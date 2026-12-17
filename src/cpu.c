/* SPDX-License-Identifier: Apache-2.0 */
/* uPD7801 decode and execute over the rows of cpu_table.h.
 *
 * Modelled: the listed instructions, the skip flag, the two string effects,
 * each instruction's state count, interrupt entry and return, SOFTI, the timer
 * and halt. A skipped instruction is read whole and costs its fetch only.
 *
 * Interrupts are sampled between steps, from the state alone, so any split of a
 * run into budgets gives the same result. */
#include "cpu.h"
#include "cpu_table.h"

#include <string.h>

/* No step stores more than three bytes. */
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
    cpu->mb = 0xff;
    cpu->mc = 0xff;
    cpu->timer = 0x0fff;
}

/* The datasheet's order, highest first: INT0, INTT, INT1, INT2, INTS, at 0004h,
 * 0008h, 0010h, 0020h and 0040h. MAME takes the lowest first, against it. */
enum { IRQ_COUNT = 5 };
static const uint8_t priority[IRQ_COUNT] = {0, 1, 2, 3, 4};

/* The source an entry would take, or IRQ_COUNT if none is unmasked. */
static unsigned pending(const MappyCpu *cpu)
{
    unsigned open = (unsigned)cpu->requests & ~(unsigned)cpu->mk;
    for (unsigned i = 0; i < IRQ_COUNT; ++i) {
        if (open >> priority[i] & 1u)
            return priority[i];
    }
    return IRQ_COUNT;
}

void mappy_cpu_set_line(MappyCpu *cpu, MappyCpuLine line, int level)
{
    uint8_t source = (uint8_t)line;
    int was = (cpu->lines & source) != 0;
    int high = level != 0;
    int rising = line != MAPPY_LINE_INT2 || (cpu->mk & MAPPY_MK_ES) != 0;

    cpu->lines = (uint8_t)(high ? cpu->lines | source : cpu->lines & ~source);
    if (line == MAPPY_LINE_INT0) /* a level */
        cpu->requests = (uint8_t)(high ? cpu->requests | source
                                       : cpu->requests & ~source);
    else if (was != high && high == rising)
        cpu->requests |= source;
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
    unsigned source = pending(cpu);
    if (cpu->iff && !cpu->ei_delay && source < IRQ_COUNT) {
        step->kind = MAPPY_CPU_STEP_INTERRUPT;
        step->states = MAPPY_IRQ_STATES;
        return MAPPY_CPU_OK;
    }
    if (cpu->halted && source == IRQ_COUNT) {
        step->kind = MAPPY_CPU_STEP_IDLE;
        step->states = MAPPY_HALT_IDLE_STATES;
        return MAPPY_CPU_OK;
    }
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
    step->states = skipped && row->mnemonic != MAPPY_OP_SOFTI ?
        skip_states(fetched, row->length) : row->states;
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

/* A port at its pins. With MC bit 4 clear, port C bit 4 is the timer F/F. */
static uint8_t read_pins(const MappyCpu *cpu, const MappyBus *bus,
                         MappyCpuPort port, uint8_t latch)
{
    uint8_t value = bus->port_in(bus->context, port, latch);
    if (port == MAPPY_PORT_C && (cpu->mc & 0x10u) == 0)
        value = (uint8_t)((value & ~0x10u) | (cpu->timer_ff ? 0x10u : 0u));
    return value;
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
        value = read_pins(cpu, bus, ports[sr],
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
static uint16_t register_pair(const MappyCpu *cpu, unsigned rp)
{
    return rp == 0 ? cpu->sp : pair(cpu, 2 * rp);
}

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

/* The string flag an instruction leaves alone: L1 for MVI A, L0 for MVI L and
 * LXI H. Fetching anything else clears both, skipped or not. */
static uint8_t string_flags_kept(uint16_t opcode)
{
    if (opcode == 0x69)
        return MAPPY_PSW_L1;
    if (opcode == 0x6f || opcode == 0x34)
        return MAPPY_PSW_L0;
    return 0; /* every other instruction ends both strings */
}

/* One BLOCK step: a byte from (HL) to (DE). The instruction runs again until
 * C borrows. No flag changes. */
static MappyCpuStatus block(MappyCpu *cpu, const MappyBus *bus,
                            MappyCpuStep *step, Writes *writes)
{
    uint8_t value = 0;
    MappyCpuStatus status = load(bus, step, pair(cpu, MAPPY_REG_H), &value);
    if (status != MAPPY_CPU_OK)
        return status;
    uint16_t to = pair(cpu, MAPPY_REG_D);
    queue(writes, to, value);
    set_register_pair(cpu, 2, (uint16_t)(to + 1));
    set_register_pair(cpu, 3, (uint16_t)(pair(cpu, MAPPY_REG_H) + 1));
    if (cpu->reg[MAPPY_REG_C]-- != 0)
        cpu->pc = (uint16_t)(cpu->pc - step->length);
    return MAPPY_CPU_OK;
}

/* RLD and RRD turn the three nibbles of A's low half and (HL). */
static MappyCpuStatus digit(MappyCpu *cpu, const MappyBus *bus,
                            MappyCpuStep *step, Writes *writes)
{
    uint16_t address = pair(cpu, MAPPY_REG_H);
    uint8_t memory = 0;
    MappyCpuStatus status = load(bus, step, address, &memory);
    if (status != MAPPY_CPU_OK)
        return status;
    unsigned a = cpu->reg[MAPPY_REG_A];
    unsigned m = memory;
    unsigned right = step->bytes[1] & 1u;
    queue(writes, address,
          (uint8_t)(right ? a << 4 | m >> 4 : m << 4 | (a & 15u)));
    cpu->reg[MAPPY_REG_A] =
        (uint8_t)((a & 0xf0u) | (right ? m & 15u : m >> 4));
    return MAPPY_CPU_OK;
}

/* Calls and returns. PC already points after the instruction. */
static MappyCpuStatus transfer(MappyCpu *cpu, const MappyBus *bus,
                               MappyCpuStep *step, Writes *writes,
                               uint16_t word)
{
    uint8_t opcode = step->bytes[0];
    uint16_t target = 0;
    MappyCpuStatus status = MAPPY_CPU_OK;

    switch (mappy_cpu_rows[step->row].mnemonic) {
    case MAPPY_OP_CALL:
        target = word;
        break;
    case MAPPY_OP_CALB:
        target = pair(cpu, MAPPY_REG_B);
        break;
    case MAPPY_OP_CALF: /* 0800h to 0FFFh */
        target = (uint16_t)(0x0800u | (opcode & 7u) << 8 | step->bytes[1]);
        break;
    case MAPPY_OP_CALT: /* the table of words at 0080h */
        status = load_word(bus, step,
                           (uint16_t)(0x0080u + 2u * (opcode & 0x3fu)),
                           &target);
        break;
    default: /* RET and RETS */
        status = pop(cpu, bus, step, &cpu->pc);
        if (mappy_cpu_rows[step->row].mnemonic == MAPPY_OP_RETS)
            cpu->psw |= MAPPY_PSW_SK;
        return status;
    }
    if (status != MAPPY_CPU_OK)
        return status;
    push(cpu, writes, cpu->pc);
    cpu->pc = target;
    return MAPPY_CPU_OK;
}

/* Moves to and from the address in bytes 2 and 3. */
static MappyCpuStatus move_direct(MappyCpu *cpu, const MappyBus *bus,
                                  MappyCpuStep *step, Writes *writes)
{
    uint16_t address = (uint16_t)((uint32_t)step->bytes[2] |
                                  (uint32_t)step->bytes[3] << 8);
    unsigned r = step->bytes[1] & 7u;
    unsigned rp = step->bytes[1] >> 4;
    uint16_t value = 0;
    MappyCpuStatus status;

    switch (mappy_cpu_rows[step->row].mnemonic) {
    case MAPPY_OP_MOV_R_WORD:
        return load(bus, step, address, &cpu->reg[r]);
    case MAPPY_OP_MOV_WORD_R:
        queue(writes, address, cpu->reg[r]);
        break;
    case MAPPY_OP_LOAD_PAIR:
        status = load_word(bus, step, address, &value);
        if (status != MAPPY_CPU_OK)
            return status;
        set_register_pair(cpu, rp, value);
        break;
    default: /* STORE_PAIR, low byte first */
        value = register_pair(cpu, rp);
        queue(writes, address, (uint8_t)value);
        queue(writes, (uint16_t)(address + 1), (uint8_t)(value >> 8));
        break;
    }
    return MAPPY_CPU_OK;
}

static void exchange(MappyCpu *cpu, unsigned first, unsigned last)
{
    for (unsigned i = first; i <= last; ++i) {
        uint8_t held = cpu->reg[i];
        cpu->reg[i] = cpu->alt[i];
        cpu->alt[i] = held;
    }
}

/* An access only the bus can serve. It is the instruction's only effect outside
 * the state, so a refusal leaves everything as it was. */
static MappyCpuStatus peripheral(MappyCpu *cpu, const MappyBus *bus,
                                 MappyCpuStep *step, MappyCpuPeripheral kind,
                                 uint16_t address)
{
    uint8_t value = cpu->reg[MAPPY_REG_A];
    step->address = address;
    if (!bus->peripheral(bus->context, kind, address, &value))
        return MAPPY_CPU_PERIPHERAL;
    if (kind == MAPPY_PERIPHERAL_IN || kind == MAPPY_PERIPHERAL_SERIAL_IN)
        cpu->reg[MAPPY_REG_A] = value;
    return MAPPY_CPU_OK;
}

/* 4C C0 to C3: PA, PB and PC are read at their pins, MK from the CPU. */
static uint8_t read_port(const MappyCpu *cpu, const MappyBus *bus,
                         uint8_t second)
{
    switch (second & 3u) {
    case 0: return read_pins(cpu, bus, MAPPY_PORT_A, cpu->pa);
    case 1: return read_pins(cpu, bus, MAPPY_PORT_B, cpu->pa);
    case 2: return read_pins(cpu, bus, MAPPY_PORT_C, cpu->pc_latch);
    default: return cpu->mk;
    }
}

/* 4D C0 to C7: PA PB PC MK MB MC TM0 TM1. MB is stored only. */
static void write_port(MappyCpu *cpu, uint8_t second)
{
    uint8_t *latches[] = {&cpu->pa, &cpu->pb, &cpu->pc_latch, &cpu->mk,
                          &cpu->mb, &cpu->mc, &cpu->tm0, &cpu->tm1};
    *latches[second & 7u] = cpu->reg[MAPPY_REG_A];
}

/* STM: load the counter from TM1:TM0 and start a new prescaler period. */
static void start_timer(MappyCpu *cpu)
{
    cpu->timer = (uint16_t)((cpu->tm1 & 0x0fu) << 8 | cpu->tm0);
    cpu->prescaler = 0;
    cpu->timer_running = 1;
    cpu->timer_ff = 1;
}

/* Count the states of one step. A borrow requests INTT, reloads and counts on,
 * so the period is (N + 1) counts, which is assumed. */
static void advance_timer(MappyCpu *cpu, unsigned states)
{
    if (!cpu->timer_running)
        return;
    unsigned total = cpu->prescaler + states;
    cpu->prescaler = (uint8_t)(total % MAPPY_TIMER_PRESCALE_STATES);
    for (unsigned n = total / MAPPY_TIMER_PRESCALE_STATES; n > 0; --n) {
        if (cpu->timer != 0) {
            --cpu->timer;
            continue;
        }
        cpu->requests |= MAPPY_IRQ_INTT;
        cpu->timer_ff = 0;
        cpu->timer = (uint16_t)((cpu->tm1 & 0x0fu) << 8 | cpu->tm0);
    }
}

/* RETI: PCL, PCH and PSW. It does not enable interrupts. */
static MappyCpuStatus interrupt_return(MappyCpu *cpu, const MappyBus *bus,
                                       MappyCpuStep *step)
{
    uint8_t psw = 0;
    MappyCpuStatus status = pop(cpu, bus, step, &cpu->pc);
    if (status == MAPPY_CPU_OK)
        status = load(bus, step, cpu->sp, &psw);
    if (status != MAPPY_CPU_OK)
        return status;
    cpu->psw = psw & (MAPPY_PSW_Z | MAPPY_PSW_SK | MAPPY_PSW_HC |
                      MAPPY_PSW_L1 | MAPPY_PSW_L0 | MAPPY_PSW_CY);
    cpu->sp = (uint16_t)(cpu->sp + 1);
    return MAPPY_CPU_OK;
}

/* PSW at SP-1, then the return address below it. */
static void push_state(MappyCpu *cpu, Writes *writes, uint8_t psw)
{
    cpu->sp = (uint16_t)(cpu->sp - 1);
    queue(writes, cpu->sp, psw);
    push(cpu, writes, cpu->pc);
}

/* Interrupt entry. The pushed PSW keeps a pending skip for the return. */
static void enter_interrupt(MappyCpu *cpu, Writes *writes)
{
    unsigned source = pending(cpu);
    push_state(cpu, writes, cpu->psw);
    cpu->iff = 0;
    cpu->halted = 0;
    cpu->psw &= (uint8_t)~(MAPPY_PSW_SK | MAPPY_PSW_L1 | MAPPY_PSW_L0);
    if (1u << source != MAPPY_IRQ_INT0) /* F0 follows its pin */
        cpu->requests &= (uint8_t)~(1u << source);
    cpu->pc = (uint16_t)(source == 0 ? 0x0004u : 0x0008u << (source - 1));
}

/* 48 00 to 04 and 10 to 14: SKIT skips on a set request flag, SKNIT on a
 * clear one. Both leave it clear, except F0, which follows its pin. */
static void skip_on_request(MappyCpu *cpu, uint8_t opcode, int negated)
{
    uint8_t source = (uint8_t)(1u << (opcode & 7u));
    if (((cpu->requests & source) != 0) != negated)
        cpu->psw |= MAPPY_PSW_SK;
    if (source != MAPPY_IRQ_INT0)
        cpu->requests &= (uint8_t)~source;
}

/* The effects on a working copy of the state. Writes are only queued. */
static MappyCpuStatus run(MappyCpu *cpu, const MappyBus *bus,
                          MappyCpuStep *step, Writes *writes)
{
    uint8_t *a = &cpu->reg[MAPPY_REG_A];
    uint8_t byte = step->bytes[1];
    uint16_t word = (uint16_t)((uint32_t)step->bytes[1] |
                               (uint32_t)step->bytes[2] << 8);
    uint8_t value = 0;
    uint16_t held = 0;
    uint16_t address;
    MappyCpuStatus status;
    /* PC already points after the instruction. */
    uint16_t at = (uint16_t)(cpu->pc - step->length);
    /* The byte that selects a register, pair, mode or bit. */
    uint8_t opcode = step->bytes[mappy_cpu_rows[step->row].page != 0];

    switch (mappy_cpu_rows[step->row].mnemonic) {
    case MAPPY_OP_NOP:
        break;
    case MAPPY_OP_STM:
        start_timer(cpu);
        break;
    case MAPPY_OP_EI: /* in effect after the following instruction */
        cpu->iff = 1;
        cpu->ei_delay = 1;
        break;
    case MAPPY_OP_DI:
        cpu->iff = 0;
        break;
    case MAPPY_OP_RETI:
        return interrupt_return(cpu, bus, step);
    case MAPPY_OP_SOFTI: /* as entry, but it leaves IFF and the requests */
        push_state(cpu, writes, cpu->psw);
        cpu->psw &= (uint8_t)~(MAPPY_PSW_SK | MAPPY_PSW_L1 | MAPPY_PSW_L0);
        cpu->pc = 0x0060;
        break;
    case MAPPY_OP_HLT:
        cpu->halted = 1;
        break;
    case MAPPY_OP_SKIT:
    case MAPPY_OP_SKNIT:
        skip_on_request(cpu, opcode,
                        mappy_cpu_rows[step->row].mnemonic == MAPPY_OP_SKNIT);
        break;
    case MAPPY_OP_LXI: /* LXI H is in the string of MVI L */
        if (opcode == 0x34) {
            if ((cpu->psw & MAPPY_PSW_L0) == 0)
                set_register_pair(cpu, 3, word);
            cpu->psw |= MAPPY_PSW_L0;
        } else {
            set_register_pair(cpu, opcode >> 4, word);
        }
        break;
    case MAPPY_OP_INX:
    case MAPPY_OP_DCX:
        held = register_pair(cpu, opcode >> 4);
        held = (uint16_t)(mappy_cpu_rows[step->row].mnemonic == MAPPY_OP_DCX ?
                          held - 1 : held + 1);
        set_register_pair(cpu, opcode >> 4, held);
        break;
    case MAPPY_OP_EX: /* V and A */
        exchange(cpu, MAPPY_REG_V, MAPPY_REG_A);
        break;
    case MAPPY_OP_EXX: /* BC, DE and HL */
        exchange(cpu, MAPPY_REG_B, MAPPY_REG_L);
        break;
    case MAPPY_OP_MOV_A_R:
        *a = cpu->reg[opcode & 7u];
        break;
    case MAPPY_OP_MOV_R_A:
        cpu->reg[opcode & 7u] = *a;
        break;
    case MAPPY_OP_MOV_R_WORD:
    case MAPPY_OP_MOV_WORD_R:
    case MAPPY_OP_LOAD_PAIR:
    case MAPPY_OP_STORE_PAIR:
        return move_direct(cpu, bus, step, writes);
    case MAPPY_OP_MVIW:
        queue(writes, working(cpu, byte), step->bytes[2]);
        break;
    case MAPPY_OP_LDAW:
        return load(bus, step, working(cpu, byte), a);
    case MAPPY_OP_STAW:
        queue(writes, working(cpu, byte), *a);
        break;
    case MAPPY_OP_LDAX:
        return load(bus, step, rpa_address(cpu, opcode & 7u), a);
    case MAPPY_OP_STAX:
        queue(writes, rpa_address(cpu, opcode & 7u), *a);
        break;
    case MAPPY_OP_MVIX:
        queue(writes, rpa_address(cpu, opcode & 7u), byte);
        break;
    case MAPPY_OP_BLOCK:
        return block(cpu, bus, step, writes);
    case MAPPY_OP_TABLE: /* C and B from the words A bytes past PC+2 */
        status = load_word(bus, step, (uint16_t)(cpu->pc + 1 + *a), &held);
        if (status != MAPPY_CPU_OK)
            return status;
        set_register_pair(cpu, 1, held);
        break;
    case MAPPY_OP_CALL:
    case MAPPY_OP_CALB:
    case MAPPY_OP_CALF:
    case MAPPY_OP_CALT:
    case MAPPY_OP_RET:
    case MAPPY_OP_RETS:
        return transfer(cpu, bus, step, writes, word);
    case MAPPY_OP_JB:
        cpu->pc = pair(cpu, MAPPY_REG_B);
        break;
    case MAPPY_OP_JR: /* a signed 6-bit distance in the opcode */
        cpu->pc = (uint16_t)(cpu->pc + (opcode & 0x1fu) - (opcode & 0x20u));
        break;
    case MAPPY_OP_JRE: /* 4Fh goes back 256 bytes less the operand */
        cpu->pc = (uint16_t)(cpu->pc + byte - (opcode & 1u ? 256 : 0));
        break;
    case MAPPY_OP_PUSH:
        push(cpu, writes, pair(cpu, 2u * (opcode >> 4)));
        break;
    case MAPPY_OP_POP:
        status = pop(cpu, bus, step, &held);
        if (status != MAPPY_CPU_OK)
            return status;
        cpu->reg[2u * (opcode >> 4)] = (uint8_t)(held >> 8);
        cpu->reg[2u * (opcode >> 4) + 1] = (uint8_t)held;
        break;
    case MAPPY_OP_CARRY:
        set_flag(&cpu->psw, MAPPY_PSW_CY, opcode & 1);
        break;
    case MAPPY_OP_SKIP_FLAG: { /* 0Ah CY, 0Ch Z; bit 4 wants it clear */
        uint8_t flag = opcode & 2u ? MAPPY_PSW_CY : MAPPY_PSW_Z;
        if (((cpu->psw & flag) != 0) == ((opcode & 0x10u) == 0))
            cpu->psw |= MAPPY_PSW_SK;
        break;
    }
    case MAPPY_OP_BIT:
        status = load(bus, step, working(cpu, byte), &value);
        if (status != MAPPY_CPU_OK)
            return status;
        if ((unsigned)value >> (opcode & 7u) & 1u)
            cpu->psw |= MAPPY_PSW_SK;
        break;
    case MAPPY_OP_DIGIT:
        return digit(cpu, bus, step, writes);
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
    case MAPPY_OP_MVI: {
        /* Only the first of a string loads: MVI A under L1, MVI L under L0. */
        uint8_t string = string_flags_kept(step->opcode);
        if ((cpu->psw & string) == 0)
            cpu->reg[opcode & 7u] = byte;
        cpu->psw |= string;
        break;
    }
    case MAPPY_OP_MOV_A_PORT:
        *a = read_port(cpu, bus, byte);
        break;
    case MAPPY_OP_MOV_PORT_A:
        write_port(cpu, byte);
        break;
    case MAPPY_OP_SIO:
        return peripheral(cpu, bus, step, MAPPY_PERIPHERAL_SERIAL_START, at);
    case MAPPY_OP_MOV_A_S:
        return peripheral(cpu, bus, step, MAPPY_PERIPHERAL_SERIAL_IN, at);
    case MAPPY_OP_MOV_S_A:
        return peripheral(cpu, bus, step, MAPPY_PERIPHERAL_SERIAL_OUT, at);
    case MAPPY_OP_PEN:
        return peripheral(cpu, bus, step, MAPPY_PERIPHERAL_PEN, at);
    case MAPPY_OP_PEX:
        return peripheral(cpu, bus, step, MAPPY_PERIPHERAL_PEX, at);
    case MAPPY_OP_PER:
        /* Port E mode. Assumed to need nothing: the console uses the external
         * bus. */
        break;
    case MAPPY_OP_IN:
    case MAPPY_OP_OUT: /* B is the high byte of the address */
        return peripheral(cpu, bus, step,
                          mappy_cpu_rows[step->row].mnemonic == MAPPY_OP_IN ?
                              MAPPY_PERIPHERAL_IN : MAPPY_PERIPHERAL_OUT,
                          (uint16_t)((uint32_t)cpu->reg[MAPPY_REG_B] << 8 |
                                     byte));
    }
    return MAPPY_CPU_OK;
}

/* One instruction on a working copy, executed or skipped. */
static MappyCpuStatus instruction(MappyCpu *next, const MappyBus *bus,
                                  MappyCpuStep *step, Writes *writes)
{
    /* SOFTI runs with a skip pending, and keeps it for its handler's return. */
    int softi = mappy_cpu_rows[step->row].mnemonic == MAPPY_OP_SOFTI;
    int skipped = !softi && (next->psw & MAPPY_PSW_SK) != 0;

    next->pc = (uint16_t)(next->pc + step->length);
    unsigned ended = (MAPPY_PSW_L1 | MAPPY_PSW_L0) &
                     ~(unsigned)string_flags_kept(step->opcode);
    next->psw &= (uint8_t)~((softi ? 0u : (unsigned)MAPPY_PSW_SK) | ended);
    next->ei_delay = 0;
    next->halted = 0;

    /* A skipped instruction is consumed whole and has no other effect. */
    return skipped ? MAPPY_CPU_OK : run(next, bus, step, writes);
}

MappyCpuStatus mappy_cpu_execute(MappyCpu *cpu, const MappyBus *bus,
                                 MappyCpuStep *step)
{
    MappyCpu next = *cpu;
    Writes writes = {.count = 0};
    int starts_timer = 0;

    if (step->kind == MAPPY_CPU_STEP_INTERRUPT) {
        enter_interrupt(&next, &writes);
    } else if (step->kind == MAPPY_CPU_STEP_INSTRUCTION) {
        MappyCpuStatus status = instruction(&next, bus, step, &writes);
        if (status != MAPPY_CPU_OK)
            return status;
        starts_timer = mappy_cpu_rows[step->row].mnemonic == MAPPY_OP_STM &&
                       (cpu->psw & MAPPY_PSW_SK) == 0;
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
    /* The timer started by STM does not count STM's own states. */
    if (!starts_timer)
        advance_timer(&next, step->states);
    *cpu = next;
    return MAPPY_CPU_OK;
}
