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

#define Z MAPPY_PSW_Z
#define SK MAPPY_PSW_SK
#define HC MAPPY_PSW_HC
#define CY MAPPY_PSW_CY

static Flat flat;
static uint8_t expected_memory[0x10000];
static unsigned vectors;
static unsigned char tested[MAPPY_CPU_ROW_COUNT]; /* rows a vector decoded to */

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
/* One immediate A instruction: A and PSW before, operand, A and PSW after. */
#define IMM(op, a0, p0, byte, a1, p1) \
    {.code = {op, byte}, \
     .before = {.reg = {A = a0}, .pc = 0x0100, .psw = p0}, \
     .after = {.reg = {A = a1}, .pc = 0x0102, .psw = p1}, \
     .states = 7}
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
     .states = 7},
    /* ANI keeps CY and HC. */
    IMM(0x07, 0x3c, Z | HC | CY, 0x0f, 0x0c, HC | CY),
    /* XRI to zero */
    IMM(0x16, 0x3c, CY, 0x3c, 0x00, Z | CY),
    /* ORI */
    IMM(0x17, 0x30, 0, 0x0f, 0x3f, 0),
    /* ADINC with a carry does not skip. */
    IMM(0x26, 0xf0, 0, 0x20, 0x10, CY),
    /* ADINC without one skips. */
    IMM(0x26, 0x01, CY, 0x02, 0x03, SK),
    /* GTI, A greater by one: the difference less one is zero. */
    IMM(0x27, 0x45, 0, 0x44, 0x45, Z | SK),
    /* GTI, equal: a borrow. */
    IMM(0x27, 0x44, 0, 0x44, 0x44, HC | CY),
    /* SUINB with a borrow */
    IMM(0x36, 0x20, 0, 0x31, 0xef, HC | CY),
    /* LTI, A less */
    IMM(0x37, 0x05, 0, 0x06, 0x05, SK | HC | CY),
    /* ADI with a half carry */
    IMM(0x46, 0x0f, CY, 0x01, 0x10, HC),
    /* ONI, nothing set: Z and no skip */
    IMM(0x47, 0x05, 0, 0x02, 0x05, Z),
    /* ACI takes the carry in. */
    IMM(0x56, 0x0f, CY, 0x00, 0x10, HC),
    /* OFFI, nothing set: Z and skip */
    IMM(0x57, 0x05, 0, 0x02, 0x05, Z | SK),
    /* SUI with a half borrow */
    IMM(0x66, 0x10, CY, 0x01, 0x0f, HC),
    /* NEI, equal: no skip */
    IMM(0x67, 0x44, 0, 0x44, 0x44, Z),
    /* SBI takes the borrow in. */
    IMM(0x76, 0x00, CY, 0x00, 0xff, HC | CY),
    /* EQI, equal */
    IMM(0x77, 0x44, 0, 0x44, 0x44, Z | SK)
};

#undef IMM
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
        tested[step.row] = 1;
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

/* The operations, numbered as the instruction set orders them. */
enum {
    ANA = 1, XRA, ORA, ADDNC, GTA, SUBNB, LTA, ADD, ONA, ADC, OFFA, SUB, NEA,
    SBB, EQA
};

typedef struct {
    uint8_t value; /* what a destination holds afterwards */
    uint8_t psw;
} Outcome;

/* The NEC PSW table in signed arithmetic, apart from the core's ALU. a is the
 * destination, b the source; psw is the value before, with SK clear. */
static Outcome expect(unsigned k, int a, int b, uint8_t psw)
{
    int carry = psw & CY ? 1 : 0;
    int result = 0, cy = carry, hc = psw & HC ? 1 : 0;
    int writes = 1, skip = 0;
    int add = -1, take = -1; /* carry or borrow taken in, if arithmetic */

    switch (k) {
    case ANA: result = a & b; break;
    case XRA: result = a ^ b; break;
    case ORA: result = a | b; break;
    case ONA: result = a & b; writes = 0; skip = result != 0; break;
    case OFFA: result = a & b; writes = 0; skip = result == 0; break;
    case ADDNC: add = 0; skip = a + b <= 255; break;
    case ADD: add = 0; break;
    case ADC: add = carry; break;
    case GTA: take = 1; writes = 0; skip = a > b; break;
    case SUBNB: take = 0; skip = a >= b; break;
    case LTA: take = 0; writes = 0; skip = a < b; break;
    case SUB: take = 0; break;
    case NEA: take = 0; writes = 0; skip = a != b; break;
    case SBB: take = carry; break;
    case EQA: take = 0; writes = 0; skip = a == b; break;
    default: assert(0);
    }
    if (add >= 0) {
        result = a + b + add;
        cy = result >= 256;
        hc = a % 16 + b % 16 + add >= 16;
    }
    if (take >= 0) {
        result = a - b - take;
        cy = result < 0;
        hc = a % 16 - b % 16 - take < 0;
    }
    result = (result + 256) % 256;
    return (Outcome){
        .value = (uint8_t)(writes ? result : a),
        .psw = (uint8_t)((result == 0 ? Z : 0) | (hc ? HC : 0) |
                         (cy ? CY : 0) | (skip ? SK : 0))
    };
}

/* The immediate A opcodes of operations 1 to 15. */
static const uint8_t immediate_a[15] = {
    0x07, 0x16, 0x17, 0x26, 0x27, 0x36, 0x37, 0x46,
    0x47, 0x56, 0x57, 0x66, 0x67, 0x76, 0x77
};

/* Every operation on every operand pair, with the flags all clear and all
 * set, which includes both carries in. */
static void check_alu(void)
{
    memset(&flat, 0, sizeof(flat));
    for (unsigned k = ANA; k <= EQA; ++k) {
        for (unsigned set = 0; set < 2; ++set) {
            const uint8_t psw = set ? Z | HC | CY : 0;
            for (unsigned a = 0; a < 256; ++a) {
                for (unsigned b = 0; b < 256; ++b) {
                    MappyCpu cpu = {.pc = 0x0100, .psw = psw};
                    MappyCpuStep step;
                    cpu.reg[MAPPY_REG_A] = (uint8_t)a;
                    flat.memory[0x0100] = immediate_a[k - 1];
                    flat.memory[0x0101] = (uint8_t)b;
                    assert(mappy_cpu_decode(&cpu, &bus, &step) ==
                           MAPPY_CPU_OK);
                    assert(mappy_cpu_execute(&cpu, &bus, &step) ==
                           MAPPY_CPU_OK);
                    Outcome want = expect(k, (int)a, (int)b, psw);
                    assert(cpu.reg[MAPPY_REG_A] == want.value);
                    assert(cpu.psw == want.psw && cpu.pc == 0x0102);
                }
            }
        }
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

/* The prefix bytes of the instruction set, each opening a second page. */
static const uint8_t pages[] = {0x48, 0x4c, 0x4d, 0x60, 0x64, 0x70, 0x74};

static int is_page(uint8_t byte)
{
    return memchr(pages, byte, sizeof(pages)) != NULL;
}

static unsigned rows_covering(uint8_t page, uint8_t opcode)
{
    unsigned count = 0;
    for (unsigned i = 0; i < MAPPY_CPU_ROW_COUNT; ++i) {
        const MappyCpuRow *row = &mappy_cpu_rows[i];
        assert(row->step != 0);
        for (unsigned at = row->first; at <= row->last; at += row->step)
            count += row->page == page && at == opcode;
    }
    return count;
}

/* One encoding: legal exactly when a row covers it. Run, it moves PC by the
 * row's length. With a skip pending, only PC and the skip and string flags
 * change. Nothing here counts as a test of a row. */
static void sweep_encoding(uint8_t page, uint8_t opcode)
{
    enum { AT = 0x0100 };
    uint8_t code[4] = {page != 0 ? page : opcode, page != 0 ? opcode : 0};
    MappyCpu before = {
        .reg = {0x11, 0x22, 0x33, 0x44, 0x20, 0x10, 0x55, 0x66},
        .pc = AT, .sp = 0xff80, .pa = 0x5a
    };
    MappyCpu cpu = before;
    MappyCpuStep step;
    MappyCpuStatus status = place(&cpu, code, &step);
    if (rows_covering(page, opcode) == 0) {
        assert(status == MAPPY_CPU_ILLEGAL && step.address == AT);
        return;
    }
    assert(status == MAPPY_CPU_OK);
    uint8_t length = step.length;
    assert(length == mappy_cpu_rows[step.row].length);
    assert(length >= 1 && length <= MAPPY_CPU_MAX_LENGTH);
    /* A three-byte base instruction gets the address after itself as its word,
     * so that a jump also ends there. */
    if (page == 0 && length == 3) {
        code[1] = (uint8_t)(AT + 3);
        code[2] = (uint8_t)((AT + 3) >> 8);
        assert(place(&cpu, code, &step) == MAPPY_CPU_OK);
    }
    assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
    assert(cpu.pc == AT + length);

    before.psw = MAPPY_PSW_Z | MAPPY_PSW_SK | MAPPY_PSW_HC | MAPPY_PSW_L1 |
                 MAPPY_PSW_L0 | MAPPY_PSW_CY;
    cpu = before;
    assert(place(&cpu, code, &step) == MAPPY_CPU_OK);
    /* Skipped: 4 states per opcode byte and 3 per operand byte. */
    unsigned opcode_bytes = page != 0 ? 2 : 1;
    assert(step.states == 4 * opcode_bytes + 3 * (length - opcode_bytes));
    memcpy(expected_memory, flat.memory, sizeof(expected_memory));
    assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
    before.pc = (uint16_t)(AT + length);
    before.psw = MAPPY_PSW_Z | MAPPY_PSW_HC | MAPPY_PSW_CY;
    assert(same_cpu(&cpu, &before));
    assert(memcmp(flat.memory, expected_memory, sizeof(expected_memory)) == 0);
}

/* All 8 pages by 256 opcode bytes. */
static void check_sweep(void)
{
    for (unsigned opcode = 0; opcode < 256; ++opcode) {
        if (!is_page((uint8_t)opcode))
            sweep_encoding(0, (uint8_t)opcode);
        for (size_t i = 0; i < sizeof(pages); ++i)
            sweep_encoding(pages[i], (uint8_t)opcode);
    }
}

/* Every row names a known page, is graded, and was run by a vector. */
static void check_rows(void)
{
    for (unsigned i = 0; i < MAPPY_CPU_ROW_COUNT; ++i) {
        const MappyCpuRow *row = &mappy_cpu_rows[i];
        assert(row->page == 0 || is_page(row->page));
        assert(row->encoding != MAPPY_GRADE_UNSET);
        assert(row->timing != MAPPY_GRADE_UNSET);
        if (!tested[i]) {
            fprintf(stderr, "untested row %u\n", i);
            abort();
        }
    }
}

int main(void)
{
    check_vectors();
    check_port_arguments();
    check_alu();
    check_refused_write();
    check_sweep();
    check_rows();
    printf("cpu ok rows=%u vectors=%u\n", (unsigned)MAPPY_CPU_ROW_COUNT,
           vectors);
    return 0;
}
