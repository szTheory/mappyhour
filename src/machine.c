/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

#include <string.h>

/* The four bytes at the end of video memory are the video chip's registers.
 * PER is 48 3C, INT2 enters at 0020h and port C bit 3 is the sound reset. */
enum { VIDEO_REGISTERS = 0x3400, PER_OPCODE = 0x483c, INT2_VECTOR = 0x0020,
       SOUND_RESET_PIN = 0x08 };

enum { FRAME_LINES = 262, FIRST_BLANK_LINE = 240 };

/* Port A selects columns and port B reads rows, both active low. Indexed by
 * input bit; pause is not part of the matrix. */
static const struct {
    uint8_t column;
    uint8_t row;
} matrix[] = {
    {0, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 2}, {1, 2}, /* player 1 */
    {0, 3}, {0, 4}, {1, 3}, {1, 4}, {0, 5}, {1, 5}, /* player 2 */
    {2, 6}, {2, 7}, {3, 6}, {3, 7}, {4, 6}, {4, 7}, /* keypad 0-5 */
    {5, 6}, {5, 7}, {6, 6}, {6, 7}, {7, 6}, {7, 7}  /* keypad 6-9, CL, EN */
};

/* The audio of one frame, counted in samples since the machine was reset. */
typedef struct {
    int16_t *audio;
    uint64_t first;
    size_t length;
    size_t done;
} AudioSink;

/* What the CPU's bus callbacks need for one instruction. */
typedef struct {
    MappyMachine *machine;
    AudioSink *sink; /* NULL when no audio is taken */
    uint64_t completion; /* guest time at which the instruction ends */
} Bus;

MappyLoad mappy_load(MappyMachine *machine, const uint8_t *image, size_t size)
{
    static const uint8_t magic[] = {'M', 'H', 'D', 'G'};
    if (!image || size < MAPPY_HEADER_SIZE)
        return MAPPY_LOAD_MALFORMED;
    if (memcmp(image, magic, sizeof(magic)) != 0)
        return MAPPY_LOAD_UNSUPPORTED;
    if (image[4] != 1)
        return MAPPY_LOAD_UNSUPPORTED;
    if (size != MAPPY_IMAGE_SIZE || image[6] != 0 || image[7] != 0)
        return MAPPY_LOAD_MALFORMED;
    if (image[5] != 1)
        return MAPPY_LOAD_UNSUPPORTED;

    memset(machine, 0, sizeof(*machine));
    memcpy(machine->cart, image + MAPPY_HEADER_SIZE, sizeof(machine->cart));
    mappy_cpu_reset(&machine->cpu);
    machine->cpu.pc = MAPPY_CART_BASE;
    machine->loaded = 1;
    return MAPPY_LOAD_OK;
}

MappyLoad mappy_load_retail(MappyMachine *machine,
                            const uint8_t *firmware, size_t firmware_size,
                            const uint8_t *chr, size_t chr_size,
                            const uint8_t *cart, size_t cart_size)
{
    if (!firmware)
        return MAPPY_LOAD_FIRMWARE_MISSING;
    if (firmware_size != MAPPY_FIRMWARE_SIZE)
        return MAPPY_LOAD_FIRMWARE_SIZE;
    if (chr_size != (chr ? (size_t)MAPPY_CHR_SIZE : 0))
        return MAPPY_LOAD_CHR_SIZE;
    if (!cart || cart_size != MAPPY_CART_SIZE)
        return MAPPY_LOAD_CART_SIZE;

    memset(machine, 0, sizeof(*machine));
    memcpy(machine->firmware, firmware, sizeof(machine->firmware));
    if (chr) {
        memcpy(machine->chr, chr, sizeof(machine->chr));
        machine->chr_present = 1;
    }
    memcpy(machine->cart, cart, sizeof(machine->cart));
    mappy_cpu_reset(&machine->cpu); /* PC 0: the firmware's first byte */
    /* The pin is high at the start of blanking. Setting the level directly
     * latches no request. */
    machine->cpu.lines |= MAPPY_LINE_INT2;
    mappy_ack_reset(&machine->ack);
    mappy_sound_reset(&machine->sound);
    machine->retail = 1;
    machine->loaded = 1;
    return MAPPY_LOAD_OK;
}

/* The raster has 262 lines a frame and blanks from line 240. Guest time 0 is
 * taken to be the start of blanking. */
int mappy_vblank(uint64_t cycles)
{
    /* A frame is period / MAPPY_FRAME_RATE_NUMERATOR states, and the phase is
     * the part of one in period-ths. Reducing first keeps the products small. */
    const uint64_t period =
        (uint64_t)MAPPY_STATE_HZ * MAPPY_FRAME_RATE_DENOMINATOR;
    uint64_t phase =
        cycles % period * (uint64_t)MAPPY_FRAME_RATE_NUMERATOR % period;
    uint64_t line =
        (FIRST_BLANK_LINE + phase * FRAME_LINES / period) % FRAME_LINES;
    return line >= FIRST_BLANK_LINE;
}

static MappyRun guest_fault(MappyMachine *machine, MappyStop reason,
                            uint16_t opcode, uint16_t address)
{
    machine->fault = (MappyRun){
        .reason = reason, .cycles = machine->cycles, .pc = machine->cpu.pc,
        .opcode = opcode, .address = address
    };
    machine->faulted = 1;
    return machine->fault;
}

static int in_video(uint16_t address)
{
    return address >= MAPPY_VIDEO_BASE &&
           address < MAPPY_VIDEO_BASE + MAPPY_VIDEO_SIZE;
}

/* Internal RAM runs to the last address. */
static int in_ram(uint16_t address)
{
    return address >= MAPPY_RAM_BASE;
}

static uint8_t read_port_b(const MappyMachine *machine, uint8_t select)
{
    uint32_t rows = 0xff;
    for (size_t bit = 0; bit < sizeof(matrix) / sizeof(matrix[0]); ++bit) {
        if ((machine->buttons >> bit & 1u) &&
            !((uint32_t)select >> matrix[bit].column & 1u))
            rows &= ~(1u << matrix[bit].row);
    }
    return (uint8_t)rows;
}

/* Pause is port C bit 0, active low. The other bits read 0. */
static uint8_t read_port_c(const MappyMachine *machine)
{
    return (machine->buttons & (uint32_t)MAPPY_INPUT_PAUSE) != 0 ? 0x00 : 0x01;
}

/* Retail port C. MC bits 0 and 1 make PC0 and PC1 inputs; PC2 and PC7 are
 * always inputs; a clear MC bit gives one of PC3 to PC6 to its control signal
 * (datasheet). An input reads the board, an output its latch. The board bits
 * that read 0, and their grades as in docs/cpu.md:
 * PC1  assumed   not connected, per the hobby analysis TKD
 * PC2  assumed   ground, per TKD
 * PC7  emulator  the cartridge line, unused
 * A control signal reads 0: emulator, and assumed for SAK on PC3. The CPU
 * puts the timer output on PC4 itself. */
static uint8_t read_retail_port_c(const MappyMachine *machine, uint8_t latch)
{
    unsigned mc = machine->cpu.mc;
    unsigned inputs = 0x84u | (mc & 0x03u);
    unsigned control = ~mc & 0x78u;
    return (uint8_t)((read_port_c(machine) & inputs) |
                     (latch & ~inputs & ~control));
}

/* 48,000 samples to 2,000,000 states is 3 to 125. */
static uint64_t sample_index(uint64_t cycles)
{
    return cycles / 125 * 3 + cycles % 125 * 3 / 125;
}

/* Produce samples up to a guest time, staying inside the frame. The retail
 * mixer derives every sample from the absolute index, so a run with no sink
 * shifts nothing. */
static void render_until(MappyMachine *machine, AudioSink *sink,
                         uint64_t cycles)
{
    uint64_t index = sample_index(cycles);
    if (index <= sink->first)
        return;
    size_t end = index - sink->first < sink->length ?
        (size_t)(index - sink->first) : sink->length;
    if (end <= sink->done)
        return;
    if (machine->retail)
        mappy_sound_retail_render(&machine->sound, sink->audio + sink->done,
                                  end - sink->done, sink->first + sink->done);
    else
        mappy_sound_render(&machine->sound, sink->audio + sink->done,
                           end - sink->done);
    sink->done = end;
}

/* Firmware and cartridge, as the profile maps them. The retail board decodes 13
 * address bits of an 8 KiB cartridge, so it repeats up to the internal RAM; the
 * diagnostic has it once. Internal RAM is checked first. */
static int read_rom(const MappyMachine *machine, uint16_t address,
                    uint8_t *value)
{
    if (machine->retail && address < MAPPY_FIRMWARE_SIZE) {
        *value = machine->firmware[address];
        return 1;
    }
    if (address >= MAPPY_CART_BASE &&
        (machine->retail || address < MAPPY_CART_BASE + MAPPY_CART_SIZE)) {
        *value = machine->cart[address & (MAPPY_CART_SIZE - 1)];
        return 1;
    }
    return 0;
}

/* The retail board's two ROMs, whose writes are ignored and counted: the
 * counter for this address, or NULL if it is neither. */
static uint64_t *rom_write_counter(MappyMachine *machine, uint16_t address)
{
    if (!machine->retail || in_ram(address))
        return NULL;
    if (address < MAPPY_FIRMWARE_SIZE)
        return &machine->counters.firmware_writes;
    if (address >= MAPPY_CART_BASE)
        return &machine->counters.cart_writes;
    return NULL;
}

/* The one decode of mapped memory, for fetch and data. The sound address is
 * write-only. */
static int bus_read(void *context, uint16_t address, uint8_t *value)
{
    const MappyMachine *machine = ((const Bus *)context)->machine;
    if (in_video(address)) {
        *value = machine->video[address - MAPPY_VIDEO_BASE];
        return 1;
    }
    if (in_ram(address)) {
        *value = machine->ram[address - MAPPY_RAM_BASE];
        return 1;
    }
    return read_rom(machine, address, value);
}

static MappyCpuStatus bus_accepts(void *context, uint16_t address,
                                  uint8_t value)
{
    MappyMachine *machine = ((const Bus *)context)->machine;
    if (in_video(address) || in_ram(address) ||
        rom_write_counter(machine, address))
        return MAPPY_CPU_OK;
    if (address != MAPPY_SOUND_ADDRESS)
        return MAPPY_CPU_WRITE;
    if (machine->retail) /* the handshake takes any byte */
        return MAPPY_CPU_OK;
    /* Ask a copy of the sound model. One instruction writes distinct
     * addresses, so at most one of its bytes comes here. */
    MappySound probe = machine->sound;
    return mappy_sound_write(&probe, value) ? MAPPY_CPU_OK : MAPPY_CPU_SOUND;
}

/* Record which fields of a completed 01h payload take more than one value.
 * noise_varied gets bit i when payload byte i differs from the previous
 * payload; noise_enable_varied gets bit i for each differing enable bit of the
 * control byte. Counts only: the previous payload is kept, nothing is printed. */
static void observe_noise(MappyCounters *counters, const uint8_t *payload)
{
    if (counters->noise_seen) {
        for (size_t i = 0; i < sizeof(counters->noise_last); ++i)
            if (payload[i] != counters->noise_last[i])
                counters->noise_varied |= UINT64_C(1) << i;
        unsigned changed =
            (unsigned)(payload[8] ^ counters->noise_last_control) & 0x0fu;
        for (size_t i = 0; i < 4; ++i)
            if (changed & (1u << i))
                counters->noise_enable_varied |= UINT64_C(1) << i;
    }
    memcpy(counters->noise_last, payload, sizeof(counters->noise_last));
    counters->noise_last_control = payload[8];
    counters->noise_seen = 1;
}

static void bus_write(void *context, uint16_t address, uint8_t value)
{
    const Bus *bus = context;
    if (in_video(address)) {
        bus->machine->video[address - MAPPY_VIDEO_BASE] = value;
        /* Stored, but retail video is not modelled. */
        if (bus->machine->retail && address >= VIDEO_REGISTERS)
            ++bus->machine->counters.video_register_writes;
        return;
    }
    if (in_ram(address)) {
        bus->machine->ram[address - MAPPY_RAM_BASE] = value;
        return;
    }
    uint64_t *ignored = rom_write_counter(bus->machine, address);
    if (ignored) {
        ++*ignored;
        return;
    }
    if (bus->machine->retail) {
        MappyMachine *machine = bus->machine;
        MappyCounters *counters = &machine->counters;
        /* Render up to the completing instruction, then apply the command at
         * that sample, so its onset falls exactly where the write completed. */
        if (bus->sink)
            render_until(machine, bus->sink, bus->completion);
        ++counters->sound_bytes;
        if (!mappy_ack_write(&machine->ack, value, bus->completion)) {
            if (counters->sound_unknown == 0)
                counters->sound_unknown_byte = value;
            ++counters->sound_unknown;
        }
        switch (machine->ack.completed) {
        case MAPPY_COMMAND_SILENCE: ++counters->sound_silence; break;
        case MAPPY_COMMAND_TONE: ++counters->sound_tone; break;
        case MAPPY_COMMAND_NOISE:
            ++counters->sound_noise;
            observe_noise(counters, machine->ack.payload);
            break;
        case MAPPY_COMMAND_PCM: ++counters->sound_pcm; break;
        default: break;
        }
        if (machine->ack.pcm_started)
            ++counters->pcm_commands;
        if (machine->ack.pcm_byte)
            ++counters->pcm_bytes;
        if (machine->ack.pcm_terminated)
            ++counters->pcm_terminators;
        if (machine->ack.completed == MAPPY_COMMAND_TONE)
            mappy_sound_tone(&machine->sound,
                             (uint8_t)((machine->ack.payload[0] >> 5) & 7u),
                             machine->ack.payload[1],
                             (uint8_t)(machine->ack.payload[2] & 0x1fu),
                             sample_index(bus->completion));
        else if (machine->ack.completed == MAPPY_COMMAND_NOISE)
            mappy_sound_noise(&machine->sound, machine->ack.payload,
                              sample_index(bus->completion));
        else if (machine->ack.completed == MAPPY_COMMAND_SILENCE)
            mappy_sound_silence(&machine->sound,
                                sample_index(bus->completion));
        return;
    }
    if (bus->sink)
        render_until(bus->machine, bus->sink, bus->completion);
    (void)mappy_sound_write(&bus->machine->sound, value); /* accepted above */
}

static uint8_t bus_port_in(void *context, MappyCpuPort port, uint8_t latch)
{
    const MappyMachine *machine = ((const Bus *)context)->machine;
    if (port == MAPPY_PORT_A)
        return latch; /* an output port reads back what it drives */
    if (port == MAPPY_PORT_B)
        return read_port_b(machine, latch);
    return machine->retail ? read_retail_port_c(machine, latch)
                           : read_port_c(machine);
}

/* No peripheral outside the ports is implemented, so none reaches the host. */
static int bus_peripheral(void *context, MappyCpuPeripheral kind,
                          uint16_t address, uint8_t *value)
{
    (void)context;
    (void)kind;
    (void)address;
    (void)value;
    return 0;
}

static MappyStop stop_of(MappyCpuStatus status)
{
    switch (status) {
    case MAPPY_CPU_OK: return MAPPY_STOP_BUDGET;
    case MAPPY_CPU_ILLEGAL: return MAPPY_STOP_OPCODE;
    case MAPPY_CPU_FETCH: return MAPPY_STOP_FETCH;
    case MAPPY_CPU_READ: return MAPPY_STOP_READ;
    case MAPPY_CPU_WRITE: return MAPPY_STOP_WRITE;
    case MAPPY_CPU_SOUND: return MAPPY_STOP_SOUND;
    case MAPPY_CPU_PERIPHERAL: return MAPPY_STOP_PERIPHERAL;
    }
    return MAPPY_STOP_OPCODE;
}

/* Set the retail board's pins for a guest time. They follow guest state and
 * time alone, so a split run sees the same. */
static void drive_pins(MappyMachine *machine)
{
    mappy_cpu_set_line(&machine->cpu, MAPPY_LINE_INT2,
                       mappy_vblank(machine->cycles));
    int was_high = machine->ack.high;
    int high = mappy_ack_level(&machine->ack, machine->cycles);
    if (high && !was_high)
        ++machine->counters.sound_acks;
    mappy_cpu_set_line(&machine->cpu, MAPPY_LINE_INT1, high);
}

/* Count what one successful retail step did. before is the CPU as it was. */
static void observe(MappyMachine *machine, const MappyCpu *before,
                    const MappyCpuStep *step, uint16_t pc)
{
    const MappyCpu *now = &machine->cpu;
    MappyCounters *counters = &machine->counters;
    /* PC5 and PC6 are driven high when latched high in port mode. */
    unsigned driven = (unsigned)now->pc_latch & now->mc & 0x60u;
    unsigned drove = (unsigned)before->pc_latch & before->mc & 0x60u;
    if (driven & ~drove) {
        ++counters->bank_selects;
        counters->bank_value = (uint8_t)((driven & ~drove) >> 5);
    }
    /* PC3, PC5 or PC6 that was in port mode and no longer is. */
    unsigned taken = (unsigned)before->mc & ~(unsigned)now->mc & 0x68u;
    if ((before->mb == 0xff && now->mb != 0xff) || taken != 0)
        ++counters->port_modes;

    if (step->kind == MAPPY_CPU_STEP_INTERRUPT && now->pc == INT2_VECTOR)
        ++counters->vblank_irqs;
    if (step->kind != MAPPY_CPU_STEP_INSTRUCTION)
        return;
    if (pc >= MAPPY_CART_BASE)
        ++counters->cart_instructions;
    if (step->opcode == PER_OPCODE && (before->psw & MAPPY_PSW_SK) == 0)
        ++counters->per;
}

/* Run whole instructions within budget. sink is NULL when no audio is taken. */
static MappyRun execute(MappyMachine *machine, uint64_t budget, AudioSink *sink)
{
    Bus context = {.machine = machine, .sink = sink};
    const MappyBus bus = {
        &context, bus_read, bus_accepts, bus_write, bus_port_in,
        bus_peripheral
    };

    while (budget > 0) {
        if (machine->retail)
            drive_pins(machine);
        MappyCpuStep step;
        MappyCpuStatus status =
            mappy_cpu_decode(&machine->cpu, &bus, &step);
        uint16_t pc = machine->cpu.pc;
        uint16_t opcode = step.opcode;

        /* The order of these decides which stop is reported. */
        if (step.states > budget)
            break;
        if (status == MAPPY_CPU_FETCH)
            return guest_fault(machine, MAPPY_STOP_FETCH, opcode,
                               step.address);
        if (step.states > UINT64_MAX - machine->cycles)
            return guest_fault(machine, MAPPY_STOP_CLOCK_LIMIT, opcode, pc);
        if (status != MAPPY_CPU_OK)
            return guest_fault(machine, stop_of(status), opcode, step.address);

        context.completion = machine->cycles + step.states;
        MappyCpu before = machine->cpu;
        status = mappy_cpu_execute(&machine->cpu, &bus, &step);
        if (status != MAPPY_CPU_OK)
            return guest_fault(machine, stop_of(status), opcode, step.address);

        if (machine->retail) {
            observe(machine, &before, &step, pc);
            /* PC3 drives its latch in port mode, else it reads low. */
            unsigned reset = (unsigned)machine->cpu.pc_latch &
                             machine->cpu.mc & SOUND_RESET_PIN;
            int reset_before = machine->ack.pc3;
            int pcm_before = machine->ack.pcm;
            unsigned left_before = machine->ack.left;
            unsigned command_before = machine->ack.command_length;
            mappy_ack_pc3(&machine->ack, reset != 0, context.completion);
            /* A falling reset line forgets an active PCM command; that command
             * is unfinished, never terminated. */
            if (pcm_before != 0 && machine->ack.pcm == 0)
                ++machine->counters.pcm_unfinished;
            /* The falling edge releases every voice to exact zero from the
             * completing sample, sharing the 00h command's release. Render the
             * samples up to the edge first so the ramp starts there. */
            if (reset_before != 0 && machine->ack.pc3 == 0) {
                /* A non-PCM command in flight is abandoned by the same edge.
                 * Its bytes are already counted in sound_bytes, so count them
                 * here as a term of the byte invariant. */
                if (left_before > 0 && command_before >= left_before)
                    machine->counters.sound_abandoned +=
                        (uint64_t)(command_before - left_before);
                if (sink)
                    render_until(machine, sink, context.completion);
                mappy_sound_silence(&machine->sound,
                                    sample_index(context.completion));
            }
        }
        machine->cycles = context.completion;
        budget -= step.states;
    }

    return (MappyRun){
        .reason = MAPPY_STOP_BUDGET, .cycles = machine->cycles,
        .pc = machine->cpu.pc
    };
}

MappyRun mappy_run(MappyMachine *machine, uint32_t budget)
{
    if (!machine->loaded)
        return (MappyRun){.reason = MAPPY_STOP_UNLOADED};
    if (machine->faulted)
        return machine->fault;
    return execute(machine, budget, NULL);
}

MappyRun mappy_run_frame(MappyMachine *machine, uint32_t buttons,
                         int16_t *audio, size_t capacity, size_t *samples)
{
    if (samples)
        *samples = 0;
    if (!machine || !audio || !samples ||
        (buttons & ~(uint32_t)MAPPY_INPUT_ALL) != 0 ||
        capacity < MAPPY_AUDIO_MAX_SAMPLES)
        return (MappyRun){.reason = MAPPY_STOP_REFUSED};
    if (!machine->loaded)
        return (MappyRun){.reason = MAPPY_STOP_UNLOADED};
    if (machine->faulted)
        return machine->fault;

    /* mappy_run may have passed the last target; start this frame from there. */
    if (machine->cycles > machine->frame_target)
        machine->frame_target = machine->cycles;

    /* The absolute target carries the fraction of a state between frames. */
    uint64_t remainder = machine->frame_remainder +
        (uint64_t)MAPPY_STATE_HZ * MAPPY_FRAME_RATE_DENOMINATOR;
    uint64_t advance = remainder / MAPPY_FRAME_RATE_NUMERATOR;
    if (advance > UINT64_MAX - machine->frame_target)
        return guest_fault(machine, MAPPY_STOP_CLOCK_LIMIT, 0, machine->cpu.pc);

    AudioSink sink = {.audio = audio,
                      .first = sample_index(machine->frame_target)};
    machine->frame_target += advance;
    machine->frame_remainder = remainder % MAPPY_FRAME_RATE_NUMERATOR;
    machine->buttons = buttons;
    sink.length = (size_t)(sample_index(machine->frame_target) - sink.first);

    uint64_t budget = machine->frame_target > machine->cycles ?
        machine->frame_target - machine->cycles : 0;
    MappyRun run = execute(machine, budget, &sink);
    if (run.reason != MAPPY_STOP_BUDGET)
        return run;
    render_until(machine, &sink, machine->frame_target);
    *samples = sink.length;
    return run;
}
