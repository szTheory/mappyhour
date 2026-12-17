/* SPDX-License-Identifier: Apache-2.0 */
/* Run a loaded machine until it has passed an ordered list of conditions on its
 * state, within a state budget. A run that misses one says which was the last
 * reached. It uses only the public machine API. */
#ifndef MAPPY_CHECKPOINT_H
#define MAPPY_CHECKPOINT_H

#include "machine.h"

#include <inttypes.h>
#include <stdio.h>

/* The step budget grows to this, which covers the costliest step. */
enum { CHECKPOINT_STEP_STATES = 64, CHECKPOINT_MESSAGE_SIZE = 160 };

typedef struct {
    const char *name;
    int (*reached)(const MappyMachine *machine);
} Checkpoint;

typedef struct {
    size_t reached;   /* how many, counted from the start of the list */
    const char *last; /* the name of the last one, or "none" */
    MappyRun run;     /* where the run ended */
} CheckpointResult;

/* One instruction: the smallest budget that advances the machine or stops it,
 * capped by what is left. A result that did neither means nothing fits. */
static MappyRun checkpoint_step(MappyMachine *machine, uint64_t left)
{
    uint64_t before = machine->cycles;
    MappyRun run = mappy_run(machine, 0);
    for (uint32_t budget = 1;
         run.reason == MAPPY_STOP_BUDGET && machine->cycles == before &&
         budget <= CHECKPOINT_STEP_STATES && budget <= left;
         ++budget)
        run = mappy_run(machine, budget);
    return run;
}

/* The conditions are tested before the first instruction and after each one,
 * in list order: a later one counts only once every earlier one has. The run
 * ends when all are reached, the guest stops or the next instruction does not
 * fit in the budget. machine must be non-null, and list hold count entries. */
static CheckpointResult checkpoint_run(MappyMachine *machine,
                                       const Checkpoint *list, size_t count,
                                       uint64_t budget)
{
    CheckpointResult result = {.last = "none"};
    uint64_t start = machine->cycles;
    result.run = mappy_run(machine, 0);
    for (;;) {
        while (result.reached < count && list[result.reached].reached(machine))
            result.last = list[result.reached++].name;
        if (result.reached == count || result.run.reason != MAPPY_STOP_BUDGET)
            return result;
        uint64_t before = machine->cycles;
        result.run = checkpoint_step(machine, budget - (before - start));
        if (result.run.reason == MAPPY_STOP_BUDGET &&
            machine->cycles == before)
            return result;
    }
}

/* The message for a run that missed a checkpoint. It holds no path. */
static void checkpoint_miss(const CheckpointResult *result, char *message,
                            size_t size)
{
    (void)snprintf(message, size,
                   "checkpoint missed: last=%s stop=%d pc=%04x cycles=%" PRIu64,
                   result->last, (int)result->run.reason,
                   (unsigned)result->run.pc, result->run.cycles);
}

#endif
