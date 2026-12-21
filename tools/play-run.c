/* SPDX-License-Identifier: Apache-2.0 */
/* A headless run of a firmware and a cartridge under scripted inputs, over the
 * public machine API. tools/private-frames.py and tools/private-qualify.py
 * build and run it. The arguments are the firmware, the character ROM or "-",
 * the cartridge, a step file, an existing output directory or "-" to write no
 * frame, and 0 or 255, the byte that fills the CPU's RAM and the video RAM
 * after loading. A step is "H frames mask", which holds those inputs for that
 * many frames, "P", which starts the play window, "S name", which renders and
 * writes the screen's color numbers to that name in the directory, or
 * "V name", which writes the raw video memory there and renders nothing. It
 * ends at the first guest stop or unsupported "S" render and prints one line
 * of fixed words and integers. Every frame is rendered too: the digest is over
 * all of them, and one that cannot be rendered is counted and leaves the
 * picture as it was. Exit status: 0 it ran, 2 something could not be read,
 * loaded or written. */
#include "machine.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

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

/* Whether a step's name is safe to join under the output directory: no path
 * separator and not "." or "..", so a serialized step file cannot write outside
 * the directory. */
static int safe_name(const char *name)
{
    if (name[0] == '\0' || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return 0;
    for (const char *at = name; *at; ++at)
        if (*at == '/' || *at == '\\')
            return 0;
    return 1;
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

/* Write the raw video memory, which is MAPPY_VIDEO_SIZE bytes from the
 * video base, to name in directory. Returns zero on failure. */
static int write_video(const char *directory, const char *name,
                       const MappyMachine *machine)
{
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/%s", directory, name);
    if (length < 0 || (size_t)length >= sizeof(path))
        return 0;
    FILE *file = fopen(path, "wb");
    if (!file)
        return 0;
    size_t put = fwrite(machine->video, 1, sizeof(machine->video), file);
    return fclose(file) == 0 && put == sizeof(machine->video);
}

/* The video chip's registers are the last bytes of video memory. */
enum { VIDEO_RAM_SIZE = MAPPY_VIDEO_SIZE - 4 };

/* What the frames of a run showed. */
typedef struct {
    uint64_t frames;
    uint64_t play_frames;
    uint64_t still;     /* unchanged pictures in a row in the play window */
    uint64_t still_max; /* and the longest such run */
    uint64_t nonzero_samples;
    uint64_t unsupported; /* frames that could not be rendered */
    uint64_t digest;      /* FNV-1a over every frame's color numbers */
} Seen;

/* Take one frame that ran: its samples and, rendered into pixels, which holds
 * the picture before it, the frame itself. */
static void observe(const MappyMachine *machine, const int16_t *audio,
                    size_t samples, uint8_t *pixels, int playing, Seen *seen)
{
    static uint8_t before[MAPPY_SCREEN_PIXELS];
    ++seen->frames;
    for (size_t i = 0; i < samples; ++i)
        seen->nonzero_samples += audio[i] != 0;
    memcpy(before, pixels, sizeof(before));
    if (mappy_render(machine, pixels, MAPPY_SCREEN_PIXELS) != MAPPY_RENDER_OK)
        ++seen->unsupported;
    for (size_t i = 0; i < MAPPY_SCREEN_PIXELS; ++i)
        seen->digest = (seen->digest ^ pixels[i]) * UINT64_C(0x100000001b3);
    if (!playing)
        return;
    /* The first frame of the window has none before it to repeat. */
    if (seen->play_frames > 0 &&
        memcmp(before, pixels, sizeof(before)) == 0) {
        if (++seen->still > seen->still_max)
            seen->still_max = seen->still;
    } else {
        seen->still = 0;
    }
    ++seen->play_frames;
}

static uint64_t microseconds(const struct timespec *from,
                             const struct timespec *to)
{
    int64_t passed =
        (int64_t)(to->tv_sec - from->tv_sec) * 1000000 +
        (to->tv_nsec - from->tv_nsec) / 1000;
    return passed > 0 ? (uint64_t)passed : 0;
}

static int report(const MappyMachine *machine, const Seen *seen,
                  MappyStop stop, const char *video, uint64_t elapsed)
{
    const MappyCounters *c = &machine->counters;
    const struct {
        const char *name;
        uint64_t value;
    } figures[] = {
        {"frames", seen->frames},
        {"play_frames", seen->play_frames},
        {"still_max", seen->still_max},
        {"nonzero_samples", seen->nonzero_samples},
        {"unsupported_frames", seen->unsupported},
        {"cycles", machine->cycles},
        {"firmware_writes", c->firmware_writes},
        {"cart_writes", c->cart_writes},
        {"cart_instructions", c->cart_instructions},
        {"bank_selects", c->bank_selects},
        {"port_modes", c->port_modes},
        {"per", c->per},
        {"video_register_writes", c->video_register_writes},
        {"vblank_irqs", c->vblank_irqs},
        {"sound_bytes", c->sound_bytes},
        {"sound_unknown", c->sound_unknown},
        {"sound_abandoned", c->sound_abandoned},
        {"sound_acks", c->sound_acks},
        {"sound_silence", c->sound_silence},
        {"sound_tone", c->sound_tone},
        {"sound_noise", c->sound_noise},
        {"sound_pcm", c->sound_pcm},
        {"pcm_bytes", c->pcm_bytes},
        {"pcm_commands", c->pcm_commands},
        {"pcm_terminators", c->pcm_terminators},
        {"pcm_unfinished", c->pcm_unfinished},
        {"noise_varied", c->noise_varied},
        {"noise_enable_varied", c->noise_enable_varied},
        {"pcm_open", machine->ack.pcm != 0 ? UINT64_C(1) : UINT64_C(0)},
        {"ack_unfinished",
         mappy_ack_unfinished(&machine->ack) ? UINT64_C(1) : UINT64_C(0)},
        {"elapsed_us", elapsed}
    };
    if (printf("stop=%s video=%s", stop_name(stop), video) < 0)
        return 0;
    for (size_t i = 0; i < sizeof(figures) / sizeof(figures[0]); ++i)
        if (printf(" %s=%" PRIu64, figures[i].name, figures[i].value) < 0)
            return 0;
    return printf(" digest=%016" PRIx64 "\n", seen->digest) >= 0;
}

int main(int argc, char **argv)
{
    static uint8_t firmware[MAPPY_FIRMWARE_SIZE + 1];
    static uint8_t chr[MAPPY_CHR_SIZE + 1];
    static uint8_t cart[MAPPY_CART_SIZE + 1];
    static uint8_t pixels[MAPPY_SCREEN_PIXELS];
    static int16_t audio[MAPPY_AUDIO_MAX_SAMPLES];
    static MappyMachine machine;

    if ((argc != 7 && argc != 8) ||
        (strcmp(argv[6], "0") != 0 && strcmp(argv[6], "255") != 0))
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
    int fill = strcmp(argv[6], "0") == 0 ? 0 : 255;
    memset(machine.ram, fill, sizeof(machine.ram));
    memset(machine.video, fill, VIDEO_RAM_SIZE);
    int writes = strcmp(argv[5], "-") != 0;

    FILE *steps = fopen(argv[4], "r");
    if (!steps)
        return 2;
    MappyStop stop = MAPPY_STOP_BUDGET;
    const char *video = "ok";
    Seen seen = {.digest = UINT64_C(0xcbf29ce484222325)};
    int playing = 0;
    int status = 0;
    char line[64];
    struct timespec from, to;
    if (timespec_get(&from, TIME_UTC) != TIME_UTC)
        status = 2;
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
                    observe(&machine, audio, samples, pixels, playing,
                            &seen);
            }
        } else if (strcmp(line, "P\n") == 0) {
            playing = 1;
        } else if (sscanf(line, "S %15s", name) == 1) {
            if (!safe_name(name))
                status = 2;
            else if (mappy_render(&machine, pixels, sizeof(pixels)) !=
                MAPPY_RENDER_OK)
                video = "unsupported";
            else if (writes && !write_screen(argv[5], name, pixels))
                status = 2;
        } else if (sscanf(line, "V %15s", name) == 1) {
            if (!safe_name(name))
                status = 2;
            else if (!writes || !write_video(argv[5], name, &machine))
                status = 2;
        } else {
            status = 2;
        }
    }
    if (timespec_get(&to, TIME_UTC) != TIME_UTC)
        status = 2;
    if (ferror(steps))
        status = 2;
    if (fclose(steps) != 0)
        status = 2;
    if (status == 0 &&
        !report(&machine, &seen, stop, video, microseconds(&from, &to)))
        status = 2;
    if (argc == 8) {
        FILE *notes = fopen(argv[7], "a");
        if (!notes ||
            fprintf(notes,
                    "play latency=%" PRIu64 " bank_selects=%" PRIu64
                    " bank_value=%u sound_unknown=%" PRIu64
                    " sound_unknown_byte=%u\n",
                    machine.ack.latency, machine.counters.bank_selects,
                    (unsigned)machine.counters.bank_value,
                    machine.counters.sound_unknown,
                    (unsigned)machine.counters.sound_unknown_byte) < 0)
            status = 2;
        if (notes && fclose(notes) != 0)
            status = 2;
    }
    return status;
}
