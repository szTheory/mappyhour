/* SPDX-License-Identifier: Apache-2.0 */
/* uPD7801 decode and execute over the rows of cpu_table.h.
 *
 * Modelled: the listed instructions, the skip flag, the MVI A string effect and
 * each instruction's state count. A skipped instruction is read whole and costs
 * its fetch only.
 *
 * Not modelled: interrupts, timer and halt. */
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

/* The operation index k of the instruction set, shared by every ALU form. */
enum {
    ANA = 1, XRA, ORA, ADDNC, GTA, SUBNB, LTA, ADD, ONA, ADC, OFFA, SUB, NEA,
    SBB, EQA
};

static void set_flag(uint8_t *psw, uint8_t flag, int on)
{
    *psw = (uint8_t)(on ? *psw | flag : *psw & ~flag);
}

/* a + b + carry, setting Z, HC and CY. HC is the true half carry. */
static uint8_t add(uint8_t a, uint8_t b, unsigned carry, uint8_t *psw)
{
    unsigned sum = (unsigned)a + b + carry;
    set_flag(psw, MAPPY_PSW_Z, (uint8_t)sum == 0);
    set_flag(psw, MAPPY_PSW_HC, (a & 15u) + (b & 15u) + carry > 15u);
    set_flag(psw, MAPPY_PSW_CY, sum > 0xff);
    return (uint8_t)sum;
}

/* a - b - borrow, setting Z, HC and CY to the borrows. */
static uint8_t subtract(uint8_t a, uint8_t b, unsigned borrow, uint8_t *psw)
{
    uint8_t difference = (uint8_t)((unsigned)a - b - borrow);
    set_flag(psw, MAPPY_PSW_Z, difference == 0);
    set_flag(psw, MAPPY_PSW_HC, (a & 15u) < (b & 15u) + borrow);
    set_flag(psw, MAPPY_PSW_CY, (unsigned)a < (unsigned)b + borrow);
    return difference;
}

/* Operation k on a destination value a and a source b. Sets the flags, and SK
 * if the operation's skip condition holds. Returns the result, which the
 * caller stores only if alu_stores says so. */
static uint8_t alu(unsigned k, uint8_t a, uint8_t b, uint8_t *psw)
{
    unsigned carry = k == ADC || k == SBB ? *psw & MAPPY_PSW_CY : 0u;
    uint8_t result;
    switch (k) {
    case ANA:
    case ONA:
    case OFFA:
        result = a & b;
        set_flag(psw, MAPPY_PSW_Z, result == 0);
        break;
    case XRA:
        result = a ^ b;
        set_flag(psw, MAPPY_PSW_Z, result == 0);
        break;
    case ORA:
        result = a | b;
        set_flag(psw, MAPPY_PSW_Z, result == 0);
        break;
    case ADDNC:
    case ADD:
    case ADC:
        result = add(a, b, carry, psw);
        break;
    default: /* GTA subtracts one more */
        result = subtract(a, b, carry + (k == GTA), psw);
        break;
    }

    int carried = (*psw & MAPPY_PSW_CY) != 0;
    int zero = (*psw & MAPPY_PSW_Z) != 0;
    int skip = ((k == ADDNC || k == GTA || k == SUBNB) && !carried) ||
               (k == LTA && carried) ||
               ((k == ONA || k == NEA) && !zero) ||
               ((k == OFFA || k == EQA) && zero);
    if (skip)
        *psw |= MAPPY_PSW_SK;
    return result;
}

/* The compares and tests leave their destination alone. */
static int alu_stores(unsigned k)
{
    return k != GTA && k != LTA && k != ONA && k != OFFA && k != NEA &&
           k != EQA;
}

/* A first-byte immediate opcode holds k in its high nibble and low bit. */
static unsigned immediate_k(uint8_t opcode)
{
    return ((unsigned)opcode >> 4) << 1 | (opcode & 1u);
}

void mappy_cpu_reset(MappyCpu *cpu)
{
    memset(cpu, 0, sizeof(*cpu));
    cpu->pa = 0xff;
    cpu->mk = 0xff;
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

/* The address rpa 1 to 7 names: (BC) (DE) (HL) (DE)+ (HL)+ (DE)- (HL)-. The
 * pair is stepped in the working copy, so only a committed instruction moves
 * it. */
static uint16_t rpa_address(MappyCpu *cpu, unsigned mode)
{
    static const struct {
        uint8_t high;
        uint16_t step;
    } modes[] = {
        {MAPPY_REG_B, 0},      {MAPPY_REG_D, 0},      {MAPPY_REG_H, 0},
        {MAPPY_REG_D, 1},      {MAPPY_REG_H, 1},      {MAPPY_REG_D, 0xffff},
        {MAPPY_REG_H, 0xffff}
    };
    unsigned high = modes[mode - 1].high;
    uint16_t address = pair(cpu, high);
    uint16_t next = (uint16_t)(address + modes[mode - 1].step);
    cpu->reg[high] = (uint8_t)(next >> 8);
    cpu->reg[high + 1] = (uint8_t)next;
    return address;
}

/* The working register wa is in the page that V names. */
static uint16_t working(const MappyCpu *cpu, uint8_t wa)
{
    return (uint16_t)((uint32_t)cpu->reg[MAPPY_REG_V] << 8 | wa);
}

static MappyCpuStatus load(const MappyBus *bus, MappyCpuStep *step,
                           uint16_t address, uint8_t *value)
{
    step->address = address;
    return bus->read(bus->context, address, value) ? MAPPY_CPU_OK
                                                   : MAPPY_CPU_READ;
}

/* Operation k with a destination that is a register or latch. */
static void alu_into(MappyCpu *cpu, unsigned k, uint8_t *destination,
                     uint8_t source)
{
    uint8_t result = alu(k, *destination, source, &cpu->psw);
    if (alu_stores(k))
        *destination = result;
}

/* opI sr2,byte: the ports are read at their pins, MK from the CPU. */
static void alu_special(MappyCpu *cpu, const MappyBus *bus, unsigned k,
                        unsigned sr, uint8_t source)
{
    static const MappyCpuPort ports[] = {MAPPY_PORT_A, MAPPY_PORT_B,
                                         MAPPY_PORT_C};
    uint8_t *latches[] = {&cpu->pa, &cpu->pb, &cpu->pc_latch, &cpu->mk};
    uint8_t value = cpu->mk;
    if (sr < 3)
        value = bus->port_in(bus->context, ports[sr],
                             sr == 2 ? cpu->pc_latch : cpu->pa);
    uint8_t result = alu(k, value, source, &cpu->psw);
    if (alu_stores(k))
        *latches[sr] = result;
}

/* Every arithmetic, logic and compare form. */
static MappyCpuStatus run_alu(MappyCpu *cpu, const MappyBus *bus,
                              MappyCpuStep *step, Writes *writes)
{
    const MappyCpuRow *row = &mappy_cpu_rows[step->row];
    /* A prefixed instruction has k and its register in the second byte. */
    uint8_t opcode = row->page != 0 ? step->bytes[1] : step->bytes[0];
    unsigned k = row->page != 0 ? opcode >> 3 & 15u : immediate_k(opcode);
    unsigned r = opcode & 7u;
    uint8_t *a = &cpu->reg[MAPPY_REG_A];
    uint8_t value = 0;
    uint16_t address;
    MappyCpuStatus status;

    switch (row->operand) {
    case MAPPY_ARG_A_BYTE:
        alu_into(cpu, k, a, step->bytes[1]);
        break;
    case MAPPY_ARG_R_A:
        alu_into(cpu, k, &cpu->reg[r], *a);
        break;
    case MAPPY_ARG_A_R:
        alu_into(cpu, k, a, cpu->reg[r]);
        break;
    case MAPPY_ARG_R_BYTE:
        alu_into(cpu, k, &cpu->reg[r], step->bytes[2]);
        break;
    case MAPPY_ARG_SR2_BYTE:
        alu_special(cpu, bus, k, opcode & 3u, step->bytes[2]);
        break;
    case MAPPY_ARG_A_RPA:
    case MAPPY_ARG_A_WA:
        address = row->operand == MAPPY_ARG_A_RPA ?
            rpa_address(cpu, r) : working(cpu, step->bytes[2]);
        status = load(bus, step, address, &value);
        if (status != MAPPY_CPU_OK)
            return status;
        alu_into(cpu, k, a, value);
        break;
    case MAPPY_ARG_WA_BYTE:
        address = working(cpu, step->bytes[1]);
        status = load(bus, step, address, &value);
        if (status != MAPPY_CPU_OK)
            return status;
        value = alu(k, value, step->bytes[2], &cpu->psw);
        if (alu_stores(k))
            queue(writes, address, value);
        break;
    default: /* no ALU row has another operand */
        break;
    }
    return MAPPY_CPU_OK;
}

/* INR and DCR: an add or subtract of one that keeps CY and skips on the carry
 * or borrow it would have set. */
static uint8_t count(uint8_t value, int down, uint8_t *psw)
{
    uint8_t carry = *psw & MAPPY_PSW_CY;
    uint8_t result = down ? subtract(value, 1, 0, psw) : add(value, 1, 0, psw);
    if ((*psw & MAPPY_PSW_CY) != 0)
        *psw |= MAPPY_PSW_SK;
    set_flag(psw, MAPPY_PSW_CY, carry != 0);
    return result;
}

/* Decimal adjust after a BCD addition. The conditions are MAME's, except that a
 * half carry adjusts a low digit of 3 too: 9 + 9 + 1 leaves 13h. */
static void decimal_adjust(uint8_t *a, uint8_t *psw)
{
    unsigned low = *a & 15u;
    unsigned high = *a >> 4;
    int carry = (*psw & MAPPY_PSW_CY) != 0;
    unsigned adjust = 0;

    if ((*psw & MAPPY_PSW_HC) == 0) {
        if (low < 10)
            adjust = high < 10 && !carry ? 0x00 : 0x60;
        else
            adjust = high < 9 && !carry ? 0x06 : 0x66;
    } else if (low < 4) {
        adjust = high < 10 && !carry ? 0x06 : 0x66;
    }
    *a = add(*a, (uint8_t)adjust, 0, psw);
    if (carry)
        *psw |= MAPPY_PSW_CY;
}

/* 48 30 to 37. Bit 0 of the second byte goes right, bit 1 takes C for A, and
 * bit 2 shifts in a zero where a rotate takes CY. */
static void shift(MappyCpu *cpu, uint8_t opcode)
{
    uint8_t *reg = &cpu->reg[opcode & 2u ? MAPPY_REG_C : MAPPY_REG_A];
    unsigned in = opcode & 4u ? 0u : cpu->psw & MAPPY_PSW_CY;
    unsigned value = *reg;
    unsigned out = opcode & 1u ? value & 1u : value >> 7;

    *reg = (uint8_t)(opcode & 1u ? value >> 1 | in << 7 : value << 1 | in);
    set_flag(&cpu->psw, MAPPY_PSW_CY, out != 0);
}

/* The pair the rp field names: SP, BC, DE or HL. */
static void set_register_pair(MappyCpu *cpu, unsigned rp, uint16_t value)
{
    if (rp == 0) {
        cpu->sp = value;
        return;
    }
    cpu->reg[2 * rp] = (uint8_t)(value >> 8);
    cpu->reg[2 * rp + 1] = (uint8_t)value;
}

/* The high byte goes to SP-1 and the low byte to SP-2. */
static void push(MappyCpu *cpu, Writes *writes, uint16_t value)
{
    queue(writes, (uint16_t)(cpu->sp - 1), (uint8_t)(value >> 8));
    queue(writes, (uint16_t)(cpu->sp - 2), (uint8_t)value);
    cpu->sp = (uint16_t)(cpu->sp - 2);
}

/* The low byte is at address, the high byte after it. */
static MappyCpuStatus load_word(const MappyBus *bus, MappyCpuStep *step,
                                uint16_t address, uint16_t *value)
{
    uint8_t low = 0, high = 0;
    MappyCpuStatus status = load(bus, step, address, &low);
    if (status == MAPPY_CPU_OK)
        status = load(bus, step, (uint16_t)(address + 1), &high);
    if (status == MAPPY_CPU_OK)
        *value = (uint16_t)((uint32_t)high << 8 | low);
    return status;
}

static MappyCpuStatus pop(MappyCpu *cpu, const MappyBus *bus,
                          MappyCpuStep *step, uint16_t *value)
{
    MappyCpuStatus status = load_word(bus, step, cpu->sp, value);
    if (status == MAPPY_CPU_OK)
        cpu->sp = (uint16_t)(cpu->sp + 2);
    return status;
}

/* The effects on a working copy of the state. Writes are only queued. */
static MappyCpuStatus run(MappyCpu *cpu, const MappyBus *bus,
                          MappyCpuStep *step, Writes *writes, uint8_t psw)
{
    uint8_t *a = &cpu->reg[MAPPY_REG_A];
    uint8_t byte = step->bytes[1];
    uint16_t word = (uint16_t)((uint32_t)step->bytes[1] |
                               (uint32_t)step->bytes[2] << 8);
    uint8_t value = 0;
    uint16_t address;
    MappyCpuStatus status;

    switch (mappy_cpu_rows[step->row].mnemonic) {
    case MAPPY_OP_NOP:
        break;
    case MAPPY_OP_LXI:
        set_register_pair(cpu, step->bytes[0] >> 4, word);
        break;
    case MAPPY_OP_CALL:
        push(cpu, writes, cpu->pc);
        cpu->pc = word;
        break;
    case MAPPY_OP_RET:
        return pop(cpu, bus, step, &cpu->pc);
    case MAPPY_OP_LDAX:
        return load(bus, step, pair(cpu, MAPPY_REG_D), a);
    case MAPPY_OP_STAX:
        queue(writes, pair(cpu, MAPPY_REG_D), *a);
        break;
    case MAPPY_OP_MVIX:
        queue(writes, pair(cpu, MAPPY_REG_D), byte);
        break;
    case MAPPY_OP_JMP:
        cpu->pc = word;
        break;
    case MAPPY_OP_ALU:
        return run_alu(cpu, bus, step, writes);
    case MAPPY_OP_INR:
    case MAPPY_OP_DCR: { /* the low bits name A, B or C */
        uint8_t *reg = &cpu->reg[step->bytes[0] & 3u];
        *reg = count(*reg,
                     mappy_cpu_rows[step->row].mnemonic == MAPPY_OP_DCR,
                     &cpu->psw);
        break;
    }
    case MAPPY_OP_INRW:
    case MAPPY_OP_DCRW:
        address = working(cpu, byte);
        status = load(bus, step, address, &value);
        if (status != MAPPY_CPU_OK)
            return status;
        queue(writes, address,
              count(value,
                    mappy_cpu_rows[step->row].mnemonic == MAPPY_OP_DCRW,
                    &cpu->psw));
        break;
    case MAPPY_OP_DAA:
        decimal_adjust(a, &cpu->psw);
        break;
    case MAPPY_OP_SHIFT:
        shift(cpu, byte);
        break;
    case MAPPY_OP_MVI: /* A is the only register with a row */
        /* Only the first of consecutive MVI A instructions loads. */
        if ((psw & MAPPY_PSW_L1) == 0)
            *a = byte;
        cpu->psw |= MAPPY_PSW_L1;
        break;
    case MAPPY_OP_MOV_A_PORT:
        /* The second byte is C1h for port B, C2h for port C. */
        *a = byte == 0xc1 ?
            bus->port_in(bus->context, MAPPY_PORT_B, cpu->pa) :
            bus->port_in(bus->context, MAPPY_PORT_C, cpu->pc_latch);
        break;
    case MAPPY_OP_MOV_PORT_A:
        cpu->pa = *a;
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
        MappyCpuStatus status = run(&next, bus, step, &writes, cpu->psw);
        if (status != MAPPY_CPU_OK)
            return status;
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
