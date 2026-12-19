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
    MODE_TEXT_ALT = 0x39,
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

/* Sprite slot, with the entry bytes as the guest writes them: Y (bit0 tall),
 * clip and colour, X (bit0 wide), tile (bit7 half). */
static void sprite(size_t slot, uint8_t y, uint8_t colour, uint8_t x,
                   uint8_t tile)
{
    uint8_t *entry = machine.video + 0x1200 + slot * 4;
    entry[0] = y;
    entry[1] = colour;
    entry[2] = x;
    entry[3] = tile;
}

/* A sprite tile's 32 pattern bytes, at 2000h plus tile times 32. */
static void pattern(uint8_t tile, const uint8_t *bytes)
{
    memcpy(machine.video + (size_t)tile * 32, bytes, 32);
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

/* The output position of the top left of map cell (column, row), the window
 * starting at plane position (24, 23). A cell left of column 3 or above row 1
 * starts outside it (the arithmetic wraps and is only used for cells inside). */
static size_t out_x(size_t column) { return column * 8 - 24; }
static size_t out_y(size_t row) { return row * 16 - 23; }

/* The colour of a cell's last pixel row, first column: text background where
 * the cell shows text, the fill where it does not. */
static uint8_t cell_floor(size_t column, size_t row)
{
    return at(out_x(column), out_y(row) + 15);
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

/* Every mode byte but 00h, 03h, 08h, 31h and 39h is refused, the buffer
 * untouched; the five are drawn. This includes each byte that differs from one
 * of them in a single bit. */
static void check_modes(void)
{
    for (unsigned mode = 0; mode < 256; ++mode) {
        reset();
        put_glyph(CODE);
        registers((uint8_t)mode, 0x62, 0x00, 0xb5);
        int supported = mode == 0x00 || mode == 0x03 || mode == 0x08 ||
                        mode == 0x31 || mode == 0x39;
        if (supported) {
            assert(render() == MAPPY_RENDER_OK);
            guards_intact();
        } else {
            assert(render() == MAPPY_RENDER_UNSUPPORTED);
            untouched();
        }
    }
    /* The fill alone, in each of the four modes that draw no text at an
     * empty clip. */
    for (unsigned i = 0; i < 4; ++i) {
        static const uint8_t modes[4] = {0x00, 0x08, 0x31, 0x39};
        reset();
        registers(modes[i], 0x6a, 0x00, 0xb5);
        assert(render() == MAPPY_RENDER_OK);
        for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
            assert(PIXELS[p] == 10);
    }
}

/* 39h is 31h with bit 3 set. MAME ignores that bit, so the two bytes must
 * render the same scene byte for byte; the retail game writes 39h for one
 * frame during a transition. The scene covers text inside the clip,
 * semi-graphics outside it and both sprite forms. */
static void check_text_alt(void)
{
    static uint8_t expected[MAPPY_SCREEN_PIXELS];
    static const uint8_t PATTERN[32] = {
        0xff, 0x00, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00,
        0xff, 0x00, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00,
        0xff, 0x00, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00,
        0xff, 0x00, 0xff, 0x00, 0xff, 0x00, 0xff, 0x00};
    for (int pass = 0; pass < 2; ++pass) {
        reset();
        put_glyph(CODE);
        pattern(1, PATTERN);
        registers(pass == 0 ? MODE_TEXT : MODE_TEXT_ALT, 0x62, 0x43, 0xb5);
        cell(5, 3, CODE);
        cell(3, 2, 0x80 | CODE);
        sprite(0, 0x40, 3, 0x20, 1);
        sprite(32, 0x50, 4, 0x30, 1);
        assert(render() == MAPPY_RENDER_OK);
        guards_intact();
        if (pass == 0)
            memcpy(expected, PIXELS, sizeof(expected));
        else
            assert(memcmp(expected, PIXELS, sizeof(expected)) == 0);
    }
}


/* The clip, by hand. 3402h = 95h: low nibble 5 gives 10 columns (0 to 9),
 * high nibble 9 gives 9 rows (0 to 8). Fill 2, text colours 11 on 5. The cell
 * holding the glyph is (9,8), the last column and the last row of the clip.
 * Cells beyond either limit by one show the fill; the others in the clip show
 * the text background even when blank. */
static void check_clip(void)
{
    static const struct {
        uint8_t clip;
        size_t columns, rows;
    } clips[] = {{0x95, 10, 9}, {0x96, 12, 9}, {0xa5, 10, 10},
                 {0x94, 8, 9}, {0x85, 10, 8}};
    for (size_t i = 0; i < sizeof(clips) / sizeof(clips[0]); ++i) {
        for (size_t row = 1; row < 15; ++row)
            for (size_t column = 3; column < 27; ++column) {
                reset();
                put_glyph(CODE);
                registers(MODE_TEXT, 0x62, clips[i].clip, 0xb5);
                assert(render() == MAPPY_RENDER_OK);
                guards_intact();
                int text = column < clips[i].columns && row < clips[i].rows;
                assert(cell_floor(column, row) == (text ? 5 : 2));
            }
        /* The glyph in the last cell of the clip draws; one beyond is a semi
         * cell, drawn in the graphics foreground (6 here), not text. The byte
         * 25h lights blocks 2, 5 and 7. */
        reset();
        put_glyph(CODE);
        registers(MODE_TEXT, 0x62, clips[i].clip, 0xb5);
        cell(clips[i].columns - 1, clips[i].rows - 1, CODE);
        assert(render() == MAPPY_RENDER_OK);
        size_t x = out_x(clips[i].columns - 1), y = out_y(clips[i].rows - 1);
        if (clips[i].columns - 1 >= 3 && clips[i].rows - 1 >= 1) {
            assert(at(x, y) == 11 && at(x + 1, y) == 5 && at(x, y + 15) == 5);
        }
        reset();
        put_glyph(CODE);
        registers(MODE_TEXT, 0x62, clips[i].clip, 0xb5);
        cell(clips[i].columns, clips[i].rows - 1, CODE);
        assert(render() == MAPPY_RENDER_OK);
        x = out_x(clips[i].columns);
        y = out_y(clips[i].rows - 1);
        assert(at(x, y) == 2 && at(x, y + 4) == 6);
        assert(at(x + 4, y + 8) == 6 && at(x + 4, y + 12) == 6);
    }
    /* An empty clip draws no text, whatever its other nibble. */
    static const uint8_t empty[] = {0x00, 0x0f, 0xf0, 0x01, 0x10};
    for (size_t i = 0; i < sizeof(empty); ++i) {
        reset();
        put_glyph(CODE);
        registers(MODE_TEXT, 0x62, empty[i], 0xb5);
        assert(render() == MAPPY_RENDER_OK);
        for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
            assert(PIXELS[p] == 2);
    }
    /* The largest clip draws columns 0 to 29 and rows 0 to 14. Visible, that
     * is columns 3 to 26 (output x 0 to 191) and rows 1 to 14 (output y 0 to
     * 216); the last row, 15, is the fill (output y 217 to 221). */
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x62, 0xff, 0xb5);
    assert(render() == MAPPY_RENDER_OK);
    for (size_t y = 0; y < H; ++y)
        for (size_t x = 0; x < W; ++x)
            assert(at(x, y) == (y < 217 ? 5 : 2));
}

/* The edges of the window, by hand, with the largest clip. The glyph is in
 * cell (3,1), which starts at plane y 16: only its rows from plane y 23 on
 * show, which is glyph row 7 (0x01: only the rightmost pixel lit) at output
 * y 0 and then the eight background rows. It is also in the last visible
 * column and the last text row: cell (26,14), plane x 208 to 215 and y 224 to
 * 239, output x 184 to 191 and y 201 to 216. Nothing is written outside the
 * window. */
static void check_edges(void)
{
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x62, 0xff, 0xb5);
    cell(3, 1, CODE);
    cell(26, 14, CODE);
    cell(3, 0, CODE); /* a row that is never visible */
    cell(0, 5, CODE); /* columns that are never visible */
    cell(29, 5, CODE);
    assert(render() == MAPPY_RENDER_OK);
    guards_intact();
    assert(at(7, 0) == 11);
    for (size_t x = 0; x < 7; ++x)
        assert(at(x, 0) == 5);
    for (size_t y = 1; y < 9; ++y)
        for (size_t x = 0; x < 8; ++x)
            assert(at(x, y) == 5);
    assert(at(184, 201) == 11 && at(185, 201) == 5);
    /* Glyph row 6 is 0x82, bit 1, so pixel 6 is lit: x 190. Row 7 is 0x01,
     * bit 0, so pixel 7 is lit: x 191. */
    assert(at(190, 207) == 11 && at(191, 207) == 5);
    assert(at(191, 208) == 11 && at(190, 208) == 5);
    assert(at(184, 216) == 5 && at(191, 216) == 5);
    /* The first row 7 of the glyph, 0x01: pixel 7 only. */
    size_t lit = 0;
    for (size_t y = 0; y < H; ++y)
        for (size_t x = 0; x < W; ++x)
            lit += at(x, y) == 11;
    /* Rows 7 of the first cell: 1 lit pixel. The last cell shows all 17. The
     * three cells that are not visible, or are visible only in part of a
     * cell that is not there, add nothing: cell (3,0) is wholly above the
     * window, cells (0,5) and (29,5) wholly beside it. */
    assert(lit == 1 + 17);
}

/* Colours: exchanging the nibbles of 3403h exchanges them in every cell, and
 * the text background is its own nibble, not the fill's. */
static void check_colours(void)
{
    for (unsigned colours = 0; colours < 256; colours += 17) {
        reset();
        put_glyph(CODE);
        registers(MODE_TEXT, 0x6a, 0x43, (uint8_t)colours);
        cell(5, 3, CODE);
        assert(render() == MAPPY_RENDER_OK);
        uint8_t foreground = (uint8_t)(colours >> 4);
        uint8_t background = (uint8_t)(colours & 15);
        assert(at(16, 25) == foreground && at(17, 25) == background);
        assert(at(16, 40) == background && at(0, 0) == background);
        assert(at(24, 0) == 10 && at(0, 41) == 10); /* fill 10, not nibble 6 */
    }
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x00, 0x43, 0xb5);
    cell(5, 3, CODE);
    assert(render() == MAPPY_RENDER_OK);
    assert(at(24, 0) == 0 && at(0, 0) == 5 && at(16, 25) == 11);
}

/* Without a character ROM, text is refused and the buffer untouched; an empty
 * clip needs none. */
static void check_chr(void)
{
    reset();
    registers(MODE_TEXT, 0x62, 0x43, 0xb5);
    assert(render() == MAPPY_RENDER_UNSUPPORTED);
    untouched();
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    assert(render() == MAPPY_RENDER_OK);
    for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
        assert(PIXELS[p] == 2);
}

/* One 16 by 16 sprite over text, by hand. The registers are those of
 * check_scene: mode 31h, fill 2, clip 43h (6 columns, 4 rows), text 11 on 5.
 * Cell (3, 2) holds the glyph, so it starts at output (0, 9). The sprite is
 * slot 0 with Y 1Eh, colour 7 (clip 0), X 1Ch, tile 0. Its pixels land at
 * plane (X - 4 + bit, Y + 2 + row), so the tile's first pixel is at plane
 * (24, 32), output (0, 9). The authored tile lights one pixel per row, at
 * x = row: a diagonal from output (0, 9) to (15, 24). A clear sprite bit shows
 * the glyph or its background beneath; a set bit covers both with colour 7. */
static void check_sprite(void)
{
    static const uint8_t diagonal[32] = {
        0x84, 0x00, 0x00, 0x00,   /* rows 0, 1: x 0, 1 */
        0x21, 0x00, 0x00, 0x00,   /* rows 2, 3: x 2, 3 */
        0x00, 0x84, 0x00, 0x00,   /* rows 4, 5: x 4, 5 */
        0x00, 0x21, 0x00, 0x00,   /* rows 6, 7: x 6, 7 */
        0x00, 0x00, 0x84, 0x00,   /* rows 8, 9: x 8, 9 */
        0x00, 0x00, 0x21, 0x00,   /* rows 10, 11: x 10, 11 */
        0x00, 0x00, 0x00, 0x84,   /* rows 12, 13: x 12, 13 */
        0x00, 0x00, 0x00, 0x21};  /* rows 14, 15: x 14, 15 */
    static uint8_t beneath[MAPPY_SCREEN_PIXELS];
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x62, 0x43, 0xb5);
    cell(3, 2, CODE);
    assert(render() == MAPPY_RENDER_OK);
    memcpy(beneath, PIXELS, sizeof(beneath));
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x62, 0x43, 0xb5);
    cell(3, 2, CODE);
    pattern(0, diagonal);
    sprite(0, 0x1e, 0x07, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    guards_intact();
    for (size_t row = 0; row < 16; ++row)
        assert(at(row, 9 + row) == 7);
    /* A set bit covers a lit glyph pixel and a text background one; a clear
     * bit leaves each as it was. (0, 9) and (0, 10) are lit glyph pixels,
     * (1, 9) a glyph background one, and row 8 is below the glyph, so (8, 17)
     * is the cell's background. */
    assert(beneath[9 * W + 0] == 11 && at(0, 9) == 7);
    assert(beneath[10 * W + 0] == 11 && at(0, 10) == 11);
    assert(beneath[9 * W + 1] == 5 && at(1, 9) == 5);
    assert(beneath[17 * W + 8] == 5 && at(8, 17) == 7);
    assert(beneath[17 * W + 9] == 5 && at(9, 17) == 5);
    /* One pixel past the sprite's box and one row above it are untouched. */
    assert(at(16, 9) == beneath[9 * W + 16]);
    assert(at(0, 8) == beneath[8 * W + 0]);
    /* A sprite whose X is below 4 draws nothing at all. */
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x62, 0x43, 0xb5);
    cell(3, 2, CODE);
    pattern(0, diagonal);
    sprite(0, 0x1e, 0x07, 0x02, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    assert(memcmp(PIXELS, beneath, MAPPY_SCREEN_PIXELS) == 0);
}

/* Sprite shape variants, each alone on the fill (clip 0), by hand. The solid
 * patterns make the drawn box visible; the half patterns make the dropped
 * quadrants visible. */
static const uint8_t SOLID[32] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
/* Bytes 0 and 1 are the left eight pixels of a row pair; bytes 2 and 3 the
 * right eight. */
static const uint8_t LEFT_HALF[32] = {
    0xff, 0xff, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00,
    0xff, 0xff, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00,
    0xff, 0xff, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00,
    0xff, 0xff, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00};
static const uint8_t RIGHT_HALF[32] = {
    0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0xff, 0xff,
    0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0xff, 0xff,
    0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0xff, 0xff,
    0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0xff, 0xff};
/* The first 16 bytes are the top eight rows, the last 16 the bottom eight. */
static const uint8_t TOP_HALF[32] = {
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t BOTTOM_HALF[32] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

static void all_colour(uint8_t colour)
{
    for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
        assert(PIXELS[p] == colour);
}

static void all_fill(void) { all_colour(2); }

/* Exactly the box [x0, x1) by [y0, y1) is colour, the rest is fill. */
static void box_fill(size_t x0, size_t y0, size_t x1, size_t y1,
                     uint8_t colour, uint8_t fill)
{
    for (size_t y = 0; y < H; ++y)
        for (size_t x = 0; x < W; ++x) {
            uint8_t want = (x >= x0 && x < x1 && y >= y0 && y < y1)
                               ? colour : fill;
            assert(at(x, y) == want);
        }
}

static void box(size_t x0, size_t y0, size_t x1, size_t y1, uint8_t colour)
{
    box_fill(x0, y0, x1, y1, colour, 2);
}

static void check_sprite_shapes(void)
{
    /* Wide: the second tile at X + 16, a 32 by 16 box. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(8, SOLID);
    sprite(0, 0x1e, 0x07, 0x1d, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 32, 25, 7);
    /* Tall: the second tile at Y + 16, a 16 by 32 box. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(1, SOLID);
    sprite(0, 0x1f, 0x07, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 16, 41, 7);
    /* Wide and tall together: four tiles, a 32 by 32 box. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(8, SOLID);
    pattern(1, SOLID);
    pattern(9, SOLID);
    sprite(0, 0x1f, 0x07, 0x1d, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 32, 41, 7);
    /* A half sprite with tile bit 6 clear drops only the right half: the left
     * eight columns, full height. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, LEFT_HALF);
    sprite(0, 0x1e, 0x07, 0x1c, 0x80);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 8, 25, 7);
    /* With the wide bit it shifts left by 8 and keeps the right half. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, RIGHT_HALF);
    sprite(0, 0x1e, 0x07, 0x1d, 0x80);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 8, 25, 7);
    /* With tile bit 6 set and no tall bit it keeps the top left eight by
     * eight, from the top half of the tile. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0x40, TOP_HALF);
    sprite(0, 0x1e, 0x07, 0x1c, 0xc0);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 8, 17, 7);
    /* With tile bit 6 and the tall bit it shifts up by 8 and keeps the bottom
     * left, from the bottom half of the tile. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0x40, BOTTOM_HALF);
    sprite(0, 0x1f, 0x07, 0x1c, 0xc0);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 8, 17, 7);
    /* The clip skips two rows per step: clip 2 starts at output row 13. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    sprite(0, 0x1e, 0x27, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 13, 16, 25, 7);
    /* A clip of 8 starts past the tile: nothing is drawn. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    sprite(0, 0x1e, 0x87, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    all_fill();
    /* A tall sprite's lower half takes the clip's low three bits: clip 10
     * draws nothing above and skips four rows of the lower tile. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(1, SOLID);
    sprite(0, 0x1f, 0xa7, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 29, 16, 41, 7);
    /* A later entry draws over an earlier one. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    sprite(0, 0x1e, 0x07, 0x1c, 0x00);
    sprite(1, 0x1e, 0x09, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 16, 25, 9);
    /* X below 4 is not drawn; the wide second tile still is, shifted. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(8, SOLID);
    sprite(0, 0x1e, 0x07, 0x03, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 6, 25, 7);
    /* X of 4 is drawn: its second tile reaches two pixels further right. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(8, SOLID);
    sprite(0, 0x1e, 0x07, 0x05, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 8, 25, 7);
    /* Y near the bottom wraps at 8 bits: the tall second tile appears at the
     * top of the window. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(1, SOLID);
    sprite(0, 0xfb, 0x07, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 0, 16, 5, 7);
    /* Y of zero is skipped even when the tall bit would put the second tile
     * in the window. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(1, SOLID);
    sprite(0, 0x01, 0x07, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    all_fill();
    /* A zero colour nibble is skipped; drawn, it would write colour 0. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    sprite(0, 0x1e, 0xf0, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    all_fill();
}

/* Semi-graphics, by hand. The fill byte 93h gives graphics foreground 9 and
 * fill 3. A map byte outside the text clip lights eight 4 by 4 blocks: bit 7
 * at the cell's top left, bit 6 to its right, then the next row, down to bit 0
 * at the bottom right. Cell (3, 2) starts at output (0, 9). */
static void check_semi(void)
{
    reset();
    registers(MODE_TEXT, 0x93, 0x00, 0xb5);
    cell(3, 2, 0xff);
    assert(render() == MAPPY_RENDER_OK);
    box_fill(0, 9, 8, 25, 9, 3);
    /* Each bit alone lights its block. */
    for (size_t bit = 0; bit < 8; ++bit) {
        reset();
        registers(MODE_TEXT, 0x93, 0x00, 0xb5);
        cell(3, 2, (uint8_t)(0x80u >> bit));
        assert(render() == MAPPY_RENDER_OK);
        size_t block_x = bit % 2, block_y = bit / 2;
        for (size_t by = 0; by < 4; ++by)
            for (size_t bx = 0; bx < 2; ++bx)
                for (size_t dy = 0; dy < 4; ++dy)
                    for (size_t dx = 0; dx < 4; ++dx) {
                        int lit = bx == block_x && by == block_y;
                        assert(at(bx * 4 + dx, 9 + by * 4 + dy) ==
                               (lit ? 9 : 3));
                    }
    }
    /* A zero byte draws nothing. */
    reset();
    registers(MODE_TEXT, 0x93, 0x00, 0xb5);
    assert(render() == MAPPY_RENDER_OK);
    all_colour(3);
    /* A cell inside the clip is text, not semi; one outside is semi. */
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x93, 0x43, 0xb5);
    cell(3, 2, 0xff);
    cell(6, 3, 0xff);
    assert(render() == MAPPY_RENDER_OK);
    assert(at(0, 9) == 5);
    assert(at(24, 25) == 9);
    /* The map row that straddles the top of the window shows only its lower
     * blocks: cell (3, 1) starts at output -7, so bit 3's block at local row 2
     * is visible at output row 1. Cell (3, 15) starts at 217 and shows its top
     * blocks. */
    reset();
    registers(MODE_TEXT, 0x93, 0x00, 0xb5);
    cell(3, 1, 0x08);
    assert(render() == MAPPY_RENDER_OK);
    assert(at(0, 1) == 9 && at(0, 0) == 3);
    reset();
    registers(MODE_TEXT, 0x93, 0x00, 0xb5);
    cell(3, 15, 0x80);
    assert(render() == MAPPY_RENDER_OK);
    assert(at(0, 217) == 9 && at(0, 221) == 3);
}

/* The two-colour lookup tables, public MAME facts, copied here so the test
 * looks up its own expectations. Entry 0 is never reached: a zero colour
 * skips the sprite before the table. */
static const uint8_t TWO_0[16] = {0, 15, 12, 13, 10, 11, 8, 9,
                                  6, 7,  4,  5,  2,  3,  1, 1};
static const uint8_t TWO_1[16] = {0, 1, 8, 11, 2, 3, 10, 9,
                                  4, 5, 12, 13, 6, 7, 14, 15};

static void check_two_colour(void)
{
    /* A wide two-colour sprite overdraws: the second tile, in the table's
     * colour, is drawn at the same 16 by 16 place, not at X + 16. */
    for (size_t slot = 32; slot < 64; slot += 16) {
        const uint8_t *table = (slot & 0x10) ? TWO_1 : TWO_0;
        for (unsigned colour = 1; colour < 16; ++colour) {
            reset();
            registers(MODE_TEXT, 0x62, 0x00, 0xb5);
            pattern(0, SOLID);
            pattern(8, SOLID);
            sprite(slot, 0x1e, (uint8_t)colour, 0x1d, 0x00);
            assert(render() == MAPPY_RENDER_OK);
            box(0, 9, 16, 25, table[colour]);
        }
    }
    /* Tall and wide-and-tall overdraw the same way. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(1, SOLID);
    sprite(32, 0x1f, 0x02, 0x1c, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 16, 25, TWO_0[2]);
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(9, SOLID);
    sprite(32, 0x1f, 0x02, 0x1d, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 16, 25, TWO_0[2]);
    /* A half two-colour sprite clears the wide and tall bits, so only the
     * base tile draws: the base colour, one quadrant. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, LEFT_HALF);
    sprite(32, 0x1e, 0x02, 0x1d, 0x80);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 8, 25, 2);
    /* The second tile is tile ^ 8, not the base tile again: tile 0 lights
     * (0, 9) in the base colour, tile 8 lights (1, 9) in the table's. */
    static const uint8_t ONE_AT_0[32] = {0x80};
    static const uint8_t ONE_AT_1[32] = {0x40};
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, ONE_AT_0);
    pattern(8, ONE_AT_1);
    sprite(32, 0x1e, 0x02, 0x1d, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    assert(at(0, 9) == 2 && at(1, 9) == TWO_0[2]);
    /* The clip applies to both draws. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(8, SOLID);
    sprite(32, 0x1e, 0x27, 0x1d, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 13, 16, 25, TWO_0[7]);
    /* A later two-colour sprite draws over an earlier ordinary one. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    pattern(0, SOLID);
    pattern(8, SOLID);
    sprite(31, 0x1e, 0x07, 0x1c, 0x00);
    sprite(32, 0x1e, 0x02, 0x1d, 0x00);
    assert(render() == MAPPY_RENDER_OK);
    box(0, 9, 16, 25, TWO_0[2]);
}

/* The scenes the retired guards no longer refuse: a regular sprite, a
 * two-colour sprite, a hidden sprite and a semi-graphics cell all draw. The
 * refusals that remain are checked in check_modes, check_chr and
 * check_properties. */
static void check_guards(void)
{
    static const uint8_t active[] = {0x02, 0x01, 0x00, 0x00};
    /* A regular sprite is drawn now. This one's X is below 4, so it changes no
     * pixel, but the scene is accepted. */
    reset();
    registers(MODE_TEXT, 0x62, 0x00, 0xb5);
    memcpy(machine.video + 0x1200, active, 4);
    assert(render() == MAPPY_RENDER_OK);
    /* MAME draws indices 32 to 63 and 96 to 127 in two-colour mode when mode
     * bit 5 is set, and mode 31h sets it. Those sprites draw now. */
    for (size_t slot = 32; slot < 128; slot += 64) {
        reset();
        registers(MODE_TEXT, 0x62, 0x00, 0xb5);
        memcpy(machine.video + 0x1200 + slot * 4, active, 4);
        assert(render() == MAPPY_RENDER_OK);
    }
    /* A sprite that is not drawn: no colour nibble, or no Y beyond the tall
     * bit. Such a slot is not a two-colour sprite either. */
    static const uint8_t hidden[][4] = {
        {0x02, 0xf0, 0x40, 0x07}, {0x01, 0x01, 0x40, 0x07},
        {0x00, 0x0f, 0x40, 0x07}};
    for (size_t i = 0; i < sizeof(hidden) / sizeof(hidden[0]); ++i) {
        reset();
        registers(MODE_TEXT, 0x62, 0x00, 0xb5);
        memcpy(machine.video + 0x1200 + 32 * 4, hidden[i], 4);
        assert(render() == MAPPY_RENDER_OK);
    }
    /* Sprites are off in the modes without the sprite bit, so the two-colour
     * guard does not apply there. */
    static const uint8_t plain[] = {0x00, 0x03, 0x08};
    for (size_t i = 0; i < sizeof(plain); ++i) {
        reset();
        registers(plain[i], 0x62, 0x00, 0xb5);
        memcpy(machine.video + 0x1200 + 32 * 4, active, 4);
        assert(render() == MAPPY_RENDER_OK);
    }
    /* A map byte outside the text clip is a semi-graphics cell where it is
     * visible: columns 3 to 26 and rows 1 to 15 of the map. Every cell, one
     * at a time, with an empty clip. Bit 7 lights the top left block. */
    for (size_t row = 0; row < 16; ++row)
        for (size_t column = 0; column < 32; ++column) {
            reset();
            put_glyph(CODE);
            registers(MODE_TEXT, 0x62, 0x00, 0xb5);
            cell(column, row, 0x80);
            assert(render() == MAPPY_RENDER_OK);
            int inside = column >= 3 && column <= 26 && row >= 1;
            int full = inside && row >= 2 && row <= 14;
            if (full)
                assert(at(out_x(column), out_y(row)) == 6);
            else if (!inside)
                for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
                    assert(PIXELS[p] == 2);
        }
    /* Inside the clip the byte is a glyph: fine. */
    reset();
    put_glyph(CODE);
    registers(MODE_TEXT, 0x62, 0x43, 0xb5);
    cell(4, 2, 0xff);
    assert(render() == MAPPY_RENDER_OK);
    /* Text in the modes that do not verify it. */
    static const uint8_t no_text[] = {0x00, 0x03, 0x08};
    for (size_t i = 0; i < sizeof(no_text); ++i) {
        reset();
        put_glyph(CODE);
        registers(no_text[i], 0x62, 0x11, 0xb5);
        assert(render() == MAPPY_RENDER_UNSUPPORTED);
        untouched();
    }
}

/* The independent derivation: a 256 by 256 plane first, then the crop. Sprites
 * are derived pixel by pixel from the written rule, separately from the
 * renderer's part-based drawing. */
static void model_pixel(uint8_t plane[256][256], int x, int y, uint8_t colour)
{
    if (x >= 0 && x < 256 && y >= 0 && y < 256)
        plane[y][x] = colour;
}

static void model_tile(const MappyMachine *m, uint8_t plane[256][256],
                       uint8_t x, uint8_t y, uint8_t tile, uint8_t colour,
                       int left, int right, int top, int bottom, uint8_t clip)
{
    const uint8_t *pat = m->video + (size_t)(tile & 0x7f) * 32;
    y = (uint8_t)(y + clip * 2);
    for (int j = clip * 4; j < 32; j += 4, y = (uint8_t)(y + 2)) {
        if (!((top && j < 16) || (bottom && j >= 16)))
            continue;
        for (int b = 0; b < 4; ++b) {
            if ((b < 2 && !left) || (b >= 2 && !right))
                continue;
            uint8_t base = (uint8_t)(x + b * 4);
            if (base < 4)
                continue;
            for (int row = 0; row < 2; ++row) {
                uint8_t nib = row ? (uint8_t)(pat[j + b] & 0x0f)
                                  : (uint8_t)(pat[j + b] >> 4);
                for (int bit = 0; bit < 4; ++bit)
                    if (nib & (0x8u >> bit))
                        model_pixel(plane, (int)base - 4 + bit,
                                    (int)y + 2 + row, colour);
            }
        }
    }
}

static void model_sprites(const MappyMachine *m, uint8_t plane[256][256])
{
    for (size_t i = 0; i < 128; ++i) {
        const uint8_t *e = m->video + 0x1200 + i * 4;
        uint8_t sy = e[0] & 0xfe;
        int y32 = e[0] & 1;
        uint8_t clip = e[1] >> 4;
        uint8_t colour = e[1] & 0x0f;
        uint8_t sx = e[2] & 0xfe;
        int x32 = e[2] & 1;
        uint8_t tile = e[3] & 0x7f;
        int half = e[3] & 0x80;
        int left = 1, right = 1, top = 1, bottom = 1;
        if (colour == 0 || sy == 0)
            continue;
        if (half) {
            if (tile & 0x40) {
                if (y32) {
                    sy = (uint8_t)(sy - 8);
                    top = 0;
                    y32 = 0;
                } else {
                    bottom = 0;
                }
            }
            if (x32) {
                sx = (uint8_t)(sx - 8);
                left = 0;
                x32 = 0;
            } else {
                right = 0;
            }
        }
        uint8_t nx = (uint8_t)(sx + 16);
        uint8_t ny = (uint8_t)(sy + 16);
        if ((m->video[MODE] & 0x20) && (i & 0x20)) {
            model_tile(m, plane, sx, sy, tile, colour, left, right, top,
                       bottom, clip);
            if (x32 || y32) {
                uint8_t mapped = (i & 0x10) ? TWO_1[colour] : TWO_0[colour];
                uint8_t second = (uint8_t)(tile ^ (8 * x32 + y32));
                model_tile(m, plane, sx, sy, second, mapped, left, right, top,
                           bottom, clip);
            }
        } else {
            model_tile(m, plane, sx, sy, tile, colour, left, right, top,
                       bottom, clip);
            if (x32)
                model_tile(m, plane, nx, sy, (uint8_t)(tile | 8), colour, 1, 1,
                           top, bottom, clip);
            if (y32) {
                clip = (clip & 0x08) ? (uint8_t)(clip & 0x07) : 0;
                model_tile(m, plane, sx, ny, (uint8_t)(tile | 1), colour, left,
                           right, 1, 1, clip);
                if (x32)
                    model_tile(m, plane, nx, ny, (uint8_t)(tile | 9), colour,
                               1, 1, 1, 1, clip);
            }
        }
    }
}

static void model(const MappyMachine *m, uint8_t *out)
{
    static uint8_t plane[256][256];
    uint8_t fill = m->video[FILL] & 15;
    uint8_t clip = m->video[CLIP];
    uint8_t fg = (uint8_t)(m->video[COLOURS] >> 4);
    uint8_t bg = m->video[COLOURS] & 15;
    for (size_t y = 0; y < 256; ++y)
        for (size_t x = 0; x < 256; ++x)
            plane[y][x] = fill;
    size_t columns = (size_t)(clip & 15) * 2;
    size_t rows = (size_t)(clip >> 4);
    for (size_t row = 0; row < rows; ++row)
        for (size_t column = 0; column < columns; ++column) {
            size_t code = m->video[MAP + row * 32 + column] & 0x7f;
            for (size_t y = 0; y < 16; ++y)
                for (size_t x = 0; x < 8; ++x) {
                    int lit = y < 8 &&
                              ((m->chr[code * 8 + y] >> (7 - x)) & 1);
                    plane[row * 16 + y][column * 8 + x] = lit ? fg : bg;
                }
        }
    /* Semi-graphics outside the text clip: eight 4 by 4 blocks per cell, the
     * graphics foreground from the high nibble of 3401h. */
    uint8_t graphics = (uint8_t)(m->video[FILL] >> 4);
    for (size_t row = 0; row < 16; ++row)
        for (size_t column = 0; column < 32; ++column) {
            if (column < columns && row < rows)
                continue;
            uint8_t data = m->video[MAP + row * 32 + column];
            for (size_t by = 0; by < 4; ++by)
                for (size_t bx = 0; bx < 2; ++bx)
                    if (data & (0x80u >> (by * 2 + bx)))
                        for (size_t dy = 0; dy < 4; ++dy)
                            for (size_t dx = 0; dx < 4; ++dx)
                                plane[row * 16 + by * 4 + dy]
                                     [column * 8 + bx * 4 + dx] = graphics;
        }
    model_sprites(m, plane);
    for (size_t y = 0; y < H; ++y)
        for (size_t x = 0; x < W; ++x)
            out[y * W + x] = plane[23 + y][24 + x];
}

static uint32_t random_state = 0x2545f491u;
static uint8_t random_byte(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return (uint8_t)(random_state >> 11);
}

/* Random text, semi-graphics and sprite scenes, including two-colour sprites,
 * equal the plane model, never leave the window, never use a colour above 15,
 * and leave the machine as it was. Random video memory of any mode only ever
 * says OK or UNSUPPORTED. */
static void check_properties(void)
{
    static uint8_t expected[MAPPY_SCREEN_PIXELS];
    static MappyMachine before;
    for (unsigned round = 0; round < 300; ++round) {
        reset();
        for (size_t i = 0; i < sizeof(machine.chr); ++i)
            machine.chr[i] = random_byte();
        machine.chr_present = 1;
        for (size_t i = 0; i < 0x1400; ++i)
            machine.video[i] = random_byte();
        registers(MODE_TEXT, random_byte(), random_byte(), random_byte());
        before = machine;
        assert(render() == MAPPY_RENDER_OK);
        guards_intact();
        model(&machine, expected);
        assert(memcmp(PIXELS, expected, MAPPY_SCREEN_PIXELS) == 0);
        for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
            assert(PIXELS[p] < 16);
        assert(memcmp(&before, &machine, sizeof(machine)) == 0);
    }
    unsigned drawn = 0, refused = 0;
    for (unsigned round = 0; round < 3000; ++round) {
        reset();
        for (size_t i = 0; i < sizeof(machine.video); ++i)
            machine.video[i] = random_byte();
        for (size_t i = 0; i < sizeof(machine.chr); ++i)
            machine.chr[i] = random_byte();
        machine.chr_present = random_byte() & 1;
        if (round & 1) {
            static const uint8_t listed[] = {0x00, 0x03, 0x08, 0x31};
            machine.video[MODE] = listed[random_byte() & 3];
            if (random_byte() & 1)
                machine.video[CLIP] = 0;
            if (random_byte() & 1)
                memset(machine.video + MAP, 0, 0x200);
            for (size_t slot = 0; slot < 128; ++slot)
                if (random_byte() & 3)
                    machine.video[0x1201 + slot * 4] &= 0xf0;
        }
        before = machine;
        MappyRender result = render();
        assert(result == MAPPY_RENDER_OK || result == MAPPY_RENDER_UNSUPPORTED);
        if (result == MAPPY_RENDER_OK) {
            ++drawn;
            guards_intact();
            for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
                assert(PIXELS[p] < 16);
        } else {
            ++refused;
            untouched();
        }
        assert(memcmp(&before, &machine, sizeof(machine)) == 0);
    }
    assert(drawn > 100 && refused > 100);
}

int main(void)
{
    check_scene();
    check_modes();
    check_text_alt();
    check_clip();
    check_edges();
    check_colours();
    check_chr();
    check_sprite();
    check_sprite_shapes();
    check_semi();
    check_two_colour();
    check_guards();
    check_properties();
    return 0;
}
