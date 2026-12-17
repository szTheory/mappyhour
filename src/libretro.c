/* SPDX-License-Identifier: Apache-2.0 */
/* libretro adapter over the machine. It maps inputs and presents pixels and
 * samples; all guest behaviour and timing stay in the machine. */
#include "libretro.h"
#include "machine.h"

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Colour numbers 0 to 15 as XRGB8888, the values of the pinned MAME palette
 * (src/mame/epoch/scv.cpp at 75e10139652651946200cd5e70379c8772803dea). */
static const uint32_t palette[16] = {
    0x00009b, 0x000000, 0x0000ff, 0xa100ff, 0x00ff00, 0xa0ff9d, 0x00ffff,
    0x00a100, 0xff0000, 0xffa100, 0xff00ff, 0xffa09f, 0xffff00, 0xa3a000,
    0xa1a09d, 0xffffff
};

/* The pad controls that hold a machine input, per port. */
static const struct {
    unsigned port, id;
    uint32_t bit;
} pad[] = {
    {0, RETRO_DEVICE_ID_JOYPAD_LEFT, MAPPY_INPUT_P1_LEFT},
    {0, RETRO_DEVICE_ID_JOYPAD_UP, MAPPY_INPUT_P1_UP},
    {0, RETRO_DEVICE_ID_JOYPAD_DOWN, MAPPY_INPUT_P1_DOWN},
    {0, RETRO_DEVICE_ID_JOYPAD_RIGHT, MAPPY_INPUT_P1_RIGHT},
    {0, RETRO_DEVICE_ID_JOYPAD_B, MAPPY_INPUT_P1_T1},
    {0, RETRO_DEVICE_ID_JOYPAD_A, MAPPY_INPUT_P1_T2},
    {0, RETRO_DEVICE_ID_JOYPAD_START, MAPPY_INPUT_PAUSE},
    {1, RETRO_DEVICE_ID_JOYPAD_LEFT, MAPPY_INPUT_P2_LEFT},
    {1, RETRO_DEVICE_ID_JOYPAD_UP, MAPPY_INPUT_P2_UP},
    {1, RETRO_DEVICE_ID_JOYPAD_DOWN, MAPPY_INPUT_P2_DOWN},
    {1, RETRO_DEVICE_ID_JOYPAD_RIGHT, MAPPY_INPUT_P2_RIGHT},
    {1, RETRO_DEVICE_ID_JOYPAD_B, MAPPY_INPUT_P2_T1},
    {1, RETRO_DEVICE_ID_JOYPAD_A, MAPPY_INPUT_P2_T2}
};

/* The console keys in the order L and R walk them, each with its two keyboard
 * keys. None is bound by the frontend's default hotkeys or pad keys. */
static const struct {
    uint32_t bit;
    const char *message;
    unsigned keys[2];
} keypad[] = {
    {MAPPY_INPUT_KEY_1, "Keypad: 1",
     {RETROK_1, RETROK_KP1}},
    {MAPPY_INPUT_KEY_2, "Keypad: 2",
     {RETROK_2, RETROK_KP2}},
    {MAPPY_INPUT_KEY_3, "Keypad: 3",
     {RETROK_3, RETROK_KP3}},
    {MAPPY_INPUT_KEY_4, "Keypad: 4",
     {RETROK_4, RETROK_KP4}},
    {MAPPY_INPUT_KEY_5, "Keypad: 5",
     {RETROK_5, RETROK_KP5}},
    {MAPPY_INPUT_KEY_6, "Keypad: 6",
     {RETROK_6, RETROK_KP6}},
    {MAPPY_INPUT_KEY_7, "Keypad: 7",
     {RETROK_7, RETROK_KP7}},
    {MAPPY_INPUT_KEY_8, "Keypad: 8",
     {RETROK_8, RETROK_KP8}},
    {MAPPY_INPUT_KEY_9, "Keypad: 9",
     {RETROK_9, RETROK_KP9}},
    {MAPPY_INPUT_KEY_CL, "Keypad: CL",
     {RETROK_BACKSPACE, RETROK_KP_PERIOD}},
    {MAPPY_INPUT_KEY_0, "Keypad: 0",
     {RETROK_0, RETROK_KP0}},
    {MAPPY_INPUT_KEY_EN, "Keypad: EN",
     {RETROK_KP_ENTER, RETROK_EQUALS}}
};

enum { KEYS = sizeof(keypad) / sizeof(keypad[0]) };

#define DESCRIPTOR(port, button, name) \
    {port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_##button, name}
#define CONTROLLER(port) \
    DESCRIPTOR(port, LEFT, "Left"), DESCRIPTOR(port, UP, "Up"), \
    DESCRIPTOR(port, DOWN, "Down"), DESCRIPTOR(port, RIGHT, "Right"), \
    DESCRIPTOR(port, B, "Trigger 1"), DESCRIPTOR(port, A, "Trigger 2")

/* The frontend keeps these pointers while the game is loaded. */
static const struct retro_input_descriptor descriptors[] = {
    CONTROLLER(0),
    DESCRIPTOR(0, START, "Pause"),
    DESCRIPTOR(0, L, "Previous Keypad Key"),
    DESCRIPTOR(0, R, "Next Keypad Key"),
    DESCRIPTOR(0, X, "Press Selected Key"),
    CONTROLLER(1),
    {0, 0, 0, 0, NULL}
};

/* libretro allows one instance per loaded module, so the frontend callbacks
 * and the one game live in file statics. */
static retro_environment_t environment_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;

static struct {
    MappyMachine machine;
    /* What reset loads again: the image, or for the retail profile
     * (machine.retail) the cartridge and the system files read at load. */
    uint8_t image[MAPPY_IMAGE_SIZE];
    uint8_t firmware[MAPPY_FIRMWARE_SIZE];
    uint8_t chr[MAPPY_CHR_SIZE];
    size_t chr_size;
    uint8_t cart[MAPPY_CART_SIZE];
    int loaded;
    int stop_reported;
    int video_reported;
    /* Host state of the gamepad keypad selector: an index into keypad and
     * the L and R buttons of the previous frame. */
    unsigned key;
    bool previous_l, previous_r;
    /* retro_run calls since the last load or reset. */
    uint64_t frames;
    uint8_t indices[MAPPY_SCREEN_PIXELS];
    /* Zero until a frame renders; then the last rendered picture. */
    uint32_t xrgb[MAPPY_SCREEN_PIXELS];
    int16_t mono[MAPPY_AUDIO_MAX_SAMPLES];
    int16_t stereo[2 * MAPPY_AUDIO_MAX_SAMPLES];
} game;

/* Every line is path-free. Refusals and guest stops are errors, so that a
 * frontend that is not verbose still records them. */
static void core_log(enum retro_log_level level, const char *format, ...)
{
    char line[160];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (log_cb)
        log_cb(level, "%s\n", line);
    else
        fprintf(stderr, "%s\n", line);
}

/* An on-screen message through whichever message call the frontend has. An
 * error or warning stays long enough to read; a notice is brief. */
static void show_message(enum retro_log_level level, const char *text)
{
    bool notice = level == RETRO_LOG_INFO;
    unsigned version = 0;
    if (environment_cb(RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION,
                       &version) && version >= 1) {
        struct retro_message_ext message = {
            .msg = text,
            .duration = notice ? 1500 : 10000,
            .priority = level == RETRO_LOG_ERROR ? 3 : notice ? 1 : 2,
            .level = level,
            .target = RETRO_MESSAGE_TARGET_ALL,
            .type = RETRO_MESSAGE_TYPE_NOTIFICATION,
            .progress = -1
        };
        environment_cb(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message);
    } else {
        struct retro_message message = {text, notice ? 90 : 600};
        environment_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &message);
    }
}

/* The log may be off, so a problem is also shown on screen, in words that need
 * no log. */
static void report_error(const char *text)
{
    core_log(RETRO_LOG_ERROR, "%s", text);
    show_message(RETRO_LOG_ERROR, text);
}

static void report_warning(const char *text)
{
    core_log(RETRO_LOG_WARN, "%s", text);
    show_message(RETRO_LOG_WARN, text);
}

static const char *guest_stop(MappyStop reason)
{
    switch (reason) {
    case MAPPY_STOP_BUDGET: return "budget";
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

/* A guest stop is permanent until reload, so it is reported once. */
static void report_stop(const MappyRun *run)
{
    if (game.stop_reported)
        return;
    game.stop_reported = 1;
    const char *reason = guest_stop(run->reason);
    unsigned pc = run->pc, opcode = run->opcode, address = run->address;
    core_log(RETRO_LOG_ERROR,
             "guest %s pc=%04x opcode=%02x address=%04x cycles=%" PRIu64,
             reason, pc, opcode, address, run->cycles);
    /* The cycle count is left to the log, to keep the message short. */
    char message[80];
    snprintf(message, sizeof(message),
             "guest stopped: %s pc=%04x opcode=%02x address=%04x",
             reason, pc, opcode, address);
    show_message(RETRO_LOG_ERROR, message);
}

/* Clear what belongs to one run of the guest. */
static void start_session(void)
{
    memset(game.xrgb, 0, sizeof(game.xrgb));
    game.stop_reported = 0;
    game.video_reported = 0;
    game.frames = 0;
    game.key = 0;
    /* L or R held from before this run must be released before it counts. */
    game.previous_l = game.previous_r = true;
}

void retro_set_environment(retro_environment_t cb)
{
    struct retro_log_callback logging = {0};
    environment_cb = cb;
    /* A frontend may set the environment again while a game runs and refuse
     * the query then, so an earlier logger is kept. */
    if (cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging))
        log_cb = logging.log;
}

void retro_set_video_refresh(retro_video_refresh_t cb)
{
    video_cb = cb;
}

void retro_set_audio_sample(retro_audio_sample_t cb)
{
    (void)cb;
}

void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
    audio_batch_cb = cb;
}

void retro_set_input_poll(retro_input_poll_t cb)
{
    input_poll_cb = cb;
}

void retro_set_input_state(retro_input_state_t cb)
{
    input_state_cb = cb;
}

void retro_init(void)
{
}

void retro_deinit(void)
{
    memset(&game, 0, sizeof(game));
}

unsigned retro_api_version(void)
{
    return RETRO_API_VERSION;
}

void retro_get_system_info(struct retro_system_info *info)
{
    *info = (struct retro_system_info){
        .library_name = "MappyHour",
        .library_version = "0.1.0-preview",
        .valid_extensions = "mhd|bin|0",
        .need_fullpath = false,
        .block_extract = false
    };
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
    *info = (struct retro_system_av_info){
        .geometry = {
            .base_width = MAPPY_SCREEN_WIDTH,
            .base_height = MAPPY_SCREEN_HEIGHT,
            .max_width = MAPPY_SCREEN_WIDTH,
            .max_height = MAPPY_SCREEN_HEIGHT,
            /* A presentation choice; the pixel aspect is not established. */
            .aspect_ratio = 4.0f / 3.0f
        },
        .timing = {
            .fps = (double)MAPPY_FRAME_RATE_NUMERATOR /
                   (double)MAPPY_FRAME_RATE_DENOMINATOR,
            .sample_rate = (double)MAPPY_AUDIO_RATE
        }
    };
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
    (void)port;
    (void)device;
}

typedef enum { FILE_ABSENT, FILE_READ, FILE_UNREADABLE } SystemFile;

/* Read at most capacity bytes of one file of the frontend's system directory.
 * It is absent only if there is no directory or no such file. A path that does
 * not fit, or a file that cannot be opened or read, is unreadable. */
static SystemFile read_system_file(const char *name, uint8_t *bytes,
                                   size_t capacity, size_t *size)
{
    const char *directory = NULL;
    if (!environment_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &directory) ||
        !directory || !*directory)
        return FILE_ABSENT;
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/%s", directory, name);
    if (length < 0 || (size_t)length >= sizeof(path))
        return FILE_UNREADABLE;
    FILE *file = fopen(path, "rb");
    if (!file)
        return errno == ENOENT ? FILE_ABSENT : FILE_UNREADABLE;
    *size = fread(bytes, 1, capacity, file);
    int failed = ferror(file);
    if (fclose(file) != 0 || failed)
        return FILE_UNREADABLE;
    return FILE_READ;
}

static bool load_image(const void *data, size_t size)
{
    MappyLoad load = mappy_load(&game.machine, data, size);
    if (load != MAPPY_LOAD_OK) {
        report_error(load == MAPPY_LOAD_MALFORMED ? "content malformed" :
                                                    "content unsupported");
        return false;
    }
    /* mappy_load accepts only an image of exactly this size. */
    memcpy(game.image, data, sizeof(game.image));
    return true;
}

/* CRC-32 as in zlib. It only tells the user that a system file is not the
 * usual one, which still loads. The cartridge is never hashed. */
static uint32_t crc32_of(const uint8_t *bytes, size_t size)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = crc >> 1 ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

/* An 8 KiB cartridge, run with the user's own firmware. The files are read
 * into temporaries, so a refusal leaves what reset needs as it was. One byte
 * over each size is read, to see a file that is too long. */
static bool load_cartridge(const uint8_t *cart)
{
    uint8_t firmware[MAPPY_FIRMWARE_SIZE + 1];
    uint8_t chr[MAPPY_CHR_SIZE + 1];
    size_t firmware_size = 0, chr_size = 0;
    SystemFile found = read_system_file("upd7801g.s01", firmware,
                                        sizeof(firmware), &firmware_size);
    if (found != FILE_READ) {
        report_error(found == FILE_ABSENT ? "firmware missing" :
                                            "firmware unreadable");
        return false;
    }
    found = read_system_file("epochtv.chr.s02", chr, sizeof(chr), &chr_size);
    if (found == FILE_UNREADABLE) {
        report_error("character ROM unreadable");
        return false;
    }
    int has_chr = found == FILE_READ;
    MappyLoad load = mappy_load_retail(
        &game.machine, firmware, firmware_size, has_chr ? chr : NULL,
        chr_size, cart, MAPPY_CART_SIZE);
    if (load != MAPPY_LOAD_OK) {
        report_error(load == MAPPY_LOAD_FIRMWARE_SIZE ?
                         "firmware wrong size" : "character ROM wrong size");
        return false;
    }
    memcpy(game.firmware, firmware, sizeof(game.firmware));
    memcpy(game.chr, chr, chr_size);
    game.chr_size = chr_size;
    memcpy(game.cart, cart, sizeof(game.cart));
    /* The CRC-32 values MAME records for these two files. */
    if (crc32_of(game.firmware, sizeof(game.firmware)) != 0x7ac06182u)
        report_warning("firmware unrecognized");
    if (game.chr_size && crc32_of(game.chr, game.chr_size) != 0xdb521533u)
        report_warning("character ROM unrecognized");
    return true;
}

bool retro_load_game(const struct retro_game_info *info)
{
    if (!info || !info->data) {
        report_error("content missing");
        return false;
    }
    enum retro_pixel_format format = RETRO_PIXEL_FORMAT_XRGB8888;
    if (!environment_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
        report_error("XRGB8888 unsupported");
        return false;
    }
    /* The extension is not trusted: an image is told by its magic or its size,
     * and a cartridge by its size. */
    if (info->size == MAPPY_IMAGE_SIZE ||
        (info->size >= 4 && memcmp(info->data, "MHDG", 4) == 0)) {
        if (!load_image(info->data, info->size))
            return false;
    } else if (info->size == MAPPY_CART_SIZE) {
        if (!load_cartridge(info->data))
            return false;
    } else {
        report_error("cartridge wrong size");
        return false;
    }
    start_session();
    game.loaded = 1;
    /* The frontend only reads the list; the API type is not const. */
    environment_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS,
                   (void *)descriptors);
    core_log(RETRO_LOG_INFO, "content loaded");
    return true;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info *info,
                             size_t count)
{
    (void)type;
    (void)info;
    (void)count;
    return false;
}

static bool pad_held(unsigned port, unsigned id)
{
    return input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, id) != 0;
}

/* L and R move the selection on their press edge; X holds the selected key.
 * The selection cannot move while X is down, so the held key is the one
 * selected when X went down. */
static uint32_t selector_input(void)
{
    bool l = pad_held(0, RETRO_DEVICE_ID_JOYPAD_L);
    bool r = pad_held(0, RETRO_DEVICE_ID_JOYPAD_R);
    bool x = pad_held(0, RETRO_DEVICE_ID_JOYPAD_X);
    bool back = l && !game.previous_l;
    bool forward = r && !game.previous_r;
    game.previous_l = l;
    game.previous_r = r;
    if (!x && back != forward) {
        game.key = (game.key + (forward ? 1u : KEYS - 1u)) % KEYS;
        show_message(RETRO_LOG_INFO, keypad[game.key].message);
    }
    return x ? keypad[game.key].bit : 0;
}

/* Polled, so a press and release between two frames is not seen. */
static uint32_t keyboard_input(void)
{
    uint32_t buttons = 0;
    for (size_t i = 0; i < KEYS; ++i)
        for (size_t n = 0; n < 2; ++n)
            if (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, keypad[i].keys[n]))
                buttons |= keypad[i].bit;
    return buttons;
}

static uint32_t held_inputs(void)
{
    uint32_t buttons = selector_input() | keyboard_input();
    for (size_t i = 0; i < sizeof(pad) / sizeof(pad[0]); ++i)
        if (pad_held(pad[i].port, pad[i].id))
            buttons |= pad[i].bit;
    return buttons;
}

static void draw_frame(void)
{
    MappyRender render =
        mappy_render(&game.machine, game.indices, sizeof(game.indices));
    if (render == MAPPY_RENDER_OK) {
        for (size_t i = 0; i < MAPPY_SCREEN_PIXELS; ++i)
            game.xrgb[i] = palette[game.indices[i] & 0x0f];
    } else if (!game.video_reported) {
        game.video_reported = 1;
        report_error("video unsupported");
    }
}

void retro_run(void)
{
    if (!game.loaded)
        return;
    ++game.frames;
    input_poll_cb();

    size_t samples = 0;
    MappyRun run = mappy_run_frame(&game.machine, held_inputs(), game.mono,
                                   MAPPY_AUDIO_MAX_SAMPLES, &samples);
    /* A stopped or unsupported frame presents the picture unchanged. */
    if (run.reason == MAPPY_STOP_BUDGET)
        draw_frame();
    else
        report_stop(&run);
    video_cb(game.xrgb, MAPPY_SCREEN_WIDTH, MAPPY_SCREEN_HEIGHT,
             MAPPY_SCREEN_WIDTH * sizeof(game.xrgb[0]));

    if (run.reason != MAPPY_STOP_BUDGET) {
        /* Silence keeps the frontend's pacing. */
        samples = MAPPY_AUDIO_MAX_SAMPLES - 1;
        memset(game.mono, 0, samples * sizeof(game.mono[0]));
    }
    if (samples > MAPPY_AUDIO_MAX_SAMPLES || samples == 0)
        return;
    for (size_t i = 0; i < samples; ++i)
        game.stereo[2 * i] = game.stereo[2 * i + 1] = game.mono[i];
    audio_batch_cb(game.stereo, samples);
}

/* The machine has no reset; loading what was retained again is one. */
void retro_reset(void)
{
    if (!game.loaded)
        return;
    MappyLoad load = game.machine.retail ?
        mappy_load_retail(&game.machine, game.firmware, sizeof(game.firmware),
                          game.chr_size ? game.chr : NULL, game.chr_size,
                          game.cart, sizeof(game.cart)) :
        mappy_load(&game.machine, game.image, sizeof(game.image));
    if (load == MAPPY_LOAD_OK)
        start_session();
}

void retro_unload_game(void)
{
    if (game.loaded)
        core_log(RETRO_LOG_INFO, "unloaded frames=%" PRIu64, game.frames);
    memset(&game, 0, sizeof(game));
}

size_t retro_serialize_size(void)
{
    return 0;
}

bool retro_serialize(void *data, size_t size)
{
    (void)data;
    (void)size;
    return false;
}

bool retro_unserialize(const void *data, size_t size)
{
    (void)data;
    (void)size;
    return false;
}

void retro_cheat_reset(void)
{
}

void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
    (void)index;
    (void)enabled;
    (void)code;
}

unsigned retro_get_region(void)
{
    return RETRO_REGION_NTSC;
}

void *retro_get_memory_data(unsigned id)
{
    (void)id;
    return NULL;
}

size_t retro_get_memory_size(unsigned id)
{
    (void)id;
    return 0;
}
