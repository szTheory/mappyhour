/* SPDX-License-Identifier: Apache-2.0 */
/* The retail mixer on the frozen 01h bit map, the authored timbres, the mix
 * ceiling and the click bounds. Every expected sample is worked out by hand
 * from the written rule in docs/audio.md and the payload values chosen here;
 * none is taken from running the mixer. The 01h field assignment is invented
 * and marked OPEN in the contract: these tests pin the invented behavior so it
 * cannot drift, not a validated map. */
#include "machine.h"

#include <assert.h>
#include <string.h>

enum {
    GUARD = 64,
    FRAME = 801,
    LONG_SAMPLES = 10 * FRAME
};

/* The mixer's sample buffer, with guard bytes on both sides. */
static int16_t arena[GUARD + MAPPY_AUDIO_MAX_SAMPLES + GUARD];
#define SAMPLES (arena + GUARD)

/* A long buffer for the frame-lag autocorrelation. */
static int16_t long_arena[GUARD + LONG_SAMPLES + GUARD];
#define LONG_AUDIO (long_arena + GUARD)

/* Four guard-buffered buffers, one per render chunk size. */
static int16_t chunk_arena[4][GUARD + MAPPY_AUDIO_MAX_SAMPLES + GUARD];
#define CHUNK_AUDIO(i) (chunk_arena[i] + GUARD)

/* The authored 1/2 square at an absolute sample: high for the first half of
 * the cycle of 2 * (period + 1) samples. */
static int square_high(uint8_t period, uint64_t sample)
{
    uint32_t cycle = 2u * ((uint32_t)period + 1u);
    uint32_t phase = (uint32_t)(sample % cycle);
    return phase < (uint32_t)period + 1u;
}

/* The LFSR's low bit after a number of steps from the published seed. The
 * step itself is the contract rule and is proven separately. */
static int lfsr_bit_after(uint64_t steps)
{
    uint16_t state = 0xace1;
    for (uint64_t i = 0; i < steps % 65535u; ++i)
        state = mappy_sound_lfsr_step(state);
    return (int)(state & 1u);
}

/* The nine payload bytes: four (period, volume) pairs and the control byte.
 * One voice enabled at a time, so the mix is that voice alone. */
static void check_noise_parse(void)
{
    static const uint8_t period[4] = {3, 5, 7, 1};
    static const uint8_t volume[4] = {4, 6, 8, 10};
    MappySound sound;

    for (int voice = 0; voice < 4; ++voice) {
        uint8_t payload[9] = {
            period[0], volume[0], period[1], volume[1],
            period[2], volume[2], period[3], volume[3],
            (uint8_t)(1u << voice)
        };
        int level = volume[voice] * MAPPY_SOUND_NOISE_STEP;
        mappy_sound_reset(&sound);
        mappy_sound_noise(&sound, payload, 0);
        mappy_sound_retail_render(&sound, SAMPLES, 48, 0);
        for (int i = 0; i < 48; ++i) {
            int high;
            if (voice < 3) {
                high = square_high(period[voice], (uint64_t)i);
            } else {
                uint32_t step_samples = (uint32_t)period[3] + 1u;
                high = lfsr_bit_after((uint64_t)i / step_samples);
            }
            assert(SAMPLES[i] == (high ? level : -level));
        }
    }

    /* The control byte's low four bits enable all four channels at once. */
    static const uint8_t all[9] = {
        3, 4, 5, 6, 7, 8, 1, 10, 0x0f
    };
    mappy_sound_reset(&sound);
    mappy_sound_noise(&sound, all, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 24, 0);
    for (int i = 0; i < 24; ++i) {
        int expected = 0;
        for (int voice = 0; voice < 3; ++voice) {
            int level = volume[voice] * MAPPY_SOUND_NOISE_STEP;
            expected += square_high(period[voice], (uint64_t)i) ?
                level : -level;
        }
        uint32_t step_samples = (uint32_t)period[3] + 1u;
        int level = volume[3] * MAPPY_SOUND_NOISE_STEP;
        expected += lfsr_bit_after((uint64_t)i / step_samples) ?
            level : -level;
        assert(SAMPLES[i] == expected);
    }
}

/* A constant 01h payload updated every frame preserves each voice's phase; a
 * voice enabling from off is the only one that restarts. */
static void check_noise_phase(void)
{
    static const uint8_t payload[9] = {3, 16, 5, 16, 7, 16, 1, 16, 0x0f};
    MappySound sound;
    uint32_t previous[4] = {0, 0, 0, 0};

    mappy_sound_reset(&sound);
    for (int frame = 0; frame < 4; ++frame) {
        uint64_t at = (uint64_t)frame * (uint64_t)FRAME;
        mappy_sound_noise(&sound, payload, at);
        for (int voice = 0; voice < 4; ++voice) {
            size_t field = voice < 3 ? (size_t)2 * (size_t)voice : 6u;
            uint32_t cycle = 2u * ((uint32_t)payload[field] + 1u);
            uint32_t expected = frame == 0 ? 0u :
                (previous[voice] + (uint32_t)FRAME) % cycle;
            assert(sound.retail.voice[voice].phase == expected);
            if (frame > 0)
                assert(expected != 0);
            previous[voice] = expected;
        }
        mappy_sound_retail_render(&sound, SAMPLES, (size_t)FRAME, at);
    }
}

/* The published mask has period exactly 65,535 and never reaches zero. */
static void check_lfsr_period(void)
{
    uint16_t state = 0xace1;
    for (int i = 1; i <= 65535; ++i) {
        state = mappy_sound_lfsr_step(state);
        assert(state != 0);
        if (i < 65535)
            assert(state != 0xace1);
    }
    assert(state == 0xace1);
}

/* A zero state reloads the seed before stepping. */
static void check_lfsr_zero(void)
{
    uint16_t from_zero = mappy_sound_lfsr_step(0);
    assert(from_zero != 0);
    assert(from_zero == mappy_sound_lfsr_step(0xace1));
}

static int within_ceiling(int32_t sum)
{
    return sum <= MAPPY_SOUND_CEILING && sum >= -MAPPY_SOUND_CEILING;
}

/* Four voices at full volume sum to exactly the declared ceiling, the single
 * tone reaches it too, and no sample exceeds it. */
static void check_mix_ceiling(void)
{
    enum { PERIOD = 255, VOLUME = 31 };
    static const uint8_t four[9] = {
        255, 31, 255, 31, 255, 31, 255, 31, 0x0f
    };
    static const uint8_t two[9] = {
        255, 31, 255, 31, 0, 0, 0, 0, 0x03
    };
    int level = VOLUME * MAPPY_SOUND_NOISE_STEP;
    MappySound sound;

    /* Period 255 keeps every square high and the LFSR bit 1 for 256 samples. */
    mappy_sound_reset(&sound);
    mappy_sound_noise(&sound, four, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 256, 0);
    for (int i = 0; i < 256; ++i) {
        assert(SAMPLES[i] == 4 * level);
        assert(within_ceiling(SAMPLES[i]));
    }
    assert(4 * level == MAPPY_SOUND_CEILING);

    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, 23, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 48, 0);
    assert(SAMPLES[0] == MAPPY_SOUND_CEILING);
    for (int i = 0; i < 48; ++i)
        assert(within_ceiling(SAMPLES[i]));

    mappy_sound_reset(&sound);
    mappy_sound_noise(&sound, two, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 256, 0);
    assert(SAMPLES[0] == 2 * level);
    assert(2 * level == 7936);

    /* Mutation control: four voices at step 512 would sum to 63,488, which the
     * same ceiling assertion refuses. It is never the implementation. */
    int32_t mutation = 4 * 31 * 512;
    assert(mutation == 63488);
    assert(!within_ceiling(mutation));
}

static int magnitude(int value)
{
    return value < 0 ? -value : value;
}

/* Off, volume change and release step the gain envelope by at most 168 (166
 * for the single tone); a timbre or period change moves the sample by at most
 * twice the channel level; an onset is at full level; and the absolute mean
 * over one cycle is at most three quarters of the level for every mask when
 * the cycle is a multiple of eight. */
static void check_click_bounds(void)
{
    enum { PERIOD = 255, VOLUME = 31, MEAN_PERIOD = 23 };
    static const uint8_t four[9] = {
        255, 31, 255, 31, 255, 31, 255, 31, 0x0f
    };
    int tone_level = VOLUME * MAPPY_SOUND_TONE_STEP;
    MappySound sound;

    /* A tone's release. */
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 100, 0);
    mappy_sound_silence(&sound, 100);
    mappy_sound_retail_render(&sound, SAMPLES, 97, 100);
    for (int i = 1; i <= 96; ++i)
        assert(magnitude(SAMPLES[i]) - magnitude(SAMPLES[i - 1]) <= 166 &&
               magnitude(SAMPLES[i - 1]) - magnitude(SAMPLES[i]) <= 166);
    assert(SAMPLES[96] == 0);

    /* A four-voice release, all four in phase for the ramp window. */
    mappy_sound_reset(&sound);
    mappy_sound_noise(&sound, four, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 100, 0);
    mappy_sound_silence(&sound, 100);
    mappy_sound_retail_render(&sound, SAMPLES, 97, 100);
    for (int i = 1; i <= 96; ++i)
        assert(magnitude(SAMPLES[i]) - magnitude(SAMPLES[i - 1]) <= 168 &&
               magnitude(SAMPLES[i - 1]) - magnitude(SAMPLES[i]) <= 168);
    assert(SAMPLES[96] == 0);

    /* A volume change is ramped, not stepped. */
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 100, 0);
    mappy_sound_tone(&sound, 0, PERIOD, 8, 100);
    mappy_sound_retail_render(&sound, SAMPLES, 97, 100);
    for (int i = 1; i <= 96; ++i)
        assert(magnitude(SAMPLES[i]) - magnitude(SAMPLES[i - 1]) <= 166 &&
               magnitude(SAMPLES[i - 1]) - magnitude(SAMPLES[i]) <= 166);
    assert(SAMPLES[96] == 8 * MAPPY_SOUND_TONE_STEP);

    /* A timbre change keeps the phase and moves the sample by at most twice
     * the channel level. */
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 100, 0);
    int before = SAMPLES[99];
    mappy_sound_tone(&sound, 7, PERIOD, VOLUME, 100);
    mappy_sound_retail_render(&sound, SAMPLES, 1, 100);
    assert(magnitude(SAMPLES[0] - before) <= 2 * tone_level);

    /* A period change keeps the phase modulo the new cycle. */
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 100, 0);
    before = SAMPLES[99];
    mappy_sound_tone(&sound, 0, MEAN_PERIOD, VOLUME, 100);
    mappy_sound_retail_render(&sound, SAMPLES, 1, 100);
    assert(magnitude(SAMPLES[0] - before) <= 2 * tone_level);

    /* An onset from silence is at full level in its first sample. */
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 1, 0);
    assert(SAMPLES[0] == tone_level);

    /* The absolute mean over one cycle is at most three quarters of the level
     * for every authored mask when the cycle is a multiple of eight. Period 23
     * gives cycle 48, six samples per slot, where the bound is exactly tight
     * for the seven-eighths mask. */
    for (int timbre = 0; timbre < 8; ++timbre) {
        int cycle = 2 * (MEAN_PERIOD + 1);
        int32_t sum = 0;
        mappy_sound_reset(&sound);
        mappy_sound_tone(&sound, (uint8_t)timbre, MEAN_PERIOD, VOLUME, 0);
        mappy_sound_retail_render(&sound, SAMPLES, (size_t)cycle, 0);
        for (int i = 0; i < cycle; ++i)
            sum += SAMPLES[i];
        assert(magnitude((int)sum) * 4 <= 3 * tone_level * cycle);
    }

    /* A cycle that is not a multiple of eight has unequal slots, so the
     * three-quarters bound is not claimed there. Period 4 gives cycle 10; the
     * seven-eighths mask FEh puts nine of the ten samples high, a mean of
     * exactly four fifths of the level. */
    {
        enum { PERIOD = 4, SEVEN_EIGHTHS = 6 };
        int cycle = 2 * (PERIOD + 1);
        int32_t sum = 0;
        mappy_sound_reset(&sound);
        mappy_sound_tone(&sound, SEVEN_EIGHTHS, PERIOD, VOLUME, 0);
        mappy_sound_retail_render(&sound, SAMPLES, (size_t)cycle, 0);
        for (int i = 0; i < cycle; ++i)
            sum += SAMPLES[i];
        assert(magnitude((int)sum) * 5 == 4 * tone_level * cycle);
    }
}

/* A release or a repeat that begins in a voice's low half keeps the sign the
 * voice had: level_from is a magnitude and the square sign is applied once at
 * render time. A signed level_from would flip the polarity at the onset, a
 * full-scale discontinuity. */
static void check_low_half_release(void)
{
    enum { PERIOD = 23, VOLUME = 16, LEVEL = VOLUME * MAPPY_SOUND_TONE_STEP };
    MappySound sound;
    int before;

    /* 00h release at sample 30, in the low half of the period-23 cycle. */
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 30, 0);
    before = SAMPLES[29];
    assert(before == -LEVEL);
    mappy_sound_silence(&sound, 30);
    mappy_sound_retail_render(&sound, SAMPLES, MAPPY_SOUND_RAMP + 1, 30);
    /* The first released sample keeps the preceding sign and level, so there
     * is no discontinuity, and the magnitude ramps monotonically to zero. */
    assert(SAMPLES[0] == before);
    int previous = magnitude(SAMPLES[0]);
    for (int i = 1; i <= MAPPY_SOUND_RAMP; ++i) {
        int current = magnitude(SAMPLES[i]);
        assert(current <= previous);
        previous = current;
    }
    assert(SAMPLES[MAPPY_SOUND_RAMP] == 0);

    /* A repeat of the same 02h at a low-half sample keeps its sign too. */
    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 30, 0);
    before = SAMPLES[29];
    assert(before == -LEVEL);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 30);
    mappy_sound_retail_render(&sound, SAMPLES, 1, 30);
    assert(SAMPLES[0] == before);
}

typedef struct {
    int64_t num;
    int64_t e0;
    int64_t e1;
} Correlation;

/* The normalized autocorrelation at lag 801, scaled by the noise step so every
 * product fits in 64 bits. */
static Correlation frame_lag(const int16_t *audio)
{
    Correlation c = {0, 0, 0};
    for (int i = 0; i < LONG_SAMPLES - FRAME; ++i) {
        int64_t a = audio[i] / MAPPY_SOUND_NOISE_STEP;
        int64_t b = audio[i + FRAME] / MAPPY_SOUND_NOISE_STEP;
        c.num += a * b;
        c.e0 += a * a;
        c.e1 += b * b;
    }
    return c;
}

/* A constant payload updated every frame does not buzz at the frame rate; a
 * control that restarts every phase each update does, and fails the same
 * bound. */
static void check_frame_autocorrelation(void)
{
    static const uint8_t payload[9] = {3, 16, 11, 16, 17, 16, 1, 16, 0x0f};
    MappySound sound;

    mappy_sound_reset(&sound);
    for (int frame = 0; frame < 10; ++frame) {
        uint64_t at = (uint64_t)frame * (uint64_t)FRAME;
        mappy_sound_noise(&sound, payload, at);
        mappy_sound_retail_render(&sound,
                                  LONG_AUDIO + (size_t)frame * (size_t)FRAME,
                                  (size_t)FRAME, at);
    }
    Correlation kept = frame_lag(LONG_AUDIO);
    assert(16 * kept.num * kept.num <= kept.e0 * kept.e1);

    /* The control restarts every phase and the LFSR at each update, making
     * the stream exactly periodic at the frame lag. */
    mappy_sound_reset(&sound);
    for (int frame = 0; frame < 10; ++frame) {
        uint64_t at = (uint64_t)frame * (uint64_t)FRAME;
        mappy_sound_noise(&sound, payload, at);
        for (int voice = 0; voice < 4; ++voice)
            sound.retail.voice[voice].phase = 0;
        sound.retail.lfsr = 0xace1;
        sound.retail.steps = 0;
        mappy_sound_retail_render(&sound,
                                  LONG_AUDIO + (size_t)frame * (size_t)FRAME,
                                  (size_t)FRAME, at);
    }
    Correlation reset = frame_lag(LONG_AUDIO);
    assert(reset.num > 0);
    assert(100 * reset.num * reset.num >= 81 * reset.e0 * reset.e1);
}

/* Render MAPPY_AUDIO_MAX_SAMPLES from the absolute clock in fixed chunks. */
static void render_chunks(const MappySound *base, size_t chunk, int16_t *out)
{
    MappySound sound = *base;
    size_t at = 0;
    while (at < MAPPY_AUDIO_MAX_SAMPLES) {
        size_t left = MAPPY_AUDIO_MAX_SAMPLES - at;
        size_t count = left < chunk ? left : chunk;
        mappy_sound_retail_render(&sound, out + at, count, (uint64_t)at);
        at += count;
    }
    assert(at == MAPPY_AUDIO_MAX_SAMPLES);
}

/* The same sounding state rendered in chunks of 1, 7, 96 and 801 samples
 * produces byte-identical PCM, so a split cannot shift a phase or an LFSR
 * step. Both the tone and the four-channel noise state are checked. */
static void check_retail_chunks(void)
{
    static const size_t chunks[] = {1, 7, 96, 801};
    static const uint8_t payload[9] = {3, 16, 5, 16, 7, 16, 1, 16, 0x0f};
    MappySound tone, noise;

    mappy_sound_reset(&tone);
    mappy_sound_tone(&tone, 0, 23, 16, 0);
    mappy_sound_reset(&noise);
    mappy_sound_noise(&noise, payload, 0);

    for (int state = 0; state < 2; ++state) {
        const MappySound *base = state == 0 ? &tone : &noise;
        for (size_t run = 0; run < sizeof(chunks) / sizeof(chunks[0]); ++run)
            render_chunks(base, chunks[run], CHUNK_AUDIO(run));
        for (size_t run = 1; run < sizeof(chunks) / sizeof(chunks[0]); ++run)
            assert(memcmp(CHUNK_AUDIO(0), CHUNK_AUDIO(run),
                          MAPPY_AUDIO_MAX_SAMPLES *
                              sizeof(CHUNK_AUDIO(0)[0])) == 0);
    }
}

/* A PC3 release ramps a sounding tone to exact zero over the 96-sample
 * release, with a step of at most 86 on the 8,192 level, and no nonzero tail
 * survives. This is the same release the PC3 falling edge calls. */
static void check_pc3_release(void)
{
    enum { PERIOD = 23, VOLUME = 16, RELEASE = MAPPY_SOUND_RAMP };
    MappySound sound;

    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 100, 0);
    mappy_sound_silence(&sound, 100);
    mappy_sound_retail_render(&sound, SAMPLES, RELEASE + 100, 100);

    int previous = magnitude(SAMPLES[0]);
    assert(previous == VOLUME * MAPPY_SOUND_TONE_STEP);
    for (int i = 1; i <= RELEASE; ++i) {
        int current = magnitude(SAMPLES[i]);
        assert(current <= previous);
        assert(previous - current <= 86);
        previous = current;
    }
    assert(SAMPLES[RELEASE] == 0);
    for (int i = RELEASE; i < RELEASE + 100; ++i)
        assert(SAMPLES[i] == 0);
}

/* A tone between two noise commands leaves the three noise squares cleared, so
 * a later noise command enabling them attacks from off at phase 0 instead of
 * reading stale enable and level state as if they had been sounding. */
static void check_mode_change_clears_noise(void)
{
    static const uint8_t payload[9] = {3, 16, 5, 16, 7, 16, 1, 16, 0x0f};
    MappySound sound;

    mappy_sound_reset(&sound);
    mappy_sound_noise(&sound, payload, 0); /* all four voices on */
    mappy_sound_retail_render(&sound, SAMPLES, 40, 0);

    mappy_sound_tone(&sound, 0, 23, 16, 40);
    assert(sound.retail.voice[1].enabled == 0);
    assert(sound.retail.voice[2].enabled == 0);
    assert(sound.retail.voice[3].enabled == 0);

    mappy_sound_noise(&sound, payload, 80);
    for (int voice = 1; voice < 4; ++voice) {
        assert(sound.retail.voice[voice].phase == 0);
        assert(sound.retail.voice[voice].level_from ==
               sound.retail.voice[voice].level_to);
    }
}

/* A tone at volume 0 is silent, so a following tone attacks at its full level
 * on the onset sample instead of ramping from zero. */
static void check_zero_volume_attacks(void)
{
    enum { PERIOD = 23, VOLUME = 16, LEVEL = VOLUME * MAPPY_SOUND_TONE_STEP };
    MappySound sound;

    mappy_sound_reset(&sound);
    mappy_sound_tone(&sound, 0, PERIOD, 0, 0);
    mappy_sound_retail_render(&sound, SAMPLES, 30, 0);
    for (int i = 0; i < 30; ++i)
        assert(SAMPLES[i] == 0);

    mappy_sound_tone(&sound, 0, PERIOD, VOLUME, 30);
    mappy_sound_retail_render(&sound, SAMPLES, 1, 30);
    assert(SAMPLES[0] == LEVEL);
}

int main(void)
{
    memset(arena, 0x5a, sizeof(arena));
    memset(long_arena, 0x5a, sizeof(long_arena));
    memset(chunk_arena, 0x5a, sizeof(chunk_arena));

    check_noise_parse();
    check_noise_phase();
    check_lfsr_period();
    check_lfsr_zero();
    check_mix_ceiling();
    check_click_bounds();
    check_low_half_release();
    check_mode_change_clears_noise();
    check_zero_volume_attacks();
    check_frame_autocorrelation();
    check_retail_chunks();
    check_pc3_release();

    assert(arena[GUARD - 1] == 0x5a5a);
    assert(arena[GUARD + MAPPY_AUDIO_MAX_SAMPLES] == 0x5a5a);
    for (size_t run = 0; run < 4; ++run) {
        assert(chunk_arena[run][GUARD - 1] == 0x5a5a);
        assert(chunk_arena[run][GUARD + MAPPY_AUDIO_MAX_SAMPLES] == 0x5a5a);
    }
    return 0;
}
