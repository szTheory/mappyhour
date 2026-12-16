/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

#include <string.h>

enum {
    OP_NOP = 0x00,
    OP_LXI_D = 0x24,
    OP_LDAX_D = 0x2a,
    OP_STAX_D = 0x3a,
    OP_ONI_A = 0x47,
    OP_MVIX_D = 0x4a,
    OP_PREFIX_4C = 0x4c,
    OP_PREFIX_4D = 0x4d,
    OP_JMP = 0x54,
    OP_OFFI_A = 0x57,
    OP_MVI_A = 0x69,
    OP_EQI_A = 0x77,
    /* Second bytes of the prefixed instructions. */
    OP2_MOV_PA_A = 0xc0, /* after 4Dh */
    OP2_MOV_A_PB = 0xc1, /* after 4Ch */
    OP2_MOV_A_PC = 0xc2  /* after 4Ch */
};

typedef struct {
    uint8_t bytes;
    uint8_t cycles;
} Instruction;

static const Instruction instructions[256] = {
    [OP_NOP] = {1, 4},
    [OP_LXI_D] = {3, 10},
    [OP_LDAX_D] = {1, 7},
    [OP_STAX_D] = {1, 7},
    [OP_ONI_A] = {2, 7},
    [OP_MVIX_D] = {2, 10},
    [OP_PREFIX_4C] = {2, 10},
    [OP_PREFIX_4D] = {2, 10},
    [OP_JMP] = {3, 10},
    [OP_OFFI_A] = {2, 7},
    [OP_MVI_A] = {2, 7},
    [OP_EQI_A] = {2, 7}
};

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
    machine->pc = MAPPY_CART_BASE;
    /* A MappyHour choice: no key column is selected until the guest does it. */
    machine->pa = 0xff;
    machine->loaded = 1;
    return MAPPY_LOAD_OK;
}

static MappyRun guest_fault(MappyMachine *machine, MappyStop reason,
                            uint8_t opcode, uint16_t address)
{
    machine->fault = (MappyRun){
        .reason = reason, .cycles = machine->cycles, .pc = machine->pc,
        .opcode = opcode, .address = address
    };
    machine->faulted = 1;
    return machine->fault;
}

static uint16_t read_word(const uint8_t *bytes)
{
    return (uint16_t)((uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8));
}

static int in_video(uint16_t address)
{
    return address >= MAPPY_VIDEO_BASE &&
           address < MAPPY_VIDEO_BASE + MAPPY_VIDEO_SIZE;
}

static uint8_t read_port_b(const MappyMachine *machine)
{
    uint32_t rows = 0xff;
    for (size_t bit = 0; bit < sizeof(matrix) / sizeof(matrix[0]); ++bit) {
        if ((machine->buttons >> bit & 1u) &&
            !((uint32_t)machine->pa >> matrix[bit].column & 1u))
            rows &= ~(1u << matrix[bit].row);
    }
    return (uint8_t)rows;
}

/* Pause is port C bit 0, active low. The other bits read 0. */
static uint8_t read_port_c(const MappyMachine *machine)
{
    return (machine->buttons & (uint32_t)MAPPY_INPUT_PAUSE) != 0 ? 0x00 : 0x01;
}

/* 48,000 samples to 2,000,000 states is 3 to 125. */
static uint64_t sample_index(uint64_t cycles)
{
    return cycles / 125 * 3 + cycles % 125 * 3 / 125;
}

/* Produce samples up to a guest time, staying inside the frame. */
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
    mappy_sound_render(&machine->sound, sink->audio + sink->done,
                       end - sink->done);
    sink->done = end;
}

/* Returns MAPPY_STOP_BUDGET when the write was accepted. completion is the
 * guest time at which the writing instruction ends. */
static MappyStop bus_write(MappyMachine *machine, AudioSink *sink,
                           uint16_t address, uint8_t value,
                           uint64_t completion)
{
    if (in_video(address)) {
        machine->video[address - MAPPY_VIDEO_BASE] = value;
        return MAPPY_STOP_BUDGET;
    }
    if (address != MAPPY_SOUND_ADDRESS)
        return MAPPY_STOP_WRITE;
    if (sink)
        render_until(machine, sink, completion);
    return mappy_sound_write(&machine->sound, value) ? MAPPY_STOP_BUDGET
                                                     : MAPPY_STOP_SOUND;
}

/* Run whole instructions within budget. sink is NULL when no audio is taken. */
static MappyRun execute(MappyMachine *machine, uint64_t budget, AudioSink *sink)
{
    while (budget > 0) {
        uint16_t pc = machine->pc;
        if (pc < MAPPY_CART_BASE || pc >= MAPPY_CART_BASE + MAPPY_CART_SIZE)
            return guest_fault(machine, MAPPY_STOP_FETCH, 0, pc);

        size_t offset = (size_t)(pc - MAPPY_CART_BASE);
        const uint8_t *code = machine->cart + offset;
        uint8_t opcode = code[0];
        Instruction instruction = instructions[opcode];
        if (instruction.bytes == 0)
            return guest_fault(machine, MAPPY_STOP_OPCODE, opcode, pc);
        if (instruction.cycles > budget)
            break;
        if (instruction.bytes > MAPPY_CART_SIZE - offset)
            return guest_fault(machine, MAPPY_STOP_FETCH, opcode,
                               MAPPY_CART_BASE + MAPPY_CART_SIZE);
        if (instruction.cycles > UINT64_MAX - machine->cycles)
            return guest_fault(machine, MAPPY_STOP_CLOCK_LIMIT, opcode, pc);
        if ((opcode == OP_PREFIX_4C && code[1] != OP2_MOV_A_PB &&
             code[1] != OP2_MOV_A_PC) ||
            (opcode == OP_PREFIX_4D && code[1] != OP2_MOV_PA_A))
            return guest_fault(machine, MAPPY_STOP_OPCODE, opcode, pc);

        uint16_t next = (uint16_t)(pc + instruction.bytes);
        uint64_t completion = machine->cycles + instruction.cycles;
        uint8_t skip_next = 0;
        uint8_t mvi_a_chain = 0;
        MappyStop stop = MAPPY_STOP_BUDGET;

        /* A skipped instruction is consumed whole and has no other effect. */
        if (!machine->skip) {
            switch (opcode) {
            case OP_NOP:
                break;
            case OP_LXI_D:
                machine->de = read_word(code + 1);
                break;
            case OP_LDAX_D:
                if (!in_video(machine->de))
                    return guest_fault(machine, MAPPY_STOP_READ, opcode,
                                       machine->de);
                machine->a = machine->video[machine->de - MAPPY_VIDEO_BASE];
                break;
            case OP_STAX_D:
                stop = bus_write(machine, sink, machine->de, machine->a,
                                 completion);
                break;
            case OP_MVIX_D:
                stop = bus_write(machine, sink, machine->de, code[1],
                                 completion);
                break;
            case OP_PREFIX_4C:
                machine->a = code[1] == OP2_MOV_A_PB ? read_port_b(machine)
                                                     : read_port_c(machine);
                break;
            case OP_PREFIX_4D:
                machine->pa = machine->a;
                break;
            case OP_JMP:
                next = read_word(code + 1);
                break;
            case OP_ONI_A:
                skip_next = (machine->a & code[1]) != 0;
                break;
            case OP_OFFI_A:
                skip_next = (machine->a & code[1]) == 0;
                break;
            case OP_EQI_A:
                skip_next = machine->a == code[1];
                break;
            case OP_MVI_A:
                /* Only the first of consecutive MVI A instructions loads. */
                if (!machine->mvi_a_chain)
                    machine->a = code[1];
                mvi_a_chain = 1;
                break;
            }
        }
        if (stop != MAPPY_STOP_BUDGET)
            return guest_fault(machine, stop, opcode, machine->de);

        machine->skip = skip_next;
        machine->mvi_a_chain = mvi_a_chain;
        machine->pc = next;
        machine->cycles = completion;
        budget -= instruction.cycles;
    }

    return (MappyRun){
        .reason = MAPPY_STOP_BUDGET, .cycles = machine->cycles, .pc = machine->pc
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
        return guest_fault(machine, MAPPY_STOP_CLOCK_LIMIT, 0, machine->pc);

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
