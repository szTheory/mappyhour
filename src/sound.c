/* SPDX-License-Identifier: Apache-2.0 */
/* A behavioral tone model, not a uPD1771C emulation. The command shapes follow
 * published hardware notes; the pitch, timbre, volume, mixing and silence
 * choices are invented (docs/audio.md). The diagnostic renderer below is
 * frozen; the retail mixer beside it derives every sample from the absolute
 * sample clock. The 01h bit map is invented and marked OPEN: the private
 * variation check did not confirm the field assignment. */
#include "machine.h"

#include <string.h>

enum {
    COMMAND_SILENCE = 0x00,
    COMMAND_TONE = 0x02, /* followed by timbre, period and volume */
    VOLUME_MASK = 0x1f,
    VOLUME_STEP = 512,
    NOISE_SEED = 0xace1,
    NOISE_MASK = 0xb400,
    NOISE_PERIOD = 65535
};

/* The eight authored timbres: one 8-bit mask each, bit 7 the first of eight
 * equal slots in the fundamental cycle. Authored constants, not samples, and
 * taken from no ROM-derived table. */
static const uint8_t TIMBRE_MASK[8] = {
    0xf0, 0x80, 0xc0, 0xe0, 0xf8, 0xfc, 0xfe, 0x90
};

int mappy_sound_write(MappySound *sound, uint8_t byte)
{
    if (sound->length == 0) {
        if (byte == COMMAND_SILENCE) {
            sound->playing = 0;
            sound->phase = 0;
            return 1;
        }
        if (byte != COMMAND_TONE)
            return 0;
    }
    sound->command[sound->length++] = byte;
    if (sound->length < sizeof(sound->command))
        return 1;

    uint8_t period = sound->command[2];
    uint8_t volume = sound->command[3];
    /* Repeating the sounding tone leaves its phase alone. */
    if (!sound->playing || period != sound->period || volume != sound->volume)
        sound->phase = 0;
    sound->period = period;
    sound->volume = volume;
    sound->playing = 1;
    sound->length = 0;
    return 1;
}

/* A square wave with a half period of period + 1 samples. */
void mappy_sound_render(MappySound *sound, int16_t *audio, size_t count)
{
    uint32_t half = (uint32_t)sound->period + 1;
    int16_t level = (int16_t)((sound->volume & VOLUME_MASK) * VOLUME_STEP);
    for (size_t i = 0; i < count; ++i) {
        if (!sound->playing) {
            audio[i] = 0;
            continue;
        }
        audio[i] = sound->phase < half ? level : (int16_t)-level;
        sound->phase = (sound->phase + 1) % (2 * half);
    }
}

/* One step of a generic 16-bit Galois LFSR with the published mask B400h.
 * Authored, not a chip table; a zero state reloads the seed before stepping. */
uint16_t mappy_sound_lfsr_step(uint16_t state)
{
    if (state == 0)
        state = NOISE_SEED;
    unsigned lsb = state & 1u;
    state >>= 1;
    if (lsb)
        state = (uint16_t)(state ^ NOISE_MASK);
    return state;
}

/* One fundamental cycle: exactly 2 * (period + 1) samples for every mask. */
static uint32_t cycle_of(uint8_t period)
{
    return 2u * ((uint32_t)period + 1u);
}

/* A voice's sample phase at an absolute sample, from its phase at origin. */
static uint32_t phase_at(const MappyVoice *voice, uint64_t origin,
                         uint64_t sample)
{
    uint32_t cycle = cycle_of(voice->period);
    uint32_t elapsed = sample > origin ?
        (uint32_t)((sample - origin) % cycle) : 0u;
    return (voice->phase + elapsed) % cycle;
}

/* A voice's ramped level (its signed magnitude) at an absolute sample: the
 * 96-sample integer ramp from level_from to level_to, then exact. */
static int32_t voice_gain(const MappyVoice *voice, uint64_t origin,
                          uint64_t sample)
{
    uint64_t since = sample > origin ? sample - origin : 0u;
    uint32_t gain = since < (uint64_t)MAPPY_SOUND_RAMP ?
        (uint32_t)since : (uint32_t)MAPPY_SOUND_RAMP;
    return (int32_t)voice->level_from +
        ((int32_t)voice->level_to - (int32_t)voice->level_from) *
        (int32_t)gain / (int32_t)MAPPY_SOUND_RAMP;
}

/* The sign of a square voice at an absolute sample: the mask's slot decides. */
static int voice_high(const MappyVoice *voice, uint64_t origin, uint64_t sample)
{
    uint32_t cycle = cycle_of(voice->period);
    uint32_t phase = phase_at(voice, origin, sample);
    uint32_t slot = phase * 8u / cycle;
    return (int)((TIMBRE_MASK[voice->timbre & 7u] >> (7u - slot)) & 1u);
}

/* A square voice's signed sample at an absolute sample. */
static int32_t level_at(const MappyVoice *voice, uint64_t origin,
                        uint64_t sample)
{
    int32_t level = voice_gain(voice, origin, sample);
    return voice_high(voice, origin, sample) ? level : -level;
}

/* Move a voice's phase from origin to an absolute sample. */
static void advance_voice(MappyVoice *voice, uint64_t origin, uint64_t sample)
{
    voice->phase = phase_at(voice, origin, sample);
}

/* Advance an LFSR from its cached step count to an absolute sample under the
 * given origin, period and clock select. The cached state is the state after
 * *steps steps from origin. A target behind the cache reloads the seed, so the
 * subtraction never underflows. */
static void lfsr_advance(uint16_t *lfsr, uint64_t *steps, uint64_t origin,
                         uint8_t period, uint8_t select, uint64_t sample)
{
    uint32_t step_samples = ((uint32_t)period + 1u) << (select & 3u);
    uint64_t target = sample > origin ?
        (sample - origin) / step_samples : 0u;
    uint16_t state;
    if (target >= *steps) {
        uint64_t delta = (target - *steps) % (uint64_t)NOISE_PERIOD;
        state = *lfsr;
        for (uint64_t i = 0; i < delta; ++i)
            state = mappy_sound_lfsr_step(state);
    } else {
        uint64_t delta = target % (uint64_t)NOISE_PERIOD;
        state = NOISE_SEED;
        for (uint64_t i = 0; i < delta; ++i)
            state = mappy_sound_lfsr_step(state);
    }
    *lfsr = state;
    *steps = target;
}

/* Retain the state that was current before the latest command, with its own
 * origin, so a render range that starts before the new origin stays correct. */
static void snapshot_previous(MappyRetail *retail)
{
    MappyRetailState *previous = &retail->previous;
    memcpy(previous->voice, retail->voice, sizeof(previous->voice));
    previous->mode = retail->mode;
    previous->select = retail->select;
    previous->lfsr = retail->lfsr;
    previous->origin = retail->origin;
    previous->steps = retail->steps;
    retail->has_previous = 1;
}

void mappy_sound_reset(MappySound *sound)
{
    memset(sound, 0, sizeof(*sound));
    sound->retail.lfsr = NOISE_SEED;
    snapshot_previous(&sound->retail);
    sound->retail.previous.lfsr = NOISE_SEED;
    sound->retail.previous.origin = 0;
    sound->retail.previous.mode = 0;
}

void mappy_sound_tone(MappySound *sound, uint8_t timbre, uint8_t period,
                      uint8_t volume, uint64_t sample)
{
    MappyRetail *retail = &sound->retail;
    MappyVoice *voice = &retail->voice[0];
    /* A tone that starts from silence attacks at full level and phase 0; a
     * tone replacing a sounding one ramps from the magnitude it had. A voice
     * at volume 0 is silent, so a following tone attacks rather than ramping
     * from zero. level_from and level_to are magnitudes; level_at applies the
     * sign once at render time. */
    int from_silence = retail->mode != 1 || !voice->enabled ||
                       voice->level_to == 0;
    int32_t level = from_silence ? 0 :
        voice_gain(voice, retail->origin, sample);

    snapshot_previous(retail);
    for (size_t i = 0; i < sizeof(retail->voice) / sizeof(retail->voice[0]); ++i)
        advance_voice(&retail->voice[i], retail->origin, sample);
    /* Carry the LFSR to the command sample under the old origin and step rate
     * before the shared origin moves, so no step is lost. */
    lfsr_advance(&retail->lfsr, &retail->steps, retail->origin,
                 retail->voice[3].period, retail->select, sample);

    uint32_t cycle = cycle_of(period);
    if (period != voice->period)
        voice->phase %= cycle;
    voice->timbre = (uint8_t)(timbre & 7u);
    voice->period = period;
    voice->volume = (uint8_t)(volume & VOLUME_MASK);
    voice->enabled = 1;
    retail->mode = 1;
    voice->level_to =
        (int16_t)((volume & VOLUME_MASK) * MAPPY_SOUND_TONE_STEP);
    voice->level_from = from_silence ? voice->level_to : (int16_t)level;
    if (from_silence)
        voice->phase = 0;
    /* A tone takes over the channel and renders only voice 0. Clear the other
     * three so a later noise command does not read stale enable and level
     * state as if those voices had been sounding under the tone. */
    for (size_t i = 1; i < sizeof(retail->voice) / sizeof(retail->voice[0]);
         ++i) {
        retail->voice[i].enabled = 0;
        retail->voice[i].level_from = 0;
        retail->voice[i].level_to = 0;
    }
    retail->origin = sample;
    retail->steps = 0;
}

void mappy_sound_silence(MappySound *sound, uint64_t sample)
{
    MappyRetail *retail = &sound->retail;
    int32_t level[4];

    /* The level each voice had at the command sample, before it is changed.
     * level_from holds magnitudes; the square or LFSR sign is applied once at
     * render time, so a release that begins in a voice's low half keeps its
     * sign instead of flipping polarity. */
    for (int i = 0; i < 3; ++i)
        level[i] = retail->voice[i].enabled ?
            voice_gain(&retail->voice[i], retail->origin, sample) : 0;
    snapshot_previous(retail);
    lfsr_advance(&retail->lfsr, &retail->steps, retail->origin,
                 retail->voice[3].period, retail->select, sample);
    level[3] = retail->voice[3].enabled ?
        voice_gain(&retail->voice[3], retail->origin, sample) : 0;

    for (int i = 0; i < 4; ++i) {
        MappyVoice *voice = &retail->voice[i];
        advance_voice(voice, retail->origin, sample);
        voice->level_from = (int16_t)level[i];
        voice->level_to = 0;
        /* Disabled marks the next tone as one starting from silence. */
        voice->enabled = 0;
    }
    retail->origin = sample;
    retail->steps = 0;
}

void mappy_sound_noise(MappySound *sound, const uint8_t payload[9],
                       uint64_t sample)
{
    MappyRetail *retail = &sound->retail;
    int32_t old_level[4];
    int was_enabled[4];

    for (int i = 0; i < 4; ++i) {
        was_enabled[i] = retail->voice[i].enabled;
        old_level[i] = 0;
    }
    for (int i = 0; i < 3; ++i)
        if (was_enabled[i])
            old_level[i] = voice_gain(&retail->voice[i], retail->origin,
                                      sample);

    snapshot_previous(retail);
    for (int i = 0; i < 4; ++i)
        advance_voice(&retail->voice[i], retail->origin, sample);
    lfsr_advance(&retail->lfsr, &retail->steps, retail->origin,
                 retail->voice[3].period, retail->select, sample);
    /* old_level is a magnitude; the LFSR polarity is applied once at render
     * time. */
    if (was_enabled[3])
        old_level[3] = voice_gain(&retail->voice[3], retail->origin, sample);

    for (int i = 0; i < 4; ++i) {
        MappyVoice *voice = &retail->voice[i];
        size_t at = i < 3 ? (size_t)2 * (size_t)i : 6u;
        uint8_t period = payload[at];
        uint8_t volume = (uint8_t)(payload[at + 1] & VOLUME_MASK);
        int enable = (payload[8] >> i) & 1;
        int32_t level_to =
            enable ? (int32_t)volume * MAPPY_SOUND_NOISE_STEP : 0;
        /* A voice at volume 0 is silent, so a later enabling attacks rather
         * than ramping from zero. */
        int from_silence = enable &&
            (!was_enabled[i] || voice->level_to == 0);

        if (from_silence)
            voice->phase = 0;
        else if (period != voice->period)
            voice->phase %= cycle_of(period);
        voice->timbre = 0;
        voice->period = period;
        voice->volume = volume;
        voice->enabled = (uint8_t)enable;
        voice->level_to = (int16_t)level_to;
        voice->level_from = from_silence ? (int16_t)level_to :
            (int16_t)old_level[i];
    }
    retail->mode = 2;
    retail->select = (uint8_t)((payload[8] >> 4) & 3u);
    retail->origin = sample;
    retail->steps = 0;
}

/* Emit count samples from an absolute index. A sample before the state's
 * origin emits exactly 0; the caller splits its range at the current origin, so
 * this is the total-function fallback. */
static void render_state(MappyRetailState *state, int16_t *audio, size_t count,
                         uint64_t first)
{
    for (size_t i = 0; i < count; ++i) {
        uint64_t sample = first + i;
        int32_t level = 0;
        if (sample >= state->origin) {
            if (state->mode == 1) {
                level = level_at(&state->voice[0], state->origin, sample);
            } else if (state->mode == 2) {
                lfsr_advance(&state->lfsr, &state->steps, state->origin,
                             state->voice[3].period, state->select, sample);
                int noise_high = (int)(state->lfsr & 1u);
                for (int v = 0; v < 4; ++v) {
                    int32_t gain =
                        voice_gain(&state->voice[v], state->origin, sample);
                    int high = v < 3 ?
                        voice_high(&state->voice[v], state->origin, sample) :
                        noise_high;
                    level += high ? gain : -gain;
                }
            }
        }
        audio[i] = (int16_t)level;
    }
}

void mappy_sound_retail_render(MappySound *sound, int16_t *audio, size_t count,
                               uint64_t first)
{
    MappyRetail *retail = &sound->retail;
    MappyRetailState cur = {0};
    cur.mode = retail->mode;
    cur.select = retail->select;
    cur.lfsr = retail->lfsr;
    cur.origin = retail->origin;
    cur.steps = retail->steps;
    memcpy(cur.voice, retail->voice, sizeof(cur.voice));

    size_t before = 0;
    if (first < retail->origin) {
        uint64_t ahead = retail->origin - first;
        before = ahead < (uint64_t)count ? (size_t)ahead : count;
        if (retail->has_previous) {
            MappyRetailState previous = retail->previous;
            render_state(&previous, audio, before, first);
        } else {
            memset(audio, 0, before * sizeof(*audio));
        }
    }
    if (before < count)
        render_state(&cur, audio + before, count - before, first + before);

    /* The LFSR cache carries the steps the rendered range consumed. */
    retail->lfsr = cur.lfsr;
    retail->steps = cur.steps;

    /* Once a release has run its full ramp with every voice off and every
     * level at zero, the output is exactly silent; clear the mode so a later
     * command starts from silence. */
    if (retail->mode != 0 && count > 0 &&
        first <= UINT64_MAX - (uint64_t)(count - 1)) {
        uint64_t last = first + (uint64_t)(count - 1);
        if (retail->origin <= UINT64_MAX - (uint64_t)MAPPY_SOUND_RAMP &&
            last >= retail->origin + (uint64_t)MAPPY_SOUND_RAMP) {
            int silent = 1;
            for (int i = 0; i < 4; ++i)
                if (retail->voice[i].enabled ||
                    retail->voice[i].level_to != 0)
                    silent = 0;
            if (silent)
                retail->mode = 0;
        }
    }
}
