/* SPDX-License-Identifier: Apache-2.0 */
/* The raw picture from video memory: background fill, low-resolution block
 * graphics, character-ROM text, semi-graphics cells and sprites. A mode byte
 * outside the whitelist, text without a character ROM, or a non-empty clip in
 * a non-text mode is refused before a pixel is written, so a partly drawn
 * picture is never returned. */
#include "machine.h"

#include <string.h>

enum {
    MAP_OFFSET = 0x1000,     /* 3000h: 32 by 16 cells of 8 by 16 pixels */
    SPRITE_OFFSET = 0x1200,  /* 3200h: 128 sprites of 4 bytes */
    MODE_OFFSET = 0x1400,    /* 3400h */
    BACKGROUND_OFFSET = 0x1401,
    CLIP_OFFSET = 0x1402,
    TEXT_COLOR_OFFSET = 0x1403,
    MAP_COLUMNS = 32,
    CELL_WIDTH = 8,
    CELL_HEIGHT = 16,
    GLYPH_ROWS = 8,          /* the lower eight rows of a cell are background */
    SPRITE_COUNT = 128,
    SPRITE_BYTES = 4,
    /* The whole mode byte is compared, never its bits one by one. These are:
     * background mode none, sprites off; the same with an unused bit set;
     * background mode blocks; and background mode semi-graphics with sprites
     * enabled, two-colour sprites enabled, and the normal text clip polarity.
     * MODE_TEXT_ALT is that last byte with bit 3 set, which MAME ignores and
     * the retail game writes for one frame during a transition. */
    MODE_BACKGROUND = 0x00,
    MODE_BACKGROUND_PLAIN = 0x08,
    MODE_BLOCKS = 0x03,
    MODE_TEXT = 0x31,
    MODE_TEXT_ALT = 0x39,
    /* The visible window within the 256 by 256 plane. */
    VISIBLE_X = 24,
    VISIBLE_Y = 23
};

/* The colours one picture is drawn with. graphics is the high nibble of
 * 3401h, used by the semi-graphics blocks; foreground and background are the
 * text nibbles of 3403h. */
typedef struct {
    uint8_t fill;
    uint8_t graphics;
    uint8_t foreground;
    uint8_t background;
} Colours;

/* The two-colour sprite lookup tables, public MAME facts at the pinned
 * commit. Entry 0 is never reached: a zero colour skips the sprite first. */
static const uint8_t TWO_COLOUR_0[16] = {0, 15, 12, 13, 10, 11, 8, 9,
                                         6, 7,  4,  5,  2,  3,  1, 1};
static const uint8_t TWO_COLOUR_1[16] = {0, 1, 8, 11, 2, 3, 10, 9,
                                         4, 5, 12, 13, 6, 7, 14, 15};

static int mode_supported(uint8_t mode)
{
    return mode == MODE_BACKGROUND || mode == MODE_BACKGROUND_PLAIN ||
           mode == MODE_BLOCKS || mode == MODE_TEXT || mode == MODE_TEXT_ALT;
}

/* The two bytes that ask for text, semi-graphics and sprites are drawn the
 * same way; they differ only in the unused bit 3. */
static int mode_is_text(uint8_t mode)
{
    return mode == MODE_TEXT || mode == MODE_TEXT_ALT;
}

/* Whether a map cell shows text: the clip is a column limit (twice the low
 * nibble of 3402h) and a row limit (its high nibble), and the cells before
 * both limits are text. */
static int in_clip(size_t cell_x, size_t cell_y, size_t columns, size_t rows)
{
    return cell_x < columns && cell_y < rows;
}

/* Decide, from the registers and the video memory alone, whether the picture
 * can be drawn. Nothing is written until the answer is OK. */
static MappyRender validate(const MappyMachine *machine, size_t columns,
                            size_t rows)
{
    uint8_t mode = machine->video[MODE_OFFSET];
    if (!mode_supported(mode))
        return MAPPY_RENDER_UNSUPPORTED;
    int text_needed = columns > 0 && rows > 0;
    if (!mode_is_text(mode)) {
        /* Nothing verifies text in the other modes. */
        if (text_needed)
            return MAPPY_RENDER_UNSUPPORTED;
        return MAPPY_RENDER_OK;
    }
    if (text_needed && !machine->chr_present)
        return MAPPY_RENDER_UNSUPPORTED;
    return MAPPY_RENDER_OK;
}

/* One pixel of a text cell. The glyph is the low seven bits of the map byte
 * times eight rows of eight pixels, the leftmost pixel the most significant
 * bit; set bits take the foreground and the rest of the 8 by 16 cell the
 * background. */
static uint8_t text_pixel(const MappyMachine *machine, size_t plane_x,
                          size_t plane_y, const Colours *colours)
{
    size_t cell_x = plane_x / CELL_WIDTH;
    size_t cell_y = plane_y / CELL_HEIGHT;
    size_t row = plane_y % CELL_HEIGHT;
    size_t column = plane_x % CELL_WIDTH;
    if (row >= GLYPH_ROWS)
        return colours->background;
    size_t code = machine->video[MAP_OFFSET + cell_y * MAP_COLUMNS + cell_x] &
                  0x7fu;
    uint8_t glyph = machine->chr[code * GLYPH_ROWS + row];
    return (((unsigned)glyph >> (7u - column)) & 1u) ? colours->foreground
                                                    : colours->background;
}

/* One pixel of block graphics: the high nibble is the upper block, the low
 * nibble the lower, and nibble 0 is transparent. */
static uint8_t block_pixel(const MappyMachine *machine, size_t plane_x,
                           size_t plane_y, const Colours *colours)
{
    uint8_t cell = machine->video[MAP_OFFSET +
                                  plane_y / CELL_HEIGHT * MAP_COLUMNS +
                                  plane_x / CELL_WIDTH];
    uint8_t color = plane_y % CELL_HEIGHT < 8 ? (uint8_t)(cell >> 4)
                                              : (uint8_t)(cell & 0x0f);
    return color ? color : colours->fill;
}

/* One pixel of semi-graphics: the cell's eight bits light eight 4 by 4 blocks,
 * bit 7 at the cell's top left and bit 0 at its bottom right, in the graphics
 * foreground; a clear bit is the fill. */
static uint8_t semi_pixel(const MappyMachine *machine, size_t plane_x,
                          size_t plane_y, const Colours *colours)
{
    size_t cell_x = plane_x / CELL_WIDTH;
    size_t cell_y = plane_y / CELL_HEIGHT;
    size_t block = (plane_y % CELL_HEIGHT) / 4 * 2 +
                   (plane_x % CELL_WIDTH) / 4;
    uint8_t data = machine->video[MAP_OFFSET + cell_y * MAP_COLUMNS + cell_x];
    return (data & (0x80u >> block)) ? colours->graphics : colours->fill;
}

/* One pixel of a sprite part: four bits, the leftmost pixel bit 3, at plane
 * (x - 4 + bit, y + 2). A part whose X is below 4 is not drawn, and MAME does
 * not write past plane x 255. */
static void put_pixel(uint8_t *pixels, size_t plane_x, size_t plane_y,
                      uint8_t colour)
{
    if (plane_x < (size_t)VISIBLE_X ||
        plane_x >= (size_t)VISIBLE_X + MAPPY_SCREEN_WIDTH)
        return;
    if (plane_y < (size_t)VISIBLE_Y ||
        plane_y >= (size_t)VISIBLE_Y + MAPPY_SCREEN_HEIGHT)
        return;
    pixels[(plane_y - VISIBLE_Y) * MAPPY_SCREEN_WIDTH +
           (plane_x - VISIBLE_X)] = colour;
}

static void sprite_part(uint8_t *pixels, uint8_t x, uint8_t y, uint8_t pat,
                        uint8_t colour)
{
    if (x < 4)
        return;
    unsigned plane_x = (unsigned)x - 4u;
    size_t plane_y = (size_t)y + 2;
    if (pat & 0x8u)
        put_pixel(pixels, plane_x, plane_y, colour);
    if ((pat & 0x4u) && plane_x < 255u)
        put_pixel(pixels, plane_x + 1u, plane_y, colour);
    if ((pat & 0x2u) && plane_x < 254u)
        put_pixel(pixels, plane_x + 2u, plane_y, colour);
    if ((pat & 0x1u) && plane_x < 253u)
        put_pixel(pixels, plane_x + 3u, plane_y, colour);
}

/* One tile of a sprite, sixteen rows of sixteen pixels from 32 pattern bytes
 * at tile times 32. Each four-byte group is two rows: the high nibbles the
 * even row, the low nibbles the odd one, four pixels each. The clip skips
 * whole row pairs from the top; top and bottom select the halves of the tile,
 * which a half sprite drops one of. */
static void sprite_tile(const MappyMachine *machine, uint8_t *pixels,
                        uint8_t x, uint8_t y, uint8_t tile, uint8_t colour,
                        int left, int right, int top, int bottom,
                        uint8_t clip)
{
    const uint8_t *pattern = machine->video + (size_t)tile * 32;
    y = (uint8_t)(y + clip * 2);
    for (int j = clip * 4; j < 32; j += 4, y = (uint8_t)(y + 2)) {
        if (!((top && j < 16) || (bottom && j >= 16)))
            continue;
        if (left) {
            uint8_t pat0 = pattern[j + 0];
            uint8_t pat1 = pattern[j + 1];
            sprite_part(pixels, x, y, (uint8_t)(pat0 >> 4), colour);
            sprite_part(pixels, (uint8_t)(x + 4), y, (uint8_t)(pat1 >> 4),
                        colour);
            sprite_part(pixels, x, (uint8_t)(y + 1), (uint8_t)(pat0 & 0x0f),
                        colour);
            sprite_part(pixels, (uint8_t)(x + 4), (uint8_t)(y + 1),
                        (uint8_t)(pat1 & 0x0f), colour);
        }
        if (right) {
            uint8_t pat2 = pattern[j + 2];
            uint8_t pat3 = pattern[j + 3];
            sprite_part(pixels, (uint8_t)(x + 8), y, (uint8_t)(pat2 >> 4),
                        colour);
            sprite_part(pixels, (uint8_t)(x + 12), y, (uint8_t)(pat3 >> 4),
                        colour);
            sprite_part(pixels, (uint8_t)(x + 8), (uint8_t)(y + 1),
                        (uint8_t)(pat2 & 0x0f), colour);
            sprite_part(pixels, (uint8_t)(x + 12), (uint8_t)(y + 1),
                        (uint8_t)(pat3 & 0x0f), colour);
        }
    }
}

/* The sprite table, earlier entries first so a later one draws over them. A
 * zero colour or a Y with no bit above the tall bit skips the entry. A half
 * sprite drops two quadrants and shifts its position by eight. Wide and tall
 * sprites add a tile to the right and below; the lower half of a tall sprite
 * takes a reduced clip. */
static void draw_sprites(const MappyMachine *machine, uint8_t *pixels)
{
    for (size_t i = 0; i < SPRITE_COUNT; ++i) {
        const uint8_t *entry = machine->video + SPRITE_OFFSET +
                               i * SPRITE_BYTES;
        uint8_t spr_y = entry[0] & 0xfe;
        int y_32 = entry[0] & 0x01;
        uint8_t clip = (uint8_t)(entry[1] >> 4);
        uint8_t colour = entry[1] & 0x0f;
        uint8_t spr_x = entry[2] & 0xfe;
        int x_32 = entry[2] & 0x01;
        uint8_t tile = entry[3] & 0x7f;
        int half = entry[3] & 0x80;
        int left = 1, right = 1, top = 1, bottom = 1;
        if (colour == 0 || spr_y == 0)
            continue;
        if (half) {
            if (tile & 0x40) {
                if (y_32) {
                    spr_y = (uint8_t)(spr_y - 8);
                    top = 0;
                    y_32 = 0;
                } else {
                    bottom = 0;
                }
            }
            if (x_32) {
                spr_x = (uint8_t)(spr_x - 8);
                left = 0;
                x_32 = 0;
            } else {
                right = 0;
            }
        }
        uint8_t next_x = (uint8_t)(spr_x + 16);
        uint8_t next_y = (uint8_t)(spr_y + 16);
        if ((machine->video[MODE_OFFSET] & 0x20) && (i & 0x20)) {
            /* Two-colour: the base tile, then a second tile at the same place
             * with the table's colour, so wide and tall overdraw instead of
             * adding tiles. */
            sprite_tile(machine, pixels, spr_x, spr_y, tile, colour, left,
                        right, top, bottom, clip);
            if (x_32 || y_32) {
                uint8_t mapped = (i & 0x10) ? TWO_COLOUR_1[colour]
                                            : TWO_COLOUR_0[colour];
                uint8_t second = (uint8_t)(tile ^ (8 * x_32 + y_32));
                sprite_tile(machine, pixels, spr_x, spr_y, second, mapped,
                            left, right, top, bottom, clip);
            }
        } else {
            sprite_tile(machine, pixels, spr_x, spr_y, tile, colour, left,
                        right, top, bottom, clip);
            if (x_32)
                sprite_tile(machine, pixels, next_x, spr_y,
                            (uint8_t)(tile | 8), colour, 1, 1, top, bottom,
                            clip);
            if (y_32) {
                clip = (clip & 0x08) ? (uint8_t)(clip & 0x07) : 0;
                sprite_tile(machine, pixels, spr_x, next_y,
                            (uint8_t)(tile | 1), colour, left, right, 1, 1,
                            clip);
                if (x_32)
                    sprite_tile(machine, pixels, next_x, next_y,
                                (uint8_t)(tile | 9), colour, 1, 1, 1, 1,
                                clip);
            }
        }
    }
}

MappyRender mappy_render(const MappyMachine *machine, uint8_t *pixels,
                         size_t capacity)
{
    if (!pixels || capacity < MAPPY_SCREEN_PIXELS)
        return MAPPY_RENDER_TOO_SMALL;

    size_t columns = (size_t)(machine->video[CLIP_OFFSET] & 0x0f) * 2;
    size_t rows = (size_t)(machine->video[CLIP_OFFSET] >> 4);
    MappyRender verdict = validate(machine, columns, rows);
    if (verdict != MAPPY_RENDER_OK)
        return verdict;

    uint8_t mode = machine->video[MODE_OFFSET];
    Colours colours;
    colours.fill = machine->video[BACKGROUND_OFFSET] & 0x0f;
    colours.graphics = (uint8_t)(machine->video[BACKGROUND_OFFSET] >> 4);
    colours.foreground = (uint8_t)(machine->video[TEXT_COLOR_OFFSET] >> 4);
    colours.background = machine->video[TEXT_COLOR_OFFSET] & 0x0f;
    for (size_t y = 0; y < MAPPY_SCREEN_HEIGHT; ++y) {
        size_t plane_y = y + VISIBLE_Y;
        for (size_t x = 0; x < MAPPY_SCREEN_WIDTH; ++x) {
            size_t plane_x = x + VISIBLE_X;
            uint8_t color = colours.fill;
            if (mode == MODE_BLOCKS)
                color = block_pixel(machine, plane_x, plane_y, &colours);
            else if (mode_is_text(mode))
                color = in_clip(plane_x / CELL_WIDTH,
                                plane_y / CELL_HEIGHT, columns, rows)
                            ? text_pixel(machine, plane_x, plane_y, &colours)
                            : semi_pixel(machine, plane_x, plane_y, &colours);
            pixels[y * MAPPY_SCREEN_WIDTH + x] = color;
        }
    }
    if (mode_is_text(mode))
        draw_sprites(machine, pixels);
    return MAPPY_RENDER_OK;
}
