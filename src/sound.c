/* SPDX-License-Identifier: Apache-2.0 */
/* A behavioral tone model, not a uPD1771C emulation. The command shapes follow
 * published hardware notes; the pitch and volume mapping is invented. */
#include "machine.h"

enum {
    COMMAND_SILENCE = 0x00,
    COMMAND_TONE = 0x02, /* followed by timbre, period and volume */
    VOLUME_MASK = 0x1f,
    VOLUME_STEP = 512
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
