/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

#include <assert.h>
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

int main(void)
{
    check_admission_and_budget();
    check_faults();
    check_reset_and_budget_properties();
    check_varied_content();
    return 0;
}
