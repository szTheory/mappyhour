/* SPDX-License-Identifier: Apache-2.0 */
/* A behavioral tone model, not a uPD1771C emulation. The command shapes follow
 * published hardware notes; the pitch, timbre, volume, mixing and silence
 * choices are invented (docs/audio.md). The diagnostic renderer below is
 * frozen; the retail mixer beside it derives every sample from the absolute
 * sample clock. */
#include "machine.h"

#include <string.h>

enum {
    COMMAND_SILENCE = 0x00,
    COMMAND_TONE = 0x02, /* followed by timbre, period and volume */
    VOLUME_MASK = 0x1f,
    VOLUME_STEP = 512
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

/* A voice's signed sample at an absolute sample under its current parameters:
 * the mask's slot decides the sign, and the integer ramp decides the level. */
static int32_t level_at(const MappyVoice *voice, uint64_t origin,
                        uint64_t sample)
{
    uint32_t cycle = cycle_of(voice->period);
    uint32_t phase = phase_at(voice, origin, sample);
    uint32_t slot = phase * 8u / cycle;
    unsigned high =
        (unsigned)((TIMBRE_MASK[voice->timbre & 7u] >> (7u - slot)) & 1u);
    uint64_t since = sample > origin ? sample - origin : 0u;
    uint32_t gain = since < (uint64_t)MAPPY_SOUND_RAMP ?
        (uint32_t)since : (uint32_t)MAPPY_SOUND_RAMP;
    int32_t level = (int32_t)voice->level_from +
        ((int32_t)voice->level_to - (int32_t)voice->level_from) *
        (int32_t)gain / (int32_t)MAPPY_SOUND_RAMP;
    return high ? level : -level;
}

/* Move a voice's phase from origin to an absolute sample. */
static void advance_voice(MappyVoice *voice, uint64_t origin, uint64_t sample)
{
    voice->phase = phase_at(voice, origin, sample);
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
    sound->retail.lfsr = 0xace1;
    snapshot_previous(&sound->retail);
    sound->retail.previous.lfsr = 0xace1;
    sound->retail.previous.origin = 0;
    sound->retail.previous.mode = 0;
}

void mappy_sound_tone(MappySound *sound, uint8_t timbre, uint8_t period,
                      uint8_t volume, uint64_t sample)
{
    MappyRetail *retail = &sound->retail;
    MappyVoice *voice = &retail->voice[0];
    /* A tone that starts from silence attacks at full level and phase 0; a
     * tone replacing a sounding one ramps from the level it had. */
    int from_silence = retail->mode != 1 || !voice->enabled;
    int32_t level = from_silence ? 0 : level_at(voice, retail->origin, sample);

    snapshot_previous(retail);
    for (size_t i = 0; i < sizeof(retail->voice) / sizeof(retail->voice[0]); ++i)
        advance_voice(&retail->voice[i], retail->origin, sample);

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
    retail->origin = sample;
    retail->steps = 0;
}

void mappy_sound_silence(MappySound *sound, uint64_t sample)
{
    MappyRetail *retail = &sound->retail;
    snapshot_previous(retail);
    for (size_t i = 0; i < sizeof(retail->voice) / sizeof(retail->voice[0]); ++i) {
        MappyVoice *voice = &retail->voice[i];
        int32_t level = voice->enabled ?
            level_at(voice, retail->origin, sample) : 0;
        advance_voice(voice, retail->origin, sample);
        voice->level_from = (int16_t)level;
        voice->level_to = 0;
        /* Disabled marks the next tone as one starting from silence. */
        voice->enabled = 0;
    }
    retail->origin = sample;
    retail->steps = 0;
}

/* Emit count samples from an absolute index. A sample before the state's
 * origin emits exactly 0; the caller splits its range at the current origin, so
 * this is the total-function fallback. */
static void render_state(const MappyRetailState *state, int16_t *audio,
                         size_t count, uint64_t first)
{
    for (size_t i = 0; i < count; ++i) {
        uint64_t sample = first + i;
        int32_t level = sample < state->origin || state->mode == 0 ?
            0 : level_at(&state->voice[0], state->origin, sample);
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
        if (retail->has_previous)
            render_state(&retail->previous, audio, before, first);
        else
            memset(audio, 0, before * sizeof(*audio));
    }
    if (before < count)
        render_state(&cur, audio + before, count - before, first + before);

    /* 14-03 advances the LFSR here; the cache must carry its progress. */
    retail->lfsr = cur.lfsr;
    retail->steps = cur.steps;
}
