/* SPDX-License-Identifier: Apache-2.0 */
/* The raw picture from video memory: background fill, low-resolution block
 * graphics and character-ROM text. A mode byte that is not listed, and any
 * scene that needs a feature not built yet (sprites, semi-graphics cells), is
 * refused before a pixel is written, so a partly drawn picture is never
 * returned. */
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
     * enabled, two-colour sprites enabled, and the normal text clip polarity. */
    MODE_BACKGROUND = 0x00,
    MODE_BACKGROUND_PLAIN = 0x08,
    MODE_BLOCKS = 0x03,
    MODE_TEXT = 0x31,
    /* The visible window within the 256 by 256 plane. */
    VISIBLE_X = 24,
    VISIBLE_Y = 23
};

/* The colours one picture is drawn with. */
typedef struct {
    uint8_t fill;
    uint8_t foreground;
    uint8_t background;
} Colours;

static int mode_supported(uint8_t mode)
{
    return mode == MODE_BACKGROUND || mode == MODE_BACKGROUND_PLAIN ||
           mode == MODE_BLOCKS || mode == MODE_TEXT;
}

/* Whether a map cell shows text: the clip is a column limit (twice the low
 * nibble of 3402h) and a row limit (its high nibble), and the cells before
 * both limits are text. */
static int in_clip(size_t cell_x, size_t cell_y, size_t columns, size_t rows)
{
    return cell_x < columns && cell_y < rows;
}

/* The first and last map cells that touch the visible window. */
static size_t first_column(void) { return VISIBLE_X / CELL_WIDTH; }
static size_t last_column(void)
{
    return (VISIBLE_X + MAPPY_SCREEN_WIDTH - 1) / CELL_WIDTH;
}
static size_t first_row(void) { return VISIBLE_Y / CELL_HEIGHT; }
static size_t last_row(void)
{
    return (VISIBLE_Y + MAPPY_SCREEN_HEIGHT - 1) / CELL_HEIGHT;
}

/* A sprite is drawn when its colour nibble and its Y (low bit aside) are
 * nonzero. */
static int sprites_active(const MappyMachine *machine)
{
    for (size_t i = 0; i < SPRITE_COUNT; ++i) {
        const uint8_t *sprite = machine->video + SPRITE_OFFSET +
                                i * SPRITE_BYTES;
        if ((sprite[1] & 0x0f) != 0 && (sprite[0] & 0xfe) != 0)
            return 1;
    }
    return 0;
}

/* Whether a visible cell outside the text clip would draw semi-graphics. */
static int semi_cells_present(const MappyMachine *machine, size_t columns,
                              size_t rows)
{
    for (size_t y = first_row(); y <= last_row(); ++y)
        for (size_t x = first_column(); x <= last_column(); ++x)
            if (!in_clip(x, y, columns, rows) &&
                machine->video[MAP_OFFSET + y * MAP_COLUMNS + x] != 0)
                return 1;
    return 0;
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
    if (mode != MODE_TEXT) {
        /* Nothing verifies text in the other modes. */
        if (text_needed)
            return MAPPY_RENDER_UNSUPPORTED;
        return MAPPY_RENDER_OK;
    }
    if (text_needed && !machine->chr_present)
        return MAPPY_RENDER_UNSUPPORTED;
    if (sprites_active(machine))
        return MAPPY_RENDER_UNSUPPORTED;
    if (semi_cells_present(machine, columns, rows))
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
    colours.foreground = (uint8_t)(machine->video[TEXT_COLOR_OFFSET] >> 4);
    colours.background = machine->video[TEXT_COLOR_OFFSET] & 0x0f;
    for (size_t y = 0; y < MAPPY_SCREEN_HEIGHT; ++y) {
        size_t plane_y = y + VISIBLE_Y;
        for (size_t x = 0; x < MAPPY_SCREEN_WIDTH; ++x) {
            size_t plane_x = x + VISIBLE_X;
            uint8_t color = colours.fill;
            if (mode == MODE_BLOCKS)
                color = block_pixel(machine, plane_x, plane_y, &colours);
            else if (mode == MODE_TEXT &&
                     in_clip(plane_x / CELL_WIDTH, plane_y / CELL_HEIGHT,
                             columns, rows))
                color = text_pixel(machine, plane_x, plane_y, &colours);
            pixels[y * MAPPY_SCREEN_WIDTH + x] = color;
        }
    }
    return MAPPY_RENDER_OK;
}
