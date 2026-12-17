/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

void mappy_ack_reset(MappyAck *ack)
{
    *ack = (MappyAck){.latency = 170};
}

int mappy_ack_write(MappyAck *ack, uint8_t byte, uint64_t completion)
{
    (void)ack;
    (void)byte;
    (void)completion;
    return 0;
}

void mappy_ack_pc3(MappyAck *ack, int level, uint64_t completion)
{
    (void)ack;
    (void)level;
    (void)completion;
}

int mappy_ack_level(MappyAck *ack, uint64_t cycles)
{
    (void)ack;
    (void)cycles;
    return 0;
}

int mappy_ack_unfinished(const MappyAck *ack)
{
    (void)ack;
    return 0;
}
