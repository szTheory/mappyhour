/* SPDX-License-Identifier: Apache-2.0 */
/* The raw picture from video memory: background fill and low-resolution block
 * graphics, which need no character ROM. No sprites, text or overlays. */
#include "machine.h"

#include <string.h>

enum {
    MAP_OFFSET = 0x1000,     /* 3000h: 32 by 16 cells of 8 by 16 pixels */
    MODE_OFFSET = 0x1400,    /* 3400h */
    BACKGROUND_OFFSET = 0x1401,
    MODE_BACKGROUND = 0x00,
    MODE_BLOCKS = 0x03,
    /* The visible window within the 256 by 256 plane. */
    VISIBLE_X = 24,
    VISIBLE_Y = 23
};

MappyRender mappy_render(const MappyMachine *machine, uint8_t *pixels,
                         size_t capacity)
{
    if (!pixels || capacity < MAPPY_SCREEN_PIXELS)
        return MAPPY_RENDER_TOO_SMALL;

    uint8_t mode = machine->video[MODE_OFFSET];
    uint8_t background = machine->video[BACKGROUND_OFFSET] & 0x0f;
    if (mode == MODE_BACKGROUND) {
        memset(pixels, background, MAPPY_SCREEN_PIXELS);
        return MAPPY_RENDER_OK;
    }
    if (mode != MODE_BLOCKS)
        return MAPPY_RENDER_UNSUPPORTED;

    for (size_t y = 0; y < MAPPY_SCREEN_HEIGHT; ++y) {
        size_t plane_y = y + VISIBLE_Y;
        for (size_t x = 0; x < MAPPY_SCREEN_WIDTH; ++x) {
            size_t plane_x = x + VISIBLE_X;
            uint8_t cell = machine->video[MAP_OFFSET + plane_y / 16 * 32 +
                                          plane_x / 8];
            /* The high nibble is the upper block; nibble 0 is transparent. */
            uint8_t color = plane_y % 16 < 8 ? (uint8_t)(cell >> 4)
                                             : (uint8_t)(cell & 0x0f);
            pixels[y * MAPPY_SCREEN_WIDTH + x] = color ? color : background;
        }
    }
    return MAPPY_RENDER_OK;
}
