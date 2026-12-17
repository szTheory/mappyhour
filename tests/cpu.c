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

enum { PORT_A_PINS = 0xa1, PORT_B_PINS = 0xb1, PORT_C_PINS = 0xc1 };
/* What the flat bus returns for an external read. */
enum { EXTERNAL_DATA = 0x6e };

typedef struct {
    uint8_t memory[0x10000];
    int refuse; /* when set, every write is refused with this status */
    MappyCpuStatus refusal;
    int unreadable; /* when set, the address in hole does not read */
    uint16_t hole;
    int readonly; /* when set, a write to hole is refused */
    MappyCpuPort port;
    uint8_t latch;
    int unserved; /* when set, no peripheral access is served */
    unsigned accesses; /* peripheral accesses served, and the last of them */
    MappyCpuPeripheral kind;
    uint16_t external;
    uint8_t value;
} Flat;

#define Z MAPPY_PSW_Z
#define SK MAPPY_PSW_SK
#define HC MAPPY_PSW_HC
#define CY MAPPY_PSW_CY
#define L1 MAPPY_PSW_L1
#define L0 MAPPY_PSW_L0

static Flat flat;
static uint8_t expected_memory[0x10000];
static unsigned vectors;
static unsigned char tested[MAPPY_CPU_ROW_COUNT]; /* rows a vector decoded to */

static int flat_read(void *context, uint16_t address, uint8_t *value)
{
    const Flat *bus = context;
    if (bus->unreadable && address == bus->hole)
        return 0;
    *value = bus->memory[address];
    return 1;
}

static MappyCpuStatus flat_accepts(void *context, uint16_t address,
                                   uint8_t value)
{
    const Flat *bus = context;
    (void)value;
    if (bus->readonly && address == bus->hole)
        return MAPPY_CPU_WRITE;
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
    return port == MAPPY_PORT_A ? PORT_A_PINS :
           port == MAPPY_PORT_B ? PORT_B_PINS : PORT_C_PINS;
}

static int flat_peripheral(void *context, MappyCpuPeripheral kind,
                           uint16_t address, uint8_t *value)
{
    Flat *bus = context;
    if (bus->unserved)
        return 0;
    ++bus->accesses;
    bus->kind = kind;
    bus->external = address;
    bus->value = *value;
    if (kind == MAPPY_PERIPHERAL_IN || kind == MAPPY_PERIPHERAL_SERIAL_IN)
        *value = EXTERNAL_DATA;
    return 1;
}

static const MappyBus bus = {
    &flat, flat_read, flat_accepts, flat_write, flat_port_in, flat_peripheral
};

static int same_cpu(const MappyCpu *a, const MappyCpu *b)
{
    return memcmp(a->reg, b->reg, sizeof(a->reg)) == 0 &&
           memcmp(a->alt, b->alt, sizeof(a->alt)) == 0 && a->pc == b->pc &&
           a->sp == b->sp && a->psw == b->psw && a->pa == b->pa &&
           a->pb == b->pb && a->pc_latch == b->pc_latch && a->mk == b->mk &&
           a->mb == b->mb && a->mc == b->mc && a->tm0 == b->tm0 &&
           a->tm1 == b->tm1 && a->iff == b->iff &&
           a->ei_delay == b->ei_delay && a->requests == b->requests &&
           a->timer == b->timer && a->prescaler == b->prescaler &&
           a->timer_running == b->timer_running &&
           a->timer_ff == b->timer_ff && a->lines == b->lines &&
           a->halted == b->halted;
}

/* One instruction: the whole state before and after, and at most three bytes of
 * memory, each preset to one value and left as another. Every other byte of
 * memory must be unchanged. */
typedef struct {
    uint8_t code[4];
    MappyCpu before, after;
    uint16_t address;
    uint8_t preset, result;
    uint8_t states;
    /* A second byte of memory, for the two-byte forms. Unused if zero. */
    uint16_t address2;
    uint8_t preset2, result2;
    /* A third, for the interrupt return. Unused if zero. */
    uint16_t address3;
    uint8_t preset3, result3;
} Vector;

#define V [MAPPY_REG_V]
#define A [MAPPY_REG_A]
#define B [MAPPY_REG_B]
#define C [MAPPY_REG_C]
/* One immediate A instruction: A and PSW before, operand, A and PSW after. */
#define IMM(op, a0, p0, byte, a1, p1) \
    {.code = {op, byte}, \
     .before = {.reg = {A = a0}, .pc = 0x0100, .psw = p0}, \
     .after = {.reg = {A = a1}, .pc = 0x0102, .psw = p1}, \
     .states = 7}
#define D [MAPPY_REG_D]
#define E [MAPPY_REG_E]
#define H [MAPPY_REG_H]
#define L [MAPPY_REG_L]
/* A = 3Ch and one other register, then op A,r: A and PSW afterwards. */
#define AR(second, src, value, p0, a1, p1) \
    {.code = {0x60, second}, \
     .before = {.reg = {A = 0x3c, src = value}, .pc = 0x0100, .psw = p0}, \
     .after = {.reg = {A = a1, src = value}, .pc = 0x0102, .psw = p1}, \
     .states = 8}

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
    /* MOV A,PA */
    {.code = {0x4c, 0xc0},
     .before = {.pc = 0x0100, .pa = 0xfe},
     .after = {.reg = {A = PORT_A_PINS}, .pc = 0x0102, .pa = 0xfe},
     .states = 10},
    /* MOV A,MK reads the CPU's own mask. */
    {.code = {0x4c, 0xc3},
     .before = {.pc = 0x0100, .mk = 0x17},
     .after = {.reg = {A = 0x17}, .pc = 0x0102, .mk = 0x17},
     .states = 10},
    /* MOV PB,A, PC,A, MK,A, MB,A, MC,A, TM0,A and TM1,A */
    {.code = {0x4d, 0xc1},
     .before = {.reg = {A = 0x21}, .pc = 0x0100},
     .after = {.reg = {A = 0x21}, .pc = 0x0102, .pb = 0x21},
     .states = 10},
    {.code = {0x4d, 0xc2},
     .before = {.reg = {A = 0x32}, .pc = 0x0100},
     .after = {.reg = {A = 0x32}, .pc = 0x0102, .pc_latch = 0x32},
     .states = 10},
    {.code = {0x4d, 0xc3},
     .before = {.reg = {A = 0x43}, .pc = 0x0100},
     .after = {.reg = {A = 0x43}, .pc = 0x0102, .mk = 0x43},
     .states = 10},
    {.code = {0x4d, 0xc4},
     .before = {.reg = {A = 0x54}, .pc = 0x0100},
     .after = {.reg = {A = 0x54}, .pc = 0x0102, .mb = 0x54},
     .states = 10},
    {.code = {0x4d, 0xc5},
     .before = {.reg = {A = 0x65}, .pc = 0x0100},
     .after = {.reg = {A = 0x65}, .pc = 0x0102, .mc = 0x65},
     .states = 10},
    {.code = {0x4d, 0xc6},
     .before = {.reg = {A = 0x76}, .pc = 0x0100},
     .after = {.reg = {A = 0x76}, .pc = 0x0102, .tm0 = 0x76},
     .states = 10},
    {.code = {0x4d, 0xc7},
     .before = {.reg = {A = 0x87}, .pc = 0x0100},
     .after = {.reg = {A = 0x87}, .pc = 0x0102, .tm1 = 0x87},
     .states = 10},
    /* PER does nothing. */
    {.code = {0x48, 0x3c},
     .before = {.reg = {A = 0x5a}, .pc = 0x0100, .psw = CY},
     .after = {.reg = {A = 0x5a}, .pc = 0x0102, .psw = CY},
     .states = 11},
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
    IMM(0x77, 0x44, 0, 0x44, 0x44, Z | SK),

    /* ADD B,A */
    {.code = {0x60, 0x42},
     .before = {.reg = {A = 0x0f, B = 0x01}, .pc = 0x0100},
     .after = {.reg = {A = 0x0f, B = 0x10}, .pc = 0x0102, .psw = HC},
     .states = 8},
    /* ADC E,A takes the carry in. */
    {.code = {0x60, 0x55},
     .before = {.reg = {E = 0xff}, .pc = 0x0100, .psw = CY},
     .after = {.pc = 0x0102, .psw = Z | HC | CY},
     .states = 8},
    /* SUB A,A in the r,A encoding */
    {.code = {0x60, 0x61},
     .before = {.reg = {A = 0x5a}, .pc = 0x0100},
     .after = {.pc = 0x0102, .psw = Z},
     .states = 8},
    /* op A,B: ANA XRA ORA ADDNC GTA SUBNB LTA ADD ADC SUB NEA SBB EQA */
    AR(0x8a, B, 0x0f, 0, 0x0c, 0),
    AR(0x92, B, 0x0f, 0, 0x33, 0),
    AR(0x9a, B, 0x0f, 0, 0x3f, 0),
    AR(0xa2, B, 0x0f, 0, 0x4b, HC | SK),
    AR(0xaa, B, 0x0f, 0, 0x3c, HC | SK),
    AR(0xb2, B, 0x0f, 0, 0x2d, HC | SK),
    AR(0xba, B, 0x0f, 0, 0x3c, HC),
    AR(0xc2, B, 0x0f, 0, 0x4b, HC),
    AR(0xd2, B, 0x0f, CY, 0x4c, HC),
    AR(0xe2, B, 0x0f, 0, 0x2d, HC),
    AR(0xea, B, 0x0f, 0, 0x3c, HC | SK),
    AR(0xf2, B, 0x0f, CY, 0x2c, HC),
    AR(0xfa, B, 0x0f, 0, 0x3c, HC),
    /* op A,V, and ONA and OFFA: ANA ADC SUB ONA OFFA */
    AR(0x88, V, 0x0f, 0, 0x0c, 0),
    AR(0xd0, V, 0x0f, CY, 0x4c, HC),
    AR(0xe0, V, 0x0f, 0, 0x2d, HC),
    AR(0xc8, V, 0x0f, 0, 0x3c, SK),
    AR(0xd8, V, 0xc3, 0, 0x3c, Z | SK),

    /* ADDX (BC) */
    {.code = {0x70, 0xc1},
     .before = {.reg = {A = 0x0f, B = 0x20, C = 0x10}, .pc = 0x0100},
     .after = {.reg = {A = 0x10, B = 0x20, C = 0x10}, .pc = 0x0102,
               .psw = HC},
     .address = 0x2010, .preset = 0x01, .result = 0x01, .states = 11},
    /* ANAX (DE) */
    {.code = {0x70, 0x8a},
     .before = {.reg = {A = 0x3c, D = 0x20, E = 0x10}, .pc = 0x0100},
     .after = {.reg = {A = 0x0c, D = 0x20, E = 0x10}, .pc = 0x0102},
     .address = 0x2010, .preset = 0x0f, .result = 0x0f, .states = 11},
    /* ORAX (HL) */
    {.code = {0x70, 0x9b},
     .before = {.reg = {A = 0x3c, H = 0x20, L = 0x10}, .pc = 0x0100},
     .after = {.reg = {A = 0x3f, H = 0x20, L = 0x10}, .pc = 0x0102},
     .address = 0x2010, .preset = 0x0f, .result = 0x0f, .states = 11},
    /* SUBX (DE)+ carries into D. */
    {.code = {0x70, 0xe4},
     .before = {.reg = {A = 0x3c, D = 0x20, E = 0xff}, .pc = 0x0100},
     .after = {.reg = {A = 0x2d, D = 0x21}, .pc = 0x0102, .psw = HC},
     .address = 0x20ff, .preset = 0x0f, .result = 0x0f, .states = 11},
    /* XRAX (HL)+ */
    {.code = {0x70, 0x95},
     .before = {.reg = {A = 0x3c, H = 0x20, L = 0xff}, .pc = 0x0100},
     .after = {.reg = {A = 0x33, H = 0x21}, .pc = 0x0102},
     .address = 0x20ff, .preset = 0x0f, .result = 0x0f, .states = 11},
    /* GTAX (DE)- borrows from D. */
    {.code = {0x70, 0xae},
     .before = {.reg = {A = 0x3c, D = 0x21}, .pc = 0x0100},
     .after = {.reg = {A = 0x3c, D = 0x20, E = 0xff}, .pc = 0x0102,
               .psw = HC | SK},
     .address = 0x2100, .preset = 0x0f, .result = 0x0f, .states = 11},
    /* EQAX (HL)- wraps below zero. */
    {.code = {0x70, 0xff},
     .before = {.reg = {A = 0x0f}, .pc = 0x0100},
     .after = {.reg = {A = 0x0f, H = 0xff, L = 0xff}, .pc = 0x0102,
               .psw = Z | SK},
     .address = 0x0000, .preset = 0x0f, .result = 0x0f, .states = 11},
    /* ANAW wa: the address is V:wa. */
    {.code = {0x74, 0x88, 0x40},
     .before = {.reg = {V = 0x20, A = 0x3c}, .pc = 0x0100},
     .after = {.reg = {V = 0x20, A = 0x0c}, .pc = 0x0103},
     .address = 0x2040, .preset = 0x0f, .result = 0x0f, .states = 14},
    /* ADI H,byte */
    {.code = {0x64, 0x46, 0x0f},
     .before = {.reg = {H = 0xf1}, .pc = 0x0100},
     .after = {.pc = 0x0103, .psw = Z | HC | CY},
     .states = 11},

    /* opI sr2,byte. ANI PB reads the pins and writes the latch. */
    {.code = {0x64, 0x89, 0x0f},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0103, .pb = 0x01},
     .states = 17},
    /* XRI PC */
    {.code = {0x64, 0x92, PORT_C_PINS},
     .before = {.pc = 0x0100, .pc_latch = 0x77},
     .after = {.pc = 0x0103, .psw = Z},
     .states = 17},
    /* ORI PA */
    {.code = {0x64, 0x98, 0x0f},
     .before = {.pc = 0x0100, .pa = 0xff},
     .after = {.pc = 0x0103, .pa = 0xaf},
     .states = 17},
    /* ADINC MK reads the CPU's own mask. */
    {.code = {0x64, 0xa3, 0x05},
     .before = {.pc = 0x0100, .mk = 0x10},
     .after = {.pc = 0x0103, .mk = 0x15, .psw = SK},
     .states = 17},
    /* GTI PB writes nothing. */
    {.code = {0x64, 0xa9, 0xb0},
     .before = {.pc = 0x0100, .pb = 0x55},
     .after = {.pc = 0x0103, .pb = 0x55, .psw = Z | SK},
     .states = 14},
    /* SUINB PC */
    {.code = {0x64, 0xb2, 0x02},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0103, .pc_latch = 0xbf, .psw = HC | SK},
     .states = 17},
    /* LTI PA */
    {.code = {0x64, 0xb8, 0xa2},
     .before = {.pc = 0x0100, .pa = 0x55},
     .after = {.pc = 0x0103, .pa = 0x55, .psw = SK | HC | CY},
     .states = 14},
    /* ADI MK */
    {.code = {0x64, 0xc3, 0x01},
     .before = {.pc = 0x0100, .mk = 0xff},
     .after = {.pc = 0x0103, .psw = Z | HC | CY},
     .states = 17},
    /* ONI PB */
    {.code = {0x64, 0xc9, 0x01},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0103, .psw = SK},
     .states = 14},
    /* ACI PC */
    {.code = {0x64, 0xd2, 0x00},
     .before = {.pc = 0x0100, .psw = CY},
     .after = {.pc = 0x0103, .pc_latch = 0xc2},
     .states = 17},
    /* OFFI PA */
    {.code = {0x64, 0xd8, 0x5e},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0103, .psw = Z | SK},
     .states = 14},
    /* SUI MK */
    {.code = {0x64, 0xe3, 0x01},
     .before = {.pc = 0x0100, .mk = 0x20},
     .after = {.pc = 0x0103, .mk = 0x1f, .psw = HC},
     .states = 17},
    /* NEI PB */
    {.code = {0x64, 0xe9, PORT_B_PINS},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0103, .psw = Z},
     .states = 14},
    /* SBI PC */
    {.code = {0x64, 0xf2, 0x01},
     .before = {.pc = 0x0100, .psw = CY},
     .after = {.pc = 0x0103, .pc_latch = 0xbf, .psw = HC},
     .states = 17},
    /* EQI PA */
    {.code = {0x64, 0xf8, PORT_A_PINS},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0103, .psw = Z | SK},
     .states = 14},

    /* ANIW wa,byte */
    {.code = {0x05, 0x40, 0x0f},
     .before = {.reg = {V = 0x20}, .pc = 0x0100},
     .after = {.reg = {V = 0x20}, .pc = 0x0103},
     .address = 0x2040, .preset = 0x3c, .result = 0x0c, .states = 16},
    /* ONIW wa,byte writes nothing. */
    {.code = {0x45, 0x40, 0x0f},
     .before = {.reg = {V = 0x20}, .pc = 0x0100},
     .after = {.reg = {V = 0x20}, .pc = 0x0103, .psw = SK},
     .address = 0x2040, .preset = 0x3c, .result = 0x3c, .states = 13},
    /* INRW wa: FFh overflows and skips; CY stays clear. */
    {.code = {0x20, 0x40},
     .before = {.reg = {V = 0x20}, .pc = 0x0100},
     .after = {.reg = {V = 0x20}, .pc = 0x0102, .psw = Z | HC | SK},
     .address = 0x2040, .preset = 0xff, .result = 0x00, .states = 13},
    /* DCRW wa: 00h borrows and skips; CY stays set. */
    {.code = {0x30, 0x40},
     .before = {.reg = {V = 0x20}, .pc = 0x0100, .psw = CY},
     .after = {.reg = {V = 0x20}, .pc = 0x0102, .psw = HC | SK | CY},
     .address = 0x2040, .preset = 0x00, .result = 0xff, .states = 13},
    /* INR A */
    {.code = {0x41},
     .before = {.reg = {A = 0x0f}, .pc = 0x0100},
     .after = {.reg = {A = 0x10}, .pc = 0x0101, .psw = HC},
     .states = 4},
    /* DCR C */
    {.code = {0x53},
     .before = {.reg = {C = 0x01}, .pc = 0x0100},
     .after = {.pc = 0x0101, .psw = Z},
     .states = 4},
    /* DAA after 9 + 9 + 1: 13h with a half carry is BCD 19. */
    {.code = {0x61},
     .before = {.reg = {A = 0x13}, .pc = 0x0100, .psw = HC},
     .after = {.reg = {A = 0x19}, .pc = 0x0101},
     .states = 4},
    /* RAL: bit 7 to CY, CY to bit 0. */
    {.code = {0x48, 0x30},
     .before = {.reg = {A = 0x81}, .pc = 0x0100},
     .after = {.reg = {A = 0x02}, .pc = 0x0102, .psw = CY},
     .states = 8},
    /* SHCR */
    {.code = {0x48, 0x37},
     .before = {.reg = {C = 0x01}, .pc = 0x0100},
     .after = {.pc = 0x0102, .psw = CY},
     .states = 8},

    /* LXI SP,word */
    {.code = {0x04, 0x34, 0x12},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0103, .sp = 0x1234},
     .states = 10},
    /* CALL word: the return address goes high at SP-1, low at SP-2. */
    {.code = {0x44, 0xcd, 0xab},
     .before = {.pc = 0x12fe, .sp = 0x2000},
     .after = {.pc = 0xabcd, .sp = 0x1ffe},
     .address = 0x1fff, .result = 0x13, .address2 = 0x1ffe, .result2 = 0x01,
     .states = 16},
    /* RET */
    {.code = {0x08},
     .before = {.pc = 0x0100, .sp = 0x1ffe},
     .after = {.pc = 0x1301, .sp = 0x2000},
     .address = 0x1ffe, .preset = 0x01, .result = 0x01,
     .address2 = 0x1fff, .preset2 = 0x13, .result2 = 0x13,
     .states = 11},

    /* Any other instruction ends both strings. */
    {.code = {0x00},
     .before = {.pc = 0x0100, .psw = L1 | L0},
     .after = {.pc = 0x0101},
     .states = 4},
    /* INX B carries into B and sets no flag. */
    {.code = {0x12},
     .before = {.reg = {B = 0x12, C = 0xff}, .pc = 0x0100},
     .after = {.reg = {B = 0x13}, .pc = 0x0101},
     .states = 7},
    /* DCX D borrows from D. */
    {.code = {0x23},
     .before = {.reg = {D = 0x13}, .pc = 0x0100, .psw = CY},
     .after = {.reg = {D = 0x12, E = 0xff}, .pc = 0x0101, .psw = CY},
     .states = 7},
    /* MOV A,B and MOV L,A */
    {.code = {0x0a},
     .before = {.reg = {B = 0x5a}, .pc = 0x0100},
     .after = {.reg = {A = 0x5a, B = 0x5a}, .pc = 0x0101},
     .states = 4},
    {.code = {0x1f},
     .before = {.reg = {A = 0x5a}, .pc = 0x0100},
     .after = {.reg = {A = 0x5a, L = 0x5a}, .pc = 0x0101},
     .states = 4},
    /* EX swaps V and A only, EXX the other six only. */
    {.code = {0x10},
     .before = {.reg = {V = 1, A = 2, B = 3}, .alt = {V = 4, A = 5, B = 6},
                .pc = 0x0100},
     .after = {.reg = {V = 4, A = 5, B = 3}, .alt = {V = 1, A = 2, B = 6},
               .pc = 0x0101},
     .states = 4},
    {.code = {0x11},
     .before = {.reg = {A = 2, B = 3, L = 7}, .alt = {A = 5, B = 6, L = 8},
                .pc = 0x0100},
     .after = {.reg = {A = 2, B = 6, L = 8}, .alt = {A = 5, B = 3, L = 7},
               .pc = 0x0101},
     .states = 4},
    /* RETS returns and sets SK. */
    {.code = {0x18},
     .before = {.pc = 0x0100, .sp = 0x1ffe},
     .after = {.pc = 0x1301, .sp = 0x2000, .psw = SK},
     .address = 0x1ffe, .preset = 0x01, .result = 0x01,
     .address2 = 0x1fff, .preset2 = 0x13, .result2 = 0x13,
     .states = 11},
    /* LDAW and STAW: the address is V:wa. */
    {.code = {0x28, 0x40},
     .before = {.reg = {V = 0x20}, .pc = 0x0100},
     .after = {.reg = {V = 0x20, A = 0x9c}, .pc = 0x0102},
     .address = 0x2040, .preset = 0x9c, .result = 0x9c, .states = 10},
    {.code = {0x38, 0x40},
     .before = {.reg = {V = 0x20, A = 0x7e}, .pc = 0x0100},
     .after = {.reg = {V = 0x20, A = 0x7e}, .pc = 0x0102},
     .address = 0x2040, .result = 0x7e, .states = 10},
    /* MVIW wa,byte */
    {.code = {0x71, 0x40, 0x99},
     .before = {.reg = {V = 0x20}, .pc = 0x0100},
     .after = {.reg = {V = 0x20}, .pc = 0x0103},
     .address = 0x2040, .result = 0x99, .states = 13},
    /* TABLE with A = 4 reads C from PC+6 and B from PC+7. */
    {.code = {0x21},
     .before = {.reg = {A = 4}, .pc = 0x0100},
     .after = {.reg = {A = 4, B = 0xbb, C = 0xcc}, .pc = 0x0101},
     .address = 0x0106, .preset = 0xcc, .result = 0xcc,
     .address2 = 0x0107, .preset2 = 0xbb, .result2 = 0xbb,
     .states = 19},
    /* BLOCK moves (HL) to (DE) and stays put until C borrows. */
    {.code = {0x31},
     .before = {.reg = {C = 1, D = 0x20, H = 0x30}, .pc = 0x0100, .psw = CY},
     .after = {.reg = {D = 0x20, E = 1, H = 0x30, L = 1}, .pc = 0x0100,
               .psw = CY},
     .address = 0x2000, .result = 0x6d,
     .address2 = 0x3000, .preset2 = 0x6d, .result2 = 0x6d,
     .states = 13},
    /* MVIX B,byte */
    {.code = {0x49, 0x6b},
     .before = {.reg = {B = 0x20, C = 0x07}, .pc = 0x0100},
     .after = {.reg = {B = 0x20, C = 0x07}, .pc = 0x0102},
     .address = 0x2007, .result = 0x6b, .states = 10},
    /* JRE forward and back, from the address after it. */
    {.code = {0x4e, 0x10},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0112},
     .states = 13},
    {.code = {0x4f, 0xf0},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x00f2},
     .states = 13},
    /* BIT 3,wa skips on a set bit and sets no other flag. */
    {.code = {0x5b, 0x40},
     .before = {.reg = {V = 0x20}, .pc = 0x0100},
     .after = {.reg = {V = 0x20}, .pc = 0x0102, .psw = SK},
     .address = 0x2040, .preset = 0x08, .result = 0x08, .states = 10},
    /* CALB is one byte long. */
    {.code = {0x63},
     .before = {.reg = {B = 0xab, C = 0xcd}, .pc = 0x0100, .sp = 0x2000},
     .after = {.reg = {B = 0xab, C = 0xcd}, .pc = 0xabcd, .sp = 0x1ffe},
     .address = 0x1fff, .result = 0x01, .address2 = 0x1ffe, .result2 = 0x01,
     .states = 13},
    /* MVI V,byte, and MVI L, which starts the other string. */
    {.code = {0x68, 0x42},
     .before = {.pc = 0x0100},
     .after = {.reg = {V = 0x42}, .pc = 0x0102},
     .states = 7},
    {.code = {0x6f, 0x42},
     .before = {.pc = 0x0100},
     .after = {.reg = {L = 0x42}, .pc = 0x0102, .psw = L0},
     .states = 7},
    /* JB */
    {.code = {0x73},
     .before = {.reg = {B = 0xab, C = 0xcd}, .pc = 0x0100},
     .after = {.reg = {B = 0xab, C = 0xcd}, .pc = 0xabcd},
     .states = 4},
    /* CALF 7Dh 34h calls 0D34h. */
    {.code = {0x7d, 0x34},
     .before = {.pc = 0x0100, .sp = 0x2000},
     .after = {.pc = 0x0d34, .sp = 0x1ffe},
     .address = 0x1fff, .result = 0x01, .address2 = 0x1ffe, .result2 = 0x02,
     .states = 16},
    /* CALT 85h takes its target from 008Ah, here the bytes after it. */
    {.code = {0x85, 0x78, 0x56},
     .before = {.pc = 0x0089, .sp = 0x2000},
     .after = {.pc = 0x5678, .sp = 0x1ffe},
     .address = 0x1fff, .result = 0x00, .address2 = 0x1ffe, .result2 = 0x8a,
     .states = 19},
    /* JR: PC+1 plus a signed 6-bit offset. */
    {.code = {0xc5},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0106},
     .states = 13},
    {.code = {0xff},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0100},
     .states = 13},
    /* SKC, SKZ, SKNC, SKNZ */
    {.code = {0x48, 0x0a},
     .before = {.pc = 0x0100, .psw = CY},
     .after = {.pc = 0x0102, .psw = CY | SK},
     .states = 8},
    {.code = {0x48, 0x1c},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0102, .psw = SK},
     .states = 8},
    /* PUSH B and POP D */
    {.code = {0x48, 0x1e},
     .before = {.reg = {B = 0x12, C = 0x34}, .pc = 0x0100, .sp = 0x2000},
     .after = {.reg = {B = 0x12, C = 0x34}, .pc = 0x0102, .sp = 0x1ffe},
     .address = 0x1fff, .result = 0x12, .address2 = 0x1ffe, .result2 = 0x34,
     .states = 17},
    {.code = {0x48, 0x2f},
     .before = {.pc = 0x0100, .sp = 0x1ffe},
     .after = {.reg = {D = 0x12, E = 0x34}, .pc = 0x0102, .sp = 0x2000},
     .address = 0x1ffe, .preset = 0x34, .result = 0x34,
     .address2 = 0x1fff, .preset2 = 0x12, .result2 = 0x12,
     .states = 15},
    /* STC and CLC */
    {.code = {0x48, 0x2b},
     .before = {.pc = 0x0100, .psw = Z | HC},
     .after = {.pc = 0x0102, .psw = Z | HC | CY},
     .states = 8},
    {.code = {0x48, 0x2a},
     .before = {.pc = 0x0100, .psw = Z | HC | CY},
     .after = {.pc = 0x0102, .psw = Z | HC},
     .states = 8},
    /* RLD and RRD move nibbles between A and (HL). */
    {.code = {0x48, 0x38},
     .before = {.reg = {A = 0x12, H = 0x20}, .pc = 0x0100},
     .after = {.reg = {A = 0x13, H = 0x20}, .pc = 0x0102},
     .address = 0x2000, .preset = 0x34, .result = 0x42, .states = 17},
    {.code = {0x48, 0x39},
     .before = {.reg = {A = 0x12, H = 0x20}, .pc = 0x0100},
     .after = {.reg = {A = 0x14, H = 0x20}, .pc = 0x0102},
     .address = 0x2000, .preset = 0x34, .result = 0x23, .states = 17},
    /* SBCD and LSPD: the low byte is at the word. */
    {.code = {0x70, 0x1e, 0x00, 0x20},
     .before = {.reg = {B = 0x12, C = 0x34}, .pc = 0x0100},
     .after = {.reg = {B = 0x12, C = 0x34}, .pc = 0x0104},
     .address = 0x2000, .result = 0x34, .address2 = 0x2001, .result2 = 0x12,
     .states = 20},
    {.code = {0x70, 0x0f, 0x00, 0x20},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0104, .sp = 0x1234},
     .address = 0x2000, .preset = 0x34, .result = 0x34,
     .address2 = 0x2001, .preset2 = 0x12, .result2 = 0x12,
     .states = 20},
    /* MOV V,word and MOV B,word */
    {.code = {0x70, 0x68, 0x00, 0x20},
     .before = {.pc = 0x0100},
     .after = {.reg = {V = 0x9c}, .pc = 0x0104},
     .address = 0x2000, .preset = 0x9c, .result = 0x9c, .states = 17},
    {.code = {0x70, 0x6a, 0x00, 0x20},
     .before = {.pc = 0x0100},
     .after = {.reg = {B = 0x9c}, .pc = 0x0104},
     .address = 0x2000, .preset = 0x9c, .result = 0x9c, .states = 17},
    /* MOV word,V and MOV word,B */
    {.code = {0x70, 0x78, 0x00, 0x20},
     .before = {.reg = {V = 0x7e}, .pc = 0x0100},
     .after = {.reg = {V = 0x7e}, .pc = 0x0104},
     .address = 0x2000, .result = 0x7e, .states = 17},
    {.code = {0x70, 0x7a, 0x00, 0x20},
     .before = {.reg = {B = 0x7e}, .pc = 0x0100},
     .after = {.reg = {B = 0x7e}, .pc = 0x0104},
     .address = 0x2000, .result = 0x7e, .states = 17},
    /* STM loads TM1:TM0, 12 bits, restarts the prescaler and starts. Its own
     * states are not counted. */
    {.code = {0x19},
     .before = {.pc = 0x0100, .tm0 = 0x34, .tm1 = 0xf2, .timer = 0x0fff,
                .prescaler = 5},
     .after = {.pc = 0x0101, .tm0 = 0x34, .tm1 = 0xf2, .timer = 0x0234,
               .timer_running = 1, .timer_ff = 1},
     .states = 4},
    /* EI, held off for one instruction, and DI, at once. */
    {.code = {0x48, 0x20},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0102, .iff = 1, .ei_delay = 1},
     .states = 8},
    {.code = {0x48, 0x24},
     .before = {.pc = 0x0100, .iff = 1, .ei_delay = 1},
     .after = {.pc = 0x0102},
     .states = 8},
    /* RETI pops PCL, PCH and PSW and leaves IFF alone. */
    {.code = {0x62},
     .before = {.pc = 0x0100, .sp = 0x1ffd},
     .after = {.pc = 0x1301, .sp = 0x2000, .psw = Z | SK | HC | CY},
     .address = 0x1ffd, .preset = 0x01, .result = 0x01,
     .address2 = 0x1ffe, .preset2 = 0x13, .result2 = 0x13,
     .address3 = 0x1fff, .preset3 = 0x71, .result3 = 0x71,
     .states = 15},
    /* HLT */
    {.code = {0x01},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0101, .halted = 1},
     .states = 6},
    /* SOFTI runs with a skip pending, keeps it on the stack, and leaves IFF.
     * Its own fetch ends the strings. */
    {.code = {0x72},
     .before = {.pc = 0x0100, .sp = 0x2000, .psw = Z | SK | L1, .iff = 1},
     .after = {.pc = 0x0060, .sp = 0x1ffd, .psw = Z, .iff = 1},
     .address = 0x1fff, .result = Z | SK, .address2 = 0x1ffe, .result2 = 0x01,
     .address3 = 0x1ffd, .result3 = 0x01, .states = 19},
    /* SKIT FT skips on the set flag and clears it, and no other. */
    {.code = {0x48, 0x01},
     .before = {.pc = 0x0100, .requests = MAPPY_IRQ_INTT | MAPPY_IRQ_INT1},
     .after = {.pc = 0x0102, .psw = SK, .requests = MAPPY_IRQ_INT1},
     .states = 8},
    /* SKNIT FT: set, so no skip, and cleared. SKNIT FS: clear, so it skips. */
    {.code = {0x48, 0x11},
     .before = {.pc = 0x0100, .requests = MAPPY_IRQ_INTT},
     .after = {.pc = 0x0102},
     .states = 8},
    {.code = {0x48, 0x14},
     .before = {.pc = 0x0100},
     .after = {.pc = 0x0102, .psw = SK},
     .states = 8}
};

#undef AR
#undef IMM
#undef V
#undef A
#undef B
#undef C
#undef D
#undef E
#undef H
#undef L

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
        if (v->address2 != 0)
            flat.memory[v->address2] = v->preset2;
        if (v->address3 != 0)
            flat.memory[v->address3] = v->preset3;
        memcpy(expected_memory, flat.memory, sizeof(expected_memory));
        expected_memory[v->address] = v->result;
        if (v->address2 != 0)
            expected_memory[v->address2] = v->result2;
        if (v->address3 != 0)
            expected_memory[v->address3] = v->result3;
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

    /* MOV A,PA and MOV A,PC pass their own latches. */
    static const struct {
        uint8_t second;
        MappyCpuPort port;
        uint8_t latch;
    } moves[] = {{0xc0, MAPPY_PORT_A, 0xfb}, {0xc2, MAPPY_PORT_C, 0x3c}};
    for (size_t i = 0; i < sizeof(moves) / sizeof(moves[0]); ++i) {
        const uint8_t move[4] = {0x4c, moves[i].second};
        cpu = (MappyCpu){.pc = 0x0100, .pa = 0xfb, .pc_latch = 0x3c};
        assert(place(&cpu, move, &step) == MAPPY_CPU_OK);
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
        assert(flat.port == moves[i].port && flat.latch == moves[i].latch);
        ++vectors;
    }

    /* opI sr2 passes port A's latch for ports A and B, whose pins port B
     * depends on, and port C's own latch for port C. */
    static const struct {
        uint8_t second;
        MappyCpuPort port;
        uint8_t latch;
    } cases[] = {
        {0xc8, MAPPY_PORT_A, 0xfb},
        {0xc9, MAPPY_PORT_B, 0xfb},
        {0xca, MAPPY_PORT_C, 0x3c}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const uint8_t immediate[4] = {0x64, cases[i].second, 0x01};
        cpu = (MappyCpu){.pc = 0x0100, .pa = 0xfb, .pc_latch = 0x3c};
        assert(place(&cpu, immediate, &step) == MAPPY_CPU_OK);
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
        assert(flat.port == cases[i].port && flat.latch == cases[i].latch);
        ++vectors;
    }
}

/* IN and OUT put B and the second byte on the external bus. A bus that does
 * not serve the access leaves everything as it was. */
static void check_external(void)
{
    static const struct {
        uint8_t prefix;
        MappyCpuPeripheral kind;
    } forms[] = {{0x4c, MAPPY_PERIPHERAL_IN}, {0x4d, MAPPY_PERIPHERAL_OUT}};
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); ++i) {
        for (unsigned low = 0; low < 0xc0; ++low) {
            const uint8_t code[4] = {forms[i].prefix, (uint8_t)low};
            const uint16_t address = (uint16_t)(0x1200 | low);
            const MappyCpu before = {
                .reg = {[MAPPY_REG_A] = 0x5a, [MAPPY_REG_B] = 0x12,
                        [MAPPY_REG_C] = 0x34},
                .pc = 0x0100
            };
            MappyCpu cpu = before;
            MappyCpu want = before;
            MappyCpuStep step;
            want.pc = 0x0102;
            if (forms[i].kind == MAPPY_PERIPHERAL_IN)
                want.reg[MAPPY_REG_A] = EXTERNAL_DATA;

            assert(place(&cpu, code, &step) == MAPPY_CPU_OK);
            assert(step.length == 2 && step.states == 10);
            tested[step.row] = 1;
            assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
            assert(same_cpu(&cpu, &want));
            assert(flat.accesses == 1 && flat.kind == forms[i].kind);
            assert(flat.external == address);
            if (forms[i].kind == MAPPY_PERIPHERAL_OUT)
                assert(flat.value == 0x5a);

            cpu = before;
            assert(place(&cpu, code, &step) == MAPPY_CPU_OK);
            flat.unserved = 1;
            assert(mappy_cpu_execute(&cpu, &bus, &step) ==
                   MAPPY_CPU_PERIPHERAL);
            assert(step.address == address && same_cpu(&cpu, &before));
            ++vectors;
        }
    }
}

/* The serial and port E instructions, which only the bus can serve. The access
 * is named by the address of the instruction. */
static void check_serial_and_port_e(void)
{
    static const struct {
        uint8_t code[4];
        MappyCpuPeripheral kind;
        uint8_t length, states, a; /* A afterwards, from 5Ah */
    } cases[] = {
        {{0x09}, MAPPY_PERIPHERAL_SERIAL_START, 1, 4, 0x5a},
        {{0x4c, 0xc8}, MAPPY_PERIPHERAL_SERIAL_IN, 2, 10, EXTERNAL_DATA},
        {{0x4d, 0xc8}, MAPPY_PERIPHERAL_SERIAL_OUT, 2, 10, 0x5a},
        {{0x48, 0x2c}, MAPPY_PERIPHERAL_PEN, 2, 11, 0x5a},
        {{0x48, 0x2d}, MAPPY_PERIPHERAL_PEX, 2, 11, 0x5a}
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const MappyCpu before = {.reg = {[MAPPY_REG_A] = 0x5a},
                                 .pc = 0x0100};
        MappyCpu cpu = before;
        MappyCpu want = before;
        MappyCpuStep step;
        want.pc = (uint16_t)(0x0100 + cases[i].length);
        want.reg[MAPPY_REG_A] = cases[i].a;

        assert(place(&cpu, cases[i].code, &step) == MAPPY_CPU_OK);
        assert(step.length == cases[i].length);
        assert(step.states == cases[i].states);
        tested[step.row] = 1;
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
        assert(same_cpu(&cpu, &want));
        assert(flat.accesses == 1 && flat.kind == cases[i].kind);
        assert(flat.external == 0x0100 && flat.value == 0x5a);

        cpu = before;
        assert(place(&cpu, cases[i].code, &step) == MAPPY_CPU_OK);
        flat.unserved = 1;
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_PERIPHERAL);
        assert(step.address == 0x0100 && same_cpu(&cpu, &before));
        ++vectors;
    }
}

static void check_reset(void)
{
    MappyCpu cpu;
    memset(&cpu, 0x5a, sizeof(cpu));
    mappy_cpu_reset(&cpu);
    const MappyCpu want = {.pa = 0xff, .mk = 0xff, .mb = 0xff, .mc = 0xff,
                           .timer = 0x0fff};
    assert(same_cpu(&cpu, &want));
}

/* A failed read leaves the register pair where it was. */
static void check_refused_read(void)
{
    static const uint8_t reads[][4] = {
        {0x70, 0xc4}, {0x70, 0xc7}, {0x74, 0xc0}, {0x20, 0x00}
    };
    for (size_t i = 0; i < sizeof(reads) / sizeof(reads[0]); ++i) {
        const MappyCpu before = {
            .reg = {[MAPPY_REG_V] = 0x36, [MAPPY_REG_D] = 0x36,
                    [MAPPY_REG_H] = 0x36},
            .pc = 0x0100
        };
        MappyCpu cpu = before;
        MappyCpuStep step;
        assert(place(&cpu, reads[i], &step) == MAPPY_CPU_OK);
        flat.unreadable = 1;
        flat.hole = 0x3600;
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_READ);
        assert(step.address == 0x3600);
        assert(same_cpu(&cpu, &before));
        ++vectors;
    }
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

/* Run one instruction at the current PC. The memory around it is left as the
 * caller set it. */
static void run_one(MappyCpu *cpu, uint8_t first, uint8_t second,
                    uint8_t third)
{
    MappyCpuStep step;
    flat.memory[cpu->pc] = first;
    flat.memory[(uint16_t)(cpu->pc + 1)] = second;
    flat.memory[(uint16_t)(cpu->pc + 2)] = third;
    assert(mappy_cpu_decode(cpu, &bus, &step) == MAPPY_CPU_OK);
    assert(mappy_cpu_execute(cpu, &bus, &step) == MAPPY_CPU_OK);
}

/* Which operations write their destination. */
static int stores(unsigned k)
{
    return expect(k, 1, 2, 0).value != 1;
}

/* Registers that differ from one another, so that a wrong choice shows. */
static MappyCpu distinct(uint8_t psw)
{
    return (MappyCpu){
        .reg = {0x20, 0x12, 0x23, 0x34, 0x45, 0x56, 0x67, 0x78},
        .alt = {0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88},
        .pc = 0x0100, .sp = 0xff80, .psw = psw, .pa = 0x9a, .pb = 0xab,
        .pc_latch = 0xbc, .mk = 0xcd, .mb = 0xde, .mc = 0xef,
        .tm0 = 0x1e, .tm1 = 0x2f
    };
}

/* Every register, memory, port and working-register form of one operation on
 * one operand pair. */
static void check_form(unsigned k, uint8_t a, uint8_t b, uint8_t psw)
{
    MappyCpu cpu, want;
    Outcome o;

    for (unsigned r = 0; r < MAPPY_REG_COUNT; ++r) {
        uint8_t source = r == MAPPY_REG_A ? a : b;

        if (k != ONA && k != OFFA) { /* op r,A */
            cpu = distinct(psw);
            cpu.reg[r] = a;
            cpu.reg[MAPPY_REG_A] = source;
            want = cpu;
            o = expect(k, r == MAPPY_REG_A ? source : a, source, psw);
            want.reg[r] = o.value;
            want.psw = o.psw;
            want.pc += 2;
            run_one(&cpu, 0x60, (uint8_t)(k << 3 | r), 0);
            assert(same_cpu(&cpu, &want));
        }

        cpu = distinct(psw); /* op A,r */
        cpu.reg[r] = b;
        cpu.reg[MAPPY_REG_A] = a;
        want = cpu;
        o = expect(k, a, r == MAPPY_REG_A ? a : b, psw);
        want.reg[MAPPY_REG_A] = o.value;
        want.psw = o.psw;
        want.pc += 2;
        run_one(&cpu, 0x60, (uint8_t)(0x80 | k << 3 | r), 0);
        assert(same_cpu(&cpu, &want));

        cpu = distinct(psw); /* opI r,byte */
        cpu.reg[r] = a;
        want = cpu;
        o = expect(k, a, b, psw);
        want.reg[r] = o.value;
        want.psw = o.psw;
        want.pc += 3;
        run_one(&cpu, 0x64, (uint8_t)(k << 3 | r), b);
        assert(same_cpu(&cpu, &want));
    }

    /* opX rpa: (BC) (DE) (HL) (DE)+ (HL)+ (DE)- (HL)- */
    static const struct {
        unsigned high;
        int step;
    } modes[7] = {
        {MAPPY_REG_B, 0}, {MAPPY_REG_D, 0}, {MAPPY_REG_H, 0},
        {MAPPY_REG_D, 1}, {MAPPY_REG_H, 1}, {MAPPY_REG_D, -1},
        {MAPPY_REG_H, -1}
    };
    for (unsigned mode = 1; mode <= 7; ++mode) {
        unsigned high = modes[mode - 1].high;
        uint16_t after = (uint16_t)(0x2080 + modes[mode - 1].step);
        cpu = distinct(psw);
        cpu.reg[MAPPY_REG_A] = a;
        cpu.reg[high] = 0x20;
        cpu.reg[high + 1] = 0x80;
        want = cpu;
        o = expect(k, a, b, psw);
        want.reg[MAPPY_REG_A] = o.value;
        want.reg[high] = (uint8_t)(after >> 8);
        want.reg[high + 1] = (uint8_t)after;
        want.psw = o.psw;
        want.pc += 2;
        flat.memory[0x2080] = b;
        run_one(&cpu, 0x70, (uint8_t)(0x80 | k << 3 | mode), 0);
        assert(same_cpu(&cpu, &want) && flat.memory[0x2080] == b);
    }

    cpu = distinct(psw); /* opW wa */
    cpu.reg[MAPPY_REG_A] = a;
    want = cpu;
    o = expect(k, a, b, psw);
    want.reg[MAPPY_REG_A] = o.value;
    want.psw = o.psw;
    want.pc += 3;
    flat.memory[0x2040] = b;
    run_one(&cpu, 0x74, (uint8_t)(0x80 | k << 3), 0x40);
    assert(same_cpu(&cpu, &want) && flat.memory[0x2040] == b);

    for (unsigned sr = 0; sr < 4; ++sr) { /* opI sr2,byte */
        static const uint8_t pins[3] = {PORT_A_PINS, PORT_B_PINS,
                                        PORT_C_PINS};
        cpu = distinct(psw);
        cpu.mk = a;
        want = cpu;
        o = expect(k, sr < 3 ? pins[sr] : a, b, psw);
        if (stores(k)) {
            uint8_t *latch[4] = {&want.pa, &want.pb, &want.pc_latch,
                                 &want.mk};
            *latch[sr] = o.value;
        }
        want.psw = o.psw;
        want.pc += 3;
        run_one(&cpu, 0x64, (uint8_t)(0x80 | k << 3 | sr), b);
        assert(same_cpu(&cpu, &want));
    }

    if (k % 2 != 0) { /* opIW wa,byte */
        cpu = distinct(psw);
        want = cpu;
        o = expect(k, a, b, psw);
        want.psw = o.psw;
        want.pc += 3;
        flat.memory[0x2040] = a;
        /* (k / 2) in the high nibble, 5 in the low one */
        run_one(&cpu, (uint8_t)((k / 2) << 4 | 5), 0x40, b);
        assert(same_cpu(&cpu, &want) && flat.memory[0x2040] == o.value);
    }
}

static void check_forms(void)
{
    static const uint8_t operands[][2] = {
        {0x3c, 0x0f}, {0x0f, 0x3c}, {0x44, 0x44}, {0x00, 0x00},
        {0xff, 0x01}, {0x80, 0x80}
    };
    memset(&flat, 0, sizeof(flat));
    for (unsigned k = ANA; k <= EQA; ++k) {
        for (size_t i = 0; i < sizeof(operands) / sizeof(operands[0]); ++i) {
            check_form(k, operands[i][0], operands[i][1], 0);
            check_form(k, operands[i][0], operands[i][1], Z | HC | CY);
        }
    }
}

/* INR, DCR, INRW and DCRW keep CY and skip on the carry or borrow they would
 * have set. */
static void check_inc_dec(void)
{
    memset(&flat, 0, sizeof(flat));
    for (unsigned value = 0; value < 256; ++value) {
        for (unsigned set = 0; set < 2; ++set) {
            const uint8_t psw = set ? Z | HC | CY : 0;
            for (unsigned down = 0; down < 2; ++down) {
                uint8_t result = (uint8_t)(down ? value + 255 : value + 1);
                uint8_t flags = (uint8_t)((psw & CY) |
                    (result == 0 ? Z : 0) |
                    (value % 16 == (down ? 0u : 15u) ? HC : 0) |
                    (value == (down ? 0u : 255u) ? SK : 0));

                for (unsigned r = MAPPY_REG_A; r <= MAPPY_REG_C; ++r) {
                    MappyCpu cpu = distinct(psw);
                    cpu.reg[r] = (uint8_t)value;
                    MappyCpu want = cpu;
                    want.reg[r] = result;
                    want.psw = flags;
                    want.pc += 1;
                    run_one(&cpu, (uint8_t)((down ? 0x50 : 0x40) | r), 0, 0);
                    assert(same_cpu(&cpu, &want));
                }

                MappyCpu cpu = distinct(psw);
                MappyCpu want = cpu;
                want.psw = flags;
                want.pc += 2;
                flat.memory[0x2040] = (uint8_t)value;
                run_one(&cpu, down ? 0x30 : 0x20, 0x40, 0);
                assert(same_cpu(&cpu, &want));
                assert(flat.memory[0x2040] == result);
            }
        }
    }
}

static uint8_t bcd(unsigned value)
{
    return (uint8_t)(value / 10 << 4 | value % 10);
}

/* DAA on every A, CY and HC, then as used: the sum of two BCD bytes. */
static void check_daa(void)
{
    memset(&flat, 0, sizeof(flat));
    for (unsigned a = 0; a < 256; ++a) {
        for (unsigned set = 0; set < 4; ++set) {
            unsigned carry = set & 1, half = set >> 1;
            unsigned low = a % 16, high = a / 16;
            unsigned adjust = 0;
            /* A half carry leaves at most 3 behind; above that, nothing is
             * adjusted. */
            if (!half || low <= 3) {
                if (half || low >= 10)
                    adjust += 0x06;
                if (carry || high >= 10 || (low >= 10 && high == 9))
                    adjust += 0x60;
            }
            MappyCpu cpu = distinct((uint8_t)((carry ? CY : 0) |
                                              (half ? HC : 0)));
            cpu.reg[MAPPY_REG_A] = (uint8_t)a;
            MappyCpu want = cpu;
            want.reg[MAPPY_REG_A] = (uint8_t)(a + adjust);
            want.psw = (uint8_t)(
                ((a + adjust) % 256 == 0 ? Z : 0) |
                (low + adjust % 16 >= 16 ? HC : 0) |
                (carry || a + adjust >= 256 ? CY : 0));
            want.pc += 1;
            run_one(&cpu, 0x61, 0, 0);
            assert(same_cpu(&cpu, &want));
        }
    }

    for (unsigned x = 0; x < 100; ++x) {
        for (unsigned y = 0; y < 100; ++y) {
            for (unsigned carry = 0; carry < 2; ++carry) {
                MappyCpu cpu = distinct(carry ? CY : 0);
                cpu.reg[MAPPY_REG_A] = bcd(x);
                cpu.reg[MAPPY_REG_B] = bcd(y);
                run_one(&cpu, 0x60, 0xd2, 0); /* ADC A,B */
                run_one(&cpu, 0x61, 0, 0);    /* DAA */
                assert(cpu.reg[MAPPY_REG_A] == bcd((x + y + carry) % 100));
                assert(((cpu.psw & CY) != 0) == (x + y + carry >= 100));
            }
        }
    }
}

/* 48 30 to 37: RAL RAR RCL RCR SHAL SHAR SHCL SHCR. Only CY changes. */
static void check_shifts(void)
{
    memset(&flat, 0, sizeof(flat));
    for (unsigned op = 0; op < 8; ++op) {
        unsigned r = op == 2 || op == 3 || op >= 6 ? MAPPY_REG_C : MAPPY_REG_A;
        for (unsigned value = 0; value < 256; ++value) {
            for (unsigned set = 0; set < 2; ++set) {
                unsigned carry_in = op < 4 ? set : 0;
                unsigned result = op % 2 == 0 ?
                    value * 2 % 256 + carry_in : value / 2 + carry_in * 128;
                unsigned carry_out = op % 2 == 0 ? value / 128 : value % 2;
                MappyCpu cpu = distinct(set ? Z | HC | CY : 0);
                cpu.reg[r] = (uint8_t)value;
                MappyCpu want = cpu;
                want.reg[r] = (uint8_t)result;
                want.psw = (uint8_t)((set ? Z | HC : 0) | (carry_out ? CY : 0));
                want.pc += 2;
                run_one(&cpu, 0x48, (uint8_t)(0x30 + op), 0);
                assert(same_cpu(&cpu, &want));
            }
        }
    }
}

/* The high register of BC, DE and HL, numbered 1 to 3 as rp orders them. */
static const unsigned pair_high[] = {0, MAPPY_REG_B, MAPPY_REG_D, MAPPY_REG_H};

static uint16_t pair_value(const MappyCpu *cpu, unsigned high)
{
    return (uint16_t)((uint32_t)cpu->reg[high] << 8 | cpu->reg[high + 1]);
}

static void set_pair_value(MappyCpu *cpu, unsigned high, uint16_t value)
{
    cpu->reg[high] = (uint8_t)(value >> 8);
    cpu->reg[high + 1] = (uint8_t)value;
}

/* Every register, pair and addressing mode of the data movement forms. */
static void check_moves(void)
{
    MappyCpu cpu, want;
    memset(&flat, 0, sizeof(flat));

    for (unsigned r = MAPPY_REG_B; r <= MAPPY_REG_L; ++r) {
        cpu = distinct(0); /* MOV A,r1 */
        want = cpu;
        want.reg[MAPPY_REG_A] = want.reg[r];
        want.pc += 1;
        run_one(&cpu, (uint8_t)(0x08 + r), 0, 0);
        assert(same_cpu(&cpu, &want));

        cpu = distinct(0); /* MOV r1,A */
        want = cpu;
        want.reg[r] = want.reg[MAPPY_REG_A];
        want.pc += 1;
        run_one(&cpu, (uint8_t)(0x18 + r), 0, 0);
        assert(same_cpu(&cpu, &want));
    }

    for (unsigned r = 0; r < MAPPY_REG_COUNT; ++r) {
        cpu = distinct(0); /* MVI r,byte */
        want = cpu;
        want.reg[r] = 0xe7;
        want.psw = r == MAPPY_REG_A ? L1 : r == MAPPY_REG_L ? L0 : 0;
        want.pc += 2;
        run_one(&cpu, (uint8_t)(0x68 + r), 0xe7, 0);
        assert(same_cpu(&cpu, &want));

        cpu = distinct(0); /* MOV r,word */
        want = cpu;
        want.reg[r] = 0xd5;
        want.pc += 4;
        flat.memory[0x2080] = 0xd5;
        flat.memory[0x0102] = 0x80;
        flat.memory[0x0103] = 0x20;
        run_one(&cpu, 0x70, (uint8_t)(0x68 + r), 0x80);
        assert(same_cpu(&cpu, &want));

        cpu = distinct(0); /* MOV word,r */
        want = cpu;
        want.pc += 4;
        flat.memory[0x2080] = 0;
        run_one(&cpu, 0x70, (uint8_t)(0x78 + r), 0x80);
        assert(same_cpu(&cpu, &want));
        assert(flat.memory[0x2080] == want.reg[r]);
    }

    for (unsigned rp = 0; rp < 4; ++rp) {
        cpu = distinct(0); /* LXI rp,word */
        want = cpu;
        if (rp == 0)
            want.sp = 0xbeef;
        else
            set_pair_value(&want, pair_high[rp], 0xbeef);
        want.psw = rp == 3 ? L0 : 0;
        want.pc += 3;
        run_one(&cpu, (uint8_t)(rp << 4 | 4), 0xef, 0xbe);
        assert(same_cpu(&cpu, &want));

        for (unsigned down = 0; down < 2; ++down) { /* INX and DCX */
            static const uint16_t values[] = {0x0000, 0x00ff, 0x0100, 0xffff};
            for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
                uint16_t next = (uint16_t)(values[i] + (down ? 0xffff : 1));
                cpu = distinct(Z | HC | CY);
                if (rp == 0)
                    cpu.sp = values[i];
                else
                    set_pair_value(&cpu, pair_high[rp], values[i]);
                want = cpu;
                if (rp == 0)
                    want.sp = next;
                else
                    set_pair_value(&want, pair_high[rp], next);
                want.pc += 1;
                run_one(&cpu, (uint8_t)(rp << 4 | (down ? 3 : 2)), 0, 0);
                assert(same_cpu(&cpu, &want));
            }
        }

        /* SSPD SBCD SDED SHLD, then the matching load. */
        cpu = distinct(0);
        uint16_t value = rp == 0 ? cpu.sp : pair_value(&cpu, pair_high[rp]);
        want = cpu;
        want.pc += 4;
        flat.memory[0x0102] = 0x80;
        flat.memory[0x0103] = 0x20;
        run_one(&cpu, 0x70, (uint8_t)(rp << 4 | 0x0e), 0x80);
        assert(same_cpu(&cpu, &want));
        assert(flat.memory[0x2080] == (uint8_t)value);
        assert(flat.memory[0x2081] == (uint8_t)(value >> 8));

        cpu = distinct(0);
        want = cpu;
        if (rp == 0)
            want.sp = 0x6a5b;
        else
            set_pair_value(&want, pair_high[rp], 0x6a5b);
        want.pc += 4;
        flat.memory[0x2080] = 0x5b;
        flat.memory[0x2081] = 0x6a;
        flat.memory[0x0102] = 0x80;
        flat.memory[0x0103] = 0x20;
        run_one(&cpu, 0x70, (uint8_t)(rp << 4 | 0x0f), 0x80);
        assert(same_cpu(&cpu, &want));
    }

    /* PUSH then POP of VA BC DE HL */
    for (unsigned q = 0; q < 4; ++q) {
        cpu = distinct(0);
        cpu.sp = 0x4000;
        uint16_t value = pair_value(&cpu, 2 * q);
        want = cpu;
        want.sp = 0x3ffe;
        want.pc += 2;
        run_one(&cpu, 0x48, (uint8_t)(q << 4 | 0x0e), 0);
        assert(same_cpu(&cpu, &want));
        assert(flat.memory[0x3fff] == (uint8_t)(value >> 8));
        assert(flat.memory[0x3ffe] == (uint8_t)value);

        set_pair_value(&cpu, 2 * q, 0);
        want = cpu;
        set_pair_value(&want, 2 * q, value);
        want.sp = 0x4000;
        want.pc += 2;
        run_one(&cpu, 0x48, (uint8_t)(q << 4 | 0x0f), 0);
        assert(same_cpu(&cpu, &want));
    }

    /* LDAX and STAX: (BC) (DE) (HL) (DE)+ (HL)+ (DE)- (HL)- */
    static const struct {
        unsigned high;
        int step;
    } modes[7] = {
        {MAPPY_REG_B, 0}, {MAPPY_REG_D, 0}, {MAPPY_REG_H, 0},
        {MAPPY_REG_D, 1}, {MAPPY_REG_H, 1}, {MAPPY_REG_D, -1},
        {MAPPY_REG_H, -1}
    };
    for (unsigned mode = 1; mode <= 7; ++mode) {
        unsigned high = modes[mode - 1].high;
        uint16_t after = (uint16_t)(0x2080 + modes[mode - 1].step);

        cpu = distinct(0);
        set_pair_value(&cpu, high, 0x2080);
        want = cpu;
        set_pair_value(&want, high, after);
        want.reg[MAPPY_REG_A] = 0x3d;
        want.pc += 1;
        flat.memory[0x2080] = 0x3d;
        run_one(&cpu, (uint8_t)(0x28 + mode), 0, 0);
        assert(same_cpu(&cpu, &want));

        cpu = distinct(0);
        set_pair_value(&cpu, high, 0x2080);
        want = cpu;
        set_pair_value(&want, high, after);
        want.pc += 1;
        flat.memory[0x2080] = 0;
        run_one(&cpu, (uint8_t)(0x38 + mode), 0, 0);
        assert(same_cpu(&cpu, &want));
        assert(flat.memory[0x2080] == want.reg[MAPPY_REG_A]);

        if (mode <= 3) { /* MVIX has BC, DE and HL */
            cpu = distinct(0);
            set_pair_value(&cpu, high, 0x2080);
            want = cpu;
            want.pc += 2;
            run_one(&cpu, (uint8_t)(0x48 + mode), (uint8_t)(0xa0 + mode), 0);
            assert(same_cpu(&cpu, &want));
            assert(flat.memory[0x2080] == 0xa0 + mode);
        }
    }
}

/* Jumps, the fixed and table calls, bit tests and flag skips. */
static void check_flow(void)
{
    MappyCpu cpu, want;
    memset(&flat, 0, sizeof(flat));

    for (unsigned low = 0; low < 64; ++low) { /* JR */
        cpu = distinct(0);
        want = cpu;
        want.pc = (uint16_t)(0x0101 + (low < 32 ? (int)low : (int)low - 64));
        run_one(&cpu, (uint8_t)(0xc0 + low), 0, 0);
        assert(same_cpu(&cpu, &want));

        cpu = distinct(0); /* CALT: the word at 0080h + 2n */
        cpu.sp = 0x4000;
        uint16_t target = (uint16_t)(0x5000 + low);
        flat.memory[0x0080 + 2 * low] = (uint8_t)target;
        flat.memory[0x0081 + 2 * low] = (uint8_t)(target >> 8);
        want = cpu;
        want.pc = target;
        want.sp = 0x3ffe;
        run_one(&cpu, (uint8_t)(0x80 + low), 0, 0);
        assert(same_cpu(&cpu, &want));
        assert(flat.memory[0x3fff] == 0x01 && flat.memory[0x3ffe] == 0x01);
    }

    for (unsigned byte = 0; byte < 256; ++byte) {
        for (unsigned back = 0; back < 2; ++back) { /* JRE */
            cpu = distinct(0);
            want = cpu;
            want.pc = (uint16_t)(0x0102 + (int)byte - (back ? 256 : 0));
            run_one(&cpu, (uint8_t)(0x4e + back), (uint8_t)byte, 0);
            assert(same_cpu(&cpu, &want));
        }
    }

    for (unsigned high = 0; high < 8; ++high) { /* CALF */
        cpu = distinct(0);
        cpu.sp = 0x4000;
        want = cpu;
        want.pc = (uint16_t)(0x0800 + 256 * high + 0x5c);
        want.sp = 0x3ffe;
        run_one(&cpu, (uint8_t)(0x78 + high), 0x5c, 0);
        assert(same_cpu(&cpu, &want));
    }

    for (unsigned bit = 0; bit < 8; ++bit) { /* BIT n,wa */
        for (unsigned set = 0; set < 2; ++set) {
            cpu = distinct(Z | HC | CY);
            flat.memory[0x2040] =
                (uint8_t)(set ? 1u << bit : 0xffu & ~(1u << bit));
            want = cpu;
            want.psw = (uint8_t)(Z | HC | CY | (set ? SK : 0));
            want.pc += 2;
            run_one(&cpu, (uint8_t)(0x58 + bit), 0x40, 0);
            assert(same_cpu(&cpu, &want));
        }
    }

    for (unsigned flags = 0; flags < 4; ++flags) { /* SKC SKZ SKNC SKNZ */
        const uint8_t psw = (uint8_t)((flags & 1 ? CY : 0) |
                                      (flags & 2 ? Z : 0));
        static const struct {
            uint8_t second, flag, wanted;
        } tests[] = {
            {0x0a, CY, CY}, {0x0c, Z, Z}, {0x1a, CY, 0}, {0x1c, Z, 0}
        };
        for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) {
            cpu = distinct(psw);
            want = cpu;
            if ((psw & tests[i].flag) == tests[i].wanted)
                want.psw |= SK;
            want.pc += 2;
            run_one(&cpu, 0x48, tests[i].second, 0);
            assert(same_cpu(&cpu, &want));
        }
    }
}

/* Run the next instruction where the CPU stands and return its states. */
static unsigned step_states(MappyCpu *cpu)
{
    MappyCpuStep step;
    assert(mappy_cpu_decode(cpu, &bus, &step) == MAPPY_CPU_OK);
    assert(mappy_cpu_execute(cpu, &bus, &step) == MAPPY_CPU_OK);
    return step.states;
}

static void poke(uint16_t at, const uint8_t *code, size_t size)
{
    memcpy(flat.memory + at, code, size);
}

/* Only the first of a string of MVI A, or of MVI L and LXI H, loads. */
static void check_strings(void)
{
    static const uint8_t code[] = {
        0x69, 0x01,       /* MVI A,01h loads */
        0x69, 0x02,       /* ignored */
        0x6f, 0x03,       /* MVI L,03h loads and ends the A string */
        0x34, 0x05, 0x04, /* LXI H is ignored */
        0x6f, 0x06,       /* ignored */
        0x69, 0x07,       /* loads */
        0x34, 0x09, 0x08, /* loads H and L */
        0x6f, 0x0a,       /* ignored */
        0x00,             /* NOP ends both */
        0x6f, 0x0b,       /* loads */
        0x6e, 0x0c,       /* MVI H ends the L string */
        0x6f, 0x0d        /* loads */
    };
    static const struct {
        uint8_t a, h, l, states, psw;
    } after[] = {
        {0x01, 0x00, 0x00, 7, L1}, {0x01, 0x00, 0x00, 7, L1},
        {0x01, 0x00, 0x03, 7, L0}, {0x01, 0x00, 0x03, 10, L0},
        {0x01, 0x00, 0x03, 7, L0}, {0x07, 0x00, 0x03, 7, L1},
        {0x07, 0x08, 0x09, 10, L0}, {0x07, 0x08, 0x09, 7, L0},
        {0x07, 0x08, 0x09, 4, 0}, {0x07, 0x08, 0x0b, 7, L0},
        {0x07, 0x0c, 0x0b, 7, 0}, {0x07, 0x0c, 0x0d, 7, L0}
    };
    memset(&flat, 0, sizeof(flat));
    poke(0x0100, code, sizeof(code));
    MappyCpu cpu = {.pc = 0x0100};
    for (size_t i = 0; i < sizeof(after) / sizeof(after[0]); ++i) {
        assert(step_states(&cpu) == after[i].states);
        assert(cpu.reg[MAPPY_REG_A] == after[i].a);
        assert(cpu.reg[MAPPY_REG_H] == after[i].h);
        assert(cpu.reg[MAPPY_REG_L] == after[i].l);
        assert(cpu.psw == after[i].psw);
    }
    assert(cpu.pc == 0x0100 + sizeof(code));
    ++vectors;

    /* A skipped instruction of a group leaves its string as it was, without
     * starting one. Any other skipped instruction ends both. */
    static const struct {
        uint8_t code[3];
        uint8_t before, after;
    } skipped[] = {
        {{0x69, 0x01}, 0, 0},        {{0x69, 0x01}, L1 | L0, L1},
        {{0x6f, 0x01}, L1 | L0, L0}, {{0x34, 0x01, 0x02}, L1 | L0, L0},
        {{0x00}, L1 | L0, 0},        {{0x68, 0x01}, L1 | L0, 0}
    };
    for (size_t i = 0; i < sizeof(skipped) / sizeof(skipped[0]); ++i) {
        memset(&flat, 0, sizeof(flat));
        poke(0x0100, skipped[i].code, sizeof(skipped[i].code));
        cpu = (MappyCpu){.pc = 0x0100, .psw = (uint8_t)(SK | skipped[i].before)};
        (void)step_states(&cpu);
        assert(cpu.psw == skipped[i].after);
        assert(cpu.reg[MAPPY_REG_A] == 0 && cpu.reg[MAPPY_REG_L] == 0);
        ++vectors;
    }
}

/* BLOCK with C = 2 takes three steps of 13 states at one address. */
static void check_block(void)
{
    for (unsigned carry = 0; carry < 2; ++carry) {
        memset(&flat, 0, sizeof(flat));
        static const uint8_t code[] = {0x31}, source[] = {0xa1, 0xa2, 0xa3};
        poke(0x0100, code, sizeof(code));
        poke(0x3000, source, sizeof(source));
        MappyCpu cpu = {
            .reg = {[MAPPY_REG_C] = 2, [MAPPY_REG_D] = 0x20,
                    [MAPPY_REG_H] = 0x30},
            .pc = 0x0100, .psw = (uint8_t)(carry ? CY : 0)
        };
        for (unsigned moved = 1; moved <= 3; ++moved) {
            assert(step_states(&cpu) == 13);
            assert(cpu.pc == (moved < 3 ? 0x0100 : 0x0101));
            assert(cpu.reg[MAPPY_REG_C] == (uint8_t)(2 - moved));
            assert(pair_value(&cpu, MAPPY_REG_D) == 0x2000 + moved);
            assert(pair_value(&cpu, MAPPY_REG_H) == 0x3000 + moved);
            assert(flat.memory[0x2000 + moved - 1] == source[moved - 1]);
            assert(flat.memory[0x2000 + moved] == 0);
            assert(cpu.psw == (carry ? CY : 0));
        }
        ++vectors;
    }
}

/* RETS costs 11 states and then the skip of what it returns to. */
static void check_rets_cost(void)
{
    static const struct {
        uint8_t code[3];
        uint8_t length, total;
    } cases[] = {
        {{0x0a}, 1, 15},             /* MOV A,B: 11 + 4 */
        {{0x24, 0x34, 0x12}, 3, 21}, /* LXI D: 11 + 10 */
        {{0x48, 0x2b}, 2, 19}        /* STC: 11 + 8 */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        memset(&flat, 0, sizeof(flat));
        static const uint8_t rets[] = {0x18}, to[] = {0x00, 0x02};
        poke(0x0100, rets, sizeof(rets));
        poke(0x2000, to, sizeof(to));
        poke(0x0200, cases[i].code, sizeof(cases[i].code));
        MappyCpu cpu = {.pc = 0x0100, .sp = 0x2000};
        unsigned states = step_states(&cpu);
        assert(states == 11);
        states += step_states(&cpu);
        assert(states == cases[i].total);
        const MappyCpu want = {
            .pc = (uint16_t)(0x0200 + cases[i].length), .sp = 0x2002
        };
        assert(same_cpu(&cpu, &want));
        ++vectors;
    }
}

/* A two-byte store whose second byte is refused writes neither. */
static void check_partial_write(void)
{
    static const struct {
        uint8_t code[4];
        uint16_t refused;
    } cases[] = {
        {{0x70, 0x3e, 0x00, 0x20}, 0x2001}, /* SHLD 2000h */
        {{0x48, 0x1e}, 0x1ffe},             /* PUSH B */
        {{0x44, 0x00, 0x90}, 0x1ffe}        /* CALL */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const MappyCpu before = {
            .reg = {[MAPPY_REG_B] = 0x11, [MAPPY_REG_C] = 0x22,
                    [MAPPY_REG_H] = 0x33, [MAPPY_REG_L] = 0x44},
            .pc = 0x0100, .sp = 0x2000
        };
        MappyCpu cpu = before;
        MappyCpuStep step;
        assert(place(&cpu, cases[i].code, &step) == MAPPY_CPU_OK);
        flat.readonly = 1;
        flat.hole = cases[i].refused;
        memcpy(expected_memory, flat.memory, sizeof(expected_memory));
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_WRITE);
        assert(step.address == cases[i].refused && same_cpu(&cpu, &before));
        assert(memcmp(flat.memory, expected_memory,
                      sizeof(expected_memory)) == 0);
        ++vectors;
    }
}

/* A refused write leaves the state, PC included, and memory as they were. */
static void check_refused_write(void)
{
    static const uint8_t stores[][4] = {
        {0x3a}, {0x4a, 0x6b}, {0x20, 0x00}, {0x05, 0x00, 0x0f}
    };
    static const MappyCpuStatus refusals[] = {MAPPY_CPU_WRITE,
                                              MAPPY_CPU_SOUND};
    for (size_t i = 0; i < sizeof(stores) / sizeof(stores[0]); ++i) {
        const MappyCpu before = {
            .reg = {[MAPPY_REG_V] = 0x36, [MAPPY_REG_A] = 0x7e,
                    [MAPPY_REG_D] = 0x36},
            .pc = 0x0100, .psw = MAPPY_PSW_L1
        };
        MappyCpu cpu = before;
        MappyCpuStep step;
        assert(place(&cpu, stores[i], &step) == MAPPY_CPU_OK);
        flat.refuse = 1;
        flat.refusal = refusals[i % 2];
        memcpy(expected_memory, flat.memory, sizeof(expected_memory));
        assert(mappy_cpu_execute(&cpu, &bus, &step) == refusals[i % 2]);
        assert(step.address == 0x3600);
        assert(same_cpu(&cpu, &before));
        assert(memcmp(flat.memory, expected_memory,
                      sizeof(expected_memory)) == 0);
        ++vectors;
    }
}

/* A refused push or pop leaves SP, PC and memory as they were. */
static void check_refused_stack(void)
{
    const MappyCpu before = {.pc = 0x0100, .sp = 0x2000};
    static const uint8_t call[4] = {0x44, 0xcd, 0xab};
    static const uint8_t ret[4] = {0x08};
    MappyCpu cpu = before;
    MappyCpuStep step;

    assert(place(&cpu, call, &step) == MAPPY_CPU_OK);
    flat.refuse = 1;
    flat.refusal = MAPPY_CPU_WRITE;
    memcpy(expected_memory, flat.memory, sizeof(expected_memory));
    assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_WRITE);
    assert(step.address == 0x1fff && same_cpu(&cpu, &before));
    assert(memcmp(flat.memory, expected_memory, sizeof(expected_memory)) == 0);
    ++vectors;

    assert(place(&cpu, ret, &step) == MAPPY_CPU_OK);
    flat.unreadable = 1;
    flat.hole = 0x2001; /* the second byte of the return address */
    assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_READ);
    assert(step.address == 0x2001 && same_cpu(&cpu, &before));
    ++vectors;
}

/* Decode the next step, check its kind and cost, run it. */
static void step_of(MappyCpu *cpu, MappyCpuStepKind kind, unsigned states)
{
    MappyCpuStep step;
    assert(mappy_cpu_decode(cpu, &bus, &step) == MAPPY_CPU_OK);
    assert(step.kind == kind && step.states == states);
    assert(mappy_cpu_execute(cpu, &bus, &step) == MAPPY_CPU_OK);
}

/* The main program starts the timer so that it borrows during SKC, which leaves
 * a skip pending; the handler at 0008h counts itself in B and returns. */
static void check_timer_interrupt(void)
{
    static const uint8_t main_code[] = {
        0x69, 0x1f, 0x4d, 0xc6, /* MVI A,1Fh; MOV TM0,A: 32 counts */
        0x69, 0xfd, 0x4d, 0xc3, /* MVI A,FDh; MOV MK,A: INTT only */
        0x48, 0x20,             /* EI */
        0x48, 0x2b,             /* STC */
        0x19                    /* STM */
    };
    static const uint8_t handler[] = {
        0x42,                   /* INR B */
        0x48, 0x20,             /* EI */
        0x62                    /* RETI */
    };
    /* 62 NOPs, cleared memory, are 248 states; SKC makes 256. */
    enum { SKC_AT = 0x010d + 62, AFTER = SKC_AT + 2 };
    memset(&flat, 0, sizeof(flat));
    poke(0x0008, handler, sizeof(handler));
    poke(0x0100, main_code, sizeof(main_code));
    static const uint8_t tail[] = {0x48, 0x0a, 0x41}; /* SKC; INR A */
    poke(SKC_AT, tail, sizeof(tail));

    MappyCpu cpu;
    mappy_cpu_reset(&cpu);
    cpu.pc = 0x0100;
    cpu.sp = 0x4000;
    while (cpu.pc != SKC_AT)
        (void)step_states(&cpu);
    assert(cpu.requests == 0 && cpu.iff == 1 && !cpu.ei_delay);
    step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 8); /* SKC */
    assert(cpu.requests == MAPPY_IRQ_INTT && cpu.psw == (SK | CY));
    assert(cpu.timer == 0x1f && !cpu.timer_ff);

    step_of(&cpu, MAPPY_CPU_STEP_INTERRUPT, MAPPY_IRQ_STATES);
    assert(cpu.pc == 0x0008 && cpu.sp == 0x3ffd);
    assert(cpu.psw == CY && !cpu.iff && cpu.requests == 0);
    assert(flat.memory[0x3fff] == (SK | CY));
    assert(flat.memory[0x3ffe] == (AFTER >> 8));
    assert(flat.memory[0x3ffd] == (AFTER & 0xff));

    /* The handler runs unskipped. */
    step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 4);
    assert(cpu.reg[MAPPY_REG_B] == 1);
    step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 8);  /* EI */
    step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 15); /* RETI */
    assert(cpu.pc == AFTER && cpu.sp == 0x4000 && cpu.psw == (SK | CY));
    assert(cpu.iff && !cpu.ei_delay);
    step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 4); /* INR A, skipped */
    assert(cpu.reg[MAPPY_REG_A] == 0xfd && cpu.psw == CY);
    ++vectors;
}

/* Entry waits for no instruction while EI's delay holds, and a refused push
 * changes nothing. */
static void check_interrupt_entry(void)
{
    const MappyCpu before = {
        .pc = 0x0100, .sp = 0x2000, .iff = 1, .requests = MAPPY_IRQ_INTT,
        .psw = SK | L1 | L0 | Z
    };
    MappyCpu cpu = before;
    MappyCpuStep step;
    memset(&flat, 0, sizeof(flat));

    cpu.ei_delay = 1;
    step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 4); /* a skipped NOP */
    assert(!cpu.ei_delay && cpu.pc == 0x0101 && cpu.requests != 0);

    for (unsigned refused = 0x1ffd; refused <= 0x1fff; ++refused) {
        cpu = before;
        memset(&flat, 0, sizeof(flat));
        flat.readonly = 1;
        flat.hole = (uint16_t)refused;
        assert(mappy_cpu_decode(&cpu, &bus, &step) == MAPPY_CPU_OK);
        assert(step.kind == MAPPY_CPU_STEP_INTERRUPT);
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_WRITE);
        assert(step.address == refused && same_cpu(&cpu, &before));
        assert(flat.memory[0x1fff] == 0 && flat.memory[0x1ffd] == 0);
        ++vectors;
    }

    cpu = before;
    memset(&flat, 0, sizeof(flat));
    step_of(&cpu, MAPPY_CPU_STEP_INTERRUPT, 19);
    assert(cpu.psw == Z && cpu.pc == 0x0008 && !cpu.iff);
    assert(flat.memory[0x1fff] == (SK | L1 | L0 | Z));
    ++vectors;
}

/* Sources in the datasheet's order, with their vectors. */
static const struct {
    uint8_t flag;
    uint16_t vector;
} sources[] = {
    {MAPPY_IRQ_INT0, 0x0004}, {MAPPY_IRQ_INTT, 0x0008},
    {MAPPY_IRQ_INT1, 0x0010}, {MAPPY_IRQ_INT2, 0x0020},
    {MAPPY_IRQ_INTS, 0x0040}
};
enum { SOURCE_COUNT = sizeof(sources) / sizeof(sources[0]) };

/* Of every pair of pending sources the higher is taken first. INT0 is a level,
 * so its flag stays. */
static void check_priority(void)
{
    memset(&flat, 0, sizeof(flat));
    for (size_t high = 0; high < SOURCE_COUNT; ++high) {
        for (size_t low = high + 1; low < SOURCE_COUNT; ++low) {
            const uint8_t both =
                (uint8_t)(sources[high].flag | sources[low].flag);
            MappyCpu cpu = {.pc = 0x0100, .sp = 0x2000, .iff = 1,
                            .requests = both};
            step_of(&cpu, MAPPY_CPU_STEP_INTERRUPT, 19);
            assert(cpu.pc == sources[high].vector);
            assert(cpu.requests == (high == 0 ? both : sources[low].flag));
            if (high != 0) {
                cpu.iff = 1;
                step_of(&cpu, MAPPY_CPU_STEP_INTERRUPT, 19);
                assert(cpu.pc == sources[low].vector && cpu.requests == 0);
            }
            ++vectors;
        }
    }
}

/* A mask bit holds back its own source only, and the flag still latches. */
static void check_masks(void)
{
    memset(&flat, 0, sizeof(flat));
    for (size_t i = 0; i < SOURCE_COUNT; ++i) {
        const uint8_t flag = sources[i].flag;
        MappyCpu cpu = {.pc = 0x0100, .sp = 0x2000, .iff = 1, .mk = flag,
                        .requests = flag};
        step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 4);
        assert(cpu.requests == flag && cpu.pc == 0x0101);

        cpu.requests = 0x1f;
        step_of(&cpu, MAPPY_CPU_STEP_INTERRUPT, 19);
        assert(cpu.pc == sources[i == 0 ? 1 : 0].vector);
        assert((cpu.requests & flag) != 0);

        cpu = (MappyCpu){.pc = 0x0100, .sp = 0x2000, .iff = 1,
                         .mk = (uint8_t)~flag, .requests = 0x1f};
        step_of(&cpu, MAPPY_CPU_STEP_INTERRUPT, 19);
        assert(cpu.pc == sources[i].vector);

        /* Disabled interrupts leave the request waiting. */
        cpu = (MappyCpu){.pc = 0x0100, .requests = flag};
        step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 4);
        assert(cpu.requests == flag);
        ++vectors;
    }
}

static void check_lines(void)
{
    MappyCpu cpu = {.mk = 0xff};

    /* INT0 is a level: F0 follows the pin, through entry and SKIT F0. */
    mappy_cpu_set_line(&cpu, MAPPY_LINE_INT0, 1);
    assert(cpu.requests == MAPPY_IRQ_INT0);
    memset(&flat, 0, sizeof(flat));
    cpu.pc = 0x0100;
    cpu.sp = 0x2000;
    cpu.mk = 0;
    cpu.iff = 1;
    step_of(&cpu, MAPPY_CPU_STEP_INTERRUPT, 19);
    assert(cpu.requests == MAPPY_IRQ_INT0);
    run_one(&cpu, 0x48, 0x00, 0); /* SKIT F0 */
    assert((cpu.psw & SK) != 0 && cpu.requests == MAPPY_IRQ_INT0);
    mappy_cpu_set_line(&cpu, MAPPY_LINE_INT0, 0);
    assert(cpu.requests == 0);

    /* INT1 and INTS latch a rising edge. */
    static const struct {
        MappyCpuLine line;
        uint8_t flag;
    } rising[] = {
        {MAPPY_LINE_INT1, MAPPY_IRQ_INT1}, {MAPPY_LINE_INTS, MAPPY_IRQ_INTS}
    };
    for (size_t i = 0; i < sizeof(rising) / sizeof(rising[0]); ++i) {
        cpu = (MappyCpu){.mk = 0xff};
        mappy_cpu_set_line(&cpu, rising[i].line, 1);
        assert(cpu.requests == rising[i].flag);
        cpu.requests = 0;
        mappy_cpu_set_line(&cpu, rising[i].line, 1);
        mappy_cpu_set_line(&cpu, rising[i].line, 0);
        assert(cpu.requests == 0);
        mappy_cpu_set_line(&cpu, rising[i].line, 5); /* any nonzero is high */
        assert(cpu.requests == rising[i].flag);
    }

    /* INT2 latches the edge that MK bit 20h selects. */
    for (unsigned rising_edge = 0; rising_edge < 2; ++rising_edge) {
        cpu = (MappyCpu){.mk = (uint8_t)(rising_edge ? 0x20 : 0)};
        mappy_cpu_set_line(&cpu, MAPPY_LINE_INT2, 1);
        assert(cpu.requests == (rising_edge ? MAPPY_IRQ_INT2 : 0));
        cpu.requests = 0;
        mappy_cpu_set_line(&cpu, MAPPY_LINE_INT2, 0);
        assert(cpu.requests == (rising_edge ? 0 : MAPPY_IRQ_INT2));
    }
    ++vectors;
}

/* SKIT skips on a set flag, SKNIT on a clear one; both leave it clear, except
 * F0. No other flag changes. */
static void check_flag_tests(void)
{
    memset(&flat, 0, sizeof(flat));
    for (unsigned i = 0; i < SOURCE_COUNT; ++i) {
        for (unsigned set = 0; set < 2; ++set) {
            for (unsigned negated = 0; negated < 2; ++negated) {
                MappyCpu cpu = distinct(Z | HC | CY);
                cpu.requests =
                    (uint8_t)(set ? 0x1f : 0x1f & ~sources[i].flag);
                MappyCpu want = cpu;
                if (set != negated)
                    want.psw |= SK;
                if (i != 0)
                    want.requests &= (uint8_t)~sources[i].flag;
                want.pc += 2;
                run_one(&cpu, 0x48, (uint8_t)(negated << 4 | i), 0);
                assert(same_cpu(&cpu, &want));
            }
        }
    }
}

/* SOFTI over a pending skip: the handler returns and the skip then applies. */
static void check_softi_return(void)
{
    static const uint8_t handler[] = {0x42, 0x62}; /* INR B; RETI */
    static const uint8_t code[] = {0x72, 0x41};    /* SOFTI; INR A */
    memset(&flat, 0, sizeof(flat));
    poke(0x0060, handler, sizeof(handler));
    poke(0x0100, code, sizeof(code));
    MappyCpu cpu = {.pc = 0x0100, .sp = 0x2000, .psw = SK};
    assert(step_states(&cpu) == 19);
    assert(step_states(&cpu) == 4 && cpu.reg[MAPPY_REG_B] == 1);
    assert(step_states(&cpu) == 15 && cpu.psw == SK && cpu.pc == 0x0101);
    assert(step_states(&cpu) == 4 && cpu.reg[MAPPY_REG_A] == 0);
    ++vectors;
}

/* A halted CPU idles with the timer running until an unmasked request. */
static void check_halt(void)
{
    for (unsigned enabled = 0; enabled < 2; ++enabled) {
        memset(&flat, 0, sizeof(flat));
        flat.memory[0x0101] = 0x41; /* INR A, after the HLT */
        MappyCpu cpu = {.pc = 0x0101, .sp = 0x2000, .halted = 1,
                        .iff = (uint8_t)enabled, .mk = 0xfd,
                        .requests = MAPPY_IRQ_INT1, /* masked */
                        .timer = 2, .timer_running = 1};
        /* Three counts of 8 states until the borrow. */
        for (unsigned n = 0; n < 6; ++n) {
            assert(cpu.requests == MAPPY_IRQ_INT1);
            step_of(&cpu, MAPPY_CPU_STEP_IDLE, MAPPY_HALT_IDLE_STATES);
            assert(cpu.halted && cpu.pc == 0x0101);
        }
        assert(cpu.requests == (MAPPY_IRQ_INT1 | MAPPY_IRQ_INTT));
        if (enabled) {
            step_of(&cpu, MAPPY_CPU_STEP_INTERRUPT, 19);
            assert(cpu.pc == 0x0008 && flat.memory[0x1ffd] == 0x01);
        } else {
            step_of(&cpu, MAPPY_CPU_STEP_INSTRUCTION, 4);
            assert(cpu.pc == 0x0102 && cpu.reg[MAPPY_REG_A] == 1);
            assert(cpu.requests == (MAPPY_IRQ_INT1 | MAPPY_IRQ_INTT));
        }
        assert(!cpu.halted);
        ++vectors;
    }

    /* With nothing to wake it, a halted CPU stays as it is. */
    MappyCpu cpu = {.pc = 0x0101, .halted = 1, .iff = 1, .mk = 0xff,
                    .requests = 0x1f};
    const MappyCpu before = cpu;
    for (unsigned n = 0; n < 1000; ++n)
        step_of(&cpu, MAPPY_CPU_STEP_IDLE, 4);
    assert(same_cpu(&cpu, &before));
}

/* STM to a borrow is (N + 1) counts of 8 states, and so is each borrow after. */
static void check_timer_periods(void)
{
    static const unsigned periods[] = {0, 1, 0x0fff};
    for (size_t i = 0; i < sizeof(periods) / sizeof(periods[0]); ++i) {
        const unsigned n = periods[i];
        memset(&flat, 0, sizeof(flat));
        flat.memory[0x0100] = 0x19; /* STM, then NOPs of 4 states */
        MappyCpu cpu = {.pc = 0x0100, .tm0 = (uint8_t)n,
                        .tm1 = (uint8_t)(n >> 8)};
        assert(step_states(&cpu) == 4);
        for (unsigned period = 0; period < 2; ++period) {
            unsigned states = 0;
            while (cpu.requests == 0)
                states += step_states(&cpu);
            assert(cpu.requests == MAPPY_IRQ_INTT && !cpu.timer_ff);
            assert(states == (n + 1) * 8);
            cpu.requests = 0;
        }
        ++vectors;
    }

    /* Stopped from reset until STM. */
    memset(&flat, 0, sizeof(flat));
    MappyCpu cpu;
    mappy_cpu_reset(&cpu);
    for (unsigned n = 0; n < 20000; ++n)
        (void)step_states(&cpu);
    assert(cpu.timer == 0x0fff && cpu.requests == 0 && !cpu.timer_running);
}

/* With MC bit 4 clear, port C bit 4 reads the timer F/F. */
static void check_timer_output(void)
{
    memset(&flat, 0, sizeof(flat));
    for (unsigned high = 0; high < 2; ++high) {
        for (unsigned input = 0; input < 2; ++input) {
            MappyCpu cpu = distinct(0);
            cpu.timer_ff = (uint8_t)high;
            cpu.mc = (uint8_t)(input ? 0x10 : 0);
            const uint8_t pins = (uint8_t)(input || !high ?
                                           PORT_C_PINS : PORT_C_PINS | 0x10);
            run_one(&cpu, 0x4c, 0xc2, 0); /* MOV A,PC */
            assert(cpu.reg[MAPPY_REG_A] == pins);
            run_one(&cpu, 0x64, 0x9a, 0x00); /* ORI PC,00h reads it too */
            assert(cpu.pc_latch == pins);
            ++vectors;
        }
    }
}

/* What a run took, so that a split proves something. */
typedef struct {
    unsigned states;
    unsigned taken[SOURCE_COUNT];
    unsigned softi, idle_enabled, idle_disabled, block_interrupted;
} Taken;

enum { SPLIT_MAIN = 0x0200, SPLIT_BLOCK = 0x0219 };

/* The machine's loop on the flat bus: whole steps within the budget. */
static void run_budget(MappyCpu *cpu, unsigned budget, Taken *taken)
{
    for (;;) {
        MappyCpuStep step;
        assert(mappy_cpu_decode(cpu, &bus, &step) == MAPPY_CPU_OK);
        if (step.states > budget)
            return;
        const MappyCpu before = *cpu;
        assert(mappy_cpu_execute(cpu, &bus, &step) == MAPPY_CPU_OK);
        budget -= step.states;
        taken->states += step.states;
        if (step.kind == MAPPY_CPU_STEP_INTERRUPT) {
            for (size_t i = 0; i < SOURCE_COUNT; ++i)
                taken->taken[i] += cpu->pc == sources[i].vector;
            taken->block_interrupted += before.pc == SPLIT_BLOCK;
        } else if (step.kind == MAPPY_CPU_STEP_IDLE) {
            taken->idle_enabled += before.iff;
            taken->idle_disabled += !before.iff;
        } else {
            taken->softi += step.opcode == 0x72;
        }
    }
}

/* Every source pending or coming, a long BLOCK, SOFTI, and a HLT released with
 * interrupts enabled and one with them disabled. Each handler counts itself in
 * the working page 30h and returns. */
static void split_program(MappyCpu *cpu)
{
    static const uint8_t code[] = {
        0x04, 0x00, 0x40,       /* LXI SP,4000h */
        0x68, 0x30,             /* MVI V,30h */
        0x69, 0x0f, 0x4d, 0xc6, /* MVI A,0Fh; MOV TM0,A: 128 states */
        0x69, 0x00, 0x4d, 0xc3, /* MVI A,00h; MOV MK,A: all unmasked */
        0x24, 0x00, 0x20,       /* LXI D,2000h */
        0x34, 0x00, 0x01,       /* LXI H,0100h */
        0x6b, 0x1f,             /* MVI C,1Fh: 32 bytes */
        0x19,                   /* STM */
        0x48, 0x20,             /* EI */
        0x00,                   /* NOP */
        0x31,                   /* BLOCK, at SPLIT_BLOCK */
        0x72,                   /* SOFTI */
        0x01,                   /* HLT, enabled */
        0x48, 0x24,             /* DI */
        0x48, 0x11, 0x00,       /* SKNIT FT; NOP: drop an old request */
        0x01,                   /* HLT, disabled */
        0x42,                   /* INR B */
        0xff                    /* JR itself */
    };
    static const uint8_t int0_vector[] = {0x54, 0x80, 0x00};
    static const uint8_t int0[] = {
        0x20, 0x04, 0x64, 0x9b, 0x01, /* INRW 04h; ORI MK,01h */
        0x48, 0x20, 0x62
    };
    memset(&flat, 0, sizeof(flat));
    poke(SPLIT_MAIN, code, sizeof(code));
    poke(0x0004, int0_vector, sizeof(int0_vector));
    poke(0x0080, int0, sizeof(int0));
    static const uint16_t counting[] = {0x0008, 0x0010, 0x0020, 0x0040, 0x0060};
    for (size_t i = 0; i < sizeof(counting) / sizeof(counting[0]); ++i) {
        const uint8_t handler[] = {
            0x20, (uint8_t)counting[i], 0x48, 0x20, 0x62
        };
        poke(counting[i], handler, sizeof(handler));
    }
    for (unsigned i = 0; i < 32; ++i)
        flat.memory[0x0100 + i] = (uint8_t)(0xc0 + i);

    mappy_cpu_reset(cpu);
    cpu->pc = SPLIT_MAIN;
    mappy_cpu_set_line(cpu, MAPPY_LINE_INT0, 1);
    mappy_cpu_set_line(cpu, MAPPY_LINE_INT1, 1);
    mappy_cpu_set_line(cpu, MAPPY_LINE_INT2, 1);
    mappy_cpu_set_line(cpu, MAPPY_LINE_INTS, 1);
}

static void check_split_interrupts(void)
{
    enum { BUDGET = 4000 };
    MappyCpu whole, split;
    Taken taken = {0};
    split_program(&whole);
    run_budget(&whole, BUDGET, &taken);
    memcpy(expected_memory, flat.memory, sizeof(expected_memory));

    for (size_t i = 0; i < SOURCE_COUNT; ++i)
        assert(taken.taken[i] > 0);
    assert(taken.softi == 1 && flat.memory[0x3060] == 1);
    assert(flat.memory[0x3004] == 1 && flat.memory[0x3008] > 1);
    assert(flat.memory[0x3010] == 1 && flat.memory[0x3020] == 1);
    assert(flat.memory[0x3040] == 1 && taken.block_interrupted > 0);
    assert(taken.idle_enabled > 0 && taken.idle_disabled > 0);
    assert(memcmp(flat.memory + 0x2000, flat.memory + 0x0100, 32) == 0);
    assert(whole.reg[MAPPY_REG_B] == 1 && !whole.halted && whole.sp == 0x4000);

    for (unsigned step = 32; step <= 96; ++step) {
        Taken parts = {0};
        unsigned previous;
        split_program(&split);
        do {
            previous = parts.states;
            unsigned left = BUDGET - parts.states;
            run_budget(&split, left < step ? left : step, &parts);
        } while (parts.states != previous);
        assert(parts.states == taken.states && same_cpu(&split, &whole));
        assert(memcmp(flat.memory, expected_memory,
                      sizeof(expected_memory)) == 0);
    }
    ++vectors;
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

/* Whether an executed instruction can continue somewhere other than after
 * itself. */
static int transfers(MappyCpuMnemonic mnemonic)
{
    switch (mnemonic) {
    case MAPPY_OP_CALL:
    case MAPPY_OP_CALB:
    case MAPPY_OP_CALF:
    case MAPPY_OP_CALT:
    case MAPPY_OP_RET:
    case MAPPY_OP_RETS:
    case MAPPY_OP_JB:
    case MAPPY_OP_JR:
    case MAPPY_OP_JRE:
    case MAPPY_OP_BLOCK:
    case MAPPY_OP_RETI:
    case MAPPY_OP_SOFTI:
        return 1;
    default:
        return 0;
    }
}

/* One encoding: legal exactly when a row covers it. Run, it moves PC by the
 * row's length. With a skip pending, only PC and the skip and string flags
 * change, except for SOFTI, which is never skipped. Nothing here counts as a
 * test of a row. */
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
    assert(transfers(mappy_cpu_rows[step.row].mnemonic) ||
           cpu.pc == AT + length);

    before.psw = MAPPY_PSW_Z | MAPPY_PSW_SK | MAPPY_PSW_HC | MAPPY_PSW_L1 |
                 MAPPY_PSW_L0 | MAPPY_PSW_CY;
    cpu = before;
    assert(place(&cpu, code, &step) == MAPPY_CPU_OK);
    if (page == 0 && opcode == 0x72) { /* SOFTI, the one exception */
        assert(step.states == 19);
        assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
        assert(cpu.pc == 0x0060 && cpu.sp == before.sp - 3);
        assert((cpu.psw & SK) == 0);
        return;
    }
    /* Skipped: 4 states per opcode byte and 3 per operand byte. */
    unsigned opcode_bytes = page != 0 ? 2 : 1;
    assert(step.states == 4 * opcode_bytes + 3 * (length - opcode_bytes));
    memcpy(expected_memory, flat.memory, sizeof(expected_memory));
    assert(mappy_cpu_execute(&cpu, &bus, &step) == MAPPY_CPU_OK);
    before.pc = (uint16_t)(AT + length);
    before.psw = MAPPY_PSW_Z | MAPPY_PSW_HC | MAPPY_PSW_CY;
    /* A skipped instruction of a string group leaves its string alone. */
    if (page == 0 && opcode == 0x69)
        before.psw |= MAPPY_PSW_L1;
    if (page == 0 && (opcode == 0x6f || opcode == 0x34))
        before.psw |= MAPPY_PSW_L0;
    assert(same_cpu(&cpu, &before));
    assert(memcmp(flat.memory, expected_memory, sizeof(expected_memory)) == 0);
}

/* The legal encodings of the pages that are complete, counted from the NEC
 * operand classes. */
static void check_page_counts(void)
{
    static const struct {
        uint8_t page;
        unsigned legal;
    } pages_done[] = {
        /* The first byte has 246 instructions, seven prefixes and the three
         * illegal bytes 06, 40 and 50. */
        {0x00, 246}, {0x48, 39}, {0x4c, 197}, {0x4d, 201}, {0x60, 224},
        {0x64, 180}, {0x70, 129}, {0x74, 15}
    };
    for (size_t i = 0; i < sizeof(pages_done) / sizeof(pages_done[0]); ++i) {
        unsigned legal = 0;
        for (unsigned opcode = 0; opcode < 256; ++opcode) {
            unsigned count = rows_covering(pages_done[i].page,
                                           (uint8_t)opcode);
            assert(count <= 1);
            legal += count;
        }
        assert(legal == pages_done[i].legal);
    }
    static const uint8_t illegal[] = {0x06, 0x40, 0x50};
    for (size_t i = 0; i < sizeof(illegal); ++i)
        assert(rows_covering(0, illegal[i]) == 0);
    for (size_t i = 0; i < sizeof(pages); ++i)
        assert(rows_covering(0, pages[i]) == 0);
    assert(246 + sizeof(pages) + sizeof(illegal) == 256);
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
    check_external();
    check_serial_and_port_e();
    check_rows(); /* only the checks above count as tests of a row */
    check_port_arguments();
    check_alu();
    check_forms();
    check_inc_dec();
    check_daa();
    check_shifts();
    check_moves();
    check_flow();
    check_strings();
    check_block();
    check_rets_cost();
    check_partial_write();
    check_reset();
    check_refused_read();
    check_page_counts();
    check_refused_write();
    check_refused_stack();
    check_timer_interrupt();
    check_interrupt_entry();
    check_priority();
    check_masks();
    check_lines();
    check_flag_tests();
    check_softi_return();
    check_halt();
    check_timer_periods();
    check_timer_output();
    check_split_interrupts();
    check_sweep();
    printf("cpu ok rows=%u vectors=%u\n", (unsigned)MAPPY_CPU_ROW_COUNT,
           vectors);
    return 0;
}
