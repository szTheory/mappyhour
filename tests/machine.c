/* SPDX-License-Identifier: Apache-2.0 */
#include "checkpoint.h"
#include "machine.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t witness[MAPPY_IMAGE_SIZE] = {
    'M', 'H', 'D', 'G', 1, 1, 0, 0,
    0x24, 0x00, 0x20, 0x69, 0x5a, 0x3a, 0x54, 0x06, 0x80
};

static void check_admission_and_budget(void)
{
    MappyMachine machine = {0};
    assert(mappy_run(&machine, 100).reason == MAPPY_STOP_UNLOADED);
    assert(mappy_load(&machine, witness, sizeof(witness)) == MAPPY_LOAD_OK);
    MappyRun run = mappy_run(&machine, 23);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 17);
    assert(run.pc == 0x8005 && machine.video[0] == 0);
    assert(mappy_load(&machine, witness, sizeof(witness) - 1) ==
           MAPPY_LOAD_MALFORMED);
    run = mappy_run(&machine, 7);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 24);
    assert(run.pc == 0x8006 && machine.video[0] == 0x5a);

    uint8_t nonmatching[MAPPY_IMAGE_SIZE];
    memcpy(nonmatching, witness, sizeof(nonmatching));
    nonmatching[5] = 2;
    assert(mappy_load(&machine, nonmatching, sizeof(nonmatching)) ==
           MAPPY_LOAD_UNSUPPORTED);
    assert(machine.video[0] == 0x5a && machine.cycles == 24);

    nonmatching[5] = 1;
    nonmatching[MAPPY_HEADER_SIZE + 4] = 0x59;
    assert(mappy_load(&machine, nonmatching, sizeof(nonmatching)) ==
           MAPPY_LOAD_OK);
    memset(nonmatching, 0, sizeof(nonmatching));
    run = mappy_run(&machine, 64);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 64);
    assert(machine.video[0] == 0x59);
}

/* Every length short of a header, each in a buffer of exactly that length, so
 * the sanitized run catches a read past it. */
static void check_short_header(void)
{
    MappyMachine machine = {0};
    for (size_t size = 1; size < MAPPY_HEADER_SIZE; ++size) {
        uint8_t *image = malloc(size);
        assert(image);
        memcpy(image, witness, size);
        assert(mappy_load(&machine, image, size) == MAPPY_LOAD_MALFORMED);
        free(image);
    }
}

static void check_faults(void)
{
    uint8_t image[MAPPY_IMAGE_SIZE];
    memcpy(image, witness, sizeof(image));
    MappyMachine machine = {0};

    /* Store to a ROM address. Failure must retain the offending instruction. */
    image[MAPPY_HEADER_SIZE + 2] = 0x80;
    assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
    MappyRun run = mappy_run(&machine, 64);
    assert(run.reason == MAPPY_STOP_WRITE && run.cycles == 17);
    assert(run.pc == 0x8005 && run.opcode == 0x3a && run.address == 0x8000);
    assert(machine.cart[0] == 0x24 && machine.video[0] == 0);
    assert(mappy_run(&machine, 0).reason == MAPPY_STOP_WRITE);

    /* JMP to the last byte of the cart, where an immediate fetch crosses it. */
    image[MAPPY_HEADER_SIZE] = 0x54;
    image[MAPPY_HEADER_SIZE + 1] = 0xff;
    image[MAPPY_HEADER_SIZE + 2] = 0x9f;
    image[sizeof(image) - 1] = 0x69;
    assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
    run = mappy_run(&machine, 64);
    assert(run.reason == MAPPY_STOP_FETCH && run.cycles == 10);
    assert(run.pc == 0x9fff && run.opcode == 0x69 && run.address == 0xa000);
}

static void check_reset_and_budget_properties(void)
{
    for (uint32_t budget = 0; budget <= 128; ++budget) {
        MappyMachine first = {0};
        MappyMachine second = {0};
        assert(mappy_load(&first, witness, sizeof(witness)) == MAPPY_LOAD_OK);
        assert(mappy_load(&second, witness, sizeof(witness)) == MAPPY_LOAD_OK);
        MappyRun run = mappy_run(&first, budget);
        MappyRun replay = mappy_run(&second, budget);
        assert(run.reason == MAPPY_STOP_BUDGET && run.cycles <= budget);
        assert(run.reason == replay.reason && run.cycles == replay.cycles);
        assert(run.pc == replay.pc && first.video[0] == second.video[0]);
        assert(first.video[0] == (budget >= 24 ? 0x5a : 0));
    }
}

/* Exercise media admission and bounded execution with repeatable byte noise. */
static void check_varied_content(void)
{
    uint32_t random = UINT32_C(0x4893cae1);
    for (size_t sample = 0; sample < 256; ++sample) {
        uint8_t image[MAPPY_IMAGE_SIZE];
        memcpy(image, witness, MAPPY_HEADER_SIZE);
        for (size_t i = MAPPY_HEADER_SIZE; i < sizeof(image); ++i) {
            random ^= random << 13;
            random ^= random >> 17;
            random ^= random << 5;
            image[i] = (uint8_t)random;
        }
        MappyMachine machine = {0};
        assert(mappy_load(&machine, image, sample) != MAPPY_LOAD_OK);
        assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
        MappyRun run = mappy_run(&machine, 64);
        assert(run.cycles <= 64);
        if (run.reason != MAPPY_STOP_BUDGET) {
            MappyRun repeat = mappy_run(&machine, 64);
            assert(repeat.reason == run.reason && repeat.cycles == run.cycles);
            assert(repeat.pc == run.pc && repeat.address == run.address);
        }
    }
}

static uint32_t xorshift(uint32_t *random)
{
    *random ^= *random << 13;
    *random ^= *random >> 17;
    *random ^= *random << 5;
    return *random;
}

/* Fill a payload with random implemented instructions and a loop back, so that
 * execution gets further than it does through plain noise. */
static void random_program(uint8_t *code, uint32_t *random)
{
    /* JMP over a RET that the calls go to, then LXI SP into internal RAM. */
    static const uint8_t start[] = {0x54, 0x04, 0x80, 0x08, 0x04, 0xc0, 0xff};
    memcpy(code, start, sizeof(start));
    size_t at = sizeof(start);
    while (at + 32 < MAPPY_CART_SIZE / 8) {
        uint32_t pick = xorshift(random);
        uint8_t byte = (uint8_t)(pick >> 8);
        uint8_t low = (uint8_t)(pick >> 16);
        uint8_t high = (uint8_t)(0x30 + (pick >> 24 & 3));
        switch (pick % 12) {
        case 0: /* point DE at video memory */
            code[at++] = 0x24;
            code[at++] = low;
            code[at++] = high;
            break;
        case 1:
            code[at++] = 0x4a;
            code[at++] = byte;
            break;
        case 2:
            code[at++] = (pick & 0x100) != 0 ? 0x2a : 0x3a;
            break;
        case 3: {
            static const uint8_t compares[] = {0x47, 0x57, 0x77, 0x69};
            code[at++] = compares[pick >> 8 & 3];
            code[at++] = low;
            break;
        }
        case 4:
            code[at++] = 0x4d;
            code[at++] = 0xc0;
            break;
        case 5:
            code[at++] = 0x4c;
            code[at++] = (pick & 0x100) != 0 ? 0xc1 : 0xc2;
            break;
        case 6: { /* a tone command, then back to video memory */
            const uint8_t tone[] = {
                0x24, 0x00, 0x36, 0x4a, 0x02, 0x4a, byte, 0x4a, low,
                0x4a, (uint8_t)(pick >> 24), 0x24, low, 0x30
            };
            memcpy(code + at, tone, sizeof(tone));
            at += sizeof(tone);
            break;
        }
        case 7: { /* PUSH any pair, POP into any but DE, the store pointer */
            static const uint8_t pops[] = {0x0f, 0x1f, 0x3f};
            code[at++] = 0x48;
            code[at++] = (uint8_t)(0x0e | (pick >> 8 & 3) << 4);
            code[at++] = 0x48;
            code[at++] = pops[(pick >> 10) % 3];
            break;
        }
        case 8: /* CALL the RET */
            code[at++] = 0x44;
            code[at++] = 0x03;
            code[at++] = 0x80;
            break;
        case 9: /* op A,r: every second byte from 88h is legal */
            code[at++] = 0x60;
            code[at++] = (uint8_t)(0x88 + byte % 0x78);
            break;
        case 10: /* ADI or SUI A */
            code[at++] = (pick & 0x100) != 0 ? 0x46 : 0x66;
            code[at++] = low;
            break;
        default:
            code[at++] = 0x00;
            break;
        }
    }
    code[at++] = 0x54;
    code[at++] = 0x00;
    code[at] = 0x80;
}

/* Random payloads and inputs stay within the frame's time and sample bounds,
 * and a fault stays put. Odd samples are plain byte noise. */
static void check_random_frames(void)
{
    static uint8_t image[MAPPY_IMAGE_SIZE];
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    static MappyMachine machine;
    uint32_t random = UINT32_C(0x1d872b41);
    unsigned completed = 0, faulted = 0, audible = 0;

    memcpy(image, witness, MAPPY_HEADER_SIZE);
    for (unsigned sample = 0; sample < 256; ++sample) {
        for (size_t i = MAPPY_HEADER_SIZE; i < sizeof(image); ++i)
            image[i] = (uint8_t)xorshift(&random);
        if (sample % 2 == 0)
            random_program(image + MAPPY_HEADER_SIZE, &random);
        assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);

        for (unsigned i = 0; i < 6; ++i) {
            uint32_t buttons = xorshift(&random) & (uint32_t)MAPPY_INPUT_ALL;
            size_t samples = 0;
            MappyRun run = mappy_run_frame(&machine, buttons, audio,
                                           MAPPY_AUDIO_MAX_SAMPLES, &samples);
            assert(machine.cycles <= machine.frame_target);
            assert(samples <= MAPPY_AUDIO_MAX_SAMPLES);
            if (run.reason == MAPPY_STOP_BUDGET) {
                assert(samples == 801 || samples == 802);
                ++completed;
                for (size_t n = 0; n < samples; ++n) {
                    if (audio[n] != 0) {
                        ++audible;
                        break;
                    }
                }
                continue;
            }
            assert(samples == 0);
            uint64_t cycles = machine.cycles;
            MappyRun again = mappy_run_frame(&machine, 0, audio,
                                             MAPPY_AUDIO_MAX_SAMPLES, &samples);
            assert(again.reason == run.reason && samples == 0);
            assert(again.pc == run.pc && again.cycles == run.cycles);
            assert(again.address == run.address);
            assert(again.opcode == run.opcode);
            assert(mappy_run(&machine, 64).reason == run.reason);
            assert(machine.cycles == cycles);
            ++faulted;
            break;
        }
    }
    /* The samples reach both outcomes, and some of them make sound. */
    assert(completed > 0 && faulted > 0 && audible > 0);
}

/* Load a small hand-built program; the rest of the cartridge is NOP. */
static void load_program(MappyMachine *machine, const uint8_t *code,
                         size_t size)
{
    uint8_t image[MAPPY_IMAGE_SIZE] = {'M', 'H', 'D', 'G', 1, 1, 0, 0};
    memcpy(image + MAPPY_HEADER_SIZE, code, size);
    assert(mappy_load(machine, image, sizeof(image)) == MAPPY_LOAD_OK);
}

static uint16_t de(const MappyMachine *machine)
{
    return (uint16_t)((uint32_t)machine->cpu.reg[MAPPY_REG_D] << 8 |
                      machine->cpu.reg[MAPPY_REG_E]);
}

/* LXI SP, a call to a RET, then the instruction after the CALL. */
static void check_call_and_return(void)
{
    static const uint8_t code[] = {
        0x04, 0x90, 0xff, /* LXI SP,FF90h */
        0x44, 0x0c, 0x80, /* CALL 800Ch */
        0x24, 0x34, 0x12, /* LXI D,1234h */
        0x54, 0x09, 0x80, /* spin */
        0x08              /* RET */
    };
    MappyMachine machine = {0};
    load_program(&machine, code, sizeof(code));
    MappyRun run = mappy_run(&machine, 26);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 26);
    assert(run.pc == 0x800c && machine.cpu.sp == 0xff8e);
    assert(machine.ram[0x0e] == 0x06 && machine.ram[0x0f] == 0x80);
    run = mappy_run(&machine, 21);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 47);
    assert(run.pc == 0x8009 && machine.cpu.sp == 0xff90);
    assert(de(&machine) == 0x1234);

    /* Any split of the budget reaches the same state. */
    static MappyMachine whole, split;
    load_program(&whole, code, sizeof(code));
    assert(mappy_run(&whole, 200).reason == MAPPY_STOP_BUDGET);
    for (uint32_t step = 16; step <= 48; ++step) {
        load_program(&split, code, sizeof(code));
        uint64_t previous;
        do {
            previous = split.cycles;
            uint64_t left = 200 - split.cycles;
            uint32_t budget = left < step ? (uint32_t)left : step;
            assert(mappy_run(&split, budget).reason == MAPPY_STOP_BUDGET);
        } while (split.cycles != previous);
        assert(split.cycles == whole.cycles && split.cpu.pc == whole.cpu.pc);
        assert(split.cpu.sp == whole.cpu.sp && de(&split) == de(&whole));
        assert(memcmp(split.ram, whole.ram, sizeof(whole.ram)) == 0);
    }
}

/* A push that reaches unmapped memory changes nothing, even when its first
 * byte would have been taken. */
static void check_refused_call(void)
{
    static const struct {
        uint16_t sp, refused;
    } cases[] = {
        {0x8100, 0x80ff}, /* cartridge ROM */
        {0xff81, 0xff7f}  /* the low byte falls below internal RAM */
    };
    static MappyMachine machine, before;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint8_t code[] = {
            0x04, (uint8_t)(cases[i].sp & 0xff), (uint8_t)(cases[i].sp >> 8),
            0x44, 0x00, 0x90
        };
        load_program(&machine, code, sizeof(code));
        before = machine;
        MappyRun run = mappy_run(&machine, 100);
        assert(run.reason == MAPPY_STOP_WRITE && run.opcode == 0x44);
        assert(run.address == cases[i].refused);
        assert(run.pc == 0x8003 && run.cycles == 10);
        assert(machine.cpu.pc == 0x8003 && machine.cpu.sp == cases[i].sp);
        assert(memcmp(machine.ram, before.ram, sizeof(before.ram)) == 0);
        assert(memcmp(machine.cart, before.cart, sizeof(before.cart)) == 0);
        assert(memcmp(machine.video, before.video, sizeof(before.video)) == 0);
    }
}

/* Internal RAM spans FF80h to FFFFh, and a reload clears it. */
static void check_internal_ram(void)
{
    static const uint16_t inside[] = {0xff80, 0xffff};
    MappyMachine machine = {0};
    for (size_t i = 0; i < sizeof(inside) / sizeof(inside[0]); ++i) {
        const uint8_t code[] = {
            0x24, (uint8_t)(inside[i] & 0xff), (uint8_t)(inside[i] >> 8),
            0x4a, 0x5a, /* MVIX D,5Ah */
            0x2a        /* LDAX D */
        };
        load_program(&machine, code, sizeof(code));
        MappyRun run = mappy_run(&machine, 27);
        assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 27);
        assert(machine.ram[inside[i] - MAPPY_RAM_BASE] == 0x5a);
        assert(machine.cpu.reg[MAPPY_REG_A] == 0x5a);
        load_program(&machine, code, 0);
        for (size_t at = 0; at < MAPPY_RAM_SIZE; ++at)
            assert(machine.ram[at] == 0);
    }

    static const uint8_t below[][4] = {
        {0x24, 0x7f, 0xff, 0x2a}, /* LDAX D at FF7Fh */
        {0x24, 0x7f, 0xff, 0x3a}  /* STAX D at FF7Fh */
    };
    static const MappyStop reasons[] = {MAPPY_STOP_READ, MAPPY_STOP_WRITE};
    for (size_t i = 0; i < sizeof(below) / sizeof(below[0]); ++i) {
        load_program(&machine, below[i], sizeof(below[i]));
        MappyRun run = mappy_run(&machine, 100);
        assert(run.reason == reasons[i] && run.address == 0xff7f);
        assert(run.pc == 0x8003 && run.cycles == 10);
    }
}

/* A word store is all or nothing across the end of the address space, and a
 * table call with nothing mapped at its vector stops as a read. */
static void check_word_store_and_table_call(void)
{
    static const uint8_t store[] = {
        0x34, 0x34, 0x12,      /* LXI H,1234h */
        0x70, 0x3e, 0xff, 0xff /* SHLD FFFFh */
    };
    MappyMachine machine = {0};
    load_program(&machine, store, sizeof(store));
    MappyRun run = mappy_run(&machine, 100);
    assert(run.reason == MAPPY_STOP_WRITE && run.address == 0x0000);
    assert(run.opcode == 0x703e && run.pc == 0x8003 && run.cycles == 10);
    assert(machine.ram[MAPPY_RAM_SIZE - 1] == 0);

    static const uint8_t table_call[] = {0x04, 0x00, 0x00, 0x81};
    load_program(&machine, table_call, sizeof(table_call));
    run = mappy_run(&machine, 100);
    assert(run.reason == MAPPY_STOP_READ && run.address == 0x0082);
    assert(run.pc == 0x8003 && machine.cpu.sp == 0);
    assert(machine.ram[MAPPY_RAM_SIZE - 1] == 0 &&
           machine.ram[MAPPY_RAM_SIZE - 2] == 0);
}

static void check_skip_compares(void)
{
    static const struct {
        uint8_t opcode, a, operand;
        int skips;
    } cases[] = {
        {0x47, 0x05, 0x04, 1}, {0x47, 0x05, 0x02, 0}, /* ONI */
        {0x57, 0x05, 0x02, 1}, {0x57, 0x05, 0x04, 0}, /* OFFI */
        {0x77, 0x44, 0x44, 1}, {0x77, 0x44, 0x45, 0}  /* EQI */
    };
    MappyMachine machine = {0};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint8_t code[] = {
            0x69, cases[i].a, cases[i].opcode, cases[i].operand,
            0x24, 0x34, 0x12, /* LXI D,1234h */
            0x24, 0x78, 0x56  /* LXI D,5678h */
        };
        load_program(&machine, code, sizeof(code));
        MappyRun run = mappy_run(&machine, 24);
        assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 24);
        assert(run.pc == 0x8007);
        assert(de(&machine) == (cases[i].skips ? 0 : 0x1234));
        /* Exactly one instruction was skipped. */
        assert(mappy_run(&machine, 10).cycles == 34 && de(&machine) == 0x5678);

        /* The pending skip survives a budget boundary. */
        load_program(&machine, code, sizeof(code));
        assert(mappy_run(&machine, 14).pc == 0x8004);
        assert(mappy_run(&machine, 10).pc == 0x8007);
        assert(de(&machine) == (cases[i].skips ? 0 : 0x1234));
    }

    /* A skipped store does not write; a skipped prefixed instruction consumes
     * both bytes without moving A to port A. */
    static const uint8_t store[] = {
        0x69, 0x01, 0x24, 0x00, 0x20, 0x47, 0x01, 0x3a,
        0x47, 0x01, 0x4d, 0xc0, 0x47, 0x01, 0x4a, 0x77
    };
    load_program(&machine, store, sizeof(store));
    MappyRun run = mappy_run(&machine, 57);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 57);
    assert(run.pc == 0x8010 && machine.video[0] == 0 && machine.cpu.pa == 0xff);

    static const uint8_t unimplemented[] = {0x69, 0x01, 0x47, 0x01, 0x06};
    load_program(&machine, unimplemented, sizeof(unimplemented));
    run = mappy_run(&machine, 100);
    assert(run.reason == MAPPY_STOP_OPCODE && run.opcode == 0x06);
    assert(run.pc == 0x8004);

    static const uint8_t immediate[] = {
        0x69, 0x5a, 0x24, 0x00, 0x20, 0x4a, 0x11
    };
    load_program(&machine, immediate, sizeof(immediate));
    assert(mappy_run(&machine, 27).cycles == 27);
    assert(machine.video[0] == 0x11 && machine.cpu.reg[MAPPY_REG_A] == 0x5a);
}

/* A skipped instruction needs only its skip cost in the budget: 4 states per
 * opcode byte and 3 per operand byte. */
static void check_skip_budget(void)
{
    static const struct {
        uint8_t code[3];
        unsigned states;
        uint16_t next;
    } cases[] = {
        {{0x3a}, 4, 0x8005},             /* STAX D */
        {{0x4a, 0x77}, 7, 0x8006},       /* MVIX D,byte */
        {{0x54, 0x00, 0x80}, 10, 0x8007}, /* JMP */
        {{0x4d, 0xc0}, 8, 0x8006}        /* MOV PA,A */
    };
    MappyMachine machine = {0};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint8_t code[] = {
            0x69, 0x01, 0x47, 0x01, /* ONI skips what follows */
            cases[i].code[0], cases[i].code[1], cases[i].code[2]
        };
        load_program(&machine, code, sizeof(code));
        assert(mappy_run(&machine, 14).cycles == 14);
        MappyRun run = mappy_run(&machine, cases[i].states - 1);
        assert(run.cycles == 14 && run.pc == 0x8004);
        run = mappy_run(&machine, cases[i].states);
        assert(run.reason == MAPPY_STOP_BUDGET);
        assert(run.cycles == 14 + cases[i].states && run.pc == cases[i].next);
    }
}

/* A read-modify-write of port A starts from its output latch, not from
 * another port's pins. */
static void check_port_a_read(void)
{
    static const uint8_t code[] = {0x64, 0x98, 0x00}; /* ORI PA,00h */
    MappyMachine machine = {0};
    load_program(&machine, code, sizeof(code));
    machine.cpu.pa = 0xfb;
    MappyRun run = mappy_run(&machine, 17);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 17);
    assert(machine.cpu.pa == 0xfb);
}

static void check_mvi_a_chain(void)
{
    static const uint8_t code[] = {
        0x69, 0x01, 0x69, 0x02, 0x69, 0x03, /* only the first loads */
        0x00, 0x69, 0x04,                   /* NOP re-arms */
        0x47, 0x04, 0x69, 0x09,             /* skipped MVI A */
        0x69, 0x05
    };
    MappyMachine machine = {0};
    load_program(&machine, code, sizeof(code));
    assert(mappy_run(&machine, 7).cycles == 7 &&
           machine.cpu.reg[MAPPY_REG_A] == 0x01);
    assert(mappy_run(&machine, 14).cycles == 21 &&
           machine.cpu.reg[MAPPY_REG_A] == 0x01);
    assert(mappy_run(&machine, 11).cycles == 32 &&
           machine.cpu.reg[MAPPY_REG_A] == 0x04);
    assert(mappy_run(&machine, 21).cycles == 53 &&
           machine.cpu.reg[MAPPY_REG_A] == 0x05);
}

/* The machine serves no peripheral: the access stops by name before anything
 * changes, and stays stopped. */
static void check_peripheral_stop(const uint8_t *code, size_t size,
                                  uint32_t setup, uint16_t opcode,
                                  uint16_t address)
{
    static MappyMachine machine, expected;
    load_program(&machine, code, size);
    MappyRun run = mappy_run(&machine, setup);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == setup);
    uint16_t pc = run.pc;
    memcpy(&expected, &machine, sizeof(expected));

    run = mappy_run(&machine, 100);
    assert(run.reason == MAPPY_STOP_PERIPHERAL && run.opcode == opcode);
    assert(run.pc == pc && run.address == address && run.cycles == setup);
    expected.faulted = 1;
    memcpy(&expected.fault, &machine.fault, sizeof(expected.fault));
    assert(memcmp(&machine, &expected, sizeof(machine)) == 0);

    MappyRun again = mappy_run(&machine, 100);
    assert(again.reason == run.reason && again.opcode == run.opcode);
    assert(again.pc == run.pc && again.address == run.address);
    assert(again.cycles == run.cycles);
    assert(memcmp(&machine, &expected, sizeof(machine)) == 0);
}

/* IN and OUT, after MVI A,5Ah and LXI B,1234h. */
static void check_external_stops(void)
{
    static const uint8_t prefixes[] = {0x4c, 0x4d};
    for (size_t i = 0; i < sizeof(prefixes); ++i) {
        const uint8_t code[] = {0x69, 0x5a, 0x14, 0x34, 0x12,
                                prefixes[i], 0x07};
        check_peripheral_stop(code, sizeof(code), 17,
                              (uint16_t)(prefixes[i] << 8 | 0x07), 0x1207);
    }
}

/* SIO, MOV A,S, MOV S,A, PEN and PEX, after MVI A,5Ah. */
static void check_serial_and_port_e_stops(void)
{
    static const struct {
        uint8_t code[2];
        size_t size;
        uint16_t opcode;
    } cases[] = {
        {{0x09}, 1, 0x09},
        {{0x4c, 0xc8}, 2, 0x4cc8},
        {{0x4d, 0xc8}, 2, 0x4dc8},
        {{0x48, 0x2d}, 2, 0x482d}, /* PEX */
        {{0x48, 0x2c}, 2, 0x482c}  /* PEN */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint8_t code[4] = {0x69, 0x5a};
        memcpy(code + 2, cases[i].code, cases[i].size);
        check_peripheral_stop(code, 2 + cases[i].size, 7, cases[i].opcode,
                              0x8002);
    }
}

/* Run a whole program that ends within the given states, and return A. */
static uint8_t run_to(MappyMachine *machine, const uint8_t *code, size_t size,
                      uint32_t buttons, uint32_t states)
{
    load_program(machine, code, size);
    machine->buttons = buttons;
    MappyRun run = mappy_run(machine, states);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == states);
    assert(run.pc == MAPPY_CART_BASE + size);
    return machine->cpu.reg[MAPPY_REG_A];
}

/* Every latch is stored and PER changes nothing. A port read gives the port A
 * latch, the keyboard rows, the pause bit or the mask. */
static void check_port_latches(void)
{
    static const uint8_t store[] = {
        0x69, 0x11, 0x4d, 0xc0, 0x69, 0x22, 0x4d, 0xc1,
        0x69, 0x33, 0x4d, 0xc2, 0x69, 0x44, 0x4d, 0xc3,
        0x69, 0x55, 0x4d, 0xc4, 0x69, 0x66, 0x4d, 0xc5,
        0x69, 0x77, 0x4d, 0xc6, 0x69, 0x88, 0x4d, 0xc7,
        0x48, 0x3c
    };
    static MappyMachine machine;
    assert(run_to(&machine, store, sizeof(store), 0, 147) == 0x88);
    const MappyCpu *cpu = &machine.cpu;
    assert(cpu->pa == 0x11 && cpu->pb == 0x22 && cpu->pc_latch == 0x33);
    assert(cpu->mk == 0x44 && cpu->mb == 0x55 && cpu->mc == 0x66);
    assert(cpu->tm0 == 0x77 && cpu->tm1 == 0x88);

    load_program(&machine, store, 0);
    assert(cpu->pa == 0xff && cpu->pb == 0 && cpu->pc_latch == 0);
    assert(cpu->mk == 0xff && cpu->mb == 0xff && cpu->mc == 0xff);
    assert(cpu->tm0 == 0 && cpu->tm1 == 0);

    static const uint8_t port_a[] = {0x69, 0xfb, 0x4d, 0xc0,
                                     0x69, 0x00, 0x4c, 0xc0};
    assert(run_to(&machine, port_a, sizeof(port_a), 0, 34) == 0xfb);

    /* The port B latch does not show on the pins: the keys do. */
    static const uint8_t port_b_rows[] = {0x69, 0xfe, 0x4d, 0xc0,
                                          0x4d, 0xc1, 0x4c, 0xc1};
    assert(run_to(&machine, port_b_rows, sizeof(port_b_rows),
                  MAPPY_INPUT_P1_UP, 37) == 0xfd);

    static const uint8_t port_c[] = {0x69, 0x5a, 0x4d, 0xc2, 0x4c, 0xc2};
    assert(run_to(&machine, port_c, sizeof(port_c), 0, 27) == 0x01);
    assert(run_to(&machine, port_c, sizeof(port_c), MAPPY_INPUT_PAUSE, 27) ==
           0x00);

    static const uint8_t mask[] = {0x69, 0x17, 0x4d, 0xc3,
                                   0x69, 0x00, 0x4c, 0xc3};
    assert(run_to(&machine, mask, sizeof(mask), 0, 34) == 0x17);
}

static void check_prefix_and_read_faults(void)
{
    MappyMachine machine = {0};
    static const uint8_t illegal[] = {0x48, 0x05};
    load_program(&machine, illegal, sizeof(illegal));
    MappyRun stopped = mappy_run(&machine, 100);
    assert(stopped.reason == MAPPY_STOP_OPCODE);
    assert(stopped.opcode == 0x4805); /* both bytes */
    assert(stopped.pc == 0x8000 && stopped.cycles == 0);

    static const uint8_t prefixes[] = {0x4c, 0x4d};
    for (size_t i = 0; i < sizeof(prefixes); ++i) {
        uint8_t image[MAPPY_IMAGE_SIZE] = {'M', 'H', 'D', 'G', 1, 1, 0, 0,
                                           0x54, 0xff, 0x9f};
        image[sizeof(image) - 1] = prefixes[i];
        assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
        MappyRun run = mappy_run(&machine, 100);
        assert(run.reason == MAPPY_STOP_FETCH && run.opcode == prefixes[i]);
        assert(run.pc == 0x9fff && run.address == 0xa000);
    }

    static const uint16_t unreadable[] = {0x1fff, 0x3404, 0x3600, 0xa000};
    for (size_t i = 0; i < sizeof(unreadable) / sizeof(unreadable[0]); ++i) {
        const uint8_t code[] = {0x24, (uint8_t)(unreadable[i] & 0xff),
                                (uint8_t)(unreadable[i] >> 8), 0x2a};
        load_program(&machine, code, sizeof(code));
        MappyRun run = mappy_run(&machine, 100);
        assert(run.reason == MAPPY_STOP_READ && run.opcode == 0x2a);
        assert(run.address == unreadable[i] && run.pc == 0x8003);
    }

    /* The cartridge reads as data. */
    static const uint8_t read_cart[] = {0x24, 0x00, 0x80, 0x2a};
    load_program(&machine, read_cart, sizeof(read_cart));
    assert(mappy_run(&machine, 17).cycles == 17);
    assert(machine.cpu.reg[MAPPY_REG_A] == 0x24);

    /* Video memory is fetched like any mapped memory: here its cleared bytes
     * run as NOPs. */
    static const uint8_t into_video[] = {0x54, 0x00, 0x20};
    load_program(&machine, into_video, sizeof(into_video));
    MappyRun ran = mappy_run(&machine, 18);
    assert(ran.reason == MAPPY_STOP_BUDGET && ran.cycles == 18);
    assert(ran.pc == 0x2002);

    static const uint8_t read_back[] = {
        0x24, 0x03, 0x34, 0x4a, 0x6b, 0x2a
    };
    load_program(&machine, read_back, sizeof(read_back));
    assert(mappy_run(&machine, 27).cycles == 27 &&
           machine.cpu.reg[MAPPY_REG_A] == 0x6b);

    static const uint8_t unmapped[] = {0x24, 0x04, 0x34, 0x4a, 0x01};
    load_program(&machine, unmapped, sizeof(unmapped));
    MappyRun run = mappy_run(&machine, 100);
    assert(run.reason == MAPPY_STOP_WRITE && run.opcode == 0x4a);
    assert(run.address == 0x3404);
}

static uint8_t port_b(uint32_t buttons, uint8_t select)
{
    const uint8_t code[] = {0x69, select, 0x4d, 0xc0, 0x4c, 0xc1};
    MappyMachine machine = {0};
    load_program(&machine, code, sizeof(code));
    machine.buttons = buttons;
    assert(mappy_run(&machine, 27).cycles == 27);
    assert(machine.cpu.pa == select);
    return machine.cpu.reg[MAPPY_REG_A];
}

static void check_key_matrix(void)
{
    /* Column (port A bit) and row (port B bit) of input bits 0 to 23. */
    static const struct {
        uint8_t column, row;
    } wiring[24] = {
        {0, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 2}, {1, 2},
        {0, 3}, {0, 4}, {1, 3}, {1, 4}, {0, 5}, {1, 5},
        {2, 6}, {2, 7}, {3, 6}, {3, 7}, {4, 6}, {4, 7},
        {5, 6}, {5, 7}, {6, 6}, {6, 7}, {7, 6}, {7, 7}
    };
    for (unsigned bit = 0; bit < 24; ++bit) {
        for (unsigned column = 0; column < 8; ++column) {
            uint8_t select = (uint8_t)(0xffu & ~(1u << column));
            uint8_t expected = 0xff;
            if (column == wiring[bit].column)
                expected = (uint8_t)(0xffu & ~(1u << wiring[bit].row));
            assert(port_b(UINT32_C(1) << bit, select) == expected);
        }
    }
    assert(port_b(MAPPY_INPUT_P1_LEFT | MAPPY_INPUT_P1_RIGHT, 0xfc) == 0xfc);
    assert(port_b(MAPPY_INPUT_ALL, 0xff) == 0xff);
    assert(port_b(MAPPY_INPUT_PAUSE, 0x00) == 0xff);

    /* Reset leaves no column selected. */
    static const uint8_t unselected[] = {0x4c, 0xc1};
    MappyMachine machine = {0};
    load_program(&machine, unselected, sizeof(unselected));
    machine.buttons = MAPPY_INPUT_ALL;
    assert(mappy_run(&machine, 10).cycles == 10 &&
           machine.cpu.reg[MAPPY_REG_A] == 0xff);
}

/* Port C bit 0 is the pause key, active low; the other bits read 0. */
static void check_pause_port(void)
{
    static const uint8_t code[] = {0x4c, 0xc2};
    static const struct {
        uint32_t buttons;
        uint8_t port;
    } cases[] = {
        {0, 0x01},
        {MAPPY_INPUT_PAUSE, 0x00},
        {MAPPY_INPUT_ALL & ~MAPPY_INPUT_PAUSE, 0x01}
    };
    MappyMachine machine = {0};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        load_program(&machine, code, sizeof(code));
        machine.buttons = cases[i].buttons;
        MappyRun run = mappy_run(&machine, 10);
        assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 10);
        assert(run.pc == 0x8002 &&
               machine.cpu.reg[MAPPY_REG_A] == cases[i].port);
    }
}

static void check_renderer_modes(void)
{
    static uint8_t pixels[MAPPY_SCREEN_PIXELS + 1];
    MappyMachine machine = {0};
    load_program(&machine, witness, 0);
    machine.video[0x1400] = 0x03;
    machine.video[0x1401] = 0xf1;
    machine.video[0x1000 + 4 * 32 + 9] = 0x5c;
    machine.video[0x1000 + 4 * 32 + 10] = 0x05;
    /* Cell (9,4) starts at output x 48, y 41. */
    const size_t at = 41 * MAPPY_SCREEN_WIDTH + 48;
    const size_t half = 8 * MAPPY_SCREEN_WIDTH;
    assert(mappy_render(&machine, pixels, MAPPY_SCREEN_PIXELS) ==
           MAPPY_RENDER_OK);
    assert(pixels[at] == 5 && pixels[at + 7] == 5);
    assert(pixels[at + half] == 12 && pixels[at + 2 * half - MAPPY_SCREEN_WIDTH + 7] == 12);
    assert(pixels[at + 8] == 1 && pixels[at + 8 + half] == 5);
    assert(pixels[0] == 1 && pixels[MAPPY_SCREEN_PIXELS - 1] == 1);

    machine.video[0x1400] = 0x00;
    assert(mappy_render(&machine, pixels, MAPPY_SCREEN_PIXELS) ==
           MAPPY_RENDER_OK);
    for (size_t i = 0; i < MAPPY_SCREEN_PIXELS; ++i)
        assert(pixels[i] == 1);

    memset(pixels, 0xaa, sizeof(pixels));
    static const uint8_t unsupported[] = {0x01, 0x13};
    for (size_t i = 0; i < sizeof(unsupported); ++i) {
        machine.video[0x1400] = unsupported[i];
        assert(mappy_render(&machine, pixels, MAPPY_SCREEN_PIXELS) ==
               MAPPY_RENDER_UNSUPPORTED);
    }
    machine.video[0x1400] = 0x03;
    assert(mappy_render(&machine, pixels, MAPPY_SCREEN_PIXELS - 1) ==
           MAPPY_RENDER_TOO_SMALL);
    assert(mappy_render(&machine, NULL, MAPPY_SCREEN_PIXELS) ==
           MAPPY_RENDER_TOO_SMALL);
    for (size_t i = 0; i < sizeof(pixels); ++i)
        assert(pixels[i] == 0xaa);
    assert(mappy_render(&machine, pixels, sizeof(pixels)) == MAPPY_RENDER_OK);
    assert(pixels[MAPPY_SCREEN_PIXELS] == 0xaa);

    /* A machine that never loaded renders color 0 everywhere. */
    static const MappyMachine unloaded;
    assert(mappy_render(&unloaded, pixels, MAPPY_SCREEN_PIXELS) ==
           MAPPY_RENDER_OK);
    for (size_t i = 0; i < MAPPY_SCREEN_PIXELS; ++i)
        assert(pixels[i] == 0);
}

static void send(MappySound *sound, const uint8_t *bytes, size_t size)
{
    for (size_t i = 0; i < size; ++i)
        assert(mappy_sound_write(sound, bytes[i]));
}

static void check_sound_parser(void)
{
    static const uint8_t tone[] = {0x02, 0x00, 0x17, 0x10};
    static const uint8_t higher[] = {0x02, 0x00, 0x0b, 0x10};
    static const uint8_t muted[] = {0x02, 0x00, 0x17, 0xe0};
    MappySound sound = {0};
    int16_t audio[72];

    assert(!mappy_sound_write(&sound, 0x01));
    send(&sound, tone, sizeof(tone));
    mappy_sound_render(&sound, audio, 30);
    assert(audio[0] == 8192 && audio[23] == 8192 && audio[24] == -8192);

    send(&sound, tone, sizeof(tone));
    mappy_sound_render(&sound, audio, 24);
    assert(audio[0] == -8192 && audio[17] == -8192 && audio[18] == 8192);

    send(&sound, higher, sizeof(higher));
    mappy_sound_render(&sound, audio, 24);
    assert(audio[0] == 8192 && audio[11] == 8192 && audio[12] == -8192);

    send(&sound, muted, sizeof(muted));
    mappy_sound_render(&sound, audio, 72);
    for (size_t i = 0; i < 72; ++i)
        assert(audio[i] == 0);

    send(&sound, tone, sizeof(tone));
    assert(mappy_sound_write(&sound, 0x00));
    mappy_sound_render(&sound, audio, 72);
    for (size_t i = 0; i < 72; ++i)
        assert(audio[i] == 0);

    static const uint8_t refused[] = {0x24, 0x00, 0x36, 0x4a, 0x01};
    static int16_t frame_audio[MAPPY_AUDIO_MAX_SAMPLES];
    MappyMachine machine = {0};
    load_program(&machine, refused, sizeof(refused));
    size_t samples = 1;
    MappyRun run = mappy_run_frame(&machine, 0, frame_audio,
                                   MAPPY_AUDIO_MAX_SAMPLES, &samples);
    assert(run.reason == MAPPY_STOP_SOUND && samples == 0);
    assert(run.address == 0x3600 && run.pc == 0x8003 && run.cycles == 10);
    samples = 1;
    run = mappy_run_frame(&machine, 0, frame_audio, MAPPY_AUDIO_MAX_SAMPLES,
                          &samples);
    assert(run.reason == MAPPY_STOP_SOUND && samples == 0 && run.cycles == 10);
}

/* A refused sound byte takes no samples up to itself and leaves the tone where
 * it was. */
static void check_refused_sound_leaves_tone(void)
{
    static uint8_t code[128]; /* NOP unless written below */
    static const uint8_t start[] = {
        0x24, 0x00, 0x36, 0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10
    };
    memcpy(code, start, sizeof(start));
    code[sizeof(start) + 100] = 0x4a; /* 400 states later */
    code[sizeof(start) + 101] = 0x01;

    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    MappyMachine machine = {0};
    load_program(&machine, code, sizeof(code));
    size_t samples = 1;
    MappyRun run = mappy_run_frame(&machine, 0, audio,
                                   MAPPY_AUDIO_MAX_SAMPLES, &samples);
    assert(run.reason == MAPPY_STOP_SOUND && run.cycles == 450);
    assert(machine.sound.playing && machine.sound.phase == 0);
}

/* Volume 0 is silent and the level never falls from 0 to 31. */
static void check_volume_sweep(void)
{
    int previous = 0;
    for (int volume = 0; volume < 32; ++volume) {
        const uint8_t tone[] = {0x02, 0x00, 0x17, (uint8_t)volume};
        MappySound sound = {0};
        int16_t audio[48];
        send(&sound, tone, sizeof(tone));
        mappy_sound_render(&sound, audio, 48);
        int peak = 0;
        for (size_t i = 0; i < 48; ++i) {
            int level = audio[i] < 0 ? -audio[i] : audio[i];
            if (level > peak)
                peak = level;
        }
        assert(volume == 0 ? peak == 0 : peak >= previous);
        previous = peak;
    }
    assert(previous > 0);
}

/* The eight authored timbres, one 8-bit mask each (docs/audio.md). */
static const uint8_t timbre_masks[8] = {
    0xf0, 0x80, 0xc0, 0xe0, 0xf8, 0xfc, 0xfe, 0x90
};

/* The length of one polarity run, from silence, at period: period + 1. */
static int measure_half(MappySound *sound, uint8_t period)
{
    int cycle = 2 * (period + 1);
    int16_t audio[512];
    mappy_sound_reset(sound);
    mappy_sound_tone(sound, 0, period, 16, 0);
    mappy_sound_retail_render(sound, audio, (size_t)cycle, 0);
    int half = 0;
    while (half < cycle && audio[half] == audio[0])
        ++half;
    return half;
}

/* Every timbre's exact sample signature is computed from the contract formula
 * and the authored mask, never stored as a table of expected samples. */
static void check_retail_timbres(void)
{
    enum { PERIOD = 23, VOLUME = 16, CYCLE = 48, LEVEL = 8192 };
    static const uint8_t tone[] = {0x02, 0x00, 0x17, 0x10};
    static const uint8_t periods[] = {0, 1, 23, 255};
    MappySound sound;
    int16_t audio[512];
    int16_t retail[512];

    for (int timbre = 0; timbre < 8; ++timbre) {
        mappy_sound_reset(&sound);
        mappy_sound_tone(&sound, (uint8_t)timbre, PERIOD, VOLUME, 0);
        mappy_sound_retail_render(&sound, audio, CYCLE, 0);
        for (int i = 0; i < CYCLE; ++i) {
            int slot = i * 8 / CYCLE;
            int high = (timbre_masks[timbre] >> (7 - slot)) & 1;
            assert(audio[i] == (high ? LEVEL : -LEVEL));
        }
    }

    /* Timbre 0 reproduces the diagnostic square exactly. */
    MappySound diagnostic = {0};
    send(&diagnostic, tone, sizeof(tone));
    mappy_sound_render(&diagnostic, audio, CYCLE);
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, retail, CYCLE, 0);
    assert(memcmp(audio, retail, CYCLE * sizeof(*audio)) == 0);

    /* A tone starting from silence at odd sample 1 still begins at phase 0. */
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 1);
    mappy_sound_retail_render(&sound, audio, CYCLE, 1);
    for (int i = 0; i < 24; ++i)
        assert(audio[i] == LEVEL);
    for (int i = 24; i < CYCLE; ++i)
        assert(audio[i] == -LEVEL);

    /* The measured half-period is period + 1 for four periods. */
    for (size_t k = 0; k < sizeof(periods) / sizeof(periods[0]); ++k)
        assert(measure_half(&sound, periods[k]) == periods[k] + 1);
    assert(measure_half(&sound, 11) == 12);
    assert(measure_half(&sound, 23) == 24);
    assert(measure_half(&sound, 11) != measure_half(&sound, 23));
}

/* The retail tone's 32 volume steps are exact and strictly increasing, and
 * volume 0 is exactly zero. */
static void check_retail_volume_sweep(void)
{
    MappySound sound;
    int16_t audio[48];
    int previous = 0;
    for (int volume = 0; volume < 32; ++volume) {
        mappy_sound_reset(&sound);
        mappy_sound_tone(&sound, 0, 23, (uint8_t)volume, 0);
        mappy_sound_retail_render(&sound, audio, 48, 0);
        int peak = 0;
        for (size_t i = 0; i < 48; ++i) {
            int level = audio[i] < 0 ? -audio[i] : audio[i];
            if (level > peak)
                peak = level;
        }
        assert(peak == volume * 512);
        if (volume == 0) {
            for (size_t i = 0; i < 48; ++i)
                assert(audio[i] == 0);
        } else {
            assert(peak > previous);
        }
        previous = peak;
    }
    assert(previous == 31 * 512);
}

/* Sound commands: direct writes and small guest programs. */
static void check_sound_commands(void)
{
    static const uint8_t tone[] = {0x02, 0x00, 0x17, 0x10};
    static const uint8_t partial[] = {0x02, 0x00, 0x0b};
    static const uint8_t timbre[] = {0x02, 0x07, 0x17, 0x10};
    static const uint8_t longest[] = {0x02, 0x00, 0xff, 0x1f};
    MappySound sound = {0};
    int16_t audio[48];

    /* A partial command leaves the previous output running. */
    send(&sound, tone, sizeof(tone));
    mappy_sound_render(&sound, audio, 10);
    send(&sound, partial, sizeof(partial));
    mappy_sound_render(&sound, audio, 24);
    assert(audio[0] == 8192 && audio[13] == 8192 && audio[14] == -8192);
    assert(mappy_sound_write(&sound, 0x10));
    mappy_sound_render(&sound, audio, 24);
    assert(audio[0] == 8192 && audio[11] == 8192 && audio[12] == -8192);

    /* Timbre is ignored, so changing it alone keeps the phase. */
    send(&sound, tone, sizeof(tone));
    mappy_sound_render(&sound, audio, 10);
    send(&sound, timbre, sizeof(timbre));
    mappy_sound_render(&sound, audio, 24);
    assert(audio[13] == 8192 && audio[14] == -8192);

    /* The longest period at full volume stays in range and in bounds. */
    static int16_t wave[1026];
    wave[0] = wave[1025] = 1234;
    send(&sound, longest, sizeof(longest));
    mappy_sound_render(&sound, wave + 1, 1024);
    for (size_t i = 0; i < 1024; ++i)
        assert(wave[i + 1] == (i / 256 % 2 == 0 ? 15872 : -15872));
    assert(wave[0] == 1234 && wave[1025] == 1234);

    /* The guest starts a tone and then silences it. */
    static const uint8_t start_stop[] = {
        0x24, 0x00, 0x36,                               /* LXI D,3600h */
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10, /* tone */
        0x4a, 0x00,                                     /* silence */
        0x54, 0x0d, 0x80                                /* spin */
    };
    static int16_t frame_audio[MAPPY_AUDIO_MAX_SAMPLES];
    MappyMachine machine = {0};
    size_t samples = 0;
    load_program(&machine, start_stop, sizeof(start_stop));
    assert(mappy_run(&machine, 50).cycles == 50);
    assert(machine.sound.playing && !machine.sound.length);
    assert(mappy_run(&machine, 10).cycles == 60 && !machine.sound.playing);
    load_program(&machine, start_stop, sizeof(start_stop));
    assert(mappy_run_frame(&machine, 0, frame_audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    /* Both writes complete within the first two samples. */
    for (size_t i = 2; i < samples; ++i)
        assert(frame_audio[i] == 0);

    /* A reload drops a half-received command and the phase. */
    static const uint8_t half[] = {
        0x24, 0x00, 0x36,
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10,
        0x4a, 0x02, 0x4a, 0x00,
        0x54, 0x0f, 0x80
    };
    load_program(&machine, half, sizeof(half));
    assert(mappy_run_frame(&machine, 0, frame_audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    assert(machine.sound.length == 2 && machine.sound.playing);
    assert(machine.sound.phase != 0);
    load_program(&machine, start_stop, 0);
    assert(!machine.sound.length && !machine.sound.playing);
    assert(!machine.sound.phase && !machine.sound.period);
    assert(!machine.sound.volume);

    /* An unknown command faults until the next load. */
    static const uint8_t unknown[] = {0x24, 0x00, 0x36, 0x4a, 0x01};
    load_program(&machine, unknown, sizeof(unknown));
    MappyRun run = mappy_run(&machine, 100);
    assert(run.reason == MAPPY_STOP_SOUND && run.address == 0x3600);
    assert(mappy_run(&machine, 100).reason == MAPPY_STOP_SOUND);
    load_program(&machine, unknown, 0);
    assert(mappy_run(&machine, 100).reason == MAPPY_STOP_BUDGET);
}

/* A sound command takes effect at the sample where the instruction writing its
 * last byte completes, in whichever frame that falls. */
static void check_sound_write_timing(void)
{
    static const uint8_t to_sound[] = {0x24, 0x00, 0x36}; /* LXI D,3600h */
    static const uint8_t to_video[] = {0x24, 0x00, 0x20}; /* LXI D,2000h */
    static const uint8_t tone[] = {
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10
    };
    static uint8_t code[MAPPY_CART_SIZE]; /* NOP unless written below */
    size_t at = 0;
    memcpy(code + at, to_sound, sizeof(to_sound));
    at += sizeof(to_sound) + 1000;         /* 1,000 NOPs */
    memcpy(code + at, tone, sizeof(tone)); /* complete at state 4,050 */
    at += sizeof(tone);
    memcpy(code + at, to_video, sizeof(to_video));
    at += sizeof(to_video);
    for (int i = 0; i < 3000; ++i) {       /* 30,000 states, into frame 2 */
        code[at++] = 0x4a;
        code[at++] = 0x00;
    }
    memcpy(code + at, to_sound, sizeof(to_sound));
    at += sizeof(to_sound) + 500;          /* 500 NOPs */
    code[at++] = 0x4a;                     /* silence, at state 36,080 */
    code[at++] = 0x00;
    uint16_t spin = (uint16_t)(MAPPY_CART_BASE + at);
    code[at++] = 0x54;
    code[at++] = (uint8_t)(spin & 0xff);
    code[at++] = (uint8_t)(spin >> 8);

    /* Sample index is states * 3 / 125. The tone's last write starts in
     * sample 96 and completes in sample 97. */
    enum { ONSET = 97, SILENCE = 865, HALF = 24 };
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    MappyMachine machine = {0};
    load_program(&machine, code, at);
    size_t first = 0;
    for (int frame = 0; frame < 2; ++frame) {
        size_t samples = 0;
        MappyRun run = mappy_run_frame(&machine, 0, audio,
                                       MAPPY_AUDIO_MAX_SAMPLES, &samples);
        assert(run.reason == MAPPY_STOP_BUDGET);
        for (size_t n = 0; n < samples; ++n) {
            size_t index = first + n;
            int expected = 0;
            if (index >= ONSET && index < SILENCE)
                expected = (index - ONSET) / HALF % 2 == 0 ? 8192 : -8192;
            assert(audio[n] == expected);
        }
        first += samples;
    }
    assert(first > SILENCE);
}

/* A volume change alone restarts the wave. A refused byte changes nothing. */
static void check_volume_change_and_refusal(void)
{
    static const uint8_t tone[] = {0x02, 0x00, 0x17, 0x10};
    static const uint8_t louder[] = {0x02, 0x00, 0x17, 0x1f};
    MappySound sound = {0};
    int16_t audio[30];

    send(&sound, tone, sizeof(tone));
    mappy_sound_render(&sound, audio, 30); /* 6 samples into the low half */
    send(&sound, louder, sizeof(louder));
    mappy_sound_render(&sound, audio, 24);
    assert(audio[0] == 15872 && audio[23] == 15872);

    assert(!mappy_sound_write(&sound, 0x01));
    mappy_sound_render(&sound, audio, 24);
    assert(audio[0] == -15872 && audio[23] == -15872);
}

/* Only 3600h reaches the sound model; its neighbors are unmapped. */
static void check_sound_address(void)
{
    static const uint16_t neighbors[] = {0x35ff, 0x3601, 0x3700};
    MappyMachine machine = {0};
    for (size_t i = 0; i < sizeof(neighbors) / sizeof(neighbors[0]); ++i) {
        const uint8_t code[] = {0x24, (uint8_t)(neighbors[i] & 0xff),
                                (uint8_t)(neighbors[i] >> 8), 0x4a, 0x00};
        load_program(&machine, code, sizeof(code));
        MappyRun run = mappy_run(&machine, 100);
        assert(run.reason == MAPPY_STOP_WRITE && run.opcode == 0x4a);
        assert(run.address == neighbors[i] && run.pc == 0x8003);
    }
}

/* Each prefix accepts only its own second bytes, skipped or not. */
static void check_prefix_second_bytes(void)
{
    static const uint8_t wrong[][2] = {
        {0x4c, 0xc4}, {0x4c, 0xc9}, {0x4d, 0xc9}
    };
    MappyMachine machine = {0};
    for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); ++i) {
        load_program(&machine, wrong[i], sizeof(wrong[i]));
        MappyRun run = mappy_run(&machine, 100);
        assert(run.reason == MAPPY_STOP_OPCODE);
        assert(run.opcode == (wrong[i][0] << 8 | wrong[i][1]));
        assert(run.pc == 0x8000 && run.cycles == 0);
    }

    /* MVI A,01h; ONI A,01h skips the prefixed instruction after them. */
    static const uint8_t skipped[] = {0x69, 0x01, 0x47, 0x01, 0x48, 0x05};
    load_program(&machine, skipped, sizeof(skipped));
    MappyRun run = mappy_run(&machine, 100);
    assert(run.reason == MAPPY_STOP_OPCODE && run.opcode == 0x4805);
    assert(run.pc == 0x8004 && run.cycles == 14);

    /* A skipped IN touches no peripheral. */
    static const uint8_t passed[] = {0x69, 0x01, 0x47, 0x01, 0x4c, 0x00};
    load_program(&machine, passed, sizeof(passed));
    run = mappy_run(&machine, 22);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 22);
    assert(run.pc == 0x8006);
}

/* A timer interrupt pushes into internal RAM and reaches the vector, where no
 * firmware is mapped: the stop names it. */
static void check_timer_interrupt(void)
{
    static const uint8_t code[] = {
        0x04, 0xc0, 0xff, /* LXI SP,FFC0h */
        0x69, 0x07,       /* MVI A,07h */
        0x4d, 0xc6,       /* MOV TM0,A: a period of 64 states */
        0x69, 0xfd,       /* MVI A,FDh */
        0x4d, 0xc3,       /* MOV MK,A: INTT only */
        0x48, 0x2b,       /* STC */
        0x48, 0x20,       /* EI */
        0x19,             /* STM, which ends at state 64 */
        0xff              /* JR itself, 13 states */
    };
    static MappyMachine machine;
    load_program(&machine, code, sizeof(code));
    /* The fifth JR passes the borrow. The entry then waits for its 19 states. */
    MappyRun run = mappy_run(&machine, 129);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 129);
    run = mappy_run(&machine, MAPPY_IRQ_STATES - 1);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 129);
    assert(run.pc == 0x8010 && machine.cpu.sp == 0xffc0);

    run = mappy_run(&machine, 100);
    assert(run.reason == MAPPY_STOP_FETCH && run.pc == 0x0008);
    assert(run.address == 0x0008 && run.cycles == 148);
    assert(machine.cpu.sp == 0xffbd && !machine.cpu.iff);
    assert(machine.ram[0x3f] == MAPPY_PSW_CY);
    assert(machine.ram[0x3e] == 0x80 && machine.ram[0x3d] == 0x10);

    /* Any split of the budget stops at the same place. */
    static MappyMachine split;
    for (uint32_t step = 19; step <= 64; ++step) {
        load_program(&split, code, sizeof(code));
        MappyRun part;
        do
            part = mappy_run(&split, step);
        while (part.reason == MAPPY_STOP_BUDGET && part.cycles < 148);
        part = mappy_run(&split, step);
        assert(part.reason == run.reason && part.pc == run.pc);
        assert(part.cycles == run.cycles);
        assert(memcmp(split.ram, machine.ram, sizeof(split.ram)) == 0);
    }

    /* A stack in the cartridge refuses the push, and nothing changes. */
    static const uint8_t refused[] = {
        0x04, 0x00, 0x90, 0x69, 0x00, 0x4d, 0xc6, 0x69, 0xfd, 0x4d, 0xc3,
        0x48, 0x20, 0x19, 0xff
    };
    load_program(&machine, refused, sizeof(refused));
    run = mappy_run(&machine, 200);
    assert(run.reason == MAPPY_STOP_WRITE && run.opcode == 0);
    assert(run.pc == 0x800e && run.address == 0x8fff);
    assert(machine.cpu.sp == 0x9000 && machine.cpu.iff);
    assert(machine.cpu.requests == MAPPY_IRQ_INTT);
}

/* A guest halted with every source masked is not a fault: it uses up its
 * budget in idle steps. */
static void check_halt(void)
{
    static const uint8_t code[] = {0x01}; /* HLT */
    static MappyMachine machine;
    load_program(&machine, code, sizeof(code));
    MappyRun run = mappy_run(&machine, 1000);
    assert(run.reason == MAPPY_STOP_BUDGET && run.cycles == 998);
    assert(run.pc == 0x8001 && machine.cpu.halted && !machine.faulted);
}

static int a_loaded(const MappyMachine *machine)
{
    return machine->cpu.reg[MAPPY_REG_A] == 0x5a;
}

static int de_points_at_video(const MappyMachine *machine)
{
    return de(machine) == MAPPY_VIDEO_BASE;
}

static int byte_stored(const MappyMachine *machine)
{
    return machine->video[0] == 0x5a;
}

static int never(const MappyMachine *machine)
{
    (void)machine;
    return 0;
}

/* The checkpoint runner counts in order and names the last one reached. */
static void check_checkpoints(void)
{
    static const uint8_t store[] = {
        0x69, 0x5a,       /* MVI A,5Ah */
        0x24, 0x00, 0x20, /* LXI D,2000h */
        0x3a,             /* STAX D */
        0x54, 0x06, 0x80  /* spin */
    };
    static const uint8_t stops[] = {0x69, 0x5a, 0x06}; /* 06h is illegal */
    static const Checkpoint list[] = {
        {"loaded", a_loaded},
        {"pointed", de_points_at_video},
        {"stored", byte_stored}
    };
    /* The second one holds after MVI, but the first is never reached. */
    static const Checkpoint blocked[] = {
        {"never", never},
        {"loaded", a_loaded}
    };
    static MappyMachine machine;
    char message[CHECKPOINT_MESSAGE_SIZE];

    load_program(&machine, store, sizeof(store));
    CheckpointResult result = checkpoint_run(&machine, list, 3, 100);
    assert(result.reached == 3 && strcmp(result.last, "stored") == 0);
    assert(result.run.reason == MAPPY_STOP_BUDGET);
    assert(result.run.cycles == 24 && result.run.pc == 0x8006);

    /* The budget covers MVI but not LXI. */
    load_program(&machine, store, sizeof(store));
    result = checkpoint_run(&machine, list, 3, 16);
    assert(result.reached == 1);
    checkpoint_miss(&result, message, sizeof(message));
    assert(strcmp(message,
                  "checkpoint missed: last=loaded stop=0 pc=8002 cycles=7") ==
           0);

    load_program(&machine, store, sizeof(store));
    result = checkpoint_run(&machine, blocked, 2, 100);
    assert(result.reached == 0);
    checkpoint_miss(&result, message, sizeof(message));
    assert(strcmp(message,
                  "checkpoint missed: last=none stop=0 pc=8006 cycles=94") ==
           0);

    load_program(&machine, stops, sizeof(stops));
    result = checkpoint_run(&machine, list, 3, 100);
    assert(result.reached == 1);
    checkpoint_miss(&result, message, sizeof(message));
    assert(strcmp(message,
                  "checkpoint missed: last=loaded stop=2 pc=8002 cycles=7") ==
           0);
}

static void check_frame_limits(void)
{
    static const uint8_t spin[] = {0x54, 0x00, 0x80};
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    size_t samples = 1;
    MappyMachine machine = {0};
    MappyRun run = mappy_run_frame(&machine, 0, audio,
                                   MAPPY_AUDIO_MAX_SAMPLES, &samples);
    assert(run.reason == MAPPY_STOP_UNLOADED && samples == 0);

    load_program(&machine, spin, sizeof(spin));
    assert(mappy_run_frame(NULL, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_REFUSED);
    assert(mappy_run_frame(&machine, 0, NULL, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_REFUSED);
    assert(mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           NULL).reason == MAPPY_STOP_REFUSED);
    assert(machine.cycles == 0 && machine.frame_target == 0);

    run = mappy_run_frame(&machine, MAPPY_INPUT_ALL, audio,
                          MAPPY_AUDIO_MAX_SAMPLES, &samples);
    assert(run.reason == MAPPY_STOP_BUDGET && samples == 801);
    assert(machine.frame_target == 33376 && machine.cycles == 33370);

    /* A frame still runs one frame of guest time after mappy_run has passed
     * the last frame's target. */
    assert(mappy_run(&machine, 2000000).cycles == 2033370);
    run = mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                          &samples);
    assert(run.reason == MAPPY_STOP_BUDGET);
    assert(samples == 801 || samples == 802);
    assert(run.cycles >= 2033370 + 33360 && run.cycles <= 2033370 + 33378);

    machine.frame_target = UINT64_MAX - 100;
    samples = 1;
    run = mappy_run_frame(&machine, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                          &samples);
    assert(run.reason == MAPPY_STOP_CLOCK_LIMIT && samples == 0);
    assert(mappy_run(&machine, 100).reason == MAPPY_STOP_CLOCK_LIMIT);

    machine.cpu.pa = 0;
    machine.cpu.psw = MAPPY_PSW_SK | MAPPY_PSW_L1;
    machine.sound.playing = 1;
    load_program(&machine, spin, sizeof(spin));
    assert(machine.cpu.pa == 0xff && !machine.cpu.psw);
    assert(!machine.sound.playing && !machine.sound.length);
    assert(!machine.frame_target && !machine.frame_remainder);
    assert(!machine.buttons && !machine.faulted);
}

int main(void)
{
    check_admission_and_budget();
    check_short_header();
    check_faults();
    check_reset_and_budget_properties();
    check_varied_content();
    check_call_and_return();
    check_refused_call();
    check_internal_ram();
    check_word_store_and_table_call();
    check_skip_compares();
    check_skip_budget();
    check_port_a_read();
    check_mvi_a_chain();
    check_prefix_and_read_faults();
    check_external_stops();
    check_serial_and_port_e_stops();
    check_port_latches();
    check_key_matrix();
    check_pause_port();
    check_renderer_modes();
    check_sound_parser();
    check_refused_sound_leaves_tone();
    check_sound_commands();
    check_volume_sweep();
    check_retail_timbres();
    check_retail_volume_sweep();
    check_sound_write_timing();
    check_volume_change_and_refusal();
    check_sound_address();
    check_prefix_second_bytes();
    check_timer_interrupt();
    check_halt();
    check_checkpoints();
    check_frame_limits();
    check_random_frames();
    return 0;
}
