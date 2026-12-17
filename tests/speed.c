/* SPDX-License-Identifier: Apache-2.0 */
/* A tripwire for large slowdowns of frame run plus render on the diagnostic,
 * not a benchmark.
 *
 * usage: speed diag.mhd [floor]
 *
 * Status 0 if the real-time multiple reaches the floor, 1 if it does not and 2
 * if nothing was measured: a stopped guest cannot look fast. */
#include "machine.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* Multiples of real time: under a tenth of the first measurement, 35.0 on
 * 2026-12-17, on an Apple M5 Pro laptop (arm64, Apple clang 21, -O2) with a load
 * average above 60. Do not tighten it: it has to hold on slower hosts. */
static const double default_floor = 3.0;

enum { BLOCK_FRAMES = 600, FAILED = 2 };

static int load(MappyMachine *machine, const char *path)
{
    static uint8_t image[MAPPY_IMAGE_SIZE + 1];
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    size_t size = fread(image, 1, sizeof(image), file);
    int read = !ferror(file);
    (void)fclose(file);
    return read && mappy_load(machine, image, size) == MAPPY_LOAD_OK;
}

int main(int argc, char **argv)
{
    static MappyMachine machine;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    static uint8_t pixels[MAPPY_SCREEN_PIXELS];
    double floor = default_floor;

    if (argc == 3) {
        char *end;
        floor = strtod(argv[2], &end);
        if (end == argv[2] || *end != '\0' || !(floor > 0))
            argc = 0;
    }
    if (argc != 2 && argc != 3) {
        (void)fputs("usage: speed diag.mhd [floor]\n", stderr);
        return FAILED;
    }
    if (!load(&machine, argv[1])) {
        (void)fputs("speed: content not loaded\n", stderr);
        return FAILED;
    }

    /* Processor time keeps other load on the host mostly out of the number. */
    clock_t start = clock();
    clock_t now = start;
    unsigned long frames = 0;
    if (start == (clock_t)-1) {
        (void)fputs("speed: no processor clock\n", stderr);
        return FAILED;
    }
    while ((double)(now - start) < 0.5 * CLOCKS_PER_SEC) {
        for (unsigned i = 0; i < BLOCK_FRAMES; ++i) {
            size_t samples = 0;
            MappyRun run = mappy_run_frame(&machine, 0, audio,
                                           MAPPY_AUDIO_MAX_SAMPLES, &samples);
            if (run.reason != MAPPY_STOP_BUDGET ||
                mappy_render(&machine, pixels, sizeof(pixels)) !=
                    MAPPY_RENDER_OK) {
                (void)fprintf(stderr, "speed: stopped reason=%d pc=%04x\n",
                              (int)run.reason, (unsigned)run.pc);
                return FAILED;
            }
        }
        frames += BLOCK_FRAMES;
        now = clock();
        if (now == (clock_t)-1) {
            (void)fputs("speed: no processor clock\n", stderr);
            return FAILED;
        }
    }

    double seconds = (double)(now - start) / CLOCKS_PER_SEC;
    double realtime = (double)frames * (double)MAPPY_FRAME_RATE_DENOMINATOR /
                      (double)MAPPY_FRAME_RATE_NUMERATOR / seconds;
    if (realtime < floor) {
        (void)printf("speed slow realtime=%.1f floor=%.0f\n", realtime, floor);
        return 1;
    }
    (void)printf("speed ok frames=%lu realtime=%.1f floor=%.0f\n", frames,
                 realtime, floor);
    return 0;
}
