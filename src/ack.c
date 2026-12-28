/* SPDX-License-Identifier: Apache-2.0 */
/* The sound handshake, as MappyHour assumes it. No sound processor is
 * modelled: a command byte is taken, acknowledged on INT1, and the class and
 * arguments of a completed command are reported for the retail mixer in
 * src/sound.c. Every rule of the handshake is in this file, so that a trace of
 * the real one changes nothing else. The grades are those of docs/cpu.md;
 * "TKD" is the hobby analysis https://takeda-toshiya.my.coocan.jp/scv/scv.pdf,
 * whose author calls its sound section provisional.
 *
 * datasheet  INT1 requests on its rising edge.
 * emulator   MAME wires the sound processor to INT1, and port C bit 3 low
 *            holds that processor in reset.
 * assumed    Every byte drops INT1, and every byte of a command but the last
 *            raises it again (TKD).
 * assumed    The commands are 00h alone, 02h and 3 bytes, 01h and 9 bytes, and
 *            1Fh up to the bytes FEh 00h (TKD).
 * assumed    An unknown first byte is a whole command.
 * assumed    The command classes and their argument bytes are those shapes;
 *            the retail mixer consumes them and adds no parser.
 * assumed    An acknowledge takes 85 us, which no source gives.
 * assumed    The reset line rising while no command is unfinished gives one
 *            acknowledge.
 * assumed    The reset line falling forgets the command, cancels the pending
 *            acknowledge and drops INT1.
 * assumed    Bytes written while the reset line is low are still taken, so a
 *            guest that never raises it does not hang. */
#include "machine.h"

enum {
    DEFAULT_LATENCY = 170, /* 85 us in states */
    COMMAND_SILENCE = 0x00,
    COMMAND_NOISE = 0x01,
    COMMAND_TONE = 0x02,
    COMMAND_PCM = 0x1f,
    PCM_END_FIRST = 0xfe,
    PCM_END_SECOND = 0x00
};

/* MappyAck.pcm: outside PCM, inside it, or inside it just after FEh. */
enum { PCM_NONE, PCM_DATA, PCM_ENDING };

static void schedule(MappyAck *ack, uint64_t from)
{
    /* A time past the end of guest time never comes. */
    ack->pending = ack->latency != MAPPY_ACK_NEVER &&
                   ack->latency <= UINT64_MAX - from;
    if (ack->pending)
        ack->due = from + ack->latency;
}

void mappy_ack_reset(MappyAck *ack)
{
    *ack = (MappyAck){.latency = DEFAULT_LATENCY};
}

int mappy_ack_write(MappyAck *ack, uint8_t byte, uint64_t completion)
{
    int known = 1;
    ack->completed = MAPPY_COMMAND_NONE;
    ack->pcm_started = 0;
    ack->pcm_byte = 0;
    ack->pcm_terminated = 0;
    if (ack->pcm != PCM_NONE) {
        ack->pcm_byte = 1;
        if (ack->pcm == PCM_ENDING && byte == PCM_END_SECOND) {
            ack->pcm = PCM_NONE;
            ack->pcm_terminated = 1;
            ack->completed = MAPPY_COMMAND_PCM;
        } else {
            ack->pcm = byte == PCM_END_FIRST ? PCM_ENDING : PCM_DATA;
        }
    } else if (ack->left > 0) {
        /* The payload holds a fixed-length command's argument bytes; the
         * array is nine bytes, the longest payload. */
        if (ack->payload_at < sizeof(ack->payload))
            ack->payload[ack->payload_at++] = byte;
        --ack->left;
        if (ack->left == 0) {
            ack->command_length = 0;
            if (ack->payload_at == 3)
                ack->completed = MAPPY_COMMAND_TONE;
            else if (ack->payload_at == 9)
                ack->completed = MAPPY_COMMAND_NOISE;
        }
    } else {
        ack->payload_at = 0;
        ack->command_length = 0;
        switch (byte) {
        case COMMAND_SILENCE:
            ack->completed = MAPPY_COMMAND_SILENCE;
            break;
        case COMMAND_NOISE:
            ack->left = 9;
            ack->command_length = 10;
            break;
        case COMMAND_TONE:
            ack->left = 3;
            ack->command_length = 4;
            break;
        case COMMAND_PCM:
            ack->pcm = PCM_DATA;
            ack->pcm_started = 1;
            ack->pcm_byte = 1;
            break;
        default: known = 0; break;
        }
    }
    ack->high = 0;
    ack->pending = 0;
    if (mappy_ack_unfinished(ack))
        schedule(ack, completion);
    return known;
}

void mappy_ack_pc3(MappyAck *ack, int level, uint64_t completion)
{
    int up = level != 0;
    if (up == ack->pc3)
        return;
    ack->pc3 = (uint8_t)up;
    if (!up) {
        ack->left = 0;
        ack->command_length = 0;
        ack->pcm = PCM_NONE;
        ack->pending = 0;
        ack->high = 0;
    } else if (!mappy_ack_unfinished(ack)) {
        schedule(ack, completion);
    }
}

int mappy_ack_level(MappyAck *ack, uint64_t cycles)
{
    if (ack->pending && cycles >= ack->due) {
        ack->high = 1;
        ack->pending = 0;
    }
    return ack->high;
}

int mappy_ack_unfinished(const MappyAck *ack)
{
    return ack->left > 0 || ack->pcm != PCM_NONE;
}
