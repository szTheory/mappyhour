/* SPDX-License-Identifier: Apache-2.0 */
/* A small libretro host. It loads the built module as a frontend would and
 * checks only what crosses the libretro interface. */
#include "libretro.h"
#include "machine.h"

#include <assert.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef NDEBUG
#error "the smoke host needs its assertions"
#endif

#define SYMBOLS(X) \
    X(retro_set_environment) X(retro_set_video_refresh) \
    X(retro_set_audio_sample) X(retro_set_audio_sample_batch) \
    X(retro_set_input_poll) X(retro_set_input_state) X(retro_init) \
    X(retro_deinit) X(retro_api_version) X(retro_get_system_info) \
    X(retro_get_system_av_info) X(retro_set_controller_port_device) \
    X(retro_reset) X(retro_run) X(retro_serialize_size) X(retro_serialize) \
    X(retro_unserialize) X(retro_cheat_reset) X(retro_cheat_set) \
    X(retro_load_game) X(retro_load_game_special) X(retro_unload_game) \
    X(retro_get_region) X(retro_get_memory_data) X(retro_get_memory_size)

/* The header declares the entry points; typeof is not C11, so each pointer
 * type is spelled out. */
typedef struct {
    void (*retro_set_environment)(retro_environment_t);
    void (*retro_set_video_refresh)(retro_video_refresh_t);
    void (*retro_set_audio_sample)(retro_audio_sample_t);
    void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
    void (*retro_set_input_poll)(retro_input_poll_t);
    void (*retro_set_input_state)(retro_input_state_t);
    void (*retro_init)(void);
    void (*retro_deinit)(void);
    unsigned (*retro_api_version)(void);
    void (*retro_get_system_info)(struct retro_system_info *);
    void (*retro_get_system_av_info)(struct retro_system_av_info *);
    void (*retro_set_controller_port_device)(unsigned, unsigned);
    void (*retro_reset)(void);
    void (*retro_run)(void);
    size_t (*retro_serialize_size)(void);
    bool (*retro_serialize)(void *, size_t);
    bool (*retro_unserialize)(const void *, size_t);
    void (*retro_cheat_reset)(void);
    void (*retro_cheat_set)(unsigned, bool, const char *);
    bool (*retro_load_game)(const struct retro_game_info *);
    bool (*retro_load_game_special)(unsigned, const struct retro_game_info *,
                                    size_t);
    void (*retro_unload_game)(void);
    unsigned (*retro_get_region)(void);
    void *(*retro_get_memory_data)(unsigned);
    size_t (*retro_get_memory_size)(unsigned);
} Core;

enum {
    BLACK = 0x000000, GREEN = 0x00ff00, YELLOW = 0xffff00, GREY = 0xa1a09d,
    PITCH = MAPPY_SCREEN_WIDTH * 4
};

static Core core;

/* What the core handed to the host, and what the host answers. */
static struct {
    uint32_t pixels[MAPPY_SCREEN_PIXELS];
    int16_t stereo[2 * MAPPY_AUDIO_MAX_SAMPLES];
    size_t frames;
    unsigned polls, videos, batches;
    char line[256];
    unsigned lines;
    char message[64];
    unsigned messages, shutdowns;
    int refuse_format;
    int trigger;
    /* Nonzero: answer every input query from the generator with this state. */
    uint32_t noise;
} host;

static uint32_t next_random(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *state = x;
}

static void host_log(enum retro_log_level level, const char *format, ...)
{
    assert(level == RETRO_LOG_INFO);
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(host.line, sizeof(host.line), format, arguments);
    va_end(arguments);
    assert(length > 0 && (size_t)length < sizeof(host.line));
    assert(host.line[length - 1] == '\n');
    host.line[length - 1] = '\0';
    ++host.lines;
}

static bool host_environment(unsigned command, void *data)
{
    switch (command) {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        assert(*(const enum retro_pixel_format *)data ==
               RETRO_PIXEL_FORMAT_XRGB8888);
        return !host.refuse_format;
    case RETRO_ENVIRONMENT_SET_MESSAGE:
        snprintf(host.message, sizeof(host.message), "%s",
                 ((const struct retro_message *)data)->msg);
        ++host.messages;
        return true;
    case RETRO_ENVIRONMENT_SHUTDOWN:
        ++host.shutdowns;
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        ((struct retro_log_callback *)data)->log = host_log;
        return true;
    default:
        return false;
    }
}

static void host_video(const void *data, unsigned width, unsigned height,
                       size_t pitch)
{
    assert(data && width == MAPPY_SCREEN_WIDTH &&
           height == MAPPY_SCREEN_HEIGHT && pitch == PITCH);
    memcpy(host.pixels, data, sizeof(host.pixels));
    ++host.videos;
}

static void host_audio_sample(int16_t left, int16_t right)
{
    (void)left;
    (void)right;
    assert(0 && "the core submits audio in batches");
}

static size_t host_audio_batch(const int16_t *data, size_t frames)
{
    assert(data && frames <= MAPPY_AUDIO_MAX_SAMPLES);
    memcpy(host.stereo, data, frames * 2 * sizeof(data[0]));
    host.frames = frames;
    ++host.batches;
    return frames;
}

static void host_input_poll(void)
{
    ++host.polls;
}

static int16_t host_input_state(unsigned port, unsigned device, unsigned index,
                                unsigned id)
{
    assert(host.polls > 0);
    (void)index;
    if (host.noise)
        return (int16_t)(next_random(&host.noise) & 1u);
    return port == 0 && device == RETRO_DEVICE_JOYPAD &&
           id == RETRO_DEVICE_ID_JOYPAD_B && host.trigger;
}

/* ISO C has no conversion from an object pointer to a function pointer. */
static void resolve(void *module, const char *name, void *target, size_t size)
{
    void *symbol = dlsym(module, name);
    if (!symbol) {
        fprintf(stderr, "missing symbol %s\n", name);
        assert(symbol);
    }
    assert(size == sizeof(symbol));
    memcpy(target, &symbol, size);
}

typedef struct {
    uint8_t bytes[MAPPY_IMAGE_SIZE];
    size_t size;
} Image;

static void read_image(const char *name, Image *image)
{
    FILE *file = fopen(name, "rb");
    assert(file);
    image->size = fread(image->bytes, 1, sizeof(image->bytes), file);
    assert(fclose(file) == 0);
    assert(image->size == sizeof(image->bytes));
}

static bool load(const void *data, size_t size)
{
    struct retro_game_info game = {.data = data, .size = size};
    return core.retro_load_game(&game);
}

/* One frame: exactly one input poll, one picture and one audio batch. */
static void step(void)
{
    host.polls = host.videos = host.batches = 0;
    host.frames = 0;
    core.retro_run();
    assert(host.polls == 1 && host.videos == 1 && host.batches == 1);
    assert(host.frames == 801 || host.frames == 802);
    for (size_t i = 0; i < host.frames; ++i)
        assert(host.stereo[2 * i] == host.stereo[2 * i + 1]);
}

static uint32_t pixel(int x, int y)
{
    return host.pixels[y * MAPPY_SCREEN_WIDTH + x];
}

static int cell_is(int column, int row, uint32_t color)
{
    for (int y = 16 * row - 23; y < 16 * row - 7; ++y)
        for (int x = 8 * column - 24; x < 8 * column - 16; ++x)
            if (pixel(x, y) != color)
                return 0;
    return 1;
}

static size_t sounding(void)
{
    size_t count = 0;
    for (size_t i = 0; i < host.frames; ++i)
        count += host.stereo[2 * i] != 0;
    return count;
}

static void check_description(void)
{
    assert(core.retro_api_version() == RETRO_API_VERSION);

    struct retro_system_info info = {0};
    core.retro_get_system_info(&info);
    assert(strcmp(info.library_name, "MappyHour") == 0);
    assert(strcmp(info.library_version, "0.1.0-preview") == 0);
    assert(strcmp(info.valid_extensions, "mhd") == 0);
    assert(!info.need_fullpath && !info.block_extract);

    struct retro_system_av_info av = {0};
    core.retro_get_system_av_info(&av);
    assert(av.geometry.base_width == 192 && av.geometry.base_height == 222);
    assert(av.geometry.max_width == 192 && av.geometry.max_height == 222);
    assert(av.geometry.aspect_ratio == 4.0f / 3.0f);
    assert(av.timing.fps == 4772727.0 / 79648.0);
    assert(av.timing.sample_rate == 48000.0);
}

static unsigned check_trigger(const Image *diag)
{
    assert(load(diag->bytes, diag->size));
    assert(strcmp(host.line, "content loaded") == 0);

    host.trigger = 0;
    step();
    assert(cell_is(9, 4, GREY));
    assert(pixel(0, 0) == BLACK);
    assert(sounding() == 0);

    host.trigger = 1;
    size_t audible = 0;
    for (int i = 0; i < 3; ++i) {
        step();
        assert(cell_is(9, 4, YELLOW));
        assert(cell_is(23, 5, GREEN));
        audible += sounding();
    }
    assert(audible > 0);
    host.trigger = 0;
    core.retro_unload_game();
    return 1;
}

/* The same program without its sound writes: the picture answers, silently. */
static void check_silent_control(const Image *nosound)
{
    assert(load(nosound->bytes, nosound->size));
    host.trigger = 1;
    for (int i = 0; i < 3; ++i) {
        step();
        assert(cell_is(9, 4, YELLOW));
        assert(sounding() == 0);
    }
    host.trigger = 0;
    core.retro_unload_game();
}

static void check_refusals(const Image *diag)
{
    assert(!load(diag->bytes, 10));
    assert(strcmp(host.line, "content malformed") == 0);
    assert(!core.retro_load_game(NULL));
    assert(!load(NULL, diag->size));
    host.refuse_format = 1;
    assert(!load(diag->bytes, diag->size));
    host.refuse_format = 0;
}

/* The value of one key = "value" line of the .info file. */
static void info_value(const char *name, const char *key, char *value,
                       size_t capacity)
{
    FILE *file = fopen(name, "r");
    assert(file);
    char line[256];
    size_t key_length = strlen(key);
    unsigned found = 0;
    while (fgets(line, sizeof(line), file)) {
        if (strncmp(line, key, key_length) != 0 ||
            strncmp(line + key_length, " = \"", 4) != 0)
            continue;
        char *start = line + key_length + 4;
        char *end = strchr(start, '"');
        assert(end && (size_t)(end - start) < capacity);
        memcpy(value, start, (size_t)(end - start));
        value[end - start] = '\0';
        ++found;
    }
    assert(fclose(file) == 0 && found == 1);
}

static void check_metadata(const char *name)
{
    struct retro_system_info info = {0};
    core.retro_get_system_info(&info);
    char value[128];
    info_value(name, "corename", value, sizeof(value));
    assert(strcmp(value, info.library_name) == 0);
    info_value(name, "supported_extensions", value, sizeof(value));
    assert(strcmp(value, info.valid_extensions) == 0);
    info_value(name, "display_version", value, sizeof(value));
    assert(strcmp(value, info.library_version) == 0);
}

static void check_absent_features(void)
{
    uint8_t byte = 0;
    assert(core.retro_serialize_size() == 0);
    assert(!core.retro_serialize(&byte, sizeof(byte)));
    assert(!core.retro_unserialize(&byte, sizeof(byte)));
    for (unsigned id = 0; id <= RETRO_MEMORY_VIDEO_RAM; ++id) {
        assert(core.retro_get_memory_data(id) == NULL);
        assert(core.retro_get_memory_size(id) == 0);
    }
    assert(!core.retro_load_game_special(0, NULL, 0));
    assert(core.retro_get_region() == RETRO_REGION_NTSC);

    host.polls = host.videos = host.batches = 0;
    core.retro_run();
    assert(host.polls == 0 && host.videos == 0 && host.batches == 0);
}

static int picture_is_zero(void)
{
    for (size_t i = 0; i < MAPPY_SCREEN_PIXELS; ++i)
        if (host.pixels[i] != 0)
            return 0;
    return 1;
}

static void check_wrong_magic(const Image *diag)
{
    static Image wrong;
    wrong = *diag;
    wrong.bytes[0] = 'X';
    assert(!load(wrong.bytes, wrong.size));
    assert(strcmp(host.line, "content unsupported") == 0);
    assert(load(diag->bytes, diag->size));
    step();
    assert(cell_is(9, 4, GREY));
    core.retro_unload_game();
}

/* One frame of a stopped guest: nothing drawn and a whole frame of silence. */
static void stopped_step(void)
{
    step();
    assert(picture_is_zero());
    assert(host.frames == MAPPY_AUDIO_MAX_SAMPLES - 1);
    assert(sounding() == 0);
}

static void check_guest_stop(const Image *diag, const Image *fault)
{
    static const char stop[] =
        "guest opcode pc=8005 opcode=01 address=8005 cycles=17";

    /* An earlier game in the same module has drawn a picture. */
    assert(load(diag->bytes, diag->size));
    step();
    assert(!picture_is_zero());

    assert(load(fault->bytes, fault->size));
    unsigned lines = host.lines, messages = host.messages;
    stopped_step();
    assert(host.lines == lines + 1 && strcmp(host.line, stop) == 0);
    assert(host.messages == messages + 1);
    assert(strcmp(host.message, "guest stopped (see log)") == 0);
    for (int i = 0; i < 3; ++i)
        stopped_step();
    assert(host.lines == lines + 1 && host.messages == messages + 1);

    /* Reset runs the guest again, and its stop is reported again. */
    core.retro_reset();
    lines = host.lines;
    stopped_step();
    assert(host.lines == lines + 1 && strcmp(host.line, stop) == 0);
    assert(host.messages == messages + 2);
    assert(host.shutdowns == 0);
    core.retro_unload_game();
}

static void check_unsupported_video(const Image *badmode)
{
    assert(load(badmode->bytes, badmode->size));
    unsigned lines = host.lines;
    for (int i = 0; i < 4; ++i) {
        step();
        assert(picture_is_zero());
        assert(host.lines == lines + 1);
        assert(strcmp(host.line, "video unsupported") == 0);
    }
    core.retro_unload_game();
}

enum { RECORDED = 4 };

typedef struct {
    uint32_t pixels[RECORDED][MAPPY_SCREEN_PIXELS];
    int16_t stereo[RECORDED][2 * MAPPY_AUDIO_MAX_SAMPLES];
    size_t frames[RECORDED];
} Recording;

/* Idle, then trigger 1 held. */
static void record(Recording *recording)
{
    memset(recording, 0, sizeof(*recording));
    for (int i = 0; i < RECORDED; ++i) {
        host.trigger = i > 0;
        step();
        memcpy(recording->pixels[i], host.pixels, sizeof(host.pixels));
        memcpy(recording->stereo[i], host.stereo,
               host.frames * 2 * sizeof(host.stereo[0]));
        recording->frames[i] = host.frames;
    }
    host.trigger = 0;
}

static void check_reset_and_reload(const Image *diag)
{
    static Recording fresh, again;
    char unloaded[32];
    snprintf(unloaded, sizeof(unloaded), "unloaded frames=%d", RECORDED);

    assert(load(diag->bytes, diag->size));
    record(&fresh);
    core.retro_reset();
    record(&again);
    assert(memcmp(&fresh, &again, sizeof(fresh)) == 0);
    core.retro_unload_game();
    assert(strcmp(host.line, unloaded) == 0);

    for (int i = 0; i < 2; ++i) {
        assert(load(diag->bytes, diag->size));
        record(&again);
        assert(memcmp(&fresh, &again, sizeof(fresh)) == 0);
        core.retro_unload_game();
        assert(strcmp(host.line, unloaded) == 0);
    }
}

/* Random content and input through the loaded module, from a fixed seed. This
 * is a bounded deterministic check; coverage-guided fuzzing (a fuzzer, corpus
 * and CI budget) is deferred. The sanitized run finds reads past each image,
 * which is allocated at its exact length. */
static unsigned check_random(void)
{
    /* Implemented opcodes and operands that lead somewhere. Uniform bytes
     * mostly stop at the first instruction. */
    static const uint8_t likely[] = {
        0x00, 0x24, 0x2a, 0x3a, 0x47, 0x4a, 0x4c, 0x4d, 0x54, 0x57, 0x69,
        0x77, 0xc0, 0xc1, 0xc2, 0x30, 0x34, 0x36, 0x80, 0x01, 0x02, 0x03
    };
    static const uint8_t header[MAPPY_HEADER_SIZE] = {
        'M', 'H', 'D', 'G', 1, 1, 0, 0
    };
    uint32_t state = 0x4d415050u;
    unsigned cases = 0, accepted = 0;
    host.noise = 0x534d4f4bu;
    for (unsigned i = 0; i < 256; ++i) {
        int valid = i % 2 == 0;
        size_t size = valid ? (size_t)MAPPY_IMAGE_SIZE
                            : next_random(&state) % (MAPPY_IMAGE_SIZE + 17);
        uint8_t *image = malloc(size);
        assert(image || size == 0);
        for (size_t at = 0; at < size; ++at) {
            uint32_t value = next_random(&state);
            image[at] = i % 4 == 2
                ? likely[value % sizeof(likely)] : (uint8_t)value;
            if (at < MAPPY_HEADER_SIZE && (valid || value >> 8 & 7u))
                image[at] = header[at];
        }
        if (load(image, size)) {
            ++accepted;
            for (int frame = 0; frame < 4; ++frame) {
                host.polls = host.videos = host.batches = 0;
                host.frames = 0;
                core.retro_run();
                assert(host.polls == 1 && host.videos == 1);
                assert(host.batches <= 1);
                assert(host.frames <= MAPPY_AUDIO_MAX_SAMPLES);
            }
            core.retro_unload_game();
        }
        free(image);
        ++cases;
    }
    host.noise = 0;
    assert(accepted > 0 && accepted < cases);
    return cases;
}

int main(int argc, char **argv)
{
    if (argc != 7) {
        fputs("usage: libretro-smoke module diag nosound info fault badmode\n",
              stderr);
        return 2;
    }
    static Image diag, nosound, fault, badmode;
    read_image(argv[2], &diag);
    read_image(argv[3], &nosound);
    read_image(argv[5], &fault);
    read_image(argv[6], &badmode);

    void *module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!module) {
        fputs("module did not load\n", stderr);
        return 1;
    }
#define RESOLVE(name) resolve(module, #name, &core.name, sizeof(core.name));
    SYMBOLS(RESOLVE)
#undef RESOLVE

    core.retro_set_environment(host_environment);
    core.retro_set_video_refresh(host_video);
    core.retro_set_audio_sample(host_audio_sample);
    core.retro_set_audio_sample_batch(host_audio_batch);
    core.retro_set_input_poll(host_input_poll);
    core.retro_set_input_state(host_input_state);
    core.retro_init();

    check_description();
    unsigned inputs = check_trigger(&diag);
    check_silent_control(&nosound);
    check_refusals(&diag);
    check_metadata(argv[4]);
    check_absent_features();
    check_wrong_magic(&diag);
    check_guest_stop(&diag, &fault);
    check_unsupported_video(&badmode);
    check_reset_and_reload(&diag);
    unsigned random = check_random();

    core.retro_deinit();
    assert(dlclose(module) == 0);
    printf("libretro ok inputs=%u lifecycle=checked random=%u\n", inputs,
           random);
    return 0;
}
