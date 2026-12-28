/* SPDX-License-Identifier: Apache-2.0 */
/* A small libretro host. It loads the built module as a frontend would and
 * checks only what crosses the libretro interface. */
#define _POSIX_C_SOURCE 200809L /* symlink */
#include "libretro.h"
#include "machine.h"

#include <assert.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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
    BLACK = 0x000000, GREEN = 0x00ff00, CYAN = 0x00ffff, RED = 0xff0000,
    YELLOW = 0xffff00, GREY = 0xa1a09d,
    PITCH = MAPPY_SCREEN_WIDTH * 4,
    LAST_KEY_X = 18, LAST_KEY_Y = 12,
    PADS = 2, MAX_DESCRIPTORS = 32
};

#define PAD(id) (1u << RETRO_DEVICE_ID_JOYPAD_##id)

static Core core;

/* What the core handed to the host, and what the host answers. */
static struct {
    uint32_t pixels[MAPPY_SCREEN_PIXELS];
    int16_t stereo[2 * MAPPY_AUDIO_MAX_SAMPLES];
    size_t frames;
    unsigned polls, videos, batches;
    char line[256];
    unsigned lines;
    /* The WARN lines among them. */
    char warning[64];
    unsigned warnings;
    char message[64];
    unsigned messages, shutdowns;
    unsigned message_version;
    struct retro_input_descriptor descriptors[MAX_DESCRIPTORS];
    unsigned descriptor_count;
    int refuse_format;
    int refuse_log;
    /* Whether GET_SYSTEM_DIRECTORY is answered, and with what. */
    int answer_directory;
    const char *system_directory;
    /* Held RetroPad buttons of each port, one bit per button id. */
    unsigned pad[PADS];
    bool keyboard[RETROK_LAST];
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

/* Keypad notices are short; warnings about system files, refusals, guest
 * stops and unsupported video stay long enough to read. The kind decides what
 * each must be sent with. */
static enum retro_log_level kind_of(const char *text)
{
    if (strncmp(text, "Keypad: ", 8) == 0)
        return RETRO_LOG_INFO;
    if (strcmp(text, "firmware unrecognized") == 0 ||
        strcmp(text, "character ROM unrecognized") == 0)
        return RETRO_LOG_WARN;
    return RETRO_LOG_ERROR;
}

static void keep_message(const char *text)
{
    assert(strlen(text) < sizeof(host.message));
    snprintf(host.message, sizeof(host.message), "%s", text);
    ++host.messages;
}

static void host_log(enum retro_log_level level, const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(host.line, sizeof(host.line), format, arguments);
    va_end(arguments);
    assert(length > 0 && (size_t)length < sizeof(host.line));
    assert(host.line[length - 1] == '\n');
    host.line[length - 1] = '\0';
    /* A frontend that is not verbose may drop INFO, so every refusal and
     * guest stop must be an error. Only the two lifecycle lines are INFO, and
     * only the two warnings are WARN. */
    int routine = strcmp(host.line, "content loaded") == 0 ||
                  strncmp(host.line, "unloaded ", 9) == 0;
    assert(level == (routine ? RETRO_LOG_INFO : kind_of(host.line)));
    if (level == RETRO_LOG_WARN) {
        assert((size_t)length <= sizeof(host.warning));
        memcpy(host.warning, host.line, (size_t)length);
        ++host.warnings;
    }
    ++host.lines;
}

static bool host_environment(unsigned command, void *data)
{
    switch (command) {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        assert(*(const enum retro_pixel_format *)data ==
               RETRO_PIXEL_FORMAT_XRGB8888);
        return !host.refuse_format;
    case RETRO_ENVIRONMENT_SET_MESSAGE: {
        const struct retro_message *message = data;
        assert(host.message_version == 0);
        assert(message->frames ==
               (kind_of(message->msg) == RETRO_LOG_INFO ? 90 : 600));
        keep_message(message->msg);
        return true;
    }
    case RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION:
        if (host.message_version == 0)
            return false;
        *(unsigned *)data = host.message_version;
        return true;
    case RETRO_ENVIRONMENT_SET_MESSAGE_EXT: {
        const struct retro_message_ext *message = data;
        assert(host.message_version >= 1);
        enum retro_log_level kind = kind_of(message->msg);
        assert(message->duration == (kind == RETRO_LOG_INFO ? 1500 : 10000));
        assert(message->priority == (kind == RETRO_LOG_INFO ? 1 :
                                     kind == RETRO_LOG_WARN ? 2 : 3));
        assert(message->level == kind);
        assert(message->target == RETRO_MESSAGE_TARGET_ALL);
        assert(message->type == RETRO_MESSAGE_TYPE_NOTIFICATION);
        assert(message->progress == -1);
        keep_message(message->msg);
        return true;
    }
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS: {
        const struct retro_input_descriptor *entry = data;
        for (host.descriptor_count = 0; entry->description; ++entry) {
            assert(host.descriptor_count < MAX_DESCRIPTORS);
            host.descriptors[host.descriptor_count++] = *entry;
        }
        return true;
    }
    case RETRO_ENVIRONMENT_SHUTDOWN:
        ++host.shutdowns;
        return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        if (!host.answer_directory)
            return false;
        *(const char **)data = host.system_directory;
        return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
        if (host.refuse_log)
            return false;
        ((struct retro_log_callback *)data)->log = host_log;
        return true;
    default:
        return false;
    }
}

/* What a frontend passes while it only asks a loaded core about itself. */
static bool ignoring_environment(unsigned command, void *data)
{
    (void)command;
    (void)data;
    return false;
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
    if (device == RETRO_DEVICE_KEYBOARD)
        return port == 0 && id < RETROK_LAST && host.keyboard[id];
    return device == RETRO_DEVICE_JOYPAD && port < PADS && id < 16 &&
           (host.pad[port] >> id & 1u);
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

/* The largest absolute sample of the recorded batch, in a wider signed type so
 * the most negative sample cannot overflow. */
static long peak(void)
{
    long largest = 0;
    for (size_t i = 0; i < host.frames; ++i) {
        for (size_t channel = 0; channel < 2; ++channel) {
            long sample = host.stereo[2 * i + channel];
            long magnitude = sample < 0 ? -sample : sample;
            if (magnitude > largest)
                largest = magnitude;
        }
    }
    return largest;
}

/* The host delivery bound: a batch is at most MAPPY_AUDIO_MAX_SAMPLES frames
 * and its peak is within MAPPY_SOUND_CEILING in either direction. */
static int within(size_t frames, long level)
{
    return frames <= MAPPY_AUDIO_MAX_SAMPLES &&
           level <= MAPPY_SOUND_CEILING && level >= -MAPPY_SOUND_CEILING;
}

/* One frame: exactly one input poll, one picture and one audio batch. */
static void step(void)
{
    host.polls = host.videos = host.batches = 0;
    host.frames = 0;
    core.retro_run();
    assert(host.polls == 1 && host.videos == 1 && host.batches == 1);
    assert(host.frames == 801 || host.frames == 802);
    assert(within(host.frames, peak()));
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
    assert(strcmp(info.library_version, "0.5.0-preview") == 0);
    assert(strcmp(info.valid_extensions, "mhd|bin|0") == 0);
    assert(!info.need_fullpath && !info.block_extract);

    struct retro_system_av_info av = {0};
    core.retro_get_system_av_info(&av);
    assert(av.geometry.base_width == 192 && av.geometry.base_height == 222);
    assert(av.geometry.max_width == 192 && av.geometry.max_height == 222);
    assert(av.geometry.aspect_ratio == 4.0f / 3.0f);
    assert(av.timing.fps == 4772727.0 / 79648.0);
    assert(av.timing.sample_rate == 48000.0);
}

static void check_trigger(const Image *diag)
{
    assert(load(diag->bytes, diag->size));
    assert(strcmp(host.line, "content loaded") == 0);

    host.pad[0] = 0;
    step();
    assert(cell_is(9, 4, GREY));
    assert(pixel(0, 0) == BLACK);
    assert(sounding() == 0);

    host.pad[0] = PAD(B);
    size_t audible = 0;
    for (int i = 0; i < 3; ++i) {
        step();
        assert(cell_is(9, 4, YELLOW));
        assert(cell_is(23, 5, GREEN));
        audible += sounding();
    }
    assert(audible > 0);
    host.pad[0] = 0;
    core.retro_unload_game();
}

/* The same program without its sound writes: the picture answers, silently. */
static void check_silent_control(const Image *nosound)
{
    assert(load(nosound->bytes, nosound->size));
    host.pad[0] = PAD(B);
    for (int i = 0; i < 3; ++i) {
        step();
        assert(cell_is(9, 4, YELLOW));
        assert(sounding() == 0);
        assert(peak() == 0);
    }
    host.pad[0] = 0;
    core.retro_unload_game();
}

/* The last load sent exactly one more log line and one message, both this. */
static void refused(unsigned lines, unsigned messages, const char *text)
{
    assert(host.lines == lines + 1 && strcmp(host.line, text) == 0);
    assert(host.messages == messages + 1 && strcmp(host.message, text) == 0);
}

static void check_refusals(const Image *diag, unsigned message_version)
{
    host.message_version = message_version;
    unsigned lines = host.lines, messages = host.messages;
    assert(!load(diag->bytes, 10));
    refused(lines++, messages++, "content malformed");
    assert(!core.retro_load_game(NULL));
    refused(lines++, messages++, "content missing");
    assert(!load(NULL, diag->size));
    refused(lines++, messages++, "content missing");
    host.refuse_format = 1;
    assert(!load(diag->bytes, diag->size));
    refused(lines, messages, "XRGB8888 unsupported");
    host.refuse_format = 0;
    host.message_version = 0;
}

/* Every control: the button that holds it, its cell and lit colour. A keypad
 * key has no button of its own. The keys are listed in selector order; number
 * is 0 to 9 for keys 0 to 9, 10 for CL and 11 for EN. */
typedef struct {
    unsigned port, button;
    int column, row;
    uint32_t color;
    const char *key;
    int number;
} Control;

static const Control controls[] = {
    {0, PAD(LEFT), 5, 4, YELLOW, NULL, 0},
    {0, PAD(UP), 6, 3, YELLOW, NULL, 0},
    {0, PAD(DOWN), 6, 5, YELLOW, NULL, 0},
    {0, PAD(RIGHT), 7, 4, YELLOW, NULL, 0},
    {0, PAD(B), 9, 4, YELLOW, NULL, 0},
    {0, PAD(A), 11, 4, YELLOW, NULL, 0},
    {1, PAD(LEFT), 5, 8, YELLOW, NULL, 0},
    {1, PAD(UP), 6, 7, YELLOW, NULL, 0},
    {1, PAD(DOWN), 6, 9, YELLOW, NULL, 0},
    {1, PAD(RIGHT), 7, 8, YELLOW, NULL, 0},
    {1, PAD(B), 9, 8, YELLOW, NULL, 0},
    {1, PAD(A), 11, 8, YELLOW, NULL, 0},
    {0, PAD(START), 23, 3, RED, NULL, 0},
    {0, 0, 16, 3, CYAN, "1", 1},
    {0, 0, 18, 3, CYAN, "2", 2},
    {0, 0, 20, 3, CYAN, "3", 3},
    {0, 0, 16, 5, CYAN, "4", 4},
    {0, 0, 18, 5, CYAN, "5", 5},
    {0, 0, 20, 5, CYAN, "6", 6},
    {0, 0, 16, 7, CYAN, "7", 7},
    {0, 0, 18, 7, CYAN, "8", 8},
    {0, 0, 20, 7, CYAN, "9", 9},
    {0, 0, 16, 9, CYAN, "CL", 10},
    {0, 0, 18, 9, CYAN, "0", 0},
    {0, 0, 20, 9, CYAN, "EN", 11}
};

enum {
    CONTROLS = sizeof(controls) / sizeof(controls[0]),
    KEYS = 12,
    FIRST_KEY = CONTROLS - KEYS
};

/* The colour of the last-key cell is the palette colour number + 2. */
static const uint32_t latch_colors[KEYS] = {
    0x0000ff, 0xa100ff, 0x00ff00, 0xa0ff9d, 0x00ffff, 0x00a100,
    0xff0000, 0xffa100, 0xff00ff, 0xffa09f, 0xffff00, 0xa3a000
};

static uint32_t idle[MAPPY_SCREEN_PIXELS];

/* A fresh game with nothing held; its idle picture is kept. */
static void start_idle(const Image *diag)
{
    host.pad[0] = host.pad[1] = 0;
    assert(load(diag->bytes, diag->size));
    step();
    memcpy(idle, host.pixels, sizeof(idle));
}

/* The pixels that differ from the idle picture are exactly those of the listed
 * cells. */
static void changed_only(const int (*cells)[2], size_t count)
{
    for (int y = 0; y < MAPPY_SCREEN_HEIGHT; ++y) {
        for (int x = 0; x < MAPPY_SCREEN_WIDTH; ++x) {
            int expected = 0;
            for (size_t i = 0; i < count; ++i)
                expected |= (x + 24) / 8 == cells[i][0] &&
                            (y + 23) / 16 == cells[i][1];
            assert((pixel(x, y) != idle[y * MAPPY_SCREEN_WIDTH + x]) ==
                   expected);
        }
    }
}

/* One frame with these buttons on port 0, then one with none. */
static void tap(unsigned buttons)
{
    host.pad[0] = buttons;
    step();
    host.pad[0] = 0;
    step();
}

/* Hold X for one frame and check that exactly the listed key is down. */
static void press_selected(const Control *key)
{
    const int cells[2][2] = {
        {key->column, key->row}, {LAST_KEY_X, LAST_KEY_Y}
    };
    host.pad[0] = PAD(X);
    step();
    assert(cell_is(key->column, key->row, CYAN));
    assert(cell_is(LAST_KEY_X, LAST_KEY_Y, latch_colors[key->number]));
    changed_only(cells, 2);
    host.pad[0] = 0;
    step();
    assert(cell_is(key->column, key->row, GREY));
    changed_only(cells + 1, 1);
}

static void check_button(const Image *diag, const Control *control)
{
    int cells[2][2] = {{control->column, control->row}, {23, 5}};
    /* Player 1 trigger 1 also lights the sound marker. */
    size_t count = control->port == 0 && control->button == PAD(B) ? 2 : 1;
    start_idle(diag);
    assert(cell_is(control->column, control->row, GREY));
    host.pad[control->port] = control->button;
    step();
    assert(cell_is(control->column, control->row, control->color));
    changed_only((const int (*)[2])cells, count);
    host.pad[control->port] = 0;
    step();
    assert(cell_is(control->column, control->row, GREY));
    changed_only((const int (*)[2])cells, 0);
    core.retro_unload_game();
}

/* The key is reached with L and R only, then held with X. */
static void check_key(const Image *diag, size_t position)
{
    start_idle(diag);
    for (size_t i = 0; i < position; ++i)
        tap(PAD(R));
    press_selected(&controls[FIRST_KEY + position]);
    core.retro_unload_game();
}

static unsigned check_controls(const Image *diag, unsigned *keypad)
{
    unsigned inputs = 0;
    *keypad = 0;
    for (size_t i = 0; i < CONTROLS; ++i) {
        if (controls[i].key) {
            check_key(diag, i - FIRST_KEY);
            ++*keypad;
        } else {
            check_button(diag, &controls[i]);
        }
        ++inputs;
    }
    return inputs;
}

/* Buttons with no control leave the picture and the selection alone. */
static void check_unused_buttons(const Image *diag)
{
    static const struct {
        unsigned port, button;
    } unused[] = {
        {0, PAD(SELECT)}, {0, PAD(Y)}, {1, PAD(SELECT)}, {1, PAD(Y)},
        {1, PAD(START)}, {1, PAD(L)}, {1, PAD(R)}, {1, PAD(X)},
        {0, PAD(L2)}, {0, PAD(R2)}, {1, PAD(L2)}, {1, PAD(R2)}
    };
    start_idle(diag);
    unsigned messages = host.messages;
    for (size_t i = 0; i < sizeof(unused) / sizeof(unused[0]); ++i) {
        host.pad[unused[i].port] = unused[i].button;
        step();
        changed_only(NULL, 0);
        host.pad[unused[i].port] = 0;
    }
    assert(host.messages == messages);
    core.retro_unload_game();
}

/* The next change sends exactly this one message, however long it is held. */
static void select_one(unsigned button, const char *name)
{
    char expected[16];
    snprintf(expected, sizeof(expected), "Keypad: %s", name);
    unsigned messages = host.messages;
    host.pad[0] = button;
    for (int i = 0; i < 3; ++i)
        step();
    host.pad[0] = 0;
    step();
    assert(host.messages == messages + 1);
    assert(strcmp(host.message, expected) == 0);
}

static void check_selector(const Image *diag, unsigned message_version)
{
    const Control *one = &controls[FIRST_KEY];
    host.message_version = message_version;

    start_idle(diag);
    unsigned messages = host.messages;
    step();
    assert(host.messages == messages);
    for (size_t i = 1; i <= KEYS; ++i)
        select_one(PAD(R), controls[FIRST_KEY + i % KEYS].key);
    select_one(PAD(L), "EN");
    select_one(PAD(R), "1");

    /* Both edges in one frame change nothing. */
    messages = host.messages;
    tap(PAD(L) | PAD(R));
    assert(host.messages == messages);
    press_selected(one);

    /* The key is latched when X goes down, and L and R wait for X to go up. */
    host.pad[0] = PAD(X);
    step();
    static const unsigned during[] = {PAD(R), 0, PAD(L), 0, PAD(R)};
    for (size_t i = 0; i < sizeof(during) / sizeof(during[0]); ++i) {
        host.pad[0] = PAD(X) | during[i];
        step();
        assert(cell_is(one->column, one->row, CYAN));
        assert(cell_is(LAST_KEY_X, LAST_KEY_Y, latch_colors[one->number]));
    }
    /* R stays held after X: that is not a new press. */
    host.pad[0] = PAD(R);
    step();
    host.pad[0] = 0;
    step();
    assert(host.messages == messages);
    press_selected(one);

    /* Reset and load both select 1 again. */
    select_one(PAD(R), "2");
    core.retro_reset();
    step();
    press_selected(one);
    select_one(PAD(R), "2");
    core.retro_unload_game();
    start_idle(diag);
    press_selected(one);

    /* L or R already held at reset or load is not a new press. */
    static const unsigned held[] = {PAD(L), PAD(R)};
    for (size_t i = 0; i < sizeof(held) / sizeof(held[0]); ++i) {
        for (int reload = 0; reload < 2; ++reload) {
            host.pad[0] = held[i];
            step();
            if (reload) {
                core.retro_unload_game();
                assert(load(diag->bytes, diag->size));
            } else {
                core.retro_reset();
            }
            messages = host.messages;
            step();
            step();
            host.pad[0] = 0;
            step();
            assert(host.messages == messages);
            press_selected(one);
        }
    }
    core.retro_unload_game();
    host.message_version = 0;
}

/* Both host keys of each console key, in the order of the keypad entries of
 * controls. */
static const unsigned bindings[KEYS][2] = {
    {RETROK_1, RETROK_KP1}, {RETROK_2, RETROK_KP2}, {RETROK_3, RETROK_KP3},
    {RETROK_4, RETROK_KP4}, {RETROK_5, RETROK_KP5}, {RETROK_6, RETROK_KP6},
    {RETROK_7, RETROK_KP7}, {RETROK_8, RETROK_KP8}, {RETROK_9, RETROK_KP9},
    {RETROK_BACKSPACE, RETROK_KP_PERIOD}, {RETROK_0, RETROK_KP0},
    {RETROK_KP_ENTER, RETROK_EQUALS}
};

static unsigned check_keyboard(const Image *diag)
{
    unsigned bound = 0;
    for (size_t i = 0; i < KEYS; ++i) {
        const Control *key = &controls[FIRST_KEY + i];
        const int cells[2][2] = {
            {key->column, key->row}, {LAST_KEY_X, LAST_KEY_Y}
        };
        for (int n = 0; n < 2; ++n) {
            start_idle(diag);
            host.keyboard[bindings[i][n]] = true;
            step();
            assert(cell_is(key->column, key->row, CYAN));
            assert(cell_is(LAST_KEY_X, LAST_KEY_Y, latch_colors[key->number]));
            changed_only(cells, 2);
            host.keyboard[bindings[i][n]] = false;
            step();
            changed_only(cells + 1, 1);
            core.retro_unload_game();
            ++bound;
        }
    }
    return bound;
}

/* Every host key without a console key, held together. Among them are those a
 * frontend binds to its own actions and pad buttons. */
static void check_unbound_keys(const Image *diag)
{
    start_idle(diag);
    for (size_t i = 0; i < RETROK_LAST; ++i)
        host.keyboard[i] = true;
    for (size_t i = 0; i < KEYS; ++i)
        host.keyboard[bindings[i][0]] = host.keyboard[bindings[i][1]] = false;
    step();
    changed_only(NULL, 0);
    memset(host.keyboard, 0, sizeof(host.keyboard));
    core.retro_unload_game();
}

static void check_key_with_direction(const Image *diag)
{
    const Control *left = &controls[0];
    const Control *five = &controls[FIRST_KEY + 4];
    const int cells[3][2] = {
        {left->column, left->row}, {five->column, five->row},
        {LAST_KEY_X, LAST_KEY_Y}
    };
    start_idle(diag);
    host.pad[0] = left->button;
    host.keyboard[RETROK_5] = true;
    step();
    assert(cell_is(left->column, left->row, left->color));
    assert(cell_is(five->column, five->row, CYAN));
    changed_only(cells, 3);
    host.pad[0] = 0;
    host.keyboard[RETROK_5] = false;
    core.retro_unload_game();
}

static void check_descriptors(const Image *diag)
{
    static const struct {
        unsigned port, id;
        const char *name;
    } expected[] = {
        {0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
        {0, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
        {0, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
        {0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
        {0, RETRO_DEVICE_ID_JOYPAD_B, "Trigger 1"},
        {0, RETRO_DEVICE_ID_JOYPAD_A, "Trigger 2"},
        {0, RETRO_DEVICE_ID_JOYPAD_START, "Pause"},
        {0, RETRO_DEVICE_ID_JOYPAD_L, "Previous Keypad Key"},
        {0, RETRO_DEVICE_ID_JOYPAD_R, "Next Keypad Key"},
        {0, RETRO_DEVICE_ID_JOYPAD_X, "Press Selected Key"},
        {1, RETRO_DEVICE_ID_JOYPAD_LEFT, "Left"},
        {1, RETRO_DEVICE_ID_JOYPAD_UP, "Up"},
        {1, RETRO_DEVICE_ID_JOYPAD_DOWN, "Down"},
        {1, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Right"},
        {1, RETRO_DEVICE_ID_JOYPAD_B, "Trigger 1"},
        {1, RETRO_DEVICE_ID_JOYPAD_A, "Trigger 2"}
    };
    enum { EXPECTED = sizeof(expected) / sizeof(expected[0]) };

    host.descriptor_count = 0;
    assert(load(diag->bytes, diag->size));
    assert(host.descriptor_count == EXPECTED);
    for (size_t i = 0; i < EXPECTED; ++i) {
        unsigned found = 0;
        for (size_t n = 0; n < EXPECTED; ++n) {
            const struct retro_input_descriptor *entry = &host.descriptors[n];
            found += entry->port == expected[i].port &&
                     entry->device == RETRO_DEVICE_JOYPAD &&
                     entry->index == 0 && entry->id == expected[i].id &&
                     strcmp(entry->description, expected[i].name) == 0;
        }
        assert(found == 1);
    }
    core.retro_unload_game();
}

/* The system files the core reads. */
#define FIRMWARE_NAME "upd7801g.s01"
#define CHR_NAME "epochtv.chr.s02"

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

/* The .info file says what the loaded core does. */
static void check_metadata(const char *name, const Image *diag)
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
    info_value(name, "needs_fullpath", value, sizeof(value));
    assert(strcmp(value, info.need_fullpath ? "true" : "false") == 0);
    info_value(name, "savestate", value, sizeof(value));
    assert(strcmp(value, core.retro_serialize_size() ? "true" : "false") == 0);

    /* The two system files the core reads. The diagnostic needs neither. */
    info_value(name, "firmware_count", value, sizeof(value));
    assert(strcmp(value, "2") == 0);
    info_value(name, "firmware0_path", value, sizeof(value));
    assert(strcmp(value, FIRMWARE_NAME) == 0);
    info_value(name, "firmware1_path", value, sizeof(value));
    assert(strcmp(value, CHR_NAME) == 0);
    info_value(name, "firmware0_opt", value, sizeof(value));
    assert(strcmp(value, "true") == 0);
    info_value(name, "firmware1_opt", value, sizeof(value));
    assert(strcmp(value, "true") == 0);

    host.descriptor_count = 0;
    assert(load(diag->bytes, diag->size));
    core.retro_unload_game();
    info_value(name, "input_descriptors", value, sizeof(value));
    assert(strcmp(value, host.descriptor_count ? "true" : "false") == 0);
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
    unsigned lines = host.lines, messages = host.messages;
    assert(!load(wrong.bytes, wrong.size));
    refused(lines, messages, "content unsupported");
    assert(load(diag->bytes, diag->size));
    step();
    assert(cell_is(9, 4, GREY));
    core.retro_unload_game();
}

/* A refused load leaves the running game as it was: its picture, its keypad
 * selection and the image that reset loads again. */
static void check_refused_load_keeps_game(const Image *diag)
{
    static Image wrong;
    wrong = *diag;
    wrong.bytes[0] = 'X';
    const Control *two = &controls[FIRST_KEY + 1];
    const int latched[1][2] = {{LAST_KEY_X, LAST_KEY_Y}};

    /* Select key 2 and press it, so host and guest both hold some state. */
    start_idle(diag);
    tap(PAD(R));
    press_selected(two);

    assert(!load(diag->bytes, 10));
    assert(!load(wrong.bytes, wrong.size));
    host.refuse_format = 1;
    assert(!load(diag->bytes, diag->size));
    host.refuse_format = 0;
    assert(!core.retro_load_game(NULL));

    step();
    changed_only(latched, 1);
    press_selected(two);

    core.retro_reset();
    step();
    changed_only(NULL, 0);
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

static void check_guest_stop(const Image *diag, const Image *fault,
                             unsigned message_version)
{
    static const char stop[] =
        "guest opcode pc=8005 opcode=06 address=8005 cycles=17";
    /* The message has to carry the reason: a frontend that is not logging
     * has nothing else to show. */
    static const char shown[] =
        "guest stopped: opcode pc=8005 opcode=06 address=8005";
    host.message_version = message_version;

    /* An earlier game in the same module has drawn a picture. */
    assert(load(diag->bytes, diag->size));
    step();
    assert(!picture_is_zero());

    assert(load(fault->bytes, fault->size));
    unsigned lines = host.lines, messages = host.messages;
    stopped_step();
    assert(host.lines == lines + 1 && strcmp(host.line, stop) == 0);
    assert(host.messages == messages + 1);
    assert(strcmp(host.message, shown) == 0);
    for (int i = 0; i < 3; ++i)
        stopped_step();
    assert(host.lines == lines + 1 && host.messages == messages + 1);

    /* Reset runs the guest again, and its stop is reported again. */
    core.retro_reset();
    lines = host.lines;
    stopped_step();
    assert(host.lines == lines + 1 && strcmp(host.line, stop) == 0);
    assert(host.messages == messages + 2);
    assert(strcmp(host.message, shown) == 0);
    assert(host.shutdowns == 0);
    core.retro_unload_game();
    host.message_version = 0;
}

static void check_unsupported_video(const Image *badmode,
                                    unsigned message_version)
{
    host.message_version = message_version;
    assert(load(badmode->bytes, badmode->size));
    unsigned lines = host.lines, messages = host.messages;
    for (int i = 0; i < 4; ++i) {
        step();
        assert(picture_is_zero());
        assert(host.lines == lines + 1);
        assert(strcmp(host.line, "video unsupported") == 0);
        assert(host.messages == messages + 1);
        assert(strcmp(host.message, "video unsupported") == 0);
    }
    core.retro_unload_game();
    host.message_version = 0;
}

/* Draw a picture, then press the trigger that makes this image stop or select
 * an unsupported mode: that picture is submitted again, unchanged. */
static void check_picture_is_kept(const Image *image, const char *line)
{
    host.pad[0] = 0;
    assert(load(image->bytes, image->size));
    step();
    assert(cell_is(9, 4, GREY));
    memcpy(idle, host.pixels, sizeof(idle));

    host.pad[0] = PAD(B);
    unsigned lines = host.lines;
    for (int i = 0; i < 3; ++i) {
        step();
        assert(host.lines == lines + 1);
        assert(strncmp(host.line, line, strlen(line)) == 0);
        changed_only(NULL, 0);
    }

    /* Reset clears it, and the trigger still held allows no new picture. The
     * next stop or unsupported mode is reported again. */
    core.retro_reset();
    lines = host.lines;
    step();
    assert(picture_is_zero());
    assert(host.lines == lines + 1);
    assert(strncmp(host.line, line, strlen(line)) == 0);
    host.pad[0] = 0;
    core.retro_unload_game();
}

enum { RECORDED = 4 };

typedef struct {
    uint32_t pixels[RECORDED][MAPPY_SCREEN_PIXELS];
    int16_t stereo[RECORDED][2 * MAPPY_AUDIO_MAX_SAMPLES];
    size_t frames[RECORDED];
} Recording;

/* The bound predicate has teeth: the in-range case passes, one frame too many
 * and a peak beyond the ceiling in either direction are refused. Then a
 * multi-frame sweep keeps every diagnostic batch inside the bound. */
static void check_host_audio_bounds(const Image *diag)
{
    enum { FRAMES = 32 };
    /* The unchanged in-range case passes. */
    assert(within((size_t)MAPPY_AUDIO_MAX_SAMPLES, MAPPY_SOUND_CEILING));
    /* One more frame than the bound, one sample above the ceiling, and one
     * below the negative ceiling are each refused. */
    assert(!within((size_t)(MAPPY_AUDIO_MAX_SAMPLES + 1), 0));
    assert(!within((size_t)1, MAPPY_SOUND_CEILING + 1));
    assert(!within((size_t)1, -MAPPY_SOUND_CEILING - 1));

    /* Many frames, each bounded and within the ceiling. */
    host.pad[0] = 0;
    assert(load(diag->bytes, diag->size));
    for (int frame = 0; frame < FRAMES; ++frame) {
        step();
        assert(within(host.frames, peak()));
    }
    core.retro_unload_game();
}

/* Every frame from load submits the samples that are due, none lost or added.
 * The run is long enough for frames of 802. */
static void check_audio_total(const Image *diag)
{
    enum { FRAMES = 600 };
    uint64_t total = 0;
    host.pad[0] = 0;
    assert(load(diag->bytes, diag->size));
    for (uint64_t frame = 1; frame <= FRAMES; ++frame) {
        step();
        total += host.frames;
        /* The machine keeps guest time in whole states, then in samples. */
        uint64_t states = frame * MAPPY_STATE_HZ *
            MAPPY_FRAME_RATE_DENOMINATOR / MAPPY_FRAME_RATE_NUMERATOR;
        assert(total == states * MAPPY_AUDIO_RATE / MAPPY_STATE_HZ);
    }
    assert(total > 801u * FRAMES);
    core.retro_unload_game();
}

/* L and R presses alone: the same pictures and samples as an idle run. */
static void check_selection_is_host_only(const Image *diag)
{
    static Recording idle_run, selecting;
    static const unsigned buttons[RECORDED] = {0, PAD(R), PAD(L), PAD(R)};
    Recording *runs[] = {&idle_run, &selecting};
    for (int run = 0; run < 2; ++run) {
        memset(runs[run], 0, sizeof(*runs[run]));
        assert(load(diag->bytes, diag->size));
        unsigned messages = host.messages;
        for (int i = 0; i < RECORDED; ++i) {
            host.pad[0] = run ? buttons[i] : 0;
            step();
            memcpy(runs[run]->pixels[i], host.pixels, sizeof(host.pixels));
            memcpy(runs[run]->stereo[i], host.stereo,
                   host.frames * 2 * sizeof(host.stereo[0]));
            runs[run]->frames[i] = host.frames;
        }
        host.pad[0] = 0;
        assert(host.messages == messages + (run ? 3u : 0u));
        core.retro_unload_game();
    }
    assert(memcmp(&idle_run, &selecting, sizeof(idle_run)) == 0);
}

/* Idle, then trigger 1 held. */
static void record(Recording *recording)
{
    memset(recording, 0, sizeof(*recording));
    for (int i = 0; i < RECORDED; ++i) {
        host.pad[0] = i > 0 ? PAD(B) : 0;
        step();
        memcpy(recording->pixels[i], host.pixels, sizeof(host.pixels));
        memcpy(recording->stereo[i], host.stereo,
               host.frames * 2 * sizeof(host.stereo[0]));
        recording->frames[i] = host.frames;
    }
    host.pad[0] = 0;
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

    /* RetroArch sets the environment again while a game runs and answers
     * nothing for a moment. The logger it gave earlier must be kept. */
    assert(load(diag->bytes, diag->size));
    core.retro_set_environment(ignoring_environment);
    host.refuse_log = 1;
    core.retro_set_environment(host_environment);
    host.refuse_log = 0;
    record(&again);
    assert(memcmp(&fresh, &again, sizeof(fresh)) == 0);
    core.retro_unload_game();
    assert(strcmp(host.line, unloaded) == 0);
}

/* The work directory: it holds the stand-ins and serves as the system
 * directory. */
static const char *work_directory;
static uint8_t stand_in_firmware[MAPPY_FIRMWARE_SIZE];
static uint8_t stand_in_cart[MAPPY_CART_SIZE];
/* System files with the CRC-32 of the usual ones. */
static uint8_t known_firmware[MAPPY_FIRMWARE_SIZE];
static uint8_t known_chr[MAPPY_CHR_SIZE];

static void work_path(const char *name, char *path, size_t capacity)
{
    int length = snprintf(path, capacity, "%s/%s", work_directory, name);
    assert(length > 0 && (size_t)length < capacity);
}

static void read_work(const char *name, uint8_t *bytes, size_t size)
{
    char path[1024];
    work_path(name, path, sizeof(path));
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t got = fread(bytes, 1, size, file);
    assert(got == size);
    assert(fclose(file) == 0);
}

/* Put a system file of this size in place, or take it away when bytes is
 * NULL. */
static void system_file(const char *name, const uint8_t *bytes, size_t size)
{
    char path[1024];
    work_path(name, path, sizeof(path));
    if (!bytes) {
        remove(path);
        return;
    }
    FILE *file = fopen(path, "wb");
    assert(file);
    size_t put = fwrite(bytes, 1, size, file);
    assert(put == size);
    assert(fclose(file) == 0);
}

/* The stand-in firmware and nothing else, in an answered system directory. */
static void offer_firmware(void)
{
    system_file(FIRMWARE_NAME, stand_in_firmware, sizeof(stand_in_firmware));
    system_file(CHR_NAME, NULL, 0);
    host.system_directory = work_directory;
    host.answer_directory = 1;
}

static void withdraw_firmware(void)
{
    system_file(FIRMWARE_NAME, NULL, 0);
    system_file(CHR_NAME, NULL, 0);
    host.system_directory = NULL;
    host.answer_directory = 0;
}

/* The stand-in cartridge boots, shows player 1 trigger 1, plays its tone, and
 * reset gives the same frames again. The mono mixer reaches the frontend as an
 * equal pair on both channels. */
static void check_retail_boot(void)
{
    static Recording fresh, again;
    int heard = 0;
    offer_firmware();
    host.pad[0] = 0;
    assert(load(stand_in_cart, sizeof(stand_in_cart)));
    assert(strcmp(host.line, "content loaded") == 0);
    record(&fresh);
    for (int i = 0; i < RECORDED; ++i) {
        memcpy(host.pixels, fresh.pixels[i], sizeof(host.pixels));
        assert(cell_is(9, 4, i > 0 ? YELLOW : GREY));
        long frame_peak = 0;
        for (size_t n = 0; n < fresh.frames[i]; ++n) {
            int16_t left = fresh.stereo[i][2 * n];
            int16_t right = fresh.stereo[i][2 * n + 1];
            assert(left == right);
            assert(left == 0 || left == 8192 || left == -8192);
            assert(left >= -MAPPY_SOUND_CEILING &&
                   left <= MAPPY_SOUND_CEILING);
            long magnitude = left < 0 ? -(long)left : (long)left;
            if (magnitude > frame_peak)
                frame_peak = magnitude;
            if (left != 0)
                heard = 1;
        }
        assert(within(fresh.frames[i], frame_peak));
    }
    assert(heard);
    core.retro_reset();
    record(&again);
    assert(memcmp(&fresh, &again, sizeof(fresh)) == 0);
    core.retro_unload_game();
    withdraw_firmware();
}

static void refuse_load(const void *data, size_t size, const char *text)
{
    unsigned lines = host.lines, messages = host.messages;
    assert(!load(data, size));
    refused(lines, messages, text);
}

/* The work directory padded with slashes to this length, which names the same
 * directory. */
static const char *padded_directory(size_t length)
{
    static char padded[4096];
    size_t used = strlen(work_directory);
    assert(used < length && length < sizeof(padded));
    memset(padded, '/', length);
    memcpy(padded, work_directory, used);
    padded[length] = '\0';
    return padded;
}

/* A system file that is there and cannot be read is not taken for absent: a
 * directory in its place opens and does not read, and a link to itself does
 * not open. */
static void refuse_unreadable(const char *name, const void *cart,
                              const char *text)
{
    char path[1024];
    work_path(name, path, sizeof(path));
    system_file(name, NULL, 0);
    assert(mkdir(path, 0700) == 0);
    refuse_load(cart, MAPPY_CART_SIZE, text);
    system_file(name, NULL, 0);
    assert(symlink(name, path) == 0);
    refuse_load(cart, MAPPY_CART_SIZE, text);
    system_file(name, NULL, 0);
}

/* A path that does not fit is a file that cannot be read. */
static void check_long_paths(const void *cart)
{
    static char long_directory[5000];
    memset(long_directory, 'a', sizeof(long_directory) - 1);
    host.system_directory = long_directory;
    refuse_load(cart, MAPPY_CART_SIZE, "firmware unreadable");

    /* Cut at 4095 characters, this firmware path names "u" in the work
     * directory, which holds a loadable firmware: only the length check
     * refuses it. That needs a host whose paths reach 4095 characters; on a
     * shorter one the open fails either way. */
    system_file("u", stand_in_firmware, sizeof(stand_in_firmware));
    host.system_directory = padded_directory(4093);
    refuse_load(cart, MAPPY_CART_SIZE, "firmware unreadable");
    system_file("u", NULL, 0);

    /* Here the firmware's path fits and the longer character ROM's does not.
     * A host with shorter paths cannot open the firmware either. */
    system_file(CHR_NAME, known_chr, sizeof(known_chr));
    host.system_directory = padded_directory(4080);
    char path[4200];
    int length = snprintf(path, sizeof(path), "%s/%s", host.system_directory,
                          FIRMWARE_NAME);
    assert(length == 4093);
    FILE *file = fopen(path, "rb");
    refuse_load(cart, MAPPY_CART_SIZE,
                file ? "character ROM unreadable" : "firmware unreadable");
    if (file)
        assert(fclose(file) == 0);
    system_file(CHR_NAME, NULL, 0);
    host.system_directory = work_directory;
}

/* Every retail refusal while this content runs with trigger 1 held: each is
 * one fixed line and message, and the game keeps its picture and what reset
 * loads. */
static void check_retail_refusals(const void *running, size_t running_size,
                                  unsigned message_version)
{
    /* One byte more than each file, to make it too long. */
    static const uint8_t zeros[MAPPY_CART_SIZE + 1];
    /* The cartridge of every refused load differs from the running one: had
     * one been retained, reset would show it. */
    static uint8_t other_cart[MAPPY_CART_SIZE];
    memcpy(other_cart, stand_in_cart, sizeof(other_cart));
    other_cart[0] = 'h';

    host.message_version = message_version;
    offer_firmware();
    assert(load(running, running_size));
    host.pad[0] = PAD(B);
    step();
    step();
    assert(cell_is(9, 4, YELLOW));
    memcpy(idle, host.pixels, sizeof(idle));

    system_file(FIRMWARE_NAME, NULL, 0);
    refuse_load(other_cart, sizeof(other_cart), "firmware missing");
    system_file(FIRMWARE_NAME, stand_in_firmware, sizeof(stand_in_firmware));
    host.answer_directory = 0;
    refuse_load(other_cart, sizeof(other_cart), "firmware missing");
    host.answer_directory = 1;
    host.system_directory = NULL;
    refuse_load(other_cart, sizeof(other_cart), "firmware missing");
    host.system_directory = work_directory;
    check_long_paths(other_cart);
    refuse_unreadable(FIRMWARE_NAME, other_cart, "firmware unreadable");
    system_file(FIRMWARE_NAME, stand_in_firmware, sizeof(stand_in_firmware));
    refuse_unreadable(CHR_NAME, other_cart, "character ROM unreadable");

    system_file(FIRMWARE_NAME, zeros, MAPPY_FIRMWARE_SIZE - 1);
    refuse_load(other_cart, sizeof(other_cart), "firmware wrong size");
    system_file(FIRMWARE_NAME, zeros, MAPPY_FIRMWARE_SIZE + 1);
    refuse_load(other_cart, sizeof(other_cart), "firmware wrong size");
    /* Another firmware of the right size: had the refused load retained it,
     * reset would show it. */
    system_file(FIRMWARE_NAME, zeros, MAPPY_FIRMWARE_SIZE);
    system_file(CHR_NAME, zeros, MAPPY_CHR_SIZE - 1);
    refuse_load(other_cart, sizeof(other_cart),
                "character ROM wrong size");
    system_file(CHR_NAME, zeros, MAPPY_CHR_SIZE + 1);
    refuse_load(other_cart, sizeof(other_cart),
                "character ROM wrong size");

    static const size_t sizes[] = {
        0, 3, MAPPY_CART_SIZE - 1, MAPPY_CART_SIZE + 1
    };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
        refuse_load(zeros, sizes[i], "cartridge wrong size");
    /* A truncated image is told by its magic. */
    refuse_load("MHDG\1\1\0\0\0\0", 10, "content malformed");

    step();
    changed_only(NULL, 0);
    core.retro_reset();
    step();
    step();
    changed_only(NULL, 0);
    host.pad[0] = 0;
    core.retro_unload_game();
    withdraw_firmware();
    host.message_version = 0;
}

/* Load the stand-in cartridge, which must be taken with exactly this warning,
 * or with none when text is NULL. */
static void load_warning(const char *text)
{
    unsigned warnings = host.warnings, messages = host.messages;
    assert(load(stand_in_cart, sizeof(stand_in_cart)));
    unsigned expected = text ? 1u : 0u;
    assert(host.warnings == warnings + expected);
    assert(host.messages == messages + expected);
    if (text) {
        assert(strcmp(host.warning, text) == 0);
        assert(strcmp(host.message, text) == 0);
    }
    /* Reset reads no file, so it warns of nothing. */
    core.retro_reset();
    step();
    assert(host.warnings == warnings + expected);
    core.retro_unload_game();
}

static void check_retail_warnings(unsigned message_version)
{
    static const uint8_t other_chr[MAPPY_CHR_SIZE];
    host.message_version = message_version;
    offer_firmware();
    load_warning("firmware unrecognized");
    system_file(FIRMWARE_NAME, known_firmware, sizeof(known_firmware));
    load_warning(NULL);
    system_file(CHR_NAME, other_chr, sizeof(other_chr));
    load_warning("character ROM unrecognized");
    system_file(CHR_NAME, known_chr, sizeof(known_chr));
    load_warning(NULL);
    withdraw_firmware();
    host.message_version = 0;
}

/* Random content and input through the loaded module, from a fixed seed. This
 * is a bounded deterministic check; coverage-guided fuzzing (a fuzzer, corpus
 * and CI budget) is deferred. The sanitized run finds reads past each image,
 * which is allocated at its exact length. */
static unsigned check_random(void)
{
    /* Opcodes and operands that lead somewhere: moves, ports, the stack,
     * calls, jumps and the ALU, with a peripheral stop (SIO, 09h) among them.
     * Uniform bytes reach fewer of these. */
    static const uint8_t likely[] = {
        0x00, 0x04, 0x08, 0x09, 0x0e, 0x0f, 0x24, 0x2a, 0x3a, 0x44, 0x46,
        0x47, 0x48, 0x4a, 0x4c, 0x4d, 0x54, 0x57, 0x60, 0x69, 0x77, 0xc0,
        0xc1, 0xc2, 0xc3, 0xff, 0x30, 0x34, 0x36, 0x80, 0x01, 0x02, 0x03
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
    if (argc != 10) {
        fputs("usage: libretro-smoke module diag nosound info fault badmode "
              "latefault latemode work\n", stderr);
        return 2;
    }
    static Image diag, nosound, fault, badmode, latefault, latemode;
    read_image(argv[2], &diag);
    read_image(argv[3], &nosound);
    read_image(argv[5], &fault);
    read_image(argv[6], &badmode);
    read_image(argv[7], &latefault);
    read_image(argv[8], &latemode);
    work_directory = argv[9];
    read_work("firmware.bin", stand_in_firmware, sizeof(stand_in_firmware));
    read_work("cart.bin", stand_in_cart, sizeof(stand_in_cart));
    read_work("firmware-known.bin", known_firmware, sizeof(known_firmware));
    read_work("chr-known.bin", known_chr, sizeof(known_chr));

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
    check_trigger(&diag);
    unsigned keypad = 0;
    unsigned inputs = check_controls(&diag, &keypad);
    check_unused_buttons(&diag);
    unsigned keyboard = check_keyboard(&diag);
    check_unbound_keys(&diag);
    check_key_with_direction(&diag);
    check_selector(&diag, 0);
    check_selector(&diag, 1);
    check_descriptors(&diag);
    check_selection_is_host_only(&diag);
    check_host_audio_bounds(&diag);
    check_audio_total(&diag);
    check_silent_control(&nosound);
    check_refusals(&diag, 0);
    check_refusals(&diag, 1);
    check_metadata(argv[4], &diag);
    check_absent_features();
    check_wrong_magic(&diag);
    check_refused_load_keeps_game(&diag);
    check_guest_stop(&diag, &fault, 0);
    check_guest_stop(&diag, &fault, 1);
    check_unsupported_video(&badmode, 0);
    check_unsupported_video(&badmode, 1);
    check_picture_is_kept(&latefault, "guest write ");
    check_picture_is_kept(&latemode, "video unsupported");
    check_reset_and_reload(&diag);
    check_retail_boot();
    for (unsigned version = 0; version < 2; ++version) {
        check_retail_refusals(stand_in_cart, sizeof(stand_in_cart), version);
        check_retail_refusals(diag.bytes, diag.size, version);
        check_retail_warnings(version);
    }
    unsigned random = check_random();

    core.retro_deinit();
    assert(dlclose(module) == 0);
    printf("libretro ok inputs=%u keypad=%u keyboard=%u lifecycle=checked "
           "random=%u\n", inputs, keypad, keyboard, random);
    return 0;
}
