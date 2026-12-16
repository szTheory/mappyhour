/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

#include <string.h>

enum {
    OP_NOP = 0x00,
    OP_LXI_D = 0x24,
    OP_STAX_D = 0x3a,
    OP_JMP = 0x54,
    OP_MVI_A = 0x69
};

typedef struct {
    uint8_t bytes;
    uint8_t cycles;
} Instruction;

static const Instruction instructions[256] = {
    [OP_NOP] = {1, 4},
    [OP_LXI_D] = {3, 10},
    [OP_STAX_D] = {1, 7},
    [OP_JMP] = {3, 10},
    [OP_MVI_A] = {2, 7}
};

MappyLoad mappy_load(MappyMachine *machine, const uint8_t *image, size_t size)
{
    static const uint8_t magic[] = {'M', 'H', 'D', 'G'};
    if (!image || size < MAPPY_HEADER_SIZE)
        return MAPPY_LOAD_MALFORMED;
    if (memcmp(image, magic, sizeof(magic)) != 0)
        return MAPPY_LOAD_UNSUPPORTED;
    if (image[4] != 1)
        return MAPPY_LOAD_UNSUPPORTED;
    if (size != MAPPY_IMAGE_SIZE || image[6] != 0 || image[7] != 0)
        return MAPPY_LOAD_MALFORMED;
    if (image[5] != 1)
        return MAPPY_LOAD_UNSUPPORTED;

    memset(machine, 0, sizeof(*machine));
    memcpy(machine->cart, image + MAPPY_HEADER_SIZE, sizeof(machine->cart));
    machine->pc = MAPPY_CART_BASE;
    machine->loaded = 1;
    return MAPPY_LOAD_OK;
}

static MappyRun guest_fault(MappyMachine *machine, MappyStop reason,
                            uint8_t opcode, uint16_t address)
{
    machine->fault = (MappyRun){
        .reason = reason, .cycles = machine->cycles, .pc = machine->pc,
        .opcode = opcode, .address = address
    };
    machine->faulted = 1;
    return machine->fault;
}

static uint16_t read_word(const uint8_t *bytes)
{
    return (uint16_t)((uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8));
}

MappyRun mappy_run(MappyMachine *machine, uint32_t budget)
{
    if (!machine->loaded)
        return (MappyRun){.reason = MAPPY_STOP_UNLOADED};
    if (machine->faulted)
        return machine->fault;

    while (budget > 0) {
        uint16_t pc = machine->pc;
        if (pc < MAPPY_CART_BASE || pc >= MAPPY_CART_BASE + MAPPY_CART_SIZE)
            return guest_fault(machine, MAPPY_STOP_FETCH, 0, pc);

        size_t offset = (size_t)(pc - MAPPY_CART_BASE);
        const uint8_t *code = machine->cart + offset;
        uint8_t opcode = code[0];
        Instruction instruction = instructions[opcode];
        if (instruction.bytes == 0)
            return guest_fault(machine, MAPPY_STOP_OPCODE, opcode, pc);
        if (instruction.cycles > budget)
            break;
        if (instruction.bytes > MAPPY_CART_SIZE - offset)
            return guest_fault(machine, MAPPY_STOP_FETCH, opcode,
                               MAPPY_CART_BASE + MAPPY_CART_SIZE);
        if (instruction.cycles > UINT64_MAX - machine->cycles)
            return guest_fault(machine, MAPPY_STOP_CLOCK_LIMIT, opcode, pc);

        uint16_t next = (uint16_t)(pc + instruction.bytes);
        switch (opcode) {
        case OP_NOP:
            break;
        case OP_LXI_D:
            machine->de = read_word(code + 1);
            break;
        case OP_STAX_D:
            if (machine->de < MAPPY_VIDEO_BASE ||
                machine->de >= MAPPY_VIDEO_BASE + MAPPY_VIDEO_SIZE)
                return guest_fault(machine, MAPPY_STOP_WRITE, opcode, machine->de);
            machine->video[machine->de - MAPPY_VIDEO_BASE] = machine->a;
            break;
        case OP_JMP:
            next = read_word(code + 1);
            break;
        case OP_MVI_A:
            machine->a = code[1];
            break;
        }

        machine->pc = next;
        machine->cycles += instruction.cycles;
        budget -= instruction.cycles;
    }

    return (MappyRun){
        .reason = MAPPY_STOP_BUDGET, .cycles = machine->cycles, .pc = machine->pc
    };
}

MappyRun mappy_run_frame(MappyMachine *machine, uint32_t buttons,
                         int16_t *audio, size_t capacity, size_t *samples)
{
    (void)buttons;
    (void)audio;
    (void)capacity;
    *samples = 0;
    return mappy_run(machine, 0);
}
