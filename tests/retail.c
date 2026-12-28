/* SPDX-License-Identifier: Apache-2.0 */
/* The retail profile, on authored stand-ins only. The arguments are the
 * stand-in firmware and cartridge that tests/fixture.c writes. */
#include "checkpoint.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Far more states than the stand-ins need to reach their loop. */
enum { BOOT_BUDGET = 10000 };

/* The seeded cases, from one fixed seed each. */
enum { RANDOM_CASES = 256, RANDOM_FRAMES = 4 };

static uint8_t stand_in_firmware[MAPPY_FIRMWARE_SIZE];
static uint8_t stand_in_cart[MAPPY_CART_SIZE];

static void read_image(const char *path, uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t got = fread(bytes, 1, size, file);
    assert(got == size); /* a short read leaves nothing more to ask for */
    int more = fgetc(file);
    int closed = fclose(file);
    assert(more == EOF && closed == 0);
}

static void load(MappyMachine *machine, const uint8_t *firmware,
                 const uint8_t *cart)
{
    MappyLoad result = mappy_load_retail(
        machine, firmware, MAPPY_FIRMWARE_SIZE, NULL, 0, cart,
        MAPPY_CART_SIZE);
    assert(result == MAPPY_LOAD_OK);
}

static int booted(const MappyMachine *machine)
{
    return machine->ram[0] == 0xa5;
}

static int entered(const MappyMachine *machine)
{
    return machine->cpu.pc >= MAPPY_CART_BASE &&
           machine->cpu.pc < MAPPY_RAM_BASE;
}

/* The acknowledge of the sound reset arrived. */
static int ready(const MappyMachine *machine)
{
    return machine->video[0] == 0x5a;
}

/* Every tone byte but the last was acknowledged. */
static int sent(const MappyMachine *machine)
{
    return machine->video[1] == 0xa5;
}

static const Checkpoint boot[] = {
    {"booted", booted}, {"entered", entered}, {"ready", ready},
    {"sent", sent}
};

enum { BOOT_COUNT = sizeof(boot) / sizeof(boot[0]) };

static void check_boot(void)
{
    static MappyMachine machine;
    load(&machine, stand_in_firmware, stand_in_cart);
    assert(machine.cpu.pc == 0);
    CheckpointResult result =
        checkpoint_run(&machine, boot, BOOT_COUNT, BOOT_BUDGET);
    if (result.reached != BOOT_COUNT) {
        char message[CHECKPOINT_MESSAGE_SIZE];
        checkpoint_miss(&result, message, sizeof(message));
        (void)fprintf(stderr, "%s\n", message);
    }
    assert(result.reached == BOOT_COUNT);
    assert(result.run.reason == MAPPY_STOP_BUDGET);
    assert(machine.cpu.pc_latch & 0x08);
    assert(machine.counters.video_register_writes == 2);
}

/* Negative control: a cartridge that does not start with 'H' is never run. */
static void check_not_entered(void)
{
    static MappyMachine machine;
    static uint8_t cart[MAPPY_CART_SIZE];
    memcpy(cart, stand_in_cart, sizeof(cart));
    cart[0] = 'h';
    load(&machine, stand_in_firmware, cart);
    CheckpointResult result =
        checkpoint_run(&machine, boot, BOOT_COUNT, BOOT_BUDGET);
    char message[CHECKPOINT_MESSAGE_SIZE];
    checkpoint_miss(&result, message, sizeof(message));
    assert(result.reached == 1);
    assert(result.run.reason == MAPPY_STOP_BUDGET);
    assert(strstr(message, "last=booted stop=0"));
}

/* A retail machine whose firmware is the given bytes, the rest NOP. */
static void load_program(MappyMachine *machine, const uint8_t *program,
                         size_t size, const uint8_t *cart)
{
    static uint8_t firmware[MAPPY_FIRMWARE_SIZE];
    assert(size <= sizeof(firmware));
    memset(firmware, 0, sizeof(firmware));
    memcpy(firmware, program, size);
    load(machine, firmware, cart);
}

/* Every refusal has its own value and leaves a running machine untouched. */
static void check_refusals(void)
{
    static MappyMachine machine, before;
    static uint8_t firmware[MAPPY_FIRMWARE_SIZE + 1];
    static uint8_t chr[MAPPY_CHR_SIZE + 1];
    static uint8_t cart[MAPPY_CART_SIZE + 1];
    const struct {
        const uint8_t *firmware;
        size_t firmware_size;
        const uint8_t *chr;
        size_t chr_size;
        const uint8_t *cart;
        size_t cart_size;
        MappyLoad expected;
    } cases[] = {
        {NULL, MAPPY_FIRMWARE_SIZE, NULL, 0, cart, MAPPY_CART_SIZE,
         MAPPY_LOAD_FIRMWARE_MISSING},
        {firmware, MAPPY_FIRMWARE_SIZE - 1, NULL, 0, cart, MAPPY_CART_SIZE,
         MAPPY_LOAD_FIRMWARE_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE + 1, NULL, 0, cart, MAPPY_CART_SIZE,
         MAPPY_LOAD_FIRMWARE_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, chr, MAPPY_CHR_SIZE - 1, cart,
         MAPPY_CART_SIZE, MAPPY_LOAD_CHR_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, chr, MAPPY_CHR_SIZE + 1, cart,
         MAPPY_CART_SIZE, MAPPY_LOAD_CHR_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, NULL, MAPPY_CHR_SIZE, cart,
         MAPPY_CART_SIZE, MAPPY_LOAD_CHR_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, NULL, 0, cart, MAPPY_CART_SIZE - 1,
         MAPPY_LOAD_CART_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, NULL, 0, cart, MAPPY_CART_SIZE + 1,
         MAPPY_LOAD_CART_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, NULL, 0, NULL, MAPPY_CART_SIZE,
         MAPPY_LOAD_CART_SIZE}
    };

    load(&machine, stand_in_firmware, stand_in_cart);
    assert(mappy_run(&machine, 100).reason == MAPPY_STOP_BUDGET);
    assert(machine.cycles > 0);
    memcpy(&before, &machine, sizeof(machine));
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        MappyLoad result = mappy_load_retail(
            &machine, cases[i].firmware, cases[i].firmware_size, cases[i].chr,
            cases[i].chr_size, cases[i].cart, cases[i].cart_size);
        assert(result == cases[i].expected);
        assert(memcmp(&before, &machine, sizeof(machine)) == 0);
    }
    /* A whole character ROM is taken and kept. */
    chr[0] = 0x3c;
    assert(mappy_load_retail(&machine, firmware, MAPPY_FIRMWARE_SIZE, chr,
                             MAPPY_CHR_SIZE, cart,
                             MAPPY_CART_SIZE) == MAPPY_LOAD_OK);
    assert(machine.chr_present && machine.chr[0] == 0x3c);
}

/* The cartridge repeats every 8 KiB and the internal RAM covers its end. */
static void check_mirrors(void)
{
    static const uint16_t from[] = {0x8000, 0xa000, 0xc000, 0xe000, 0xff7f,
                                    0xff80};
    static const uint8_t expected[] = {0x21, 0x21, 0x21, 0x21, 0x43, 0x65};
    static uint8_t cart[MAPPY_CART_SIZE];
    static MappyMachine machine;
    uint8_t program[64] = {0x24, 0x80, 0xff, 0x4a, 0x65}; /* FF80h = 65h */
    size_t at = 5;
    for (size_t i = 0; i < sizeof(from) / sizeof(from[0]); ++i) {
        program[at++] = 0x24; /* LXI D,from */
        program[at++] = (uint8_t)(from[i] & 0xff);
        program[at++] = (uint8_t)(from[i] >> 8);
        program[at++] = 0x2a; /* LDAX D */
        program[at++] = 0x34; /* LXI H,FFA0h+i */
        program[at++] = (uint8_t)(0xa0 + i);
        program[at++] = 0xff;
        program[at++] = 0x3b; /* STAX H */
    }
    program[at] = 0x54; /* JMP to itself */
    program[at + 1] = (uint8_t)at;

    cart[0] = 0x21;
    cart[0x1f7f] = 0x43;
    cart[0x1f80] = 0x99;
    load_program(&machine, program, sizeof(program), cart);
    assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
    assert(memcmp(machine.ram + 0x20, expected, sizeof(expected)) == 0);
}

/* A write to either ROM is taken, changes nothing and is counted. */
static void check_rom_writes(void)
{
    static const uint8_t program[] = {
        0x24, 0x10, 0x00, 0x4a, 0x77, /* (0010h) = 77h */
        0x24, 0x00, 0xa0, 0x4a, 0x77, /* (A000h) = 77h */
        0x54, 0x0a, 0x00              /* JMP to itself */
    };
    static MappyMachine machine;
    load_program(&machine, program, sizeof(program), stand_in_cart);
    assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
    assert(machine.cpu.pc == 0x000a);
    assert(machine.firmware[0x10] == 0x00);
    assert(memcmp(machine.cart, stand_in_cart, sizeof(machine.cart)) == 0);
    assert(machine.counters.firmware_writes == 1);
    assert(machine.counters.cart_writes == 1);
    load(&machine, stand_in_firmware, stand_in_cart);
    assert(machine.counters.firmware_writes == 0);
    assert(machine.counters.cart_writes == 0);
}

/* There is no open bus: what is not mapped stops and names the access. */
static void check_unmapped(void)
{
    static const struct {
        uint16_t address;
        uint8_t write;
    } cases[] = {
        {0x1000, 0}, {0x1fff, 0}, {0x3404, 0}, {0x3600, 0},
        {0x1000, 1}, {0x1fff, 1}, {0x3404, 1}
    };
    static MappyMachine machine;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint8_t program[5] = {0x24, (uint8_t)(cases[i].address & 0xff),
                              (uint8_t)(cases[i].address >> 8), 0x2a, 0x00};
        if (cases[i].write)
            program[3] = 0x4a; /* MVIX D,00h */
        load_program(&machine, program, sizeof(program), stand_in_cart);
        MappyRun run = mappy_run(&machine, 1000);
        assert(run.reason ==
               (cases[i].write ? MAPPY_STOP_WRITE : MAPPY_STOP_READ));
        assert(run.address == cases[i].address && run.pc == 3);
    }
}

/* The same store: a stop for the diagnostic, ignored by the retail board. */
static void check_profiles_differ(void)
{
    static const uint8_t store[] = {
        0x24, 0x00, 0x80, 0x4a, 0x01, /* (8000h) = 01h */
        0x54, 0x05, 0x80              /* JMP to itself */
    };
    static const uint8_t enter[] = {0x54, 0x00, 0x80}; /* JMP 8000h */
    static uint8_t image[MAPPY_IMAGE_SIZE] = {'M', 'H', 'D', 'G', 1, 1, 0, 0};
    static MappyMachine machine;

    memcpy(image + MAPPY_HEADER_SIZE, store, sizeof(store));
    assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
    MappyRun run = mappy_run(&machine, 1000);
    assert(run.reason == MAPPY_STOP_WRITE && run.address == 0x8000);

    load_program(&machine, enter, sizeof(enter), image + MAPPY_HEADER_SIZE);
    assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
    assert(machine.counters.cart_writes == 1);
}

static void check_cart_instructions(void)
{
    static const uint8_t enter[] = {0x00, 0x54, 0x00, 0x80}; /* NOP, JMP */
    static uint8_t cart[MAPPY_CART_SIZE] = {0x00, 0x00, 0x54, 0x02, 0x80};
    static MappyMachine machine;
    load_program(&machine, enter, sizeof(enter), cart);
    for (int i = 0; i < 2; ++i)
        (void)checkpoint_step(&machine, CHECKPOINT_STEP_STATES);
    assert(machine.cpu.pc == 0x8000);
    assert(machine.counters.cart_instructions == 0);
    for (int i = 0; i < 4; ++i)
        (void)checkpoint_step(&machine, CHECKPOINT_STEP_STATES);
    assert(machine.counters.cart_instructions == 4);
}

/* Run a program that ends by looping on itself, on the retail profile. */
static void run_program(MappyMachine *machine, const uint8_t *program,
                        size_t size)
{
    static uint8_t looped[256];
    assert(size + 3 <= sizeof(looped));
    memcpy(looped, program, size);
    looped[size] = 0x54; /* JMP to itself */
    looped[size + 1] = (uint8_t)size;
    looped[size + 2] = 0;
    load_program(machine, looped, size + 3, stand_in_cart);
    assert(mappy_run(machine, 2000).reason == MAPPY_STOP_BUDGET);
    assert(machine->cpu.pc == size);
}

/* A read-modify-write of port C must not clear the other latches. */
static void check_port_c_keeps_latches(void)
{
    static const uint8_t program[] = {
        0x69, 0x28, 0x4d, 0xc2, /* MVI A,28h; MOV PC,A */
        0x64, 0x9a, 0x40        /* ORI PC,40h */
    };
    static MappyMachine machine;
    run_program(&machine, program, sizeof(program));
    assert((machine.cpu.pc_latch & 0x68) == 0x68);
}

/* MC, then the latch, then MOV A,PC into the first RAM byte. */
static void check_port_c_reads(void)
{
    static const struct {
        uint8_t mc, latch, paused, timer, expected;
    } cases[] = {
        {0xff, 0xff, 0, 0, 0x79}, {0xff, 0xff, 1, 0, 0x78},
        {0xff, 0x00, 0, 0, 0x01}, {0xfc, 0xff, 1, 0, 0x7b},
        {0xfc, 0x00, 0, 0, 0x00}, {0xfd, 0xff, 1, 0, 0x7a},
        {0x87, 0xff, 0, 0, 0x01}, {0x87, 0xff, 0, 1, 0x11},
        {0xf7, 0xff, 0, 0, 0x71}
    };
    static MappyMachine machine;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint8_t program[] = {
            0x69, cases[i].mc, 0x4d, 0xc5,    /* MOV MC,A */
            0x24, 0x80, 0xff,                 /* LXI D,FF80h */
            0x69, cases[i].latch, 0x4d, 0xc2, /* MOV PC,A */
            0x4c, 0xc2, 0x3a,                 /* MOV A,PC; STAX D */
            0x54, 0x0e, 0x00                  /* JMP to itself */
        };
        load_program(&machine, program, sizeof(program), stand_in_cart);
        machine.buttons = cases[i].paused ? (uint32_t)MAPPY_INPUT_PAUSE : 0;
        machine.cpu.timer_ff = cases[i].timer;
        assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
        assert(machine.ram[0] == cases[i].expected);
    }
}

/* The diagnostic reads only the pause bit, whatever it drives. */
static void check_port_c_diagnostic(void)
{
    static const uint8_t store[] = {
        0x69, 0xff, 0x4d, 0xc2, /* MVI A,FFh; MOV PC,A */
        0x4c, 0xc2,             /* MOV A,PC */
        0x24, 0x80, 0xff, 0x3a, /* (FF80h) = A */
        0x54, 0x0a, 0x80        /* JMP to itself */
    };
    static uint8_t image[MAPPY_IMAGE_SIZE] = {'M', 'H', 'D', 'G', 1, 1, 0, 0};
    static MappyMachine machine;
    memcpy(image + MAPPY_HEADER_SIZE, store, sizeof(store));
    assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
    assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
    assert(machine.ram[0] == 0x01);
}

static void check_bank_selects(void)
{
    static const uint8_t program[] = {
        0x69, 0x20, 0x4d, 0xc2, /* PC5 high: 1 */
        0x4d, 0xc2,             /* held: no change */
        0x64, 0x9a, 0x40,       /* PC6 high: 2 */
        0x69, 0x00, 0x4d, 0xc2, /* both low */
        0x69, 0x60, 0x4d, 0xc2, /* both high at once: 3 */
        0x69, 0x00, 0x4d, 0xc2,
        0x69, 0x9f, 0x4d, 0xc5, /* PC5 and PC6 in control mode */
        0x69, 0x60, 0x4d, 0xc2  /* latched but not driven */
    };
    static MappyMachine machine;
    run_program(&machine, program, sizeof(program));
    assert(machine.counters.bank_selects == 3);
    assert(machine.counters.bank_value == 3);

    /* The value is the latest select's pins; a release changes nothing. */
    static const uint8_t pc5[] = {0x69, 0x20, 0x4d, 0xc2, 0x69, 0x00, 0x4d, 0xc2};
    run_program(&machine, pc5, sizeof(pc5));
    assert(machine.counters.bank_selects == 1);
    assert(machine.counters.bank_value == 1);
    static const uint8_t pc6[] = {0x69, 0x40, 0x4d, 0xc2};
    run_program(&machine, pc6, sizeof(pc6));
    assert(machine.counters.bank_value == 2);
    static const uint8_t then6[] = {0x69, 0x20, 0x4d, 0xc2, 0x69, 0x60, 0x4d,
                                    0xc2};
    run_program(&machine, then6, sizeof(then6));
    assert(machine.counters.bank_selects == 2);
    assert(machine.counters.bank_value == 2);
    static const uint8_t none[] = {0x00};
    run_program(&machine, none, sizeof(none));
    assert(machine.counters.bank_selects == 0 && machine.counters.bank_value == 0);
}

static void check_port_modes(void)
{
    static const uint8_t program[] = {
        0x69, 0xff, 0x4d, 0xc4, /* MB stays FFh */
        0x4d, 0xc5,             /* MC stays FFh */
        0x69, 0x00, 0x4d, 0xc4, /* MB leaves FFh: 1 */
        0x4d, 0xc4,             /* already left */
        0x69, 0xf7, 0x4d, 0xc5, /* PC3 to control: 2 */
        0x4d, 0xc5,             /* already there */
        0x69, 0xdf, 0x4d, 0xc5, /* PC5 to control: 3 */
        0x69, 0xbf, 0x4d, 0xc5, /* PC6 to control: 4 */
        0x69, 0xef, 0x4d, 0xc5  /* PC4 does not count */
    };
    static MappyMachine machine;
    run_program(&machine, program, sizeof(program));
    assert(machine.counters.port_modes == 4);
}

static void check_per(void)
{
    static const uint8_t program[] = {
        0x48, 0x3c,       /* PER */
        0x69, 0x01,       /* MVI A,01h */
        0x77, 0x01,       /* EQI A,01h: skip the next */
        0x48, 0x3c        /* PER, skipped */
    };
    static MappyMachine machine;
    run_program(&machine, program, sizeof(program));
    assert(machine.counters.per == 1);
}

static void check_video_registers(void)
{
    static const uint8_t program[] = {
        0x24, 0xff, 0x33, 0x4a, 0x11, /* (33FFh): video RAM */
        0x24, 0x00, 0x34, 0x4a, 0x22,
        0x24, 0x01, 0x34, 0x4a, 0x33,
        0x24, 0x02, 0x34, 0x4a, 0x44,
        0x24, 0x03, 0x34, 0x4a, 0x55
    };
    static uint8_t image[MAPPY_IMAGE_SIZE] = {'M', 'H', 'D', 'G', 1, 1, 0, 0};
    static MappyMachine machine;
    run_program(&machine, program, sizeof(program));
    assert(machine.counters.video_register_writes == 4);
    assert(memcmp(machine.video + 0x13ff, "\x11\x22\x33\x44\x55", 5) == 0);

    static const uint8_t store[] = {
        0x24, 0x00, 0x34, 0x4a, 0x22, /* (3400h) = 22h */
        0x54, 0x05, 0x80              /* JMP to itself */
    };
    memcpy(image + MAPPY_HEADER_SIZE, store, sizeof(store));
    assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
    assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
    assert(machine.video[0x1400] == 0x22);
    assert(machine.counters.video_register_writes == 0);
}

static void check_vblank_timing(void)
{
    assert(mappy_vblank(0) && mappy_vblank(2802));
    assert(!mappy_vblank(2803) && !mappy_vblank(33376));
    assert(mappy_vblank(33377));
    /* Every frame target falls just before the next vblank. */
    const uint64_t period =
        (uint64_t)MAPPY_STATE_HZ * MAPPY_FRAME_RATE_DENOMINATOR;
    for (uint64_t k = 1; k < 1000; ++k) {
        uint64_t target = k * period / MAPPY_FRAME_RATE_NUMERATOR;
        assert(!mappy_vblank(target) && mappy_vblank(target + 1));
    }
    for (uint64_t i = 0; i < 100000; ++i) {
        uint64_t late = UINT64_MAX - i;
        assert(mappy_vblank(late) == mappy_vblank(late % period));
    }
}

static void run_frames(MappyMachine *machine, uint32_t buttons, int count)
{
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    for (int i = 0; i < count; ++i) {
        size_t samples = 0;
        MappyRun run = mappy_run_frame(machine, buttons, audio,
                                       MAPPY_AUDIO_MAX_SAMPLES, &samples);
        assert(run.reason == MAPPY_STOP_BUDGET);
    }
}

/* Both edges interrupt: the one that starts the first frame's picture and then
 * two for every later frame. */
static void check_vblank_interrupts(void)
{
    static MappyMachine machine;
    load(&machine, stand_in_firmware, stand_in_cart);
    assert(machine.cpu.lines & MAPPY_LINE_INT2);
    assert(!(machine.cpu.requests & MAPPY_IRQ_INT2));
    for (int frame = 1; frame <= 120; ++frame) {
        run_frames(&machine, 0, 1);
        assert(machine.counters.vblank_irqs == (uint64_t)frame * 2 - 1);
    }
    assert(machine.ram[1] == 239);
}

/* Run to a guest time in calls of at most chunk states. */
static void run_to(MappyMachine *machine, uint64_t target, uint32_t chunk)
{
    uint64_t before;
    do {
        before = machine->cycles;
        uint64_t left = target - before;
        MappyRun run =
            mappy_run(machine, left < chunk ? (uint32_t)left : chunk);
        assert(run.reason == MAPPY_STOP_BUDGET);
    } while (machine->cycles != before);
}

static void assert_same_guest(const MappyMachine *a, const MappyMachine *b)
{
    /* MappyCpu has no padding up to its last member. */
    assert(memcmp(&a->cpu, &b->cpu, offsetof(MappyCpu, halted) + 1) == 0);
    assert(memcmp(a->ram, b->ram, sizeof(a->ram)) == 0);
    assert(memcmp(a->video, b->video, sizeof(a->video)) == 0);
    assert(a->cycles == b->cycles);
    assert(a->ack.due == b->ack.due && a->ack.pending == b->ack.pending);
    assert(a->ack.high == b->ack.high && a->ack.pc3 == b->ack.pc3);
    assert(a->ack.left == b->ack.left && a->ack.pcm == b->ack.pcm);
    assert(memcmp(&a->counters, &b->counters, sizeof(a->counters)) == 0);
}

/* Splitting a run changes nothing, and a replay is equal. */
static void check_split_runs(void)
{
    static const uint32_t chunks[] = {UINT32_MAX, 64, 97, 2803, 33377};
    static MappyMachine whole, split;
    load(&whole, stand_in_firmware, stand_in_cart);
    run_to(&whole, 200000, UINT32_MAX);
    assert(whole.counters.vblank_irqs == 11);
    for (size_t i = 0; i < sizeof(chunks) / sizeof(chunks[0]); ++i) {
        load(&split, stand_in_firmware, stand_in_cart);
        run_to(&split, 200000, chunks[i]);
        assert_same_guest(&whole, &split);
    }
}

static void check_diagnostic_has_no_vblank(void)
{
    static uint8_t image[MAPPY_IMAGE_SIZE] = {
        'M', 'H', 'D', 'G', 1, 1, 0, 0,
        0x54, 0x00, 0x80 /* JMP to itself */
    };
    static MappyMachine machine;
    assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
    run_frames(&machine, 0, 3);
    assert(!(machine.cpu.lines & MAPPY_LINE_INT2));
    assert(!(machine.cpu.requests & MAPPY_IRQ_INT2));
    assert(machine.counters.vblank_irqs == 0);
}

/* The stand-in passes its sound waits at any latency, and not without an
 * acknowledge. */
static void check_handshake(void)
{
    static const uint64_t latencies[] = {50, 170, 1000, MAPPY_ACK_NEVER};
    static MappyMachine machine;
    for (size_t i = 0; i < sizeof(latencies) / sizeof(latencies[0]); ++i) {
        load(&machine, stand_in_firmware, stand_in_cart);
        assert(machine.ack.latency == 170);
        machine.ack.latency = latencies[i];
        CheckpointResult result =
            checkpoint_run(&machine, boot, BOOT_COUNT, BOOT_BUDGET);
        assert(result.run.reason == MAPPY_STOP_BUDGET);
        if (latencies[i] == MAPPY_ACK_NEVER) {
            assert(result.reached == 2);
            assert(strcmp(result.last, "entered") == 0);
            assert(machine.counters.sound_bytes == 0);
            assert(machine.counters.sound_acks == 0);
            continue;
        }
        assert(result.reached == BOOT_COUNT);
        assert(mappy_run(&machine, 20000).reason == MAPPY_STOP_BUDGET);
        assert(machine.counters.sound_bytes == 4);
        assert(machine.counters.sound_acks == 4);
        assert(machine.counters.sound_unknown == 0);
    }
}

/* The command shapes: each byte drops INT1 and every byte but the last raises
 * it again, latency states later. */
static void check_ack_commands(void)
{
    static const struct {
        uint8_t bytes[10];
        size_t size;
    } commands[] = {
        {{0x00}, 1},
        {{0x02, 0x00, 0x17, 0x10}, 4},
        {{0x01}, 10},
        /* FEh then anything but 00h does not end PCM. */
        {{0x1f, 0x00, 0xfe, 0x01, 0x00, 0xfe, 0xfe, 0x00}, 8}
    };
    MappyAck ack;
    mappy_ack_reset(&ack);
    uint64_t now = 1000;
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); ++i) {
        for (size_t at = 0; at < commands[i].size; ++at, now += 1000) {
            int more = at + 1 < commands[i].size;
            assert(mappy_ack_write(&ack, commands[i].bytes[at], now));
            assert(mappy_ack_unfinished(&ack) == more);
            assert(!mappy_ack_level(&ack, now));
            assert(!mappy_ack_level(&ack, now + 169));
            assert(mappy_ack_level(&ack, now + 170) == more);
        }
    }
    assert(!mappy_ack_write(&ack, 0x7f, now));
    assert(!mappy_ack_unfinished(&ack));
    assert(!mappy_ack_level(&ack, now + 170));
    assert(mappy_ack_write(&ack, 0x02, now));
    assert(mappy_ack_unfinished(&ack));
}

/* Every completed command increments exactly one class counter, the PCM
 * framing counters count the 1Fh bytes, and the byte invariant holds. */
static void check_command_classes(void)
{
    static const uint8_t classes[] = {
        0x24, 0x00, 0x36,                               /* LXI D,3600h */
        0x4a, 0x00,                                     /* 00h */
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10, /* 02h 00h 17h 10h */
        0x4a, 0x01,                                     /* 01h */
        0x4a, 0x11, 0x4a, 0x21, 0x4a, 0x31, 0x4a, 0x41,
        0x4a, 0x51, 0x4a, 0x61, 0x4a, 0x71, 0x4a, 0x81,
        0x4a, 0x91,                                     /* nine payload bytes */
        0x4a, 0x1f, 0x4a, 0x11, 0x4a, 0x22, 0x4a, 0x33,
        0x4a, 0xfe, 0x4a, 0x00                          /* 1Fh, data, FEh 00h */
    };
    static MappyMachine machine;
    run_program(&machine, classes, sizeof(classes));
    assert(machine.counters.sound_silence == 1);
    assert(machine.counters.sound_tone == 1);
    assert(machine.counters.sound_noise == 1);
    assert(machine.counters.sound_pcm == 1);
    assert(machine.counters.pcm_commands == 1);
    assert(machine.counters.pcm_terminators == 1);
    assert(machine.counters.pcm_bytes == 6);
    assert(machine.counters.pcm_unfinished == 0);
    assert(machine.counters.sound_unknown == 0);
    assert(machine.counters.sound_bytes ==
           machine.counters.sound_silence +
           4 * machine.counters.sound_tone +
           10 * machine.counters.sound_noise +
           machine.counters.pcm_bytes +
           machine.counters.sound_unknown +
           machine.counters.sound_abandoned);
}

/* A terminated 1Fh command is acknowledged for every byte but the last, counted
 * once as sound_pcm, and completely silent; both framing invariants hold. */
static void check_pcm_command(void)
{
    static const uint8_t program[] = {
        0x24, 0x00, 0x36,                   /* LXI D,3600h */
        0x4a, 0x1f,                         /* 1Fh */
        0x48, 0x02, 0x54, 0x05, 0x00,       /* wait for its acknowledge */
        0x4a, 0x11,                         /* a data byte */
        0x48, 0x02, 0x54, 0x0c, 0x00,
        0x4a, 0x22,
        0x48, 0x02, 0x54, 0x13, 0x00,
        0x4a, 0x33,
        0x48, 0x02, 0x54, 0x1a, 0x00,
        0x4a, 0xfe,                         /* the terminator's first byte */
        0x48, 0x02, 0x54, 0x21, 0x00,       /* wait for its acknowledge */
        0x4a, 0x00                          /* the terminator: no acknowledge */
    };
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    size_t samples = 0;

    run_program(&machine, program, sizeof(program));
    assert(machine.counters.sound_pcm == 1);
    assert(machine.counters.pcm_commands == 1);
    assert(machine.counters.pcm_terminators == 1);
    assert(machine.counters.pcm_unfinished == 0);
    assert(machine.counters.pcm_bytes == 6);
    /* Every byte of the command but the last raises INT1. */
    assert(machine.counters.sound_acks == machine.counters.pcm_bytes - 1);
    assert(machine.counters.sound_bytes ==
           machine.counters.sound_silence +
           4 * machine.counters.sound_tone +
           10 * machine.counters.sound_noise +
           machine.counters.pcm_bytes +
           machine.counters.sound_unknown +
           machine.counters.sound_abandoned);
    assert(machine.counters.pcm_commands ==
           machine.counters.pcm_terminators + machine.counters.pcm_unfinished);

    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    for (size_t i = 0; i < samples; ++i)
        assert(audio[i] == 0);
}

/* A PCM command abandoned by PC3 low counts as unfinished, never terminated,
 * and the machine is silent afterwards. */
static void check_pcm_abandoned(void)
{
    static const uint8_t program[] = {
        0x69, 0xff, 0x4d, 0xc5, /* MVI A,FFh; MOV MC,A: port C out */
        0x64, 0x9a, 0x08,       /* ORI PC,08h: raise PC3 */
        0x24, 0x00, 0x36,       /* LXI D,3600h */
        0x4a, 0x1f,             /* 1Fh: start PCM */
        0x4a, 0x11, 0x4a, 0x22, /* two data bytes */
        0x64, 0x8a, 0xf7        /* ANI PC,F7h: lower PC3, forget the command */
    };
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    size_t samples = 0;

    run_program(&machine, program, sizeof(program));
    assert(machine.counters.pcm_commands == 1);
    assert(machine.counters.pcm_unfinished == 1);
    assert(machine.counters.pcm_terminators == 0);
    assert(machine.counters.sound_pcm == 0);
    assert(machine.counters.pcm_commands ==
           machine.counters.pcm_terminators + machine.counters.pcm_unfinished);
    assert(machine.counters.sound_bytes ==
           machine.counters.sound_silence +
           4 * machine.counters.sound_tone +
           10 * machine.counters.sound_noise +
           machine.counters.pcm_bytes +
           machine.counters.sound_unknown +
           machine.counters.sound_abandoned);

    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    for (size_t i = 0; i < samples; ++i)
        assert(audio[i] == 0);
}

/* A non-PCM command abandoned mid-run by PC3 low never completes, but its
 * bytes are counted in sound_abandoned so the byte invariant still holds. */
static void check_tone_abandoned(void)
{
    static const uint8_t program[] = {
        0x69, 0xff, 0x4d, 0xc5, /* MVI A,FFh; MOV MC,A: port C out */
        0x64, 0x9a, 0x08,       /* ORI PC,08h: raise PC3 */
        0x24, 0x00, 0x36,       /* LXI D,3600h */
        0x4a, 0x02,             /* 02h: start a tone */
        0x4a, 0x00, 0x4a, 0x17, /* two of the three payload bytes */
        0x64, 0x8a, 0xf7        /* ANI PC,F7h: lower PC3, abandon the tone */
    };
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    size_t samples = 0;

    run_program(&machine, program, sizeof(program));
    assert(machine.counters.sound_bytes == 3);
    assert(machine.counters.sound_tone == 0);
    assert(machine.counters.sound_abandoned == 3);
    assert(machine.counters.sound_bytes ==
           machine.counters.sound_silence +
           4 * machine.counters.sound_tone +
           10 * machine.counters.sound_noise +
           machine.counters.pcm_bytes +
           machine.counters.sound_unknown +
           machine.counters.sound_abandoned);

    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    for (size_t i = 0; i < samples; ++i)
        assert(audio[i] == 0);
}

/* A PCM command still open at the end of a run leaves mappy_ack_unfinished
 * true and is the runner's pcm_open, the third PCM-invariant term. */
static void check_pcm_open(void)
{
    static const uint8_t program[] = {
        0x24, 0x00, 0x36,       /* LXI D,3600h */
        0x4a, 0x1f,             /* 1Fh: start PCM */
        0x4a, 0x11              /* one data byte, then spin */
    };
    static MappyMachine machine;
    uint64_t open;

    run_program(&machine, program, sizeof(program));
    assert(mappy_ack_unfinished(&machine.ack));
    assert(machine.counters.pcm_commands == 1);
    assert(machine.counters.pcm_terminators == 0);
    assert(machine.counters.pcm_unfinished == 0);
    open = mappy_ack_unfinished(&machine.ack) ? 1u : 0u;
    assert(machine.counters.pcm_commands ==
           machine.counters.pcm_terminators +
           machine.counters.pcm_unfinished + open);
}

static void check_ack_reset_line(void)
{
    MappyAck ack;
    mappy_ack_reset(&ack);
    mappy_ack_pc3(&ack, 1, 100); /* rising while idle: one acknowledge */
    assert(!mappy_ack_level(&ack, 269) && mappy_ack_level(&ack, 270));
    mappy_ack_pc3(&ack, 1, 500); /* no edge */
    assert(mappy_ack_level(&ack, 500));
    mappy_ack_pc3(&ack, 0, 600);
    assert(!mappy_ack_level(&ack, 601));
    assert(mappy_ack_write(&ack, 0x02, 700)); /* taken while low */
    assert(mappy_ack_unfinished(&ack) && mappy_ack_level(&ack, 870));
    assert(mappy_ack_write(&ack, 0x00, 880));
    mappy_ack_pc3(&ack, 1, 900); /* rising mid-command: nothing new */
    assert(mappy_ack_level(&ack, 1050));
    assert(mappy_ack_write(&ack, 0x17, 1100));
    mappy_ack_pc3(&ack, 0, 1101); /* forget, cancel and drop */
    assert(!mappy_ack_unfinished(&ack) && !mappy_ack_level(&ack, 2000));
    mappy_ack_pc3(&ack, 1, 3000);
    assert(mappy_ack_write(&ack, 0x00, 3010)); /* a whole command */
    assert(!mappy_ack_level(&ack, 9000));

    /* A due time past the end of guest time never comes, without wrapping. */
    mappy_ack_reset(&ack);
    assert(mappy_ack_write(&ack, 0x02, UINT64_MAX - 10));
    assert(!mappy_ack_level(&ack, 0) && !mappy_ack_level(&ack, UINT64_MAX));
    ack.latency = MAPPY_ACK_NEVER;
    assert(mappy_ack_write(&ack, 0x00, 0));
    assert(!mappy_ack_level(&ack, UINT64_MAX));
}

/* The guest's PC3 pin is its latch bit in port mode, else low. */
static void check_guest_reset_line(void)
{
    /* Raise PC3 and give the acknowledge time to arrive. */
    uint8_t program[120] = {0x64, 0x9a, 0x08}; /* ORI PC,08h, then NOPs */
    static MappyMachine machine;
    run_program(&machine, program, sizeof(program));
    assert(machine.cpu.lines & MAPPY_LINE_INT1);
    assert(machine.counters.sound_acks == 1);

    static const uint8_t drops[][3] = {
        {0x64, 0x8a, 0xf7}, /* ANI PC,F7h */
        {0x69, 0xf7, 0x00}  /* MVI A,F7h, for MOV MC,A below */
    };
    for (size_t i = 0; i < 2; ++i) {
        uint8_t then[125];
        memcpy(then, program, sizeof(program));
        memcpy(then + sizeof(program), drops[i], 3);
        then[123] = i ? 0x4d : 0x00;
        then[124] = i ? 0xc5 : 0x00;
        run_program(&machine, then, sizeof(then));
        assert(!(machine.cpu.lines & MAPPY_LINE_INT1));
        assert(machine.counters.sound_acks == 1);
    }

    /* PC3 given to its control signal: raising the latch is no edge. */
    uint8_t control[127] = {0x69, 0xf7, 0x4d, 0xc5, 0x64, 0x9a, 0x08};
    run_program(&machine, control, sizeof(control));
    assert(machine.counters.sound_acks == 0);

    /* An unknown byte is counted, and never a stop. */
    static const uint8_t unknown[] = {0x24, 0x00, 0x36, 0x4a, 0x7f};
    run_program(&machine, unknown, sizeof(unknown));
    assert(machine.counters.sound_bytes == 1);
    assert(machine.counters.sound_unknown == 1);
    assert(machine.counters.sound_unknown_byte == 0x7f);

    /* The first unknown byte stays; a known command never sets it. */
    static const uint8_t two[] = {0x24, 0x00, 0x36, 0x4a, 0x7f,
                                  0x24, 0x00, 0x36, 0x4a, 0x55};
    run_program(&machine, two, sizeof(two));
    assert(machine.counters.sound_unknown == 2);
    assert(machine.counters.sound_unknown_byte == 0x7f);
    static const uint8_t known[] = {0x24, 0x00, 0x36, 0x4a, 0x00};
    run_program(&machine, known, sizeof(known));
    assert(machine.counters.sound_bytes == 1);
    assert(machine.counters.sound_unknown == 0);
    assert(machine.counters.sound_unknown_byte == 0);
}

/* The retail profile turns the stand-in's tone command into an audible square:
 * every sample is 0 or exactly plus or minus 8192, the first nonzero sample is
 * plus 8192, and it begins 24 samples high then 24 low. A volume-0 tone and a
 * cartridge that writes no sound bytes are the negative controls: both are
 * exactly zero. The pad still reaches the guest. */
static void check_retail_audio(void)
{
    enum { FRAMES = 60, HALF = 24, LEVEL = 8192 };
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    static int16_t all[FRAMES * MAPPY_AUDIO_MAX_SAMPLES];
    static const uint8_t muted[] = {
        0x24, 0x00, 0x36,                               /* LXI D,3600h */
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0xe0, /* volume 0 */
        0x54, 0x0b, 0x00                                /* spin at 0x000b */
    };
    static const uint8_t quiet[] = {0x54, 0x00, 0x00}; /* spin at 0 */
    size_t total = 0;

    load(&machine, stand_in_firmware, stand_in_cart);
    for (int frame = 0; frame < FRAMES; ++frame) {
        size_t samples = 0;
        assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                               &samples).reason == MAPPY_STOP_BUDGET);
        assert(total + samples <= sizeof(all) / sizeof(all[0]));
        memcpy(all + total, audio, samples * sizeof(*audio));
        total += samples;
    }
    size_t first = 0;
    while (first < total && all[first] == 0)
        ++first;
    assert(first < total);
    for (size_t i = 0; i < total; ++i)
        assert(all[i] == 0 || all[i] == LEVEL || all[i] == -LEVEL);
    assert(all[first] == LEVEL);
    assert(first + 2 * HALF <= total);
    for (size_t i = 0; i < HALF; ++i) {
        assert(all[first + i] == LEVEL);
        assert(all[first + HALF + i] == -LEVEL);
    }
    assert(machine.counters.sound_bytes == 4);
    assert(machine.video[2] == 0xee);
    run_frames(&machine, MAPPY_INPUT_P1_T1, 1);
    assert(machine.video[2] == 0xcc);

    /* Negative controls: a volume-0 tone, and a cartridge with no sound. */
    load_program(&machine, muted, sizeof(muted), stand_in_cart);
    for (int frame = 0; frame < 2; ++frame) {
        size_t samples = 0;
        assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                               &samples).reason == MAPPY_STOP_BUDGET);
        for (size_t i = 0; i < samples; ++i)
            assert(audio[i] == 0);
    }
    assert(machine.counters.sound_bytes == 4);
    load_program(&machine, quiet, sizeof(quiet), stand_in_cart);
    for (int frame = 0; frame < 2; ++frame) {
        size_t samples = 0;
        assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                               &samples).reason == MAPPY_STOP_BUDGET);
        for (size_t i = 0; i < samples; ++i)
            assert(audio[i] == 0);
    }
    assert(machine.counters.sound_bytes == 0);
}

/* A freshly loaded retail machine that writes no sound command is exactly
 * silent for a whole frame. 14-04 extends this rather than defining a second
 * load-silence case. */
static void check_load_silence(void)
{
    static const uint8_t quiet[] = {0x54, 0x00, 0x00}; /* spin at 0 */
    static const uint8_t tone[] = {
        0x24, 0x00, 0x36,                               /* LXI D,3600h */
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10, /* 02h 00h 17h 10h */
        0x54, 0x0b, 0x00                                /* spin at 0x000b */
    };
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    size_t samples = 0;

    load_program(&machine, quiet, sizeof(quiet), stand_in_cart);
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    assert(samples == 801 || samples == 802);
    for (size_t i = 0; i < samples; ++i)
        assert(audio[i] == 0);
    assert(machine.counters.sound_bytes == 0);

    /* A reload after a tone returns to exact silence for a whole frame. */
    load_program(&machine, tone, sizeof(tone), stand_in_cart);
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    int heard = 0;
    for (size_t i = 0; i < samples; ++i)
        if (audio[i] != 0)
            heard = 1;
    assert(heard);

    load_program(&machine, quiet, sizeof(quiet), stand_in_cart);
    samples = 0;
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    assert(samples == 801 || samples == 802);
    for (size_t i = 0; i < samples; ++i)
        assert(audio[i] == 0);
    assert(machine.counters.sound_bytes == 0);
}

/* A byte of E0h selects timbre 7 at the machine seam: bits 7-5, not a masked
 * low three bits, which would select timbre 0 and the 24/24 square. Timbre 7
 * (mask 90h) at period 23 has six-sample slots: 6 high, 12 low, 6 high, 24
 * low. */
static void check_retail_timbre_selector(void)
{
    static const uint8_t program[] = {
        0x24, 0x00, 0x36,                               /* LXI D,3600h */
        0x4a, 0x02, 0x4a, 0xe0, 0x4a, 0x17, 0x4a, 0x10, /* 02h E0h 17h 10h */
        0x54, 0x0b, 0x00                                /* spin at 0x000b */
    };
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    size_t samples = 0;

    load_program(&machine, program, sizeof(program), stand_in_cart);
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    size_t first = 0;
    while (first < samples && audio[first] == 0)
        ++first;
    assert(first + 48 <= samples);
    for (size_t i = 0; i < samples; ++i)
        assert(audio[i] == 0 || audio[i] == 8192 || audio[i] == -8192);
    for (size_t i = 0; i < 6; ++i)
        assert(audio[first + i] == 8192);
    for (size_t i = 6; i < 18; ++i)
        assert(audio[first + i] == -8192);
    for (size_t i = 18; i < 24; ++i)
        assert(audio[first + i] == 8192);
    for (size_t i = 24; i < 48; ++i)
        assert(audio[first + i] == -8192);
    assert(machine.ack.completed == MAPPY_COMMAND_TONE);
}

/* A completed 00h command stops a sounding tone through the same release the
 * PC3 path uses: after the completing frame, every sample from 96 onward is
 * exactly 0, and the next full frame is entirely 0. The delay loop keeps the
 * tone sounding for several frames first. */
static void check_retail_silence_command(void)
{
    static const uint8_t program[] = {
        0x24, 0x00, 0x36,                               /* LXI D,3600h */
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10, /* 02h 00h 17h 10h */
        0x34, 0x88, 0x13,                               /* LXI H,5000 */
        0x33,                                           /* delay: DCX H */
        0x0e,                                           /* MOV A,H */
        0x60, 0x9f,                                     /* ORA A,L */
        0x48, 0x0c,                                     /* SKZ: skip the JR */
        0xf9,                                           /* JR delay (-7) */
        0x4a, 0x00,                                     /* 00h */
        0x54, 0x17, 0x00                                /* spin at 0x0017 */
    };
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    int heard = 0, completed = 0;

    load_program(&machine, program, sizeof(program), stand_in_cart);
    for (int frame = 0; frame < 20 && !completed; ++frame) {
        size_t samples = 0;
        assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                               &samples).reason == MAPPY_STOP_BUDGET);
        for (size_t i = 0; i < samples; ++i)
            if (audio[i] == 8192 || audio[i] == -8192)
                heard = 1;
        completed = machine.ack.completed == MAPPY_COMMAND_SILENCE;
    }
    assert(heard && completed);

    size_t samples = 0;
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    for (size_t i = MAPPY_SOUND_RAMP; i < samples; ++i)
        assert(audio[i] == 0);
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    for (size_t i = 0; i < samples; ++i)
        assert(audio[i] == 0);
}

/* A PC3 falling edge while a tone sounds releases every voice to exact zero:
 * the tone is heard first, then after the drop the release tail is gone within
 * one frame and the following frame is entirely silent. */
static void check_pc3_release_audio(void)
{
    static const uint8_t program[] = {
        0x64, 0x9a, 0x08,                   /* ORI PC,08h: raise PC3 */
        0x24, 0x00, 0x36,                   /* LXI D,3600h */
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10, /* tone */
        0x34, 0x88, 0x13,                   /* LXI H,5000 */
        0x33, 0x0e, 0x60, 0x9f, 0x48, 0x0c, 0xf9, /* delay loop */
        0x64, 0x8a, 0xf7,                   /* ANI PC,F7h: lower PC3 */
        0x54, 0x1b, 0x00                    /* spin at 0x001b */
    };
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    int heard = 0, dropped = 0;
    size_t samples = 0;

    load_program(&machine, program, sizeof(program), stand_in_cart);
    for (int frame = 0; frame < 20 && !dropped; ++frame) {
        assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                               &samples).reason == MAPPY_STOP_BUDGET);
        for (size_t i = 0; i < samples; ++i)
            if (audio[i] != 0)
                heard = 1;
        if (frame > 0 && machine.ack.pc3 == 0)
            dropped = 1;
    }
    assert(heard && dropped);

    /* The release is at most 96 samples into the next frame. */
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    for (size_t i = MAPPY_SOUND_RAMP; i < samples; ++i)
        assert(audio[i] == 0);
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    for (size_t i = 0; i < samples; ++i)
        assert(audio[i] == 0);
}

static uint32_t next_random(uint32_t *state)
{
    uint32_t value = *state;
    value ^= value << 13;
    value ^= value >> 17;
    value ^= value << 5;
    return *state = value;
}

/* Opcodes and operands that lead somewhere: moves, ports, the stack, calls,
 * jumps and the ALU. Uniform bytes stop sooner. */
static uint8_t likely_byte(uint32_t *state)
{
    static const uint8_t likely[] = {
        0x00, 0x04, 0x08, 0x09, 0x0e, 0x0f, 0x24, 0x2a, 0x3a, 0x44, 0x46,
        0x47, 0x48, 0x4a, 0x4c, 0x4d, 0x54, 0x57, 0x60, 0x64, 0x69, 0x77,
        0xc0, 0xc1, 0xc2, 0xc3, 0xff, 0x30, 0x34, 0x36, 0x80, 0x01, 0x02
    };
    return likely[next_random(state) % sizeof(likely)];
}

/* A buffer of exactly size random bytes, so that the sanitizer sees a read
 * past its end. The caller frees it. */
static uint8_t *random_bytes(uint32_t *state, size_t size, int likely)
{
    uint8_t *bytes = malloc(size);
    assert(bytes || size == 0);
    for (size_t at = 0; at < size; ++at)
        bytes[at] = likely ? likely_byte(state) : (uint8_t)next_random(state);
    return bytes;
}

/* Usually the right size, else one off, empty or anything up to twice it. */
static size_t random_size(uint32_t *state, size_t right)
{
    uint32_t pick = next_random(state) % 16;
    if (pick == 0)
        return right - 1;
    if (pick == 1)
        return right + 1;
    if (pick == 2)
        return 0;
    if (pick == 3)
        return next_random(state) % (2 * right);
    return right;
}

/* Run frames with inputs drawn from seed until the guest stops. */
static MappyRun play(MappyMachine *machine, uint32_t seed)
{
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    MappyRun run = {.reason = MAPPY_STOP_BUDGET};
    for (int frame = 0;
         frame < RANDOM_FRAMES && run.reason == MAPPY_STOP_BUDGET; ++frame) {
        uint32_t buttons = next_random(&seed) & (uint32_t)MAPPY_INPUT_ALL;
        size_t samples = 0;
        run = mappy_run_frame(machine, buttons, audio,
                              MAPPY_AUDIO_MAX_SAMPLES, &samples);
        assert((samples > 0) == (run.reason == MAPPY_STOP_BUDGET));
    }
    assert(run.reason != MAPPY_STOP_UNLOADED &&
           run.reason != MAPPY_STOP_REFUSED);
    return run;
}

/* Random files and sizes are refused without a change, or load and run. */
static void check_random_loads(void)
{
    static MappyMachine machine, before;
    uint32_t state = 0x4c4f4144u;
    unsigned loaded = 0, refused = 0;
    load(&machine, stand_in_firmware, stand_in_cart);
    for (unsigned i = 0; i < RANDOM_CASES; ++i) {
        size_t firmware_size = random_size(&state, MAPPY_FIRMWARE_SIZE);
        size_t chr_size = random_size(&state, MAPPY_CHR_SIZE);
        size_t cart_size = random_size(&state, MAPPY_CART_SIZE);
        int has_firmware = next_random(&state) % 16 != 0;
        int has_chr = next_random(&state) % 2 != 0;
        if (!has_chr && next_random(&state) % 8 != 0)
            chr_size = 0;
        uint8_t *firmware = random_bytes(&state, firmware_size, i % 2 != 0);
        uint8_t *chr = random_bytes(&state, chr_size, 0);
        uint8_t *cart = random_bytes(&state, cart_size, i % 2 != 0);

        memcpy(&before, &machine, sizeof(machine));
        MappyLoad result = mappy_load_retail(
            &machine, has_firmware ? firmware : NULL, firmware_size,
            has_chr ? chr : NULL, chr_size, cart, cart_size);
        int right = has_firmware && firmware &&
                    firmware_size == MAPPY_FIRMWARE_SIZE &&
                    chr_size == (has_chr ? (size_t)MAPPY_CHR_SIZE : 0) &&
                    cart && cart_size == MAPPY_CART_SIZE;
        assert((result == MAPPY_LOAD_OK) == right);
        if (result == MAPPY_LOAD_OK) {
            ++loaded;
            (void)play(&machine, next_random(&state));
        } else {
            ++refused;
            assert(memcmp(&before, &machine, sizeof(machine)) == 0);
        }
        free(firmware);
        free(chr);
        free(cart);
    }
    assert(loaded > 0 && refused > 0);
}

/* Random cartridge code behind the stand-in firmware, with random inputs for
 * each frame. Some cases stop and some run every frame, and each repeats. */
static void check_random_programs(void)
{
    static MappyMachine first, again;
    uint32_t state = 0x50524f47u;
    unsigned stopped = 0, completed = 0;
    for (unsigned i = 0; i < RANDOM_CASES; ++i) {
        uint8_t *cart = random_bytes(&state, MAPPY_CART_SIZE, i % 4 != 0);
        cart[0] = 'H';
        if (i % 4 >= 2) {
            /* A short random start, then a loop on itself. */
            size_t at = 1 + next_random(&state) % 64;
            cart[at] = 0x54;
            cart[at + 1] = (uint8_t)at;
            cart[at + 2] = MAPPY_CART_BASE >> 8;
        }
        uint32_t seed = next_random(&state);
        load(&first, stand_in_firmware, cart);
        load(&again, stand_in_firmware, cart);
        free(cart);
        MappyRun run = play(&first, seed);
        MappyRun repeat = play(&again, seed);
        assert(run.reason == repeat.reason && run.pc == repeat.pc);
        assert(run.address == repeat.address && run.opcode == repeat.opcode);
        assert_same_guest(&first, &again);
        /* Every case reaches its own code, even one that stops at once. */
        assert(first.counters.cart_instructions > 0 ||
               run.pc > MAPPY_CART_BASE);
        if (run.reason == MAPPY_STOP_BUDGET)
            ++completed;
        else
            ++stopped;
    }
    assert(stopped > 0 && completed > 0);
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    read_image(argv[1], stand_in_firmware, sizeof(stand_in_firmware));
    read_image(argv[2], stand_in_cart, sizeof(stand_in_cart));
    check_boot();
    check_not_entered();
    check_refusals();
    check_mirrors();
    check_rom_writes();
    check_unmapped();
    check_profiles_differ();
    check_cart_instructions();
    check_port_c_keeps_latches();
    check_port_c_reads();
    check_port_c_diagnostic();
    check_bank_selects();
    check_port_modes();
    check_per();
    check_video_registers();
    check_vblank_timing();
    check_vblank_interrupts();
    check_split_runs();
    check_diagnostic_has_no_vblank();
    check_handshake();
    check_ack_commands();
    check_command_classes();
    check_pcm_command();
    check_pcm_abandoned();
    check_tone_abandoned();
    check_pcm_open();
    check_ack_reset_line();
    check_guest_reset_line();
    check_retail_audio();
    check_load_silence();
    check_retail_timbre_selector();
    check_retail_silence_command();
    check_pc3_release_audio();
    check_random_loads();
    check_random_programs();
    return 0;
}
