/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MAPPY_MACHINE_H
#define MAPPY_MACHINE_H

#include "cpu.h"

#include <stddef.h>
#include <stdint.h>

enum {
    MAPPY_CRYSTAL_HZ = 4000000,
    /* Instruction costs are counted in states of two crystal periods. */
    MAPPY_STATE_HZ = 2000000,
    MAPPY_CART_BASE = 0x8000,
    MAPPY_CART_SIZE = 8192,
    MAPPY_FIRMWARE_SIZE = 4096, /* the CPU's internal ROM, at 0000h */
    MAPPY_CHR_SIZE = 1024,
    MAPPY_HEADER_SIZE = 8,
    MAPPY_IMAGE_SIZE = MAPPY_HEADER_SIZE + MAPPY_CART_SIZE,
    MAPPY_VIDEO_BASE = 0x2000,
    MAPPY_VIDEO_SIZE = 0x1404,
    MAPPY_SOUND_ADDRESS = 0x3600,
    /* The CPU's own RAM, at the top of the address space. */
    MAPPY_RAM_BASE = 0xff80,
    MAPPY_RAM_SIZE = 128,
    MAPPY_AUDIO_RATE = 48000,
    MAPPY_AUDIO_MAX_SAMPLES = 802,
    /* The retail mixer's steps and its declared ceiling (docs/audio.md). */
    MAPPY_SOUND_TONE_STEP = 512,
    MAPPY_SOUND_NOISE_STEP = 128,
    MAPPY_SOUND_CEILING = 15872,
    MAPPY_SOUND_RAMP = 96,
    /* Japanese NTSC frames per second, as a fraction. */
    MAPPY_FRAME_RATE_NUMERATOR = 4772727,
    MAPPY_FRAME_RATE_DENOMINATOR = 79648,
    MAPPY_SCREEN_WIDTH = 192,
    MAPPY_SCREEN_HEIGHT = 222,
    MAPPY_SCREEN_PIXELS = MAPPY_SCREEN_WIDTH * MAPPY_SCREEN_HEIGHT
};

/* Logical inputs of one frame. A set bit is a held control. */
enum {
    MAPPY_INPUT_P1_LEFT = 1 << 0,
    MAPPY_INPUT_P1_UP = 1 << 1,
    MAPPY_INPUT_P1_DOWN = 1 << 2,
    MAPPY_INPUT_P1_RIGHT = 1 << 3,
    MAPPY_INPUT_P1_T1 = 1 << 4,
    MAPPY_INPUT_P1_T2 = 1 << 5,
    MAPPY_INPUT_P2_LEFT = 1 << 6,
    MAPPY_INPUT_P2_UP = 1 << 7,
    MAPPY_INPUT_P2_DOWN = 1 << 8,
    MAPPY_INPUT_P2_RIGHT = 1 << 9,
    MAPPY_INPUT_P2_T1 = 1 << 10,
    MAPPY_INPUT_P2_T2 = 1 << 11,
    MAPPY_INPUT_KEY_0 = 1 << 12,
    MAPPY_INPUT_KEY_1 = 1 << 13,
    MAPPY_INPUT_KEY_2 = 1 << 14,
    MAPPY_INPUT_KEY_3 = 1 << 15,
    MAPPY_INPUT_KEY_4 = 1 << 16,
    MAPPY_INPUT_KEY_5 = 1 << 17,
    MAPPY_INPUT_KEY_6 = 1 << 18,
    MAPPY_INPUT_KEY_7 = 1 << 19,
    MAPPY_INPUT_KEY_8 = 1 << 20,
    MAPPY_INPUT_KEY_9 = 1 << 21,
    MAPPY_INPUT_KEY_CL = 1 << 22,
    MAPPY_INPUT_KEY_EN = 1 << 23,
    MAPPY_INPUT_PAUSE = 1 << 24,
    MAPPY_INPUT_ALL = 0x01ffffff
};

typedef enum {
    MAPPY_LOAD_OK,
    MAPPY_LOAD_MALFORMED,
    MAPPY_LOAD_UNSUPPORTED,
    MAPPY_LOAD_FIRMWARE_MISSING,
    MAPPY_LOAD_FIRMWARE_SIZE,
    MAPPY_LOAD_CHR_SIZE,
    MAPPY_LOAD_CART_SIZE
} MappyLoad;

typedef enum {
    MAPPY_STOP_BUDGET,
    MAPPY_STOP_UNLOADED,
    MAPPY_STOP_OPCODE,
    MAPPY_STOP_FETCH,
    MAPPY_STOP_WRITE,
    MAPPY_STOP_CLOCK_LIMIT,
    MAPPY_STOP_READ,
    MAPPY_STOP_SOUND,
    /* A peripheral the machine does not implement was asked for. */
    MAPPY_STOP_PERIPHERAL,
    /* A frame request was invalid. Nothing advanced and nothing is retained. */
    MAPPY_STOP_REFUSED
} MappyStop;

typedef enum {
    MAPPY_RENDER_OK,
    MAPPY_RENDER_TOO_SMALL,
    MAPPY_RENDER_UNSUPPORTED
} MappyRender;

typedef struct {
    MappyStop reason;
    uint64_t cycles;
    uint16_t pc;
    uint16_t address;
    /* The first instruction byte. A prefixed instruction whose two bytes were
     * both fetched has the prefix in bits 8-15 and the second byte below. */
    uint16_t opcode;
} MappyRun;

/* The class of a command the framer has just completed. */
typedef enum {
    MAPPY_COMMAND_NONE,
    MAPPY_COMMAND_SILENCE,
    MAPPY_COMMAND_TONE,
    MAPPY_COMMAND_NOISE,
    MAPPY_COMMAND_PCM
} MappyCommand;

/* One retail voice at the moment its parameters took effect. phase is the
 * voice's sample phase at MappyRetail.origin and stays below one cycle of
 * 2 * (period + 1). */
typedef struct {
    uint8_t enabled;
    uint8_t period;
    uint8_t volume;
    uint8_t timbre;
    uint32_t phase;
    int16_t level_from;
    int16_t level_to;
} MappyVoice;

/* The retail sound state in effect from an absolute sample. */
typedef struct {
    MappyVoice voice[4];
    uint8_t mode;    /* 0 silent, 1 tone, 2 noise */
    uint8_t select;  /* the noise clock select of the latest command */
    uint16_t lfsr;   /* the LFSR state at origin */
    uint64_t origin; /* the absolute sample at which it took effect */
    uint64_t steps;  /* the LFSR step count at origin */
} MappyRetailState;

/* The current retail state and the one it replaced, so a render range that
 * starts before the current origin renders its early samples under the state
 * that actually applied then. */
typedef struct {
    MappyVoice voice[4];
    uint8_t mode;
    uint8_t select;
    uint16_t lfsr;
    uint64_t origin;
    uint64_t steps;
    MappyRetailState previous;
    uint8_t has_previous;
} MappyRetail;

/* Behavioral tone model behind the sound command address. */
typedef struct {
    uint8_t command[4];
    uint8_t length;
    uint8_t period;
    uint8_t volume;
    uint8_t playing;
    uint32_t phase;
    MappyRetail retail; /* the retail mixer's state; unused by the diagnostic */
} MappySound;

/* A latency at which no acknowledge arrives, for a negative control. */
#define MAPPY_ACK_NEVER UINT64_MAX

/* The retail profile's stand-in for the sound processor's handshake (ack.c). */
typedef struct {
    uint64_t due;     /* guest time of the pending acknowledge */
    uint64_t latency; /* states from a byte to its acknowledge, above 0 */
    uint8_t left;     /* bytes a command of fixed length still expects */
    uint8_t command_length; /* bytes the in-flight fixed-length command takes,
                             * 0 when none; lets PC3 low count its abandoned
                             * bytes */
    uint8_t pcm;      /* nonzero inside a PCM command */
    uint8_t pending;  /* an acknowledge is due */
    uint8_t high;     /* the INT1 level */
    uint8_t pc3;      /* the last level of the reset line */
    /* The latest write's report of a completed command; each write clears it. */
    uint8_t completed;      /* a MappyCommand value */
    uint8_t payload[9];     /* the arguments of a fixed-length command */
    uint8_t payload_at;     /* bytes of payload stored so far */
    uint8_t pcm_started;    /* this byte started a PCM command */
    uint8_t pcm_byte;       /* this byte was inside a PCM command */
    uint8_t pcm_terminated; /* this byte completed FEh 00h */
} MappyAck;

/* What the retail profile has seen since its load: guest use that is accepted
 * and not modelled, and progress. Every load clears them. */
typedef struct {
    uint64_t firmware_writes;   /* bytes written to firmware, ignored */
    uint64_t cart_writes;       /* bytes written to the cartridge, ignored */
    uint64_t cart_instructions; /* instructions fetched at 8000h and above */
    uint64_t bank_selects;      /* PC5 or PC6 newly driven high */
    uint8_t bank_value;         /* pins newly driven at the latest select: bit 0
                                 * PC5, bit 1 PC6; 0 until one (see bank_selects) */
    uint64_t port_modes;        /* MB left FFh, or PC3, 5 or 6 left port mode */
    uint64_t per;               /* PER executed */
    uint64_t video_register_writes; /* bytes written to 3400h-3403h */
    uint64_t vblank_irqs; /* interrupts taken to 0020h */
    uint64_t sound_bytes;   /* bytes written to 3600h, taken silently */
    uint64_t sound_unknown; /* of those, unknown first bytes of a command */
    uint8_t sound_unknown_byte; /* first byte of the first unknown command; 0
                                 * until one (see sound_unknown) */
    uint64_t sound_abandoned; /* bytes of a non-PCM command abandoned by PC3
                               * low before it completed */
    uint64_t sound_acks;    /* acknowledges delivered on INT1 */
    /* The command classes and PCM framing, for the private census
     * (docs/audio.md). Counts only; no byte value or path is kept. */
    uint64_t sound_silence;   /* completed 00h commands */
    uint64_t sound_tone;      /* completed 02h commands */
    uint64_t sound_noise;     /* completed 01h commands */
    uint64_t sound_pcm;       /* completed 1Fh commands */
    uint64_t pcm_bytes;       /* every byte of every 1Fh command */
    uint64_t pcm_commands;    /* 1Fh commands started */
    uint64_t pcm_terminators; /* 1Fh commands that saw FEh 00h */
    uint64_t pcm_unfinished;  /* 1Fh commands abandoned by PC3 low */
    /* Which 01h payload fields took more than one value: bit i for payload
     * byte i, and bit i for each of the four control-byte enable bits. */
    uint64_t noise_varied;
    uint64_t noise_enable_varied;
    uint8_t noise_last[9];      /* the previous 01h payload */
    uint8_t noise_last_control; /* its control byte */
    uint8_t noise_seen;         /* a 01h payload has been seen */
} MappyCounters;

typedef struct {
    uint8_t cart[MAPPY_CART_SIZE];
    uint8_t video[MAPPY_VIDEO_SIZE];
    uint8_t ram[MAPPY_RAM_SIZE];
    uint8_t firmware[MAPPY_FIRMWARE_SIZE];
    uint8_t chr[MAPPY_CHR_SIZE]; /* drawn as text by the renderer's text mode */
    int retail; /* loaded by mappy_load_retail */
    int chr_present;
    uint64_t cycles;
    /* State target of the last frame and the fraction carried to the next. */
    uint64_t frame_target;
    uint64_t frame_remainder;
    uint32_t buttons;
    MappyCpu cpu;
    MappySound sound;
    MappyAck ack;
    MappyCounters counters;
    int loaded;
    int faulted;
    MappyRun fault;
} MappyMachine;

/* machine must be non-null for mappy_load, mappy_run and mappy_render.
 * mappy_run_frame alone refuses a null machine.
 *
 * Zero-initialize once. Admission copies the image and resets guest state.
 * A refused load preserves the instance. Image storage must not overlap it. */
MappyLoad mappy_load(MappyMachine *machine, const uint8_t *image, size_t size);

/* Load firmware and an unbanked 8 KiB cartridge and reset to the firmware's
 * first byte. chr may be NULL with chr_size 0. Every input is validated before
 * the machine changes; a refusal preserves the session. No buffer may overlap
 * machine. machine must be non-null. */
MappyLoad mappy_load_retail(MappyMachine *machine,
                            const uint8_t *firmware, size_t firmware_size,
                            const uint8_t *chr, size_t chr_size,
                            const uint8_t *cart, size_t cart_size);

/* Whether the retail board is in vertical blanking at a guest time. */
int mappy_vblank(uint64_t cycles);

/* Run complete instructions within the supplied CPU cycle budget. Guest
 * faults retain their first PC, cycle counter and access until reload. The
 * inputs of the last frame stay held. Sound writes are accepted, but no samples
 * are produced and the diagnostic tone phase does not advance. The retail
 * profile takes every sound byte; its samples come from the absolute sample
 * clock, so a run with no audio sink shifts nothing. A following
 * mappy_run_frame runs a frame from where this call stopped. */
MappyRun mappy_run(MappyMachine *machine, uint32_t budget);

/* Run one video frame with the given inputs held. audio receives mono signed
 * 16-bit samples at MAPPY_AUDIO_RATE; capacity counts samples and must be at
 * least MAPPY_AUDIO_MAX_SAMPLES. samples is zero on any result other than
 * MAPPY_STOP_BUDGET, and the audio contents are then unspecified. */
MappyRun mappy_run_frame(MappyMachine *machine, uint32_t buttons,
                         int16_t *audio, size_t capacity, size_t *samples);

/* Write one MAPPY_SCREEN_WIDTH by MAPPY_SCREEN_HEIGHT image of color numbers,
 * row by row. The buffer is untouched unless the result is MAPPY_RENDER_OK. A
 * null or short buffer yields MAPPY_RENDER_TOO_SMALL. A zero-initialized
 * machine that never loaded yields MAPPY_RENDER_OK with every pixel 0. */
MappyRender mappy_render(const MappyMachine *machine, uint8_t *pixels,
                         size_t capacity);

/* The handshake stand-in. All pointers must be non-null. Guest times are in
 * states; completion is when the writing instruction ends. */
void mappy_ack_reset(MappyAck *ack);
/* Take a command byte. Returns zero if it starts an unknown command. */
int mappy_ack_write(MappyAck *ack, uint8_t byte, uint64_t completion);
/* The level of the sound processor's reset line, port C bit 3. */
void mappy_ack_pc3(MappyAck *ack, int level, uint64_t completion);
/* The INT1 level at a guest time, delivering an acknowledge that is due. */
int mappy_ack_level(MappyAck *ack, uint64_t cycles);
int mappy_ack_unfinished(const MappyAck *ack);

/* Accept one command byte. Returns zero, changing nothing, if it is refused. */
int mappy_sound_write(MappySound *sound, uint8_t byte);

/* Produce the next count samples of the current output. */
void mappy_sound_render(MappySound *sound, int16_t *audio, size_t count);

/* Reset the retail sound state to silence from sample 0. */
void mappy_sound_reset(MappySound *sound);

/* Apply a completed 02h tone at the absolute sample at which it completed.
 * timbre is the selector byte, period and volume the two fields. */
void mappy_sound_tone(MappySound *sound, uint8_t timbre, uint8_t period,
                      uint8_t volume, uint64_t sample);

/* Apply a completed 00h command: every voice ramps to silence from sample. */
void mappy_sound_silence(MappySound *sound, uint64_t sample);

/* Apply a completed 01h noise command at the absolute sample at which it
 * completed. The nine payload bytes hold four (period, volume) pairs and one
 * control byte; the bit map is invented and marked OPEN in docs/audio.md. */
void mappy_sound_noise(MappySound *sound, const uint8_t payload[9],
                       uint64_t sample);

/* One step of the 16-bit Galois LFSR: mask B400h, seed ACE1h, and a zero state
 * reloads the seed before stepping. Its period is 65,535. */
uint16_t mappy_sound_lfsr_step(uint16_t state);

/* Render retail samples [first, first + count) from the absolute sample clock.
 * Samples before the current origin render under the retained previous state,
 * and every sample at or after it under the current one; the caller renders up
 * to a command's completion before applying it. */
void mappy_sound_retail_render(MappySound *sound, int16_t *audio, size_t count,
                               uint64_t first);

#endif
