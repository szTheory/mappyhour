/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

int mappy_sound_write(MappySound *sound, uint8_t byte)
{
    (void)sound;
    (void)byte;
    return 0;
}

void mappy_sound_render(MappySound *sound, int16_t *audio, size_t count)
{
    (void)sound;
    for (size_t i = 0; i < count; ++i)
        audio[i] = 0;
}
