/* SPDX-License-Identifier: Apache-2.0 */
/* A small libretro host. It loads the built module as a frontend would and
 * checks only what crosses the libretro interface. */
#include "libretro.h"
#include "machine.h"

#include <assert.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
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
    int refuse_format;
    int trigger;
} host;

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

int main(int argc, char **argv)
{
    if (argc != 4) {
        fputs("usage: libretro-smoke module diag nosound\n", stderr);
        return 2;
    }
    static Image diag, nosound;
    read_image(argv[2], &diag);
    read_image(argv[3], &nosound);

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

    core.retro_deinit();
    assert(dlclose(module) == 0);
    printf("libretro ok inputs=%u\n", inputs);
    return 0;
}
