/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

#include <inttypes.h>
#include <stdio.h>

static const char *guest_stop(MappyStop reason)
{
    switch (reason) {
    case MAPPY_STOP_BUDGET: return "budget";
    case MAPPY_STOP_UNLOADED: return "unloaded";
    case MAPPY_STOP_OPCODE: return "opcode";
    case MAPPY_STOP_FETCH: return "fetch";
    case MAPPY_STOP_WRITE: return "write";
    case MAPPY_STOP_CLOCK_LIMIT: return "clock-limit";
    case MAPPY_STOP_READ: return "read";
    case MAPPY_STOP_SOUND: return "sound";
    case MAPPY_STOP_PERIPHERAL: return "peripheral";
    case MAPPY_STOP_REFUSED: return "refused";
    }
    return "unknown";
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fputs("usage: mappy-diagnostic image.mhd\n", stderr);
        return 2;
    }
    FILE *file = fopen(argv[1], "rb");
    if (!file) {
        fputs("content read-error\n", stderr);
        return 2;
    }
    uint8_t image[MAPPY_IMAGE_SIZE + 1];
    size_t size = fread(image, 1, sizeof(image), file);
    int read_error = ferror(file);
    if (fclose(file) != 0 || read_error) {
        fputs("content read-error\n", stderr);
        return 2;
    }

    MappyMachine machine = {0};
    MappyLoad load = mappy_load(&machine, image, size);
    if (load != MAPPY_LOAD_OK) {
        fputs(load == MAPPY_LOAD_MALFORMED ? "content malformed\n" :
                                             "content unsupported\n", stderr);
        return 2;
    }

    MappyRun run = mappy_run(&machine, 64);
    if (run.reason != MAPPY_STOP_BUDGET) {
        fprintf(stderr, "guest %s pc=%04x opcode=%02x address=%04x cycles=%"
                PRIu64 "\n", guest_stop(run.reason), (unsigned)run.pc,
                (unsigned)run.opcode, (unsigned)run.address, run.cycles);
        return 3;
    }
    if (machine.video[0] != 0x5a) {
        fprintf(stderr, "guest budget pc=%04x cycles=%" PRIu64 " video[2000]=%02x\n",
                (unsigned)run.pc, run.cycles, (unsigned)machine.video[0]);
        return 3;
    }
    printf("guest witness cycles=%" PRIu64 " video[2000]=5a\n", run.cycles);
    return 0;
}
