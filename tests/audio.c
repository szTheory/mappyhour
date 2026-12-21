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
    FRAME = 801
};

/* The mixer's sample buffer, with guard bytes on both sides. */
static int16_t arena[GUARD + MAPPY_AUDIO_MAX_SAMPLES + GUARD];
#define SAMPLES (arena + GUARD)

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

int main(void)
{
    memset(arena, 0x5a, sizeof(arena));

    check_noise_parse();
    check_noise_phase();
    check_lfsr_period();
    check_lfsr_zero();
    check_mix_ceiling();

    assert(arena[GUARD - 1] == 0x5a5a);
    assert(arena[GUARD + MAPPY_AUDIO_MAX_SAMPLES] == 0x5a5a);
    return 0;
}
