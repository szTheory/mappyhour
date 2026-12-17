/* SPDX-License-Identifier: Apache-2.0 */
/* uPD7801 decode and execute. The core knows no memory map: every access goes
 * through the callbacks of a MappyBus. */
#ifndef MAPPY_CPU_H
#define MAPPY_CPU_H

#include <stdint.h>

/* Indices into MappyCpu.reg, in the order of the instruction set's r field. */
enum {
    MAPPY_REG_V,
    MAPPY_REG_A,
    MAPPY_REG_B,
    MAPPY_REG_C,
    MAPPY_REG_D,
    MAPPY_REG_E,
    MAPPY_REG_H,
    MAPPY_REG_L,
    MAPPY_REG_COUNT
};

/* PSW bits. SK: the next instruction is skipped. L1 and L0: the last
 * instruction started a string of repeated loads. */
enum {
    MAPPY_PSW_Z = 0x40,
    MAPPY_PSW_SK = 0x20,
    MAPPY_PSW_HC = 0x10,
    MAPPY_PSW_L1 = 0x08,
    MAPPY_PSW_L0 = 0x04,
    MAPPY_PSW_CY = 0x01
};

/* Interrupt sources as bits of the request flags and of the mask register MK,
 * highest priority first. A set MK bit masks its source. The positions of INT2
 * and INTS are MAME's. */
enum {
    MAPPY_IRQ_INT0 = 0x01,
    MAPPY_IRQ_INTT = 0x02,
    MAPPY_IRQ_INT1 = 0x04,
    MAPPY_IRQ_INT2 = 0x08,
    MAPPY_IRQ_INTS = 0x10
};

/* MK bit 20h is no source: set, INT2 latches a rising edge, else a falling one.
 * Its position is MAME's. */
enum { MAPPY_MK_ES = 0x20 };

/* The interrupt input pins, numbered as their source bits. */
typedef enum {
    MAPPY_LINE_INT0 = MAPPY_IRQ_INT0,
    MAPPY_LINE_INT1 = MAPPY_IRQ_INT1,
    MAPPY_LINE_INT2 = MAPPY_IRQ_INT2,
    MAPPY_LINE_INTS = MAPPY_IRQ_INTS
} MappyCpuLine;

/* Costs that no source gives. All are graded assumed. */
enum {
    MAPPY_TIMER_PRESCALE_STATES = 8, /* one timer count */
    MAPPY_IRQ_STATES = 19,           /* interrupt entry, as SOFTI takes */
    MAPPY_HALT_IDLE_STATES = 4       /* one step of a halted CPU */
};

/* The whole CPU state. It holds no pointers, so a copy is independent. */
typedef struct {
    uint8_t reg[MAPPY_REG_COUNT];
    /* The alternate set that EX and EXX swap with, indexed like reg. */
    uint8_t alt[MAPPY_REG_COUNT];
    uint16_t pc;
    uint16_t sp;
    uint8_t psw;
    uint8_t pa; /* port A, B and C output latches */
    uint8_t pb;
    uint8_t pc_latch;
    uint8_t mk; /* interrupt mask register */
    uint8_t mb; /* port B and C mode registers, stored only */
    uint8_t mc;
    uint8_t tm0; /* timer period: low 8 bits, */
    uint8_t tm1; /* and high 4 */
    uint8_t iff;      /* interrupts enabled */
    uint8_t ei_delay; /* EI ran last: no interrupt before the next step */
    uint8_t requests; /* MAPPY_IRQ_ flags, latched even while masked */
    uint16_t timer;   /* 12-bit down counter */
    uint8_t prescaler; /* states toward the next count */
    uint8_t timer_running;
    uint8_t timer_ff; /* set by STM, reset when the counter borrows */
    uint8_t lines;    /* interrupt pin levels, as MappyCpuLine bits */
    uint8_t halted;   /* HLT ran and nothing has released it */
} MappyCpu;

typedef enum {
    MAPPY_CPU_OK,
    MAPPY_CPU_ILLEGAL,
    MAPPY_CPU_FETCH,
    MAPPY_CPU_READ,
    MAPPY_CPU_WRITE,
    MAPPY_CPU_SOUND,
    MAPPY_CPU_PERIPHERAL
} MappyCpuStatus;

typedef enum {
    MAPPY_PORT_A,
    MAPPY_PORT_B,
    MAPPY_PORT_C
} MappyCpuPort;

/* An access outside the core that only the bus can serve. */
typedef enum {
    MAPPY_PERIPHERAL_IN,
    MAPPY_PERIPHERAL_OUT,
    MAPPY_PERIPHERAL_SERIAL_START, /* SIO */
    MAPPY_PERIPHERAL_SERIAL_IN,    /* MOV A,S */
    MAPPY_PERIPHERAL_SERIAL_OUT,   /* MOV S,A */
    MAPPY_PERIPHERAL_PEN,
    MAPPY_PERIPHERAL_PEX
} MappyCpuPeripheral;

typedef struct {
    void *context;
    /* Used for fetch and data. Returns zero if the address is unmapped, and
     * changes nothing. */
    int (*read)(void *context, uint16_t address, uint8_t *value);
    /* Says whether a proposed write would be taken: MAPPY_CPU_OK,
     * MAPPY_CPU_WRITE or MAPPY_CPU_SOUND. It changes nothing. */
    MappyCpuStatus (*accepts)(void *context, uint16_t address, uint8_t value);
    /* Commits a write that accepts took. */
    void (*write)(void *context, uint16_t address, uint8_t value);
    /* Returns the pin value of a port. latch is port C's output latch for
     * port C, and port A's for ports A and B: what B reads depends on it. */
    uint8_t (*port_in)(void *context, MappyCpuPort port, uint8_t latch);
    /* Serves a peripheral access and returns nonzero, or returns zero and
     * changes nothing. address is the external bus address of IN and OUT, and
     * otherwise that of the instruction. value holds A, and IN and MOV A,S
     * take A from it. */
    int (*peripheral)(void *context, MappyCpuPeripheral kind,
                      uint16_t address, uint8_t *value);
} MappyBus;

/* What one step does. */
typedef enum {
    MAPPY_CPU_STEP_INSTRUCTION,
    MAPPY_CPU_STEP_INTERRUPT, /* take the highest pending source */
    MAPPY_CPU_STEP_IDLE       /* halted: only time passes */
} MappyCpuStepKind;

enum { MAPPY_CPU_MAX_LENGTH = 4 };

typedef struct {
    MappyCpuStepKind kind;
    unsigned row; /* index into mappy_cpu_rows */
    uint8_t bytes[MAPPY_CPU_MAX_LENGTH];
    uint8_t length;
    uint16_t opcode; /* a prefixed instruction has its prefix in bits 8-15 */
    uint8_t states;  /* cost of this step, known before it runs */
    uint16_t address; /* where a failed step failed */
} MappyCpuStep;

/* cpu must be non-null. Both register sets, flags, PC, SP, TM0, TM1 and the
 * port B and C latches become zero, interrupts are disabled with no request and
 * every pin low, the CPU is not halted and the timer is stopped at FFFh. MK, MB and MC become FFh: every interrupt masked
 * and the ports inputs, which is assumed. The port A latch becomes FFh,
 * a MappyHour choice: no key column selected. */
void mappy_cpu_reset(MappyCpu *cpu);

/* Set the level of an interrupt pin: nonzero is high. cpu must be non-null and
 * line one of MappyCpuLine. F0 follows INT0. INT1 and INTS request on a rising
 * edge, INT2 on the edge MAPPY_MK_ES selects at that moment. A request latches
 * whether or not it is masked. The INTS edge is assumed. */
void mappy_cpu_set_line(MappyCpu *cpu, MappyCpuLine line, int level);

/* Choose the next step from the state alone: interrupt entry if one is
 * enabled, pending and unmasked, else an idle step if the CPU is halted with no
 * unmasked request, else the instruction at PC, which releases a halt. cpu,
 * bus, bus->read and step must be non-null. Changes only *step, which is filled
 * as far as decoding got. Entry and idle steps are MAPPY_CPU_OK and fetch
 * nothing, so they have no bytes. For an instruction:
 * MAPPY_CPU_OK         every field but address
 * MAPPY_CPU_ILLEGAL    no table row has this encoding; address is PC
 * MAPPY_CPU_FETCH      address is the first unmapped byte
 * On a failure, states is what the caller's budget must cover before the
 * failure counts: the row's cost if the row is known, the cheapest row of a
 * known prefix page, otherwise zero. With a skip pending, states is the skip
 * cost instead, except for SOFTI, which is never skipped. */
MappyCpuStatus mappy_cpu_decode(const MappyCpu *cpu, const MappyBus *bus,
                                MappyCpuStep *step);

/* Run one decoded step, then advance the timer by its states. All pointers and bus callbacks must be
 * non-null, and step must come from a successful mappy_cpu_decode of this
 * unchanged state on this bus. On any result but MAPPY_CPU_OK neither the CPU
 * state nor the bus changes, and step->address names the refused access. */
MappyCpuStatus mappy_cpu_execute(MappyCpu *cpu, const MappyBus *bus,
                                 MappyCpuStep *step);

#endif
