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

/* The diagnostic, and the same program without its sound writes. */
static uint8_t image[MAPPY_IMAGE_SIZE];
static uint8_t nosound[MAPPY_IMAGE_SIZE];

/* A retail firmware that waits in a short counted loop, then writes the tone
 * 02h 00h 17h 10h: the command completes after the first frame, during a run
 * with no audio sink. The cartridge is zeroed; the firmware spins after. */
static uint8_t retail_firmware[MAPPY_FIRMWARE_SIZE];
static uint8_t retail_cart[MAPPY_CART_SIZE];

static void build_retail_firmware(void)
{
    static const uint8_t code[] = {
        0x24, 0x00, 0x36,       /* LXI D,3600h */
        0x34, 0xe8, 0x03,       /* LXI H,1000 */
        0x33,                   /* DCX H */
        0x0e,                   /* MOV A,H */
        0x60, 0x9f,             /* ORA A,L */
        0x48, 0x0c,             /* SKZ: skip the JR at zero */
        0xf9,                   /* JR back to DCX H */
        0x4a, 0x02, 0x4a, 0x00, 0x4a, 0x17, 0x4a, 0x10, /* the tone */
        0x54, 0x15, 0x00        /* JMP to itself */
    };
    memset(retail_firmware, 0, sizeof(retail_firmware));
    memcpy(retail_firmware, code, sizeof(code));
    memset(retail_cart, 0, sizeof(retail_cart));
}

static void start_retail(MappyMachine *machine)
{
    assert(mappy_load_retail(machine, retail_firmware,
                             sizeof(retail_firmware), NULL, 0, retail_cart,
                             sizeof(retail_cart)) == MAPPY_LOAD_OK);
}

/* The sample index of a guest time, the same pure function the machine uses. */
static uint64_t sample_at(uint64_t cycles)
{
    return cycles / 125 * 3 + cycles % 125 * 3 / 125;
}

typedef struct {
    MappyMachine machine;
    int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    size_t samples;
    uint8_t pixels[MAPPY_SCREEN_PIXELS];
} Replay;

static void start_image(Replay *replay, const uint8_t *cartridge)
{
    memset(replay, 0, sizeof(*replay));
    assert(mappy_load(&replay->machine, cartridge, MAPPY_IMAGE_SIZE) ==
           MAPPY_LOAD_OK);
}

static void start(Replay *replay)
{
    start_image(replay, image);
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

/* The cue schedule: idle, one input held, released. */
enum {
    PRESS_FRAME = 3, RELEASE_FRAME = 7, CUE_FRAMES = 10,
    HALF_PERIOD = 24, EDGE_BOUND = 100, LEVEL = 8192
};

/* The samples of all frames joined, so that runs cross frame boundaries. */
typedef struct {
    int16_t sample[CUE_FRAMES * MAPPY_AUDIO_MAX_SAMPLES];
    size_t first[CUE_FRAMES + 1]; /* first sample of each frame, then the end */
    uint8_t marker[CUE_FRAMES];
    uint8_t trigger[CUE_FRAMES];
} Stream;

static void record(Stream *stream, const uint8_t *cartridge, uint32_t input)
{
    static Replay replay;
    start_image(&replay, cartridge);
    size_t length = 0;
    for (int i = 0; i < CUE_FRAMES; ++i) {
        int held = i >= PRESS_FRAME && i < RELEASE_FRAME;
        frame(&replay, held ? input : 0);
        stream->first[i] = length;
        memcpy(stream->sample + length, replay.audio,
               replay.samples * sizeof(replay.audio[0]));
        length += replay.samples;
        stream->marker[i] = cell(&replay, MARKER_X, MARKER_Y);
        stream->trigger[i] = cell(&replay, 9, 4);
    }
    stream->first[CUE_FRAMES] = length;
}

static void check_silent(const Stream *stream)
{
    for (size_t i = 0; i < stream->first[CUE_FRAMES]; ++i)
        assert(stream->sample[i] == 0);
}

/* A 1,000 Hz square wave from the press frame to the release frame. */
static void check_cue_shape(void)
{
    static Stream stream;
    record(&stream, image, MAPPY_INPUT_P1_T1);
    size_t end = stream.first[CUE_FRAMES];

    size_t onset = 0;
    while (onset < end && stream.sample[onset] == 0)
        ++onset;
    assert(onset >= stream.first[PRESS_FRAME]);
    assert(onset < stream.first[PRESS_FRAME] + EDGE_BOUND);

    size_t last = end - 1;
    while (last > onset && stream.sample[last] == 0)
        --last;
    assert(last + 1 >= stream.first[RELEASE_FRAME]);
    assert(last < stream.first[RELEASE_FRAME] + EDGE_BOUND);

    /* Full level throughout, changing sign exactly every half period. */
    for (size_t i = onset; i <= last; ++i) {
        int high = (i - onset) / HALF_PERIOD % 2 == 0;
        assert(stream.sample[i] == (high ? LEVEL : -LEVEL));
    }
    for (size_t i = last + 1; i < end; ++i)
        assert(stream.sample[i] == 0);
}

/* The silent control is the same program: the two images differ only where a
 * MVIX D with a sound command byte became two NOPs. */
static void check_control_is_matched(void)
{
    static const uint8_t command[] = {0x02, 0x00, 0x17, 0x10, 0x00};
    size_t found = 0;
    for (size_t at = 0; at + 1 < MAPPY_IMAGE_SIZE; ++at) {
        if (image[at] == nosound[at])
            continue;
        assert(found < sizeof(command));
        assert(image[at] == 0x4a && image[at + 1] == command[found]);
        assert(nosound[at] == 0x00 && nosound[at + 1] == 0x00);
        ++found;
        ++at; /* past the command byte */
    }
    assert(found == sizeof(command));
    assert(image[MAPPY_IMAGE_SIZE - 1] == nosound[MAPPY_IMAGE_SIZE - 1]);
}

/* Without the guest's sound writes the picture still answers, silently. */
static void check_no_sound_write(void)
{
    static Stream stream;
    record(&stream, nosound, MAPPY_INPUT_P1_T1);
    for (int i = PRESS_FRAME; i < RELEASE_FRAME; ++i)
        assert(stream.marker[i] == 0x44 && stream.trigger[i] == 0xcc);
    check_silent(&stream);
}

static void check_other_trigger_is_silent(void)
{
    static Stream stream;
    record(&stream, image, MAPPY_INPUT_P2_T1);
    check_silent(&stream);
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
    assert(replay.machine.cpu.pc == before.cpu.pc && !replay.machine.faulted);
    assert(memcmp(replay.machine.video, before.video, sizeof(before.video)) == 0);
    frame(&replay, MAPPY_INPUT_P1_T1);
    assert(cell(&replay, 9, 4) == 0xcc);
}

static int read_image(const char *name, uint8_t *cartridge)
{
    FILE *file = fopen(name, "rb");
    if (!file)
        return 0;
    size_t size = fread(cartridge, 1, MAPPY_IMAGE_SIZE, file);
    return fclose(file) == 0 && size == MAPPY_IMAGE_SIZE;
}

static void same_voice(const MappyVoice *a, const MappyVoice *b)
{
    assert(a->enabled == b->enabled);
    assert(a->period == b->period);
    assert(a->volume == b->volume);
    assert(a->timbre == b->timbre);
    assert(a->phase == b->phase);
    assert(a->level_from == b->level_from);
    assert(a->level_to == b->level_to);
}

static void same_retail_state(const MappyRetailState *a,
                              const MappyRetailState *b)
{
    for (int i = 0; i < 4; ++i)
        same_voice(&a->voice[i], &b->voice[i]);
    assert(a->mode == b->mode);
    assert(a->select == b->select);
    assert(a->lfsr == b->lfsr);
    assert(a->origin == b->origin);
    assert(a->steps == b->steps);
}

/* Every field of guest state, compared one by one. */
static void same_state(const MappyMachine *a, const MappyMachine *b)
{
    assert(a->cycles == b->cycles);
    for (size_t i = 0; i < MAPPY_REG_COUNT; ++i)
        assert(a->cpu.reg[i] == b->cpu.reg[i] &&
               a->cpu.alt[i] == b->cpu.alt[i]);
    assert(a->cpu.pc == b->cpu.pc && a->cpu.sp == b->cpu.sp);
    assert(a->cpu.psw == b->cpu.psw && a->cpu.pa == b->cpu.pa);
    assert(a->cpu.pb == b->cpu.pb && a->cpu.pc_latch == b->cpu.pc_latch);
    assert(a->cpu.mk == b->cpu.mk && a->cpu.mb == b->cpu.mb);
    assert(a->cpu.mc == b->cpu.mc && a->cpu.tm0 == b->cpu.tm0);
    assert(a->cpu.tm1 == b->cpu.tm1);
    assert(a->cpu.iff == b->cpu.iff && a->cpu.ei_delay == b->cpu.ei_delay);
    assert(a->cpu.requests == b->cpu.requests);
    assert(a->cpu.timer == b->cpu.timer);
    assert(a->cpu.prescaler == b->cpu.prescaler);
    assert(a->cpu.timer_running == b->cpu.timer_running);
    assert(a->cpu.timer_ff == b->cpu.timer_ff);
    assert(a->cpu.lines == b->cpu.lines && a->cpu.halted == b->cpu.halted);
    assert(a->buttons == b->buttons);
    assert(a->frame_target == b->frame_target);
    assert(a->frame_remainder == b->frame_remainder);
    assert(a->loaded == b->loaded && a->faulted == b->faulted);
    assert(memcmp(a->sound.command, b->sound.command,
                  sizeof(a->sound.command)) == 0);
    assert(a->sound.length == b->sound.length);
    assert(a->sound.period == b->sound.period);
    assert(a->sound.volume == b->sound.volume);
    assert(a->sound.playing == b->sound.playing);
    assert(a->sound.phase == b->sound.phase);
    /* Every retail field, current and retained, so a split cannot hide a
     * difference in the state that renders pre-origin samples. */
    for (int i = 0; i < 4; ++i)
        same_voice(&a->sound.retail.voice[i], &b->sound.retail.voice[i]);
    assert(a->sound.retail.mode == b->sound.retail.mode);
    assert(a->sound.retail.select == b->sound.retail.select);
    assert(a->sound.retail.lfsr == b->sound.retail.lfsr);
    assert(a->sound.retail.origin == b->sound.retail.origin);
    assert(a->sound.retail.steps == b->sound.retail.steps);
    assert(a->sound.retail.has_previous == b->sound.retail.has_previous);
    same_retail_state(&a->sound.retail.previous, &b->sound.retail.previous);
    assert(memcmp(a->video, b->video, sizeof(a->video)) == 0);
    assert(memcmp(a->ram, b->ram, sizeof(a->ram)) == 0);
    assert(memcmp(a->cart, b->cart, sizeof(a->cart)) == 0);
}

enum { LONG_FRAMES = 60 };

/* Trigger 1 goes on and off while every other input takes its turn. */
static uint32_t scheduled(unsigned index)
{
    uint32_t cue = index / 5 % 2 != 0 ? (uint32_t)MAPPY_INPUT_P1_T1 : 0;
    return cue | table[index / 2 % TABLE_SIZE].bit;
}

/* Two instances given the same inputs agree on every cell, pixel and sample.
 * Returns the number of frames compared. */
static unsigned check_repeatable(void)
{
    static Replay first, second;
    start(&first);
    start(&second);
    size_t total = 0;
    size_t audible = 0;
    unsigned frames = 0;
    for (unsigned i = 0; i < LONG_FRAMES; ++i) {
        frame(&first, scheduled(i));
        frame(&second, scheduled(i));
        assert(first.samples == second.samples);
        assert(memcmp(first.audio, second.audio,
                      first.samples * sizeof(first.audio[0])) == 0);
        assert(memcmp(first.pixels, second.pixels, sizeof(first.pixels)) == 0);
        same_state(&first.machine, &second.machine);
        total += first.samples;
        audible += sounding(&first);
        ++frames;
    }
    assert(audible > 0);
    assert(total == 48061);
    assert(first.machine.frame_target == 2002578);
    return frames;
}

/* mappy_run keeps the inputs of the last frame. Changing that latch before
 * running puts a press or release edge inside the compared stretch. */
static void check_split_budgets(void)
{
    enum { BUDGET = 6000 };
    static const struct {
        uint32_t before, during;
    } edges[] = {
        {0, MAPPY_INPUT_P1_T1},
        {MAPPY_INPUT_P1_T1, 0},
        {0, MAPPY_INPUT_KEY_7 | MAPPY_INPUT_P2_UP | MAPPY_INPUT_PAUSE}
    };
    static Replay replay;
    static MappyMachine from, whole, split;

    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); ++i) {
        start(&replay);
        frame(&replay, edges[i].before);
        from = replay.machine;
        from.buttons = edges[i].during;

        whole = from;
        assert(mappy_run(&whole, BUDGET).reason == MAPPY_STOP_BUDGET);
        assert(memcmp(whole.video, from.video, sizeof(from.video)) != 0);
        if (i < 2)
            assert(whole.sound.playing != from.sound.playing);

        uint64_t end = from.cycles + BUDGET;
        for (uint32_t step = 10; step <= 64; ++step) {
            split = from;
            uint64_t previous;
            do {
                previous = split.cycles;
                uint64_t left = end - split.cycles;
                uint32_t budget = left < step ? (uint32_t)left : step;
                assert(mappy_run(&split, budget).reason == MAPPY_STOP_BUDGET);
            } while (split.cycles != previous);
            same_state(&whole, &split);
        }
    }
}

static void check_reload(void)
{
    static Replay replay, fresh;
    static MappyMachine before;
    static uint8_t refused[MAPPY_IMAGE_SIZE];
    start(&replay);
    for (int i = 0; i < 3; ++i)
        frame(&replay, MAPPY_INPUT_P1_T1);
    before = replay.machine;
    assert(before.sound.playing && before.frame_remainder != 0);
    assert(before.cpu.pa != 0xff && before.buttons != 0 && before.cycles != 0);

    memcpy(refused, image, sizeof(refused));
    refused[0] = 0;
    assert(mappy_load(&replay.machine, refused, sizeof(refused)) !=
           MAPPY_LOAD_OK);
    assert(mappy_load(&replay.machine, image, sizeof(image) - 1) !=
           MAPPY_LOAD_OK);
    same_state(&replay.machine, &before);

    assert(mappy_load(&replay.machine, image, sizeof(image)) == MAPPY_LOAD_OK);
    assert(!replay.machine.frame_target && !replay.machine.frame_remainder);
    assert(!replay.machine.sound.playing && !replay.machine.sound.phase);
    assert(replay.machine.cpu.pa == 0xff && !replay.machine.buttons);
    assert(!(replay.machine.cpu.psw & (MAPPY_PSW_SK | MAPPY_PSW_L1)));
    start(&fresh);
    same_state(&replay.machine, &fresh.machine);
}

/* A command that completes during a mappy_run with no audio sink must leave
 * the following frame identical to a frame-by-frame run, including every
 * sample before the command's origin, which renders under the retained
 * previous state. The unsigned S - origin subtraction is only ever evaluated
 * behind an S >= origin test; this comparison traps an underflow under UBSan. */
static void check_no_sink_split(void)
{
    enum { BUDGET = 8000, REFERENCE_FRAMES = 3 };
    static MappyMachine run, frames;
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    static int16_t reference[REFERENCE_FRAMES * MAPPY_AUDIO_MAX_SAMPLES];
    size_t total = 0;
    size_t samples = 0;

    build_retail_firmware();

    /* The frame-by-frame reference: the same firmware run three whole frames
     * with no intermediate mappy_run. */
    start_retail(&frames);
    for (int i = 0; i < REFERENCE_FRAMES; ++i) {
        assert(mappy_run_frame(&frames, 0, reference + total,
                               MAPPY_AUDIO_MAX_SAMPLES,
                               &samples).reason == MAPPY_STOP_BUDGET);
        total += samples;
    }

    /* Frame 1, then a budget shorter than one frame with no sink, so the tone
     * completes during the run. */
    start_retail(&run);
    assert(mappy_run_frame(&run, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    uint64_t frame_start = sample_at(run.frame_target);
    assert(mappy_run(&run, BUDGET).reason == MAPPY_STOP_BUDGET);

    uint64_t origin = run.sound.retail.origin;
    assert(run.sound.retail.has_previous);
    assert(run.sound.retail.previous.origin <= frame_start);
    assert(origin > frame_start);
    uint64_t end = sample_at(run.cycles);
    assert(origin < end);
    size_t count = (size_t)(end - frame_start);
    assert(count > 0 && count <= MAPPY_AUDIO_MAX_SAMPLES);

    /* Render the interrupted frame's span across the origin. */
    mappy_sound_retail_render(&run.sound, audio, count, frame_start);
    for (size_t i = 0; i < count; ++i) {
        uint64_t at = frame_start + i;
        assert(at < total);
        assert(audio[i] == reference[at]);
        if (at < origin)
            assert(audio[i] == 0); /* silence under the retained state */
    }

    /* The following frame runs from where the no-sink run stopped. */
    uint64_t next_first = sample_at(run.cycles);
    assert(next_first == end);
    assert(mappy_run_frame(&run, 0, audio, MAPPY_AUDIO_MAX_SAMPLES,
                           &samples).reason == MAPPY_STOP_BUDGET);
    for (size_t i = 0; i < samples; ++i) {
        uint64_t at = next_first + i;
        assert(at < total);
        assert(at >= origin);
        assert(audio[i] == reference[at]);
    }
}

int main(int argc, char **argv)
{
    if (argc != 3 || !read_image(argv[1], image) ||
        !read_image(argv[2], nosound))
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
    check_cue_shape();
    check_control_is_matched();
    check_no_sound_write();
    check_other_trigger_is_silent();
    unsigned frames = check_repeatable();
    check_split_budgets();
    check_no_sink_split();
    check_reload();
    printf("replay ok inputs=%u cue=checked frames=%u\n", inputs, frames);
    return 0;
}
