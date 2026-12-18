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
        /* The glyph in the last cell of the clip draws; one beyond is
         * refused as a cell this renderer does not build. */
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
        assert(render() == MAPPY_RENDER_UNSUPPORTED);
        untouched();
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

/* The guards that the next plans retire: a scene that needs a sprite or a
 * semi-graphics cell, or text in a mode that does not verify it, is refused
 * with the buffer untouched. */
static void check_guards(void)
{
    static const uint8_t sprites[][4] = {
        {0x02, 0x01, 0x00, 0x00}, {0xfe, 0x0f, 0x10, 0x80},
        {0x03, 0x01, 0x00, 0x00}};
    for (size_t i = 0; i < sizeof(sprites) / sizeof(sprites[0]); ++i)
        for (size_t slot = 0; slot < 128; slot += 127) {
            reset();
            registers(MODE_TEXT, 0x62, 0x00, 0xb5);
            memcpy(machine.video + 0x1200 + slot * 4, sprites[i], 4);
            assert(render() == MAPPY_RENDER_UNSUPPORTED);
            untouched();
        }
    /* A sprite that is not drawn: no colour nibble, or no Y beyond the tall
     * bit. */
    static const uint8_t hidden[][4] = {
        {0x02, 0xf0, 0x40, 0x07}, {0x01, 0x01, 0x40, 0x07},
        {0x00, 0x0f, 0x40, 0x07}};
    for (size_t i = 0; i < sizeof(hidden) / sizeof(hidden[0]); ++i) {
        reset();
        registers(MODE_TEXT, 0x62, 0x00, 0xb5);
        memcpy(machine.video + 0x1200 + 7 * 4, hidden[i], 4);
        assert(render() == MAPPY_RENDER_OK);
    }
    /* Sprites are off in the modes without the sprite bit. */
    static const uint8_t plain[] = {0x00, 0x03, 0x08};
    for (size_t i = 0; i < sizeof(plain); ++i) {
        reset();
        registers(plain[i], 0x62, 0x00, 0xb5);
        memcpy(machine.video + 0x1200, sprites[0], 4);
        assert(render() == MAPPY_RENDER_OK);
    }
    /* A map byte outside the text clip is a semi-graphics cell where it is
     * visible: columns 3 to 26 and rows 1 to 15 of the map. Every cell, one
     * at a time, with an empty clip. */
    for (size_t row = 0; row < 16; ++row)
        for (size_t column = 0; column < 32; ++column) {
            reset();
            put_glyph(CODE);
            registers(MODE_TEXT, 0x62, 0x00, 0xb5);
            cell(column, row, 0x01);
            int visible = column >= 3 && column <= 26 && row >= 1;
            assert(render() == (visible ? MAPPY_RENDER_UNSUPPORTED
                                        : MAPPY_RENDER_OK));
            if (!visible) {
                for (size_t p = 0; p < MAPPY_SCREEN_PIXELS; ++p)
                    assert(PIXELS[p] == 2);
            } else {
                untouched();
            }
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

/* The independent derivation: a 256 by 256 plane first, then the crop. */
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
    for (size_t row = 0; row < (size_t)(clip >> 4); ++row)
        for (size_t column = 0; column < (size_t)(clip & 15) * 2; ++column) {
            size_t code = m->video[MAP + row * 32 + column] & 0x7f;
            for (size_t y = 0; y < 16; ++y)
                for (size_t x = 0; x < 8; ++x) {
                    int lit = y < 8 &&
                              ((m->chr[code * 8 + y] >> (7 - x)) & 1);
                    plane[row * 16 + y][column * 8 + x] = lit ? fg : bg;
                }
        }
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

/* Random text scenes with no sprite and no semi-graphics cell equal the plane
 * model, never leave the window, never use a colour above 15, and leave the
 * machine as it was. Random video memory of any mode only ever says OK or
 * UNSUPPORTED. */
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
        for (size_t slot = 0; slot < 128; ++slot)
            machine.video[0x1201 + slot * 4] &= 0xf0; /* none is drawn */
        registers(MODE_TEXT, random_byte(), random_byte(), random_byte());
        size_t columns = (size_t)(machine.video[CLIP] & 15) * 2;
        size_t rows = (size_t)(machine.video[CLIP] >> 4);
        for (size_t row = 1; row < 16; ++row)
            for (size_t column = 3; column < 27; ++column)
                if (!(column < columns && row < rows))
                    cell(column, row, 0);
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
    check_clip();
    check_edges();
    check_colours();
    check_chr();
    check_guards();
    check_properties();
    return 0;
}
