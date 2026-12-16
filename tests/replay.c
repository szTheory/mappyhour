/* SPDX-License-Identifier: Apache-2.0 */
/* Timed input replays of the diagnostic. Guest state is only observed: every
 * change comes from mappy_run_frame running the cartridge. */
#include "machine.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { MAP = 0x1000, MARKER_X = 23, MARKER_Y = 5 };

static uint8_t image[MAPPY_IMAGE_SIZE];

typedef struct {
    MappyMachine machine;
    int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    size_t samples;
    uint8_t pixels[MAPPY_SCREEN_PIXELS];
} Replay;

static void start(Replay *replay)
{
    memset(replay, 0, sizeof(*replay));
    assert(mappy_load(&replay->machine, image, sizeof(image)) == MAPPY_LOAD_OK);
}

static void frame(Replay *replay, uint32_t buttons)
{
    MappyRun run = mappy_run_frame(&replay->machine, buttons, replay->audio,
                                   MAPPY_AUDIO_MAX_SAMPLES, &replay->samples);
    assert(run.reason == MAPPY_STOP_BUDGET);
    assert(replay->samples == 801 || replay->samples == 802);
    assert(mappy_render(&replay->machine, replay->pixels,
                        sizeof(replay->pixels)) == MAPPY_RENDER_OK);
}

static uint8_t cell(const Replay *replay, int column, int row)
{
    return replay->machine.video[MAP + row * 32 + column];
}

static int cell_is_color(const Replay *replay, int column, int row, int color)
{
    for (int y = 16 * row - 23; y < 16 * row - 7; ++y)
        for (int x = 8 * column - 24; x < 8 * column - 16; ++x)
            if (replay->pixels[y * MAPPY_SCREEN_WIDTH + x] != color)
                return 0;
    return 1;
}

static size_t sounding(const Replay *replay)
{
    size_t count = 0;
    for (size_t i = 0; i < replay->samples; ++i) {
        if (replay->audio[i] == 0)
            continue;
        assert(replay->audio[i] == 8192 || replay->audio[i] == -8192);
        ++count;
    }
    return count;
}

static void check_first_trigger(void)
{
    static Replay replay;
    start(&replay);

    frame(&replay, 0);
    assert(replay.samples == 801 && replay.machine.frame_target == 33376);
    assert(cell(&replay, 9, 4) == 0xee);
    assert(cell(&replay, MARKER_X, MARKER_Y) == 0xee);
    assert(sounding(&replay) == 0);
    assert(replay.pixels[0] == 1 && cell_is_color(&replay, 9, 4, 14));

    frame(&replay, MAPPY_INPUT_P1_T1);
    assert(cell(&replay, 9, 4) == 0xcc);
    assert(cell(&replay, MARKER_X, MARKER_Y) == 0x44);
    assert(cell_is_color(&replay, 9, 4, 12));
    assert(sounding(&replay) > 0);

    frame(&replay, 0);
    assert(cell(&replay, 9, 4) == 0xee);
    assert(cell(&replay, MARKER_X, MARKER_Y) == 0xee);
    frame(&replay, 0);
    assert(sounding(&replay) == 0);
}

static void check_refused_frames(void)
{
    static Replay replay;
    static MappyMachine before;
    start(&replay);
    frame(&replay, 0);
    before = replay.machine;

    size_t samples = 1;
    MappyRun run = mappy_run_frame(&replay.machine, UINT32_C(1) << 25,
                                   replay.audio, MAPPY_AUDIO_MAX_SAMPLES,
                                   &samples);
    assert(run.reason == MAPPY_STOP_REFUSED && samples == 0);
    samples = 1;
    run = mappy_run_frame(&replay.machine, MAPPY_INPUT_P1_T1, replay.audio,
                          MAPPY_AUDIO_MAX_SAMPLES - 1, &samples);
    assert(run.reason == MAPPY_STOP_REFUSED && samples == 0);

    assert(replay.machine.cycles == before.cycles);
    assert(replay.machine.frame_target == before.frame_target);
    assert(replay.machine.frame_remainder == before.frame_remainder);
    assert(replay.machine.buttons == before.buttons);
    assert(replay.machine.pc == before.pc && !replay.machine.faulted);
    assert(memcmp(replay.machine.video, before.video, sizeof(before.video)) == 0);
    frame(&replay, MAPPY_INPUT_P1_T1);
    assert(cell(&replay, 9, 4) == 0xcc);
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    FILE *file = fopen(argv[1], "rb");
    if (!file)
        return 2;
    size_t size = fread(image, 1, sizeof(image), file);
    if (fclose(file) != 0 || size != sizeof(image))
        return 2;

    unsigned inputs = 0;
    check_first_trigger();
    ++inputs;
    check_refused_frames();
    printf("replay ok inputs=%u\n", inputs);
    return 0;
}
