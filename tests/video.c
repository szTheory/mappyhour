/* SPDX-License-Identifier: Apache-2.0 */
/* The renderer on authored scenes. Every expected picture is worked out by
 * hand from the written rule in docs/video.md and the register values chosen
 * here; none is taken from running the renderer. The glyphs are authored. */
#include "machine.h"

#include <assert.h>
#include <string.h>

enum {
    MAP = 0x1000,
    MODE = 0x1400,
    FILL = 0x1401,
    CLIP = 0x1402,
    COLOURS = 0x1403,
    W = MAPPY_SCREEN_WIDTH,
    H = MAPPY_SCREEN_HEIGHT,
    GUARD = 64,
    MODE_TEXT = 0x31,
    CODE = 0x25
};

/* An authored glyph that no mirroring and no flip leaves unchanged. Row r
 * lights the pixels of the bits set in GLYPH[r], leftmost pixel the most
 * significant bit:
 *   0 #.......   0x80      4 #...#...   0x88
 *   1 ##.....#   0xC1      5 #....#..   0x84
 *   2 #.#...#.   0xA2      6 #.....#.   0x82
 *   3 #..#.#..   0x94      7 .......#   0x01
 * It has 17 lit pixels. */
static const uint8_t GLYPH[8] = {0x80, 0xc1, 0xa2, 0x94, 0x88, 0x84, 0x82,
                                 0x01};
static const char *const GLYPH_ART[8] = {
    "#.......", "##.....#", "#.#...#.", "#..#.#..",
    "#...#...", "#....#..", "#.....#.", ".......#"};

static MappyMachine machine;
/* The renderer's buffer, with guard bytes on both sides. */
static uint8_t arena[GUARD + MAPPY_SCREEN_PIXELS + GUARD];
#define PIXELS (arena + GUARD)

static void reset(void)
{
    memset(&machine, 0, sizeof(machine));
    memset(arena, 0xaa, sizeof(arena));
}

static void put_glyph(uint8_t code)
{
    memcpy(machine.chr + (size_t)code * 8, GLYPH, sizeof(GLYPH));
    machine.chr_present = 1;
}

static void cell(size_t column, size_t row, uint8_t value)
{
    machine.video[MAP + row * 32 + column] = value;
}

static void registers(uint8_t mode, uint8_t fill, uint8_t clip,
                      uint8_t colours)
{
    machine.video[MODE] = mode;
    machine.video[FILL] = fill;
    machine.video[CLIP] = clip;
    machine.video[COLOURS] = colours;
}

static MappyRender render(void)
{
    return mappy_render(&machine, PIXELS, MAPPY_SCREEN_PIXELS);
}

static void guards_intact(void)
{
    for (size_t i = 0; i < GUARD; ++i)
        assert(arena[i] == 0xaa && arena[GUARD + MAPPY_SCREEN_PIXELS + i] ==
                                       0xaa);
}

static uint8_t at(size_t x, size_t y)
{
    return PIXELS[y * W + x];
}

/* Whether the whole untouched-buffer promise holds. */
static void untouched(void)
{
    for (size_t i = 0; i < sizeof(arena); ++i)
        assert(arena[i] == 0xaa);
}

/* One scene, worked out by hand.
 * Registers: mode 31h, 3401h = 62h (fill 2, the high nibble is not used by
 * text), 3402h = 43h (clip: 3 * 2 = 6 columns, 4 rows), 3403h = B5h
 * (foreground 11, background 5). Cell (5,3) holds the glyph's code and cell
 * (3,2) the code with its top bit set, which selects the same glyph.
 * The window shows plane x from 24 and y from 23, so the clip, which ends at
 * plane x 47 and plane y 63, covers output x 0 to 23 and y 0 to 40: 24 * 41 =
 * 984 pixels, of which 2 * 17 = 34 are lit. Everything else is the fill:
 * 42624 - 984 = 41640 pixels.
 * Cell (5,3) starts at plane (40,48): output (16,25). Cell (3,2) starts at
 * plane (24,32): output (0,9). */
static void check_scene(void)
{
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x62, 0x43, 0xb5);
    cell(5, 3, CODE);
    cell(3, 2, 0x80 | CODE);
    assert(render() == MAPPY_RENDER_OK);
    guards_intact();
    size_t fill = 0, lit = 0, text_background = 0;
    for (size_t y = 0; y < H; ++y)
        for (size_t x = 0; x < W; ++x) {
            uint8_t colour = at(x, y);
            fill += colour == 2;
            lit += colour == 11;
            text_background += colour == 5;
            /* Nothing else appears. */
            assert(colour == 2 || colour == 5 || colour == 11);
            /* Outside the clip: the fill. */
            if (x >= 24 || y >= 41)
                assert(colour == 2);
        }
    assert(fill == 41640 && lit == 34 && text_background == 950);
    /* The two glyphs, row by row; the eight rows below each are background. */
    const size_t origins[2][2] = {{16, 25}, {0, 9}};
    for (size_t i = 0; i < 2; ++i)
        for (size_t row = 0; row < 16; ++row)
            for (size_t column = 0; column < 8; ++column) {
                int on = row < 8 && GLYPH_ART[row][column] == '#';
                assert(at(origins[i][0] + column, origins[i][1] + row) ==
                       (on ? 11 : 5));
            }
    /* The corners of the text region and its neighbours. */
    assert(at(0, 0) == 5 && at(23, 40) == 5);
    assert(at(24, 0) == 2 && at(0, 41) == 2 && at(24, 41) == 2);
    /* The glyph's first row at the top left of the first cell: a lit pixel
     * at its left edge, background beside it. */
    assert(at(16, 25) == 11 && at(17, 25) == 5);
}

/* Every mode byte but 00h, 03h, 08h and 31h is refused, the buffer untouched;
 * the four are drawn. This includes each byte that differs from one of them
 * in a single bit. */
static void check_modes(void)
{
    for (unsigned mode = 0; mode < 256; ++mode) {
        reset();
        put_glyph(CODE);
        registers((uint8_t)mode, 0x62, 0x00, 0xb5);
        int supported = mode == 0x00 || mode == 0x03 || mode == 0x08 ||
                        mode == 0x31;
        if (supported) {
            assert(render() == MAPPY_RENDER_OK);
            guards_intact();
        } else {
            assert(render() == MAPPY_RENDER_UNSUPPORTED);
            untouched();
        }
    }
    /* The fill alone, in each of the three modes that draw no text. */
    for (unsigned i = 0; i < 3; ++i) {
        static const uint8_t modes[3] = {0x00, 0x08, 0x31};
        reset();
        registers(modes[i], 0x6a, 0x00, 0xb5);
        assert(render() == MAPPY_RENDER_OK);
        for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
            assert(PIXELS[p] == 10);
    }
}

int main(void)
{
    check_scene();
    check_modes();
    return 0;
}
