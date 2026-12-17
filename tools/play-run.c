/* SPDX-License-Identifier: Apache-2.0 */
/* A headless run of a firmware and a cartridge under scripted inputs, over the
 * public machine API. tools/private-frames.py builds and runs it. The
 * arguments are the firmware, the character ROM or "-", the cartridge, a step
 * file and an existing output directory. A step is "H frames mask", which holds
 * those inputs for that many frames, or "S name", which renders and writes the
 * screen's color numbers to that name in the directory. It ends at the first
 * guest stop or unsupported render and prints one line of fixed words and
 * integers. Exit status: 0 it ran, 2 something could not be read, loaded or
 * written. */
#include "machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char *stop_name(MappyStop reason)
{
    switch (reason) {
    case MAPPY_STOP_BUDGET: return "none";
    case MAPPY_STOP_UNLOADED: return "unloaded";
    case MAPPY_STOP_OPCODE: return "opcode";
    case MAPPY_STOP_FETCH: return "fetch";
    case MAPPY_STOP_WRITE: return "write";
    case MAPPY_STOP_CLOCK_LIMIT: return "clock-limit";
    case MAPPY_STOP_READ: return "read";
    case MAPPY_STOP_SOUND: return "sound";
    case MAPPY_STOP_PERIPHERAL: return "peripheral";
    case MAPPY_STOP_REFUSED: return "refused";
    }
    return "unknown";
}

/* Read a file of at most size bytes. Returns its length, or size + 1 if it is
 * longer, and 0 if it could not be read. bytes holds size + 1. */
static size_t read_file(const char *path, uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    size_t got = fread(bytes, 1, size + 1, file);
    int failed = ferror(file);
    if (fclose(file) != 0 || failed)
        return 0;
    return got;
}

/* Write the screen to name in directory. Returns zero on failure. */
static int write_screen(const char *directory, const char *name,
                        const uint8_t *pixels)
{
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/%s", directory, name);
    if (length < 0 || (size_t)length >= sizeof(path))
        return 0;
    FILE *file = fopen(path, "wb");
    if (!file)
        return 0;
    size_t put = fwrite(pixels, 1, MAPPY_SCREEN_PIXELS, file);
    return fclose(file) == 0 && put == MAPPY_SCREEN_PIXELS;
}

int main(int argc, char **argv)
{
    static uint8_t firmware[MAPPY_FIRMWARE_SIZE + 1];
    static uint8_t chr[MAPPY_CHR_SIZE + 1];
    static uint8_t cart[MAPPY_CART_SIZE + 1];
    static uint8_t pixels[MAPPY_SCREEN_PIXELS];
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    static MappyMachine machine;

    if (argc != 6)
        return 2;
    size_t firmware_size =
        read_file(argv[1], firmware, MAPPY_FIRMWARE_SIZE);
    int has_chr = strcmp(argv[2], "-") != 0;
    size_t chr_size = has_chr ? read_file(argv[2], chr, MAPPY_CHR_SIZE) : 0;
    size_t cart_size = read_file(argv[3], cart, MAPPY_CART_SIZE);
    if (mappy_load_retail(&machine, firmware, firmware_size,
                          has_chr ? chr : NULL, chr_size, cart,
                          cart_size) != MAPPY_LOAD_OK)
        return 2;

    FILE *steps = fopen(argv[4], "r");
    if (!steps)
        return 2;
    MappyStop stop = MAPPY_STOP_BUDGET;
    const char *video = "ok";
    uint64_t frames = 0;
    int status = 0;
    char line[64];
    while (status == 0 && stop == MAPPY_STOP_BUDGET &&
           strcmp(video, "ok") == 0 && fgets(line, sizeof(line), steps)) {
        uint32_t count, mask;
        char name[16];
        if (sscanf(line, "H %" SCNu32 " %" SCNu32, &count, &mask) == 2) {
            for (uint32_t i = 0;
                 i < count && stop == MAPPY_STOP_BUDGET; ++i) {
                size_t samples;
                stop = mappy_run_frame(&machine, mask, audio,
                                       MAPPY_AUDIO_MAX_SAMPLES,
                                       &samples).reason;
                if (stop == MAPPY_STOP_BUDGET)
                    ++frames;
            }
        } else if (sscanf(line, "S %15s", name) == 1) {
            if (mappy_render(&machine, pixels, sizeof(pixels)) !=
                MAPPY_RENDER_OK)
                video = "unsupported";
            else if (!write_screen(argv[5], name, pixels))
                status = 2;
        } else {
            status = 2;
        }
    }
    if (ferror(steps))
        status = 2;
    if (fclose(steps) != 0)
        status = 2;
    if (status == 0)
        (void)printf("stop=%s video=%s frames=%" PRIu64 "\n",
                     stop_name(stop), video, frames);
    return status;
}
