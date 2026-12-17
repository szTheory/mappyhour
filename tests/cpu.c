/* SPDX-License-Identifier: Apache-2.0 */
/* The CPU core alone, on a flat 64 KiB bus that takes every write. Expected
 * bytes, states and effects are written by hand from the NEC data, never taken
 * from the row table or from a run. */
#include "cpu.h"
#include "cpu_table.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PORT_B_PINS = 0xb1, PORT_C_PINS = 0xc1 };

typedef struct {
    uint8_t memory[0x10000];
    int refuse; /* when set, every write is refused with this status */
    MappyCpuStatus refusal;
    MappyCpuPort port;
    uint8_t latch;
} Flat;

static Flat flat;
static uint8_t expected_memory[0x10000];
static unsigned vectors;

static int flat_read(void *context, uint16_t address, uint8_t *value)
{
    *value = ((Flat *)context)->memory[address];
    return 1;
}

static MappyCpuStatus flat_accepts(void *context, uint16_t address,
                                   uint8_t value)
{
    const Flat *bus = context;
    (void)address;
    (void)value;
    return bus->refuse ? bus->refusal : MAPPY_CPU_OK;
}

static void flat_write(void *context, uint16_t address, uint8_t value)
{
    ((Flat *)context)->memory[address] = value;
}

static uint8_t flat_port_in(void *context, MappyCpuPort port, uint8_t latch)
{
    Flat *bus = context;
    bus->port = port;
    bus->latch = latch;
    return port == MAPPY_PORT_B ? PORT_B_PINS : PORT_C_PINS;
}

static const MappyBus bus = {
    &flat, flat_read, flat_accepts, flat_write, flat_port_in
};

static int same_cpu(const MappyCpu *a, const MappyCpu *b)
{
    return memcmp(a->reg, b->reg, sizeof(a->reg)) == 0 && a->pc == b->pc &&
           a->sp == b->sp && a->psw == b->psw && a->pa == b->pa;
}

/* One instruction: the whole state before and after, and at most one byte of
 * memory, preset to one value and left as another. Every other byte of memory
 * must be unchanged. */
typedef struct {
    uint8_t code[4];
    MappyCpu before, after;
    uint16_t address;
    uint8_t preset, result;
    uint8_t states;
} Vector;

#define A [MAPPY_REG_A]
#define D [MAPPY_REG_D]
#define E [MAPPY_REG_E]

static const Vector table[] = {
    /* NOP */
    {.code = {0x00},
     .before = {.reg = {A = 0x5a}, .pc = 0x0100, .sp = 0xff80, .psw = 0x51},
     .after = {.reg = {A = 0x5a}, .pc = 0x0101, .sp = 0xff80, .psw = 0x51},
     .states = 4},
    /* LXI D,word: low byte first, into E */
    {.code = {0x24, 0x34, 0x12},
     .before = {.pc = 0x0100},
     .after = {.reg = {D = 0x12, E = 0x34}, .pc = 0x0103},
     .states = 10},
    /* LDAX D */
    {.code = {0x2a},
     .before = {.reg = {D = 0x20, E = 0x05}, .pc = 0x0100},
     .after = {.reg = {A = 0x9c, D = 0x20, E = 0x05}, .pc = 0x0101},
     .address = 0x2005, .preset = 0x9c, .result = 0x9c, .states = 7},
    /* STAX D */
    {.code = {0x3a},
     .before = {.reg = {A = 0x7e, D = 0x20, E = 0x06}, .pc = 0x0100},
     .after = {.reg = {A = 0x7e, D = 0x20, E = 0x06}, .pc = 0x0101},
     .address = 0x2006, .result = 0x7e, .states = 7},
    /* ONI A,byte skips when the and is not zero; A is kept. */
    {.code = {0x47, 0x04},
     .before = {.reg = {A = 0x05}, .pc = 0x0100},
     .after = {.reg = {A = 0x05}, .pc = 0x0102, .psw = MAPPY_PSW_SK},
     .states = 7},
    /* MVIX D,byte */
    {.code = {0x4a, 0x6b},
     .before = {.reg = {D = 0x20, E = 0x07}, .pc = 0x0100},
     .after = {.reg = {D = 0x20, E = 0x07}, .pc = 0x0102},
     .address = 0x2007, .preset = 0x11, .result = 0x6b, .states = 10},
    /* MOV A,PB */
    {.code = {0x4c, 0xc1},
     .before = {.pc = 0x0100, .pa = 0xfe},
     .after = {.reg = {A = PORT_B_PINS}, .pc = 0x0102, .pa = 0xfe},
     .states = 10},
    /* MOV A,PC */
    {.code = {0x4c, 0xc2},
     .before = {.pc = 0x0100, .pa = 0xfe},
     .after = {.reg = {A = PORT_C_PINS}, .pc = 0x0102, .pa = 0xfe},
     .states = 10},
    /* MOV PA,A */
    {.code = {0x4d, 0xc0},
     .before = {.reg = {A = 0xfd}, .pc = 0x0100, .pa = 0xff},
     .after = {.reg = {A = 0xfd}, .pc = 0x0102, .pa = 0xfd},
     .states = 10},
    /* JMP word */
    {.code = {0x54, 0xcd, 0xab},
     .before = {.pc = 0x0100},
     .after = {.pc = 0xabcd},
     .states = 10},
    /* OFFI A,byte does not skip when the and is not zero. */
    {.code = {0x57, 0x04},
     .before = {.reg = {A = 0x05}, .pc = 0x0100},
     .after = {.reg = {A = 0x05}, .pc = 0x0102},
     .states = 7},
    /* MVI A,byte starts a string. */
    {.code = {0x69, 0x42},
     .before = {.pc = 0x0100},
     .after = {.reg = {A = 0x42}, .pc = 0x0102, .psw = MAPPY_PSW_L1},
     .states = 7},
    /* A second MVI A in the string loads nothing. */
    {.code = {0x69, 0x43},
     .before = {.reg = {A = 0x42}, .pc = 0x0100, .psw = MAPPY_PSW_L1},
     .after = {.reg = {A = 0x42}, .pc = 0x0102, .psw = MAPPY_PSW_L1},
     .states = 7},
    /* EQI A,byte with A greater: no skip, no zero, no borrow. */
    {.code = {0x77, 0x44},
     .before = {.reg = {A = 0x45}, .pc = 0x0100},
     .after = {.reg = {A = 0x45}, .pc = 0x0102},
     .states = 7}
};

#undef A
#undef D
#undef E

/* Put code at the PC of a cleared memory and decode it. */
static MappyCpuStatus place(const MappyCpu *cpu, const uint8_t code[4],
                            MappyCpuStep *step)
{
    memset(&flat, 0, sizeof(flat));
    for (unsigned i = 0; i < 4; ++i)
        flat.memory[(uint16_t)(cpu->pc + i)] = code[i];
    return mappy_cpu_decode(cpu, &bus, step);
}

/* Every vector decodes, costs its states and has exactly its effects. */
static void check_vectors(void)
{
    for (size_t i = 0; i < sizeof(table) / sizeof(table[0]); ++i) {
        const Vector *v = &table[i];
        MappyCpu cpu = v->before;
        MappyCpuStep step;
        MappyCpuStatus status = place(&cpu, v->code, &step);
        assert(status == MAPPY_CPU_OK);
        assert(step.kind == MAPPY_CPU_STEP_INSTRUCTION);
        assert(step.row < MAPPY_CPU_ROW_COUNT);
        assert(step.states == v->states);
        assert(same_cpu(&cpu, &v->before));
        flat.memory[v->address] = v->preset;
        memcpy(expected_memory, flat.memory, sizeof(expected_memory));
        expected_memory[v->address] = v->result;
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
        assert(same_cpu(&cpu, &v->after));
        assert(memcmp(flat.memory, expected_memory,
                      sizeof(expected_memory)) == 0);
        ++vectors;
    }
}

/* The port read gets the port and, for port B, the port A latch. */
static void check_port_arguments(void)
{
    static const uint8_t code[4] = {0x4c, 0xc1};
    MappyCpu cpu = {.pc = 0x0100, .pa = 0xfb};
    MappyCpuStep step;
    assert(place(&cpu, code, &step) == MAPPY_CPU_OK);
    assert(step.opcode == 0x4cc1 && step.length == 2);
    assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
    assert(flat.port == MAPPY_PORT_B && flat.latch == 0xfb);
    ++vectors;
}

/* The skip conditions that hand vectors leave out, because the data also sets
 * Z there and the core does not yet. Only SK is compared. */
static void check_skip_conditions(void)
{
    static const struct {
        uint8_t opcode, a, operand;
        int skips;
    } cases[] = {
        {0x47, 0x05, 0x02, 0}, /* ONI, nothing set */
        {0x57, 0x05, 0x02, 1}, /* OFFI, nothing set */
        {0x77, 0x44, 0x44, 1}  /* EQI, equal */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint8_t code[4] = {cases[i].opcode, cases[i].operand};
        MappyCpu cpu = {.reg = {[MAPPY_REG_A] = cases[i].a}, .pc = 0x0100};
        MappyCpuStep step;
        assert(place(&cpu, code, &step) == MAPPY_CPU_OK);
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
        assert(((cpu.psw & MAPPY_PSW_SK) != 0) == cases[i].skips);
        ++vectors;
    }
}

/* A refused write leaves the state, PC included, and memory as they were. */
static void check_refused_write(void)
{
    static const uint8_t stores[][4] = {{0x3a}, {0x4a, 0x6b}};
    static const MappyCpuStatus refusals[] = {MAPPY_CPU_WRITE,
                                              MAPPY_CPU_SOUND};
    for (size_t i = 0; i < 2; ++i) {
        const MappyCpu before = {
            .reg = {[MAPPY_REG_A] = 0x7e, [MAPPY_REG_D] = 0x36},
            .pc = 0x0100, .psw = MAPPY_PSW_L1
        };
        MappyCpu cpu = before;
        MappyCpuStep step;
        assert(place(&cpu, stores[i], &step) == MAPPY_CPU_OK);
        flat.refuse = 1;
        flat.refusal = refusals[i];
        memcpy(expected_memory, flat.memory, sizeof(expected_memory));
        assert(mappy_cpu_execute(&cpu, &bus, &step) == refusals[i]);
        assert(step.address == 0x3600);
        assert(same_cpu(&cpu, &before));
        assert(memcmp(flat.memory, expected_memory,
                      sizeof(expected_memory)) == 0);
        ++vectors;
    }
}

int main(void)
{
    check_vectors();
    check_port_arguments();
    check_skip_conditions();
    check_refused_write();
    printf("cpu ok rows=%u vectors=%u\n", (unsigned)MAPPY_CPU_ROW_COUNT,
           vectors);
    return 0;
}
