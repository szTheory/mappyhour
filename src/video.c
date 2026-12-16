/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

MappyRender mappy_render(const MappyMachine *machine, uint8_t *pixels,
                         size_t capacity)
{
    (void)machine;
    (void)pixels;
    (void)capacity;
    return MAPPY_RENDER_UNSUPPORTED;
}
