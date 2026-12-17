/* SPDX-License-Identifier: Apache-2.0 */
/* uPD7801 decode and execute over the rows of cpu_table.h.
 *
 * Modelled: the listed instructions, the skip flag, the MVI A string effect and
 * each instruction's state count. A skipped instruction is read whole and costs
 * its fetch only.
 *
 * Not modelled: Z, CY and HC are never changed, and there are no interrupts,
 * timer or halt. */
#include "cpu.h"
#include "cpu_table.h"

#include <string.h>

/* No instruction stores more than three bytes. */
enum { MAX_WRITES = 3 };

/* What a skipped instruction costs: its fetch only. Grade: assumed, modelled on
 * MAME's cost tables for the sibling uPD7810 family. MAME's uPD7801 table
 * charges the full cost instead, and no NEC figure was found. */
enum { MAPPY_SKIP_OPCODE_STATES = 4, MAPPY_SKIP_OPERAND_STATES = 3 };

static uint8_t skip_states(unsigned opcode_bytes, unsigned length)
{
    return (uint8_t)(opcode_bytes * MAPPY_SKIP_OPCODE_STATES +
                     (length - opcode_bytes) * MAPPY_SKIP_OPERAND_STATES);
}

typedef struct {
    uint16_t address[MAX_WRITES];
    uint8_t value[MAX_WRITES];
    unsigned count;
} Writes;

static void queue(Writes *writes, uint16_t address, uint8_t value)
{
    writes->address[writes->count] = address;
    writes->value[writes->count] = value;
    ++writes->count;
}

void mappy_cpu_reset(MappyCpu *cpu)
{
    memset(cpu, 0, sizeof(*cpu));
    cpu->pa = 0xff;
}

static int is_prefix(uint8_t byte)
{
    for (unsigned i = 0; i < MAPPY_CPU_ROW_COUNT; ++i) {
        if (byte != 0 && mappy_cpu_rows[i].page == byte)
            return 1;
    }
    return 0;
}

/* Returns MAPPY_CPU_ROW_COUNT if no row covers the opcode. */
static unsigned find_row(uint8_t page, uint8_t opcode)
{
    for (unsigned i = 0; i < MAPPY_CPU_ROW_COUNT; ++i) {
        const MappyCpuRow *row = &mappy_cpu_rows[i];
        if (row->page == page && opcode >= row->first && opcode <= row->last &&
            (opcode - row->first) % row->step == 0)
            return i;
    }
    return MAPPY_CPU_ROW_COUNT;
}

static uint8_t cheapest(uint8_t page)
{
    uint8_t states = UINT8_MAX;
    for (unsigned i = 0; i < MAPPY_CPU_ROW_COUNT; ++i) {
        if (mappy_cpu_rows[i].page == page && mappy_cpu_rows[i].states < states)
            states = mappy_cpu_rows[i].states;
    }
    return states;
}

static int fetch(const MappyBus *bus, MappyCpuStep *step, uint16_t pc,
                 unsigned offset)
{
    uint16_t address = (uint16_t)(pc + offset);
    if (bus->read(bus->context, address, &step->bytes[offset]))
        return 1;
    step->address = address;
    return 0;
}

MappyCpuStatus mappy_cpu_decode(const MappyCpu *cpu, const MappyBus *bus,
                                MappyCpuStep *step)
{
    memset(step, 0, sizeof(*step));
    step->kind = MAPPY_CPU_STEP_INSTRUCTION;
    if (!fetch(bus, step, cpu->pc, 0))
        return MAPPY_CPU_FETCH;

    int skipped = (cpu->psw & MAPPY_PSW_SK) != 0;
    uint8_t page = 0;
    unsigned fetched = 1;
    step->opcode = step->bytes[0];
    if (is_prefix(step->bytes[0])) {
        page = step->bytes[0];
        if (!fetch(bus, step, cpu->pc, 1)) {
            step->states = skipped ? skip_states(2, 2) : cheapest(page);
            return MAPPY_CPU_FETCH;
        }
        fetched = 2;
        step->opcode = (uint16_t)((uint32_t)page << 8 | step->bytes[1]);
    }

    step->row = find_row(page, step->bytes[fetched - 1]);
    if (step->row == MAPPY_CPU_ROW_COUNT) {
        if (page != 0)
            step->states = skipped ? skip_states(2, 2) : cheapest(page);
        step->address = cpu->pc;
        return MAPPY_CPU_ILLEGAL;
    }
    const MappyCpuRow *row = &mappy_cpu_rows[step->row];
    step->length = row->length;
    step->states = skipped ? skip_states(fetched, row->length) : row->states;
    for (unsigned i = fetched; i < row->length; ++i) {
        if (!fetch(bus, step, cpu->pc, i))
            return MAPPY_CPU_FETCH;
    }
    return MAPPY_CPU_OK;
}

static uint16_t pair(const MappyCpu *cpu, unsigned high)
{
    return (uint16_t)((uint32_t)cpu->reg[high] << 8 | cpu->reg[high + 1]);
}

/* The effects on a working copy of the state. Writes are only queued. */
static MappyCpuStatus run_base(MappyCpu *cpu, const MappyBus *bus,
                               MappyCpuStep *step, Writes *writes, uint8_t psw)
{
    uint8_t *a = &cpu->reg[MAPPY_REG_A];
    uint8_t byte = step->bytes[1];
    uint16_t word = (uint16_t)((uint32_t)step->bytes[1] |
                               (uint32_t)step->bytes[2] << 8);

    switch (mappy_cpu_rows[step->row].mnemonic) {
    case MAPPY_OP_NOP:
        break;
    case MAPPY_OP_LXI: /* DE is the only pair with a row */
        cpu->reg[MAPPY_REG_D] = step->bytes[2];
        cpu->reg[MAPPY_REG_E] = step->bytes[1];
        break;
    case MAPPY_OP_LDAX:
        step->address = pair(cpu, MAPPY_REG_D);
        if (!bus->read(bus->context, step->address, a))
            return MAPPY_CPU_READ;
        break;
    case MAPPY_OP_STAX:
        queue(writes, pair(cpu, MAPPY_REG_D), *a);
        break;
    case MAPPY_OP_MVIX:
        queue(writes, pair(cpu, MAPPY_REG_D), byte);
        break;
    case MAPPY_OP_JMP:
        cpu->pc = word;
        break;
    case MAPPY_OP_ONI:
        if ((*a & byte) != 0)
            cpu->psw |= MAPPY_PSW_SK;
        break;
    case MAPPY_OP_OFFI:
        if ((*a & byte) == 0)
            cpu->psw |= MAPPY_PSW_SK;
        break;
    case MAPPY_OP_EQI:
        if (*a == byte)
            cpu->psw |= MAPPY_PSW_SK;
        break;
    case MAPPY_OP_MVI: /* A is the only register with a row */
        /* Only the first of consecutive MVI A instructions loads. */
        if ((psw & MAPPY_PSW_L1) == 0)
            *a = byte;
        cpu->psw |= MAPPY_PSW_L1;
        break;
    case MAPPY_OP_MOV_A_PORT: /* on the prefix pages */
    case MAPPY_OP_MOV_PORT_A:
        break;
    }
    return MAPPY_CPU_OK;
}

MappyCpuStatus mappy_cpu_execute(MappyCpu *cpu, const MappyBus *bus,
                                 MappyCpuStep *step)
{
    MappyCpu next = *cpu;
    Writes writes = {.count = 0};
    int skipped = (cpu->psw & MAPPY_PSW_SK) != 0;

    next.pc = (uint16_t)(cpu->pc + step->length);
    next.psw &= (uint8_t)~(MAPPY_PSW_SK | MAPPY_PSW_L1 | MAPPY_PSW_L0);

    /* A skipped instruction is consumed whole and has no other effect. */
    if (!skipped) {
        switch (mappy_cpu_rows[step->row].page) {
        case 0x4c:
            /* The second byte is C1h for port B, C2h for port C. */
            next.reg[MAPPY_REG_A] = step->bytes[1] == 0xc1 ?
                bus->port_in(bus->context, MAPPY_PORT_B, cpu->pa) :
                bus->port_in(bus->context, MAPPY_PORT_C, 0);
            break;
        case 0x4d:
            next.pa = cpu->reg[MAPPY_REG_A];
            break;
        default: {
            MappyCpuStatus status =
                run_base(&next, bus, step, &writes, cpu->psw);
            if (status != MAPPY_CPU_OK)
                return status;
            break;
        }
        }
    }

    for (unsigned i = 0; i < writes.count; ++i) {
        MappyCpuStatus status = bus->accepts(bus->context, writes.address[i],
                                             writes.value[i]);
        if (status != MAPPY_CPU_OK) {
            step->address = writes.address[i];
            return status;
        }
    }
    for (unsigned i = 0; i < writes.count; ++i)
        bus->write(bus->context, writes.address[i], writes.value[i]);
    *cpu = next;
    return MAPPY_CPU_OK;
}
