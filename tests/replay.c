/* SPDX-License-Identifier: Apache-2.0 */
/* Timed input replays of the diagnostic. Guest state is only observed: every
 * change comes from mappy_run_frame running the cartridge. */
#include "machine.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum {
    MAP = 0x1000,
    MARKER_X = 23, MARKER_Y = 5,
    LAST_KEY_X = 18, LAST_KEY_Y = 12,
    PAUSE_X = 23, PAUSE_Y = 3,
    UNLIT = 0xee
};

/* Every input, its screen cell and the byte the guest stores while held. A
 * keypad key also leaves latch in the last-key cell. */
static const struct {
    uint32_t bit;
    uint8_t column, row, lit, latch;
} table[] = {
    {MAPPY_INPUT_P1_LEFT, 5, 4, 0xcc, 0},
    {MAPPY_INPUT_P1_UP, 6, 3, 0xcc, 0},
    {MAPPY_INPUT_P1_DOWN, 6, 5, 0xcc, 0},
    {MAPPY_INPUT_P1_RIGHT, 7, 4, 0xcc, 0},
    {MAPPY_INPUT_P1_T1, 9, 4, 0xcc, 0},
    {MAPPY_INPUT_P1_T2, 11, 4, 0xcc, 0},
    {MAPPY_INPUT_P2_LEFT, 5, 8, 0xcc, 0},
    {MAPPY_INPUT_P2_UP, 6, 7, 0xcc, 0},
    {MAPPY_INPUT_P2_DOWN, 6, 9, 0xcc, 0},
    {MAPPY_INPUT_P2_RIGHT, 7, 8, 0xcc, 0},
    {MAPPY_INPUT_P2_T1, 9, 8, 0xcc, 0},
    {MAPPY_INPUT_P2_T2, 11, 8, 0xcc, 0},
    {MAPPY_INPUT_KEY_0, 18, 9, 0x66, 0x22},
    {MAPPY_INPUT_KEY_1, 16, 3, 0x66, 0x33},
    {MAPPY_INPUT_KEY_2, 18, 3, 0x66, 0x44},
    {MAPPY_INPUT_KEY_3, 20, 3, 0x66, 0x55},
    {MAPPY_INPUT_KEY_4, 16, 5, 0x66, 0x66},
    {MAPPY_INPUT_KEY_5, 18, 5, 0x66, 0x77},
    {MAPPY_INPUT_KEY_6, 20, 5, 0x66, 0x88},
    {MAPPY_INPUT_KEY_7, 16, 7, 0x66, 0x99},
    {MAPPY_INPUT_KEY_8, 18, 7, 0x66, 0xaa},
    {MAPPY_INPUT_KEY_9, 20, 7, 0x66, 0xbb},
    {MAPPY_INPUT_KEY_CL, 16, 9, 0x66, 0xcc},
    {MAPPY_INPUT_KEY_EN, 20, 9, 0x66, 0xdd},
    {MAPPY_INPUT_PAUSE, PAUSE_X, PAUSE_Y, 0x88, 0}
};

enum { TABLE_SIZE = sizeof(table) / sizeof(table[0]) };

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

typedef struct {
    uint8_t video[MAPPY_VIDEO_SIZE];
    uint8_t pixels[MAPPY_SCREEN_PIXELS];
} Picture;

static void take(Picture *picture, const Replay *replay)
{
    memcpy(picture->video, replay->machine.video, sizeof(picture->video));
    memcpy(picture->pixels, replay->pixels, sizeof(picture->pixels));
}

/* The video bytes and pixels that differ from the idle picture are exactly
 * those of the listed cells. */
static void changed_only(const Replay *replay, const Picture *idle,
                         const int (*cells)[2], size_t count)
{
    for (size_t at = 0; at < MAPPY_VIDEO_SIZE; ++at) {
        int expected = 0;
        for (size_t i = 0; i < count; ++i)
            expected |= at == (size_t)(MAP + cells[i][1] * 32 + cells[i][0]);
        assert((replay->machine.video[at] != idle->video[at]) == expected);
    }
    for (int y = 0; y < MAPPY_SCREEN_HEIGHT; ++y) {
        for (int x = 0; x < MAPPY_SCREEN_WIDTH; ++x) {
            int expected = 0;
            for (size_t i = 0; i < count; ++i)
                expected |= (x + 24) / 8 == cells[i][0] &&
                            (y + 23) / 16 == cells[i][1];
            int at = y * MAPPY_SCREEN_WIDTH + x;
            assert((replay->pixels[at] != idle->pixels[at]) == expected);
        }
    }
}

static void check_input(size_t index)
{
    static Replay replay;
    static Picture idle;
    start(&replay);
    frame(&replay, 0);
    take(&idle, &replay);

    int column = table[index].column;
    int row = table[index].row;
    int trigger = table[index].bit == MAPPY_INPUT_P1_T1;
    int cells[2][2] = {{column, row}, {0, 0}};
    size_t count = 1;
    if (table[index].latch) {
        cells[1][0] = LAST_KEY_X;
        cells[1][1] = LAST_KEY_Y;
        count = 2;
    } else if (trigger) {
        cells[1][0] = MARKER_X;
        cells[1][1] = MARKER_Y;
        count = 2;
    }

    frame(&replay, table[index].bit);
    assert(cell(&replay, column, row) == table[index].lit);
    assert(cell_is_color(&replay, column, row, table[index].lit & 0x0f));
    if (table[index].latch)
        assert(cell(&replay, LAST_KEY_X, LAST_KEY_Y) == table[index].latch);
    assert((sounding(&replay) > 0) == trigger);
    changed_only(&replay, &idle, (const int (*)[2])cells, count);

    frame(&replay, 0);
    assert(cell(&replay, column, row) == UNLIT);
    if (table[index].latch) {
        assert(cell(&replay, LAST_KEY_X, LAST_KEY_Y) == table[index].latch);
        changed_only(&replay, &idle, (const int (*)[2])(cells + 1), 1);
    } else {
        changed_only(&replay, &idle, (const int (*)[2])cells, 0);
    }
}

static void check_idle(void)
{
    static Replay replay;
    start(&replay);
    for (int i = 0; i < 10; ++i) {
        frame(&replay, 0);
        for (size_t n = 0; n < TABLE_SIZE; ++n)
            assert(cell(&replay, table[n].column, table[n].row) == UNLIT);
        assert(cell(&replay, LAST_KEY_X, LAST_KEY_Y) == 0x00);
        assert(sounding(&replay) == 0);
    }
}

static void check_wrong_input(void)
{
    static Replay replay;
    start(&replay);
    for (int i = 0; i < 3; ++i) {
        frame(&replay, MAPPY_INPUT_P2_T1);
        for (size_t n = 0; n < 6; ++n)
            assert(cell(&replay, table[n].column, table[n].row) == UNLIT);
        assert(cell(&replay, MARKER_X, MARKER_Y) == UNLIT);
        assert(cell(&replay, PAUSE_X, PAUSE_Y) == UNLIT);
        assert(sounding(&replay) == 0);
    }
}

static void check_chords(void)
{
    static Replay replay;
    start(&replay);
    frame(&replay, MAPPY_INPUT_P1_LEFT | MAPPY_INPUT_P1_UP |
                   MAPPY_INPUT_KEY_5 | MAPPY_INPUT_PAUSE);
    assert(cell(&replay, 5, 4) == 0xcc && cell(&replay, 6, 3) == 0xcc);
    assert(cell(&replay, 18, 5) == 0x66);
    assert(cell(&replay, PAUSE_X, PAUSE_Y) == 0x88);

    /* With two keys held the last-key cell shows one of them, depending on
     * where in the guest's scan the frame ends. */
    frame(&replay, MAPPY_INPUT_KEY_1 | MAPPY_INPUT_KEY_9);
    assert(cell(&replay, 16, 3) == 0x66 && cell(&replay, 20, 7) == 0x66);
    uint8_t latched = cell(&replay, LAST_KEY_X, LAST_KEY_Y);
    assert(latched == 0x33 || latched == 0xbb);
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
    for (size_t i = 0; i < TABLE_SIZE; ++i) {
        check_input(i);
        ++inputs;
    }
    check_idle();
    check_wrong_input();
    check_chords();
    check_first_trigger();
    check_refused_frames();
    printf("replay ok inputs=%u\n", inputs);
    return 0;
}
