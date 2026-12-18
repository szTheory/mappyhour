/* SPDX-License-Identifier: Apache-2.0 */
/* Render a raw video-memory dump and a character ROM to color numbers, over
 * the public API only. tools/private-oracle.py builds and runs it. The
 * arguments are the dump (MAPPY_VIDEO_SIZE bytes, from the video base), the
 * character ROM (MAPPY_CHR_SIZE bytes) or "-" for none, and the output path.
 * It prints "video=ok" and writes the screen's color numbers, or prints
 * "video=unsupported" and writes nothing. Exit status: 0 it ran, 2 an input
 * could not be read or has the wrong size, or the output could not be written.
 */
#include "machine.h"

#include <stdio.h>
#include <string.h>

/* Read a file that must hold exactly size bytes into bytes. Returns zero if it
 * cannot be read or its size differs. bytes holds size + 1. */
static int read_exact(const char *path, uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    size_t got = fread(bytes, 1, size + 1, file);
    int failed = ferror(file);
    if (fclose(file) != 0 || failed)
        return 0;
    return got == size;
}

int main(int argc, char **argv)
{
    static uint8_t dump[MAPPY_VIDEO_SIZE + 1];
    static uint8_t chr[MAPPY_CHR_SIZE + 1];
    static uint8_t pixels[MAPPY_SCREEN_PIXELS];
    static MappyMachine machine;

    if (argc != 4)
        return 2;
    if (!read_exact(argv[1], dump, MAPPY_VIDEO_SIZE))
        return 2;
    memcpy(machine.video, dump, sizeof(machine.video));
    if (strcmp(argv[2], "-") != 0) {
        if (!read_exact(argv[2], chr, MAPPY_CHR_SIZE))
            return 2;
        memcpy(machine.chr, chr, sizeof(machine.chr));
        machine.chr_present = 1;
    }
    if (mappy_render(&machine, pixels, sizeof(pixels)) != MAPPY_RENDER_OK)
        return printf("video=unsupported\n") < 0 ? 2 : 0;
    FILE *file = fopen(argv[3], "wb");
    if (!file)
        return 2;
    size_t put = fwrite(pixels, 1, sizeof(pixels), file);
    if (fclose(file) != 0 || put != sizeof(pixels))
        return 2;
    return printf("video=ok\n") < 0 ? 2 : 0;
}
