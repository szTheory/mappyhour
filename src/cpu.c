/* SPDX-License-Identifier: Apache-2.0 */
#include "cpu.h"

#include <string.h>

void mappy_cpu_reset(MappyCpu *cpu)
{
    memset(cpu, 0, sizeof(*cpu));
}

MappyCpuStatus mappy_cpu_decode(const MappyCpu *cpu, const MappyBus *bus,
                                MappyCpuStep *step)
{
    (void)cpu;
    (void)bus;
    memset(step, 0, sizeof(*step));
    return MAPPY_CPU_ILLEGAL;
}

MappyCpuStatus mappy_cpu_execute(MappyCpu *cpu, const MappyBus *bus,
                                 MappyCpuStep *step)
{
    (void)cpu;
    (void)bus;
    (void)step;
    return MAPPY_CPU_ILLEGAL;
}
