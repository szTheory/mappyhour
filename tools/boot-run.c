/* SPDX-License-Identifier: Apache-2.0 */
/* A bounded headless boot of a firmware and a cartridge, with no input, over
 * the public machine API. tools/private-boot.py builds and runs it. The
 * arguments are the firmware, the character ROM or "-", and the cartridge. It
 * prints fixed names and integers: a line for each acknowledge latency and the
 * verdict, which is the run at the default latency. Exit status: 0 PASS, 1
 * FAIL, 2 the inputs could not be read or loaded. */
#include "../tests/checkpoint.h"

#include <string.h>

enum {
    FRAMES = 600,
    LAST_FRAMES = 60, /* the window the verdict looks at */
    VERDICT_LATENCY = 170,
    /* Unanswered polls of INT1 in a row that no once-a-frame look reaches in
     * the window. */
    SPIN_POLLS = 256
};

/* What one run showed. */
typedef struct {
    CheckpointResult result;
    uint64_t entry_irqs;   /* vblank interrupts when the cartridge began */
    uint64_t window_irqs;  /* and when the last frames began */
    uint64_t window_bytes; /* sound bytes and acknowledges then */
    uint64_t window_acks;
    uint64_t distinct; /* addresses executed in the last frames */
    uint64_t polls;    /* polls of INT1 there that found no request */
    uint64_t streak;   /* and how many of those ended the run */
} Boot;

static int running(const MappyMachine *machine)
{
    return machine->cycles > 0;
}

static int entered(const MappyMachine *machine)
{
    return machine->cpu.pc >= MAPPY_CART_BASE &&
           machine->cpu.pc < MAPPY_RAM_BASE;
}

static const Checkpoint checkpoints[] = {
    {"running", running}, {"entered", entered}
};

enum { CHECKPOINTS = sizeof(checkpoints) / sizeof(checkpoints[0]) };

/* The byte the CPU would fetch at this address, or 0 where the retail board
 * has none. */
static uint8_t byte_at(const MappyMachine *machine, uint16_t address)
{
    if (address < MAPPY_FIRMWARE_SIZE)
        return machine->firmware[address];
    if (address >= MAPPY_RAM_BASE)
        return machine->ram[address - MAPPY_RAM_BASE];
    if (address >= MAPPY_CART_BASE)
        return machine->cart[address & (MAPPY_CART_SIZE - 1)];
    if (address >= MAPPY_VIDEO_BASE &&
        address < MAPPY_VIDEO_BASE + MAPPY_VIDEO_SIZE)
        return machine->video[address - MAPPY_VIDEO_BASE];
    return 0;
}

/* Count the step just made from before if it executed SKIT F1 or SKNIT F1
 * (48 02 and 48 12), from what the instruction did. */
static void watch_poll(const MappyMachine *machine, const MappyCpu *before,
                       Boot *boot)
{
    uint16_t pc = before->pc;
    uint8_t second = byte_at(machine, (uint16_t)(pc + 1));
    if (before->halted || (before->psw & MAPPY_PSW_SK) != 0 ||
        machine->cpu.pc != (uint16_t)(pc + 2) ||
        byte_at(machine, pc) != 0x48 || (second != 0x02 && second != 0x12))
        return;
    int skipped = (machine->cpu.psw & MAPPY_PSW_SK) != 0;
    if (skipped == (second == 0x02)) { /* the request was set */
        boot->streak = 0;
    } else {
        ++boot->polls;
        ++boot->streak;
    }
}

static uint64_t frame_states(uint64_t frames)
{
    return frames * MAPPY_STATE_HZ * MAPPY_FRAME_RATE_DENOMINATOR /
           MAPPY_FRAME_RATE_NUMERATOR;
}

/* One instruction at a time until the next does not fit before end or the
 * guest stops, latching the checkpoints. seen, if not NULL, marks each
 * address the CPU was at, and polls of INT1 are then counted. */
static void step_to(MappyMachine *machine, uint64_t end, Boot *boot,
                    uint8_t *seen)
{
    while (boot->result.run.reason == MAPPY_STOP_BUDGET &&
           machine->cycles < end) {
        uint64_t before = machine->cycles;
        MappyCpu cpu = machine->cpu;
        boot->result.run = checkpoint_step(machine, end - before);
        if (machine->cycles == before)
            return;
        if (seen) {
            if (!cpu.halted && !seen[cpu.pc]) {
                seen[cpu.pc] = 1;
                ++boot->distinct;
            }
            watch_poll(machine, &cpu, boot);
        }
        while (boot->result.reached < CHECKPOINTS &&
               checkpoints[boot->result.reached].reached(machine)) {
            boot->result.last = checkpoints[boot->result.reached++].name;
            if (boot->result.reached == CHECKPOINTS)
                boot->entry_irqs = machine->counters.vblank_irqs;
        }
    }
}

static Boot boot_run(MappyMachine *machine)
{
    static uint8_t seen[UINT16_MAX + 1];
    uint64_t end = frame_states(FRAMES);
    uint64_t window = frame_states(FRAMES - LAST_FRAMES);
    memset(seen, 0, sizeof(seen));

    Boot boot = {0};
    boot.result =
        checkpoint_run(machine, checkpoints, CHECKPOINTS, window);
    if (boot.result.reached == CHECKPOINTS)
        boot.entry_irqs = machine->counters.vblank_irqs;
    step_to(machine, window, &boot, NULL);
    boot.window_irqs = machine->counters.vblank_irqs;
    boot.window_bytes = machine->counters.sound_bytes;
    boot.window_acks = machine->counters.sound_acks;
    step_to(machine, end, &boot, seen);
    return boot;
}

/* The first thing that fails the run, or "none". */
static const char *failure(const MappyMachine *machine, const Boot *boot)
{
    if (boot->result.run.reason != MAPPY_STOP_BUDGET)
        return "guest-stop";
    if (boot->result.reached < CHECKPOINTS)
        return "not-entered";
    if (machine->counters.vblank_irqs == boot->entry_irqs)
        return "no-vblank";
    if (machine->counters.vblank_irqs == boot->window_irqs)
        return "vblank-stopped";
    if (mappy_ack_unfinished(&machine->ack) &&
        machine->counters.sound_bytes == boot->window_bytes)
        return "sound-stalled";
    /* A wait after a command that the stand-in takes as complete: no
     * acknowledge is coming. */
    if (!machine->ack.pending &&
        ((boot->polls > 0 &&
          machine->counters.sound_acks == boot->window_acks) ||
         boot->streak >= SPIN_POLLS))
        return "sound-wait";
    return "none";
}

static const char *stop_name(MappyStop reason)
{
    switch (reason) {
    case MAPPY_STOP_BUDGET: return "budget";
    case MAPPY_STOP_UNLOADED: return "unloaded";
    case MAPPY_STOP_OPCODE: return "opcode";
    case MAPPY_STOP_FETCH: return "fetch";
    case MAPPY_STOP_WRITE: return "write";
    case MAPPY_STOP_CLOCK_LIMIT: return "clock-limit";
    case MAPPY_STOP_READ: return "read";
    case MAPPY_STOP_SOUND: return "sound";
    case MAPPY_STOP_PERIPHERAL: return "peripheral";
    case MAPPY_STOP_REFUSED: return "refused";
    }
    return "unknown";
}

static void report(const MappyMachine *machine, const Boot *boot,
                   uint64_t latency)
{
    const MappyCounters *c = &machine->counters;
    const char *reason = failure(machine, boot);
    const struct {
        const char *name;
        uint64_t value;
    } figures[] = {
        {"cycles", machine->cycles},
        {"firmware_writes", c->firmware_writes},
        {"cart_writes", c->cart_writes},
        {"cart_instructions", c->cart_instructions},
        {"bank_selects", c->bank_selects},
        {"port_modes", c->port_modes},
        {"per", c->per},
        {"video_register_writes", c->video_register_writes},
        {"vblank_irqs", c->vblank_irqs},
        {"sound_bytes", c->sound_bytes},
        {"sound_unknown", c->sound_unknown},
        {"sound_acks", c->sound_acks},
        {"acks_last", c->sound_acks - boot->window_acks},
        {"polls_last", boot->polls},
        {"distinct_last", boot->distinct}
    };
    (void)printf("private-boot: latency=%" PRIu64 " result=%s reason=%s",
                 latency, strcmp(reason, "none") == 0 ? "PASS" : "FAIL",
                 reason);
    for (size_t i = 0; i < sizeof(figures) / sizeof(figures[0]); ++i)
        (void)printf(" %s=%" PRIu64, figures[i].name, figures[i].value);
    (void)printf("\n");
}

/* Where a failed verdict run got to, and its stop if the guest made one. */
static void report_miss(const Boot *boot)
{
    char message[CHECKPOINT_MESSAGE_SIZE];
    checkpoint_miss(&boot->result, message, sizeof(message));
    (void)printf("%s\n", message);
    const MappyRun *run = &boot->result.run;
    if (run->reason != MAPPY_STOP_BUDGET)
        (void)printf("stop reason=%s pc=%04x opcode=%02x address=%04x\n",
                     stop_name(run->reason), (unsigned)run->pc,
                     (unsigned)run->opcode, (unsigned)run->address);
}

/* Read a file of at most size bytes. Returns its length, or size + 1 if it is
 * longer, and 0 if it could not be read. bytes holds size + 1. */
static size_t read_file(const char *path, uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    size_t got = fread(bytes, 1, size + 1, file);
    int failed = ferror(file);
    if (fclose(file) != 0 || failed)
        return 0;
    return got;
}

int main(int argc, char **argv)
{
    static uint8_t firmware[MAPPY_FIRMWARE_SIZE + 1];
    static uint8_t chr[MAPPY_CHR_SIZE + 1];
    static uint8_t cart[MAPPY_CART_SIZE + 1];
    static MappyMachine machine;
    static const uint64_t latencies[] = {50, VERDICT_LATENCY, 1000};

    if (argc != 4 && argc != 5)
        return 2;
    FILE *notes = NULL;
    if (argc == 5) {
        notes = fopen(argv[4], "a");
        if (!notes)
            return 2;
    }
    size_t firmware_size =
        read_file(argv[1], firmware, MAPPY_FIRMWARE_SIZE);
    int has_chr = strcmp(argv[2], "-") != 0;
    size_t chr_size = has_chr ? read_file(argv[2], chr, MAPPY_CHR_SIZE) : 0;
    size_t cart_size = read_file(argv[3], cart, MAPPY_CART_SIZE);

    const char *verdict = "none";
    for (size_t i = 0; i < sizeof(latencies) / sizeof(latencies[0]); ++i) {
        if (mappy_load_retail(&machine, firmware, firmware_size,
                              has_chr ? chr : NULL, chr_size, cart,
                              cart_size) != MAPPY_LOAD_OK) {
            if (notes)
                (void)fclose(notes);
            return 2;
        }
        machine.ack.latency = latencies[i];
        Boot boot = boot_run(&machine);
        report(&machine, &boot, latencies[i]);
        if (notes &&
            fprintf(notes,
                    "boot latency=%" PRIu64 " bank_selects=%" PRIu64
                    " bank_value=%u sound_unknown=%" PRIu64
                    " sound_unknown_byte=%u\n",
                    latencies[i], machine.counters.bank_selects,
                    (unsigned)machine.counters.bank_value,
                    machine.counters.sound_unknown,
                    (unsigned)machine.counters.sound_unknown_byte) < 0) {
            (void)fclose(notes);
            return 2;
        }
        if (latencies[i] == VERDICT_LATENCY) {
            verdict = failure(&machine, &boot);
            if (strcmp(verdict, "none") != 0)
                report_miss(&boot);
        }
    }
    if (notes && fclose(notes) != 0)
        return 2;
    if (strcmp(verdict, "none") != 0) {
        (void)printf("private-boot: FAIL reason=%s\n", verdict);
        return 1;
    }
    (void)printf("private-boot: PASS\n");
    return 0;
}
