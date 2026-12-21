/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

/* A minimal assembler for the instructions the authored programs use. */
typedef struct {
    uint8_t *code;
    size_t at;
    uint16_t base;  /* the guest address of code[0] */
    size_t limit;   /* bytes that code holds */
} Program;

/* A program in cartridge space, which starts skip bytes into it. */
static Program cartridge_program(uint8_t *code, size_t skip)
{
    return (Program){.code = code, .at = skip, .base = MAPPY_CART_BASE,
                     .limit = MAPPY_CART_SIZE};
}

static void emit(Program *program, uint8_t byte)
{
    assert(program->at < program->limit);
    program->code[program->at++] = byte;
}

static void emit2(Program *program, uint8_t first, uint8_t second)
{
    emit(program, first);
    emit(program, second);
}

static uint16_t here(const Program *program)
{
    return (uint16_t)(program->base + program->at);
}

static void lxi_d(Program *program, uint16_t word)
{
    emit(program, 0x24);
    emit2(program, (uint8_t)(word & 0xff), (uint8_t)(word >> 8));
}

static void jmp(Program *program, uint16_t address)
{
    emit(program, 0x54);
    emit2(program, (uint8_t)(address & 0xff), (uint8_t)(address >> 8));
}

static void mvix_d(Program *program, uint8_t value)
{
    emit2(program, 0x4a, value);
}

/* A write to the sound address. The silent variant keeps the size of the MVIX
 * with two NOPs, so every other instruction stays where it is. */
static void sound_write(Program *program, uint8_t value, int audible)
{
    if (audible)
        mvix_d(program, value);
    else
        emit2(program, 0x00, 0x00);
}

/* Returns the position of the target, for land() to fill in. */
static size_t jmp_forward(Program *program)
{
    emit(program, 0x54);
    size_t target = program->at;
    emit2(program, 0, 0);
    return target;
}

static void land(Program *program, size_t target)
{
    uint16_t address = here(program);
    program->code[target] = (uint8_t)(address & 0xff);
    program->code[target + 1] = (uint8_t)(address >> 8);
}

/* A holds a port read; a clear bit is a held control. The two skips never store the unlit value over a held control. */
static void indicator(Program *program, uint16_t cell, uint8_t bit, uint8_t lit)
{
    lxi_d(program, cell);
    emit2(program, 0x57, bit); /* OFFI A,bit */
    mvix_d(program, 0xee);
    emit2(program, 0x47, bit); /* ONI A,bit */
    mvix_d(program, lit);
}

/* Remember the last keypad key: its byte stays after release. */
static void latch(Program *program, uint8_t bit, uint8_t value)
{
    lxi_d(program, 0x3192);
    emit2(program, 0x47, bit); /* ONI A,bit: skip the store when released */
    mvix_d(program, value);
}

static void select_column(Program *program, uint8_t column)
{
    emit2(program, 0x69, column); /* MVI A,column */
    emit2(program, 0x4d, 0xc0);   /* MOV PA,A */
    emit2(program, 0x4c, 0xc1);   /* MOV A,PB */
}

/* Sound the cue once when P1 trigger 1 is first seen held, and reset the sound
 * output once on release. The marker cell remembers which edge was taken. A
 * still holds the column FEh read; LDAX D then overwrites it. */
static void cue(Program *program, int audible)
{
    static const uint8_t tone[] = {0x02, 0x00, 0x17, 0x10};

    emit2(program, 0x57, 0x04); /* OFFI A,04h: skip the jump while held */
    size_t to_released = jmp_forward(program);

    lxi_d(program, 0x30b7);
    emit(program, 0x2a);        /* LDAX D */
    emit2(program, 0x77, 0x44); /* EQI A,44h: already sounding */
    size_t to_start = jmp_forward(program);
    size_t to_after_held = jmp_forward(program);
    land(program, to_start);
    lxi_d(program, 0x30b7);
    mvix_d(program, 0x44);
    lxi_d(program, 0x3600);
    for (size_t i = 0; i < sizeof(tone); ++i)
        sound_write(program, tone[i], audible);
    size_t to_after_start = jmp_forward(program);

    land(program, to_released);
    lxi_d(program, 0x30b7);
    emit(program, 0x2a);        /* LDAX D */
    emit2(program, 0x77, 0x44); /* EQI A,44h: skip the jump if sounding */
    size_t to_after_quiet = jmp_forward(program);
    mvix_d(program, 0xee);
    lxi_d(program, 0x3600);
    sound_write(program, 0x00, audible);

    land(program, to_after_held);
    land(program, to_after_start);
    land(program, to_after_quiet);
}

/* The cells of one port A column, lowest port B row first. A zero cell is an
 * unwired row. A keypad key has a latch value. */
typedef struct {
    uint16_t cell;
    uint8_t lit;
    uint8_t latch;
} Control;

static const struct {
    uint8_t select;
    Control rows[8];
} columns[] = {
    {0xfe, {{0x3085, 0xcc, 0}, {0x3066, 0xcc, 0}, {0x3089, 0xcc, 0},
            {0x3105, 0xcc, 0}, {0x30e6, 0xcc, 0}, {0x3109, 0xcc, 0}}},
    {0xfd, {{0x30a6, 0xcc, 0}, {0x3087, 0xcc, 0}, {0x308b, 0xcc, 0},
            {0x3126, 0xcc, 0}, {0x3107, 0xcc, 0}, {0x310b, 0xcc, 0}}},
    {0xfb, {[6] = {0x3132, 0x66, 0x22}, [7] = {0x3070, 0x66, 0x33}}},
    {0xf7, {[6] = {0x3072, 0x66, 0x44}, [7] = {0x3074, 0x66, 0x55}}},
    {0xef, {[6] = {0x30b0, 0x66, 0x66}, [7] = {0x30b2, 0x66, 0x77}}},
    {0xdf, {[6] = {0x30b4, 0x66, 0x88}, [7] = {0x30f0, 0x66, 0x99}}},
    {0xbf, {[6] = {0x30f2, 0x66, 0xaa}, [7] = {0x30f4, 0x66, 0xbb}}},
    {0x7f, {[6] = {0x3130, 0x66, 0xcc}, [7] = {0x3134, 0x66, 0xdd}}}
};

/* What a held P1 trigger 1 does besides lighting its block, once pictures have
 * been drawn: a write that stops the guest, or a video mode that is not
 * rendered. */
typedef enum { NO_TRAP, FAULT_TRAP, MODE_TRAP } Trap;

/* A holds the column FEh read and is not changed. */
static void trap(Program *program, Trap kind)
{
    if (kind == FAULT_TRAP) {
        lxi_d(program, 0x0000);     /* nothing to write to */
        emit2(program, 0x47, 0x04); /* ONI A,04h: skip the write if released */
        emit(program, 0x3a);        /* STAX D */
    } else if (kind == MODE_TRAP) {
        emit2(program, 0x57, 0x04); /* OFFI A,04h: skip the jump while held */
        size_t to_released = jmp_forward(program);
        lxi_d(program, 0x3400);
        mvix_d(program, 0x05);
        land(program, to_released);
    }
}

/* Block graphics over a black background. No character ROM is needed. */
static void diagnostic_program(Program *program, int audible, Trap kind)
{
    lxi_d(program, 0x3400);
    mvix_d(program, 0x03);
    lxi_d(program, 0x3401);
    mvix_d(program, 0x01);
    lxi_d(program, 0x30b7);
    mvix_d(program, 0xee);

    uint16_t loop = here(program);
    for (size_t column = 0; column < sizeof(columns) / sizeof(columns[0]);
         ++column) {
        select_column(program, columns[column].select);
        if (columns[column].select == 0xfe)
            trap(program, kind);
        for (unsigned row = 0; row < 8; ++row) {
            const Control *control = &columns[column].rows[row];
            uint8_t bit = (uint8_t)(1u << row);
            if (control->cell == 0)
                continue;
            indicator(program, control->cell, bit, control->lit);
            if (control->latch)
                latch(program, bit, control->latch);
        }
        /* The cue needs the column FEh read still in A. */
        if (columns[column].select == 0xfe)
            cue(program, audible);
    }
    emit2(program, 0x4c, 0xc2);              /* MOV A,PC */
    indicator(program, 0x3077, 0x01, 0x88);  /* pause */
    emit(program, 0x54); /* JMP loop */
    emit2(program, (uint8_t)(loop & 0xff), (uint8_t)(loop >> 8));
}

/* The stand-in's vblank handler, at 0020h: count in RAM, take the other edge
 * of INT2 and return. */
static void vblank_handler(Program *program)
{
    emit2(program, 0x48, 0x0e);     /* PUSH V */
    emit2(program, 0x48, 0x2e);     /* PUSH D */
    lxi_d(program, MAPPY_RAM_BASE + 1);
    emit(program, 0x2a);            /* LDAX D */
    emit2(program, 0x46, 0x01);     /* ADI A,01h */
    emit(program, 0x3a);            /* STAX D */
    emit2(program, 0x48, 0x2f);     /* POP D */
    emit2(program, 0x48, 0x0f);     /* POP V */
    emit(program, 0x64);            /* XRI MK,20h: the ES bit */
    emit2(program, 0x93, 0x20);
    emit2(program, 0x48, 0x20);     /* EI */
    emit(program, 0x62);            /* RETI */
}

/* Stand-in firmware, authored here: it sets SP and two video registers, leaves
 * a marker in RAM, raises PC3, takes the falling edge of INT2 and enters a
 * cartridge whose first byte is 'H'. */
static void firmware_program(Program *program)
{
    static const size_t unused[] = {0x04, 0x08, 0x10, 0x40};
    enum { HANDLER = 0x20, MAIN = 0x50 };

    jmp(program, MAIN);
    for (size_t i = 0; i < sizeof(unused) / sizeof(unused[0]); ++i) {
        program->at = unused[i];
        emit(program, 0x62);        /* RETI */
    }
    program->at = HANDLER;
    vblank_handler(program);
    assert(program->at <= 0x40);

    program->at = MAIN;
    emit(program, 0x04);            /* LXI SP,FFE0h */
    emit2(program, 0xe0, 0xff);
    lxi_d(program, 0x3400);
    mvix_d(program, 0x03);
    lxi_d(program, 0x3401);
    mvix_d(program, 0x01);
    lxi_d(program, MAPPY_RAM_BASE);
    mvix_d(program, 0xa5);
    emit2(program, 0x69, 0xff);     /* MVI A,FFh */
    emit2(program, 0x4d, 0xc5);     /* MOV MC,A */
    emit(program, 0x64);            /* ORI PC,08h */
    emit2(program, 0x9a, 0x08);
    emit2(program, 0x69, 0xd7);     /* MVI A,D7h: INT2 alone, falling edge */
    emit2(program, 0x4d, 0xc3);     /* MOV MK,A */
    emit2(program, 0x48, 0x20);     /* EI */
    lxi_d(program, MAPPY_CART_BASE);
    emit(program, 0x2a);            /* LDAX D */
    emit2(program, 0x77, 0x48);     /* EQI A,'H': skip the spin if equal */
    jmp(program, here(program));    /* spin */
    jmp(program, MAPPY_CART_BASE + 1);
}

/* Wait for the next INT1 request and clear it. */
static void wait_int1(Program *program)
{
    uint16_t loop = here(program);
    emit2(program, 0x48, 0x02);     /* SKIT F1: skip the jump once requested */
    jmp(program, loop);
}

/* Stand-in cartridge: 'H', a wait for the acknowledge of the sound reset, a
 * marker cell, the tone bytes with a wait after each but the last, a second
 * marker, then a loop whose third cell and whose picture block at (9,4)
 * follow player 1 trigger 1. */
static void cartridge_stand_in(Program *program)
{
    static const uint8_t tone[] = {0x02, 0x00, 0x17, 0x10};

    emit(program, 'H');
    wait_int1(program);
    lxi_d(program, MAPPY_VIDEO_BASE);
    mvix_d(program, 0x5a);
    lxi_d(program, MAPPY_SOUND_ADDRESS);
    for (size_t i = 0; i < sizeof(tone); ++i) {
        if (i > 0)
            wait_int1(program);
        mvix_d(program, tone[i]);
    }
    lxi_d(program, MAPPY_VIDEO_BASE + 1);
    mvix_d(program, 0xa5);

    uint16_t loop = here(program);
    select_column(program, 0xfe);
    indicator(program, MAPPY_VIDEO_BASE + 2, 0x04, 0xcc);
    indicator(program, 0x3089, 0x04, 0xcc); /* the same, in the picture */
    jmp(program, loop);
}

/* Copy the firmware's vblank counter into the changing cell. */
static void counter_cell(Program *program)
{
    lxi_d(program, MAPPY_RAM_BASE + 1);
    emit(program, 0x2a);            /* LDAX D */
    lxi_d(program, 0x3105);
    emit(program, 0x3a);            /* STAX D */
}

/* Wait for the vblank counter to reach count, keeping the changing cell lit. */
static void wait_vblank(Program *program, uint8_t count)
{
    uint16_t loop = here(program);
    counter_cell(program);
    emit2(program, 0x77, count);    /* EQI A,count: skip the jump if equal */
    jmp(program, loop);
}

/* Clear the 512 map bytes: B and C count two passes of 256. */
static void clear_map(Program *program)
{
    emit2(program, 0x69, 0x00);         /* MVI A,00h */
    lxi_d(program, 0x3000);             /* the map, 1000h into video memory */
    emit2(program, 0x6a, 0x01);         /* MVI B,01h */
    emit2(program, 0x6b, 0xff);         /* MVI C,FFh */
    uint16_t loop = here(program);
    emit(program, 0x3c);                /* STAX D+ */
    emit(program, 0x53);                /* DCR C: skips the jump at zero */
    jmp(program, loop);
    emit(program, 0x52);                /* DCR B: skips the jump at zero */
    jmp(program, loop);
}

/* The start block at 3089h and the left block at 308Bh, in the colours the
 * qualification's authored references use: 0xc4 yellow over green, 0xcc
 * yellow and 0xee grey. */
static void blocks(Program *program, uint8_t start, uint8_t left)
{
    lxi_d(program, 0x3089);
    mvix_d(program, start);
    lxi_d(program, 0x308b);
    mvix_d(program, left);
}

/* A cartridge that shows its start block at once, waits for its hundredth
 * frame whatever the input, then moves the block while player 1 Right is
 * held. */
static void self_start_cart(Program *program)
{
    emit(program, 'H');
    clear_map(program);
    blocks(program, 0xee, 0x00);
    wait_vblank(program, 100);
    uint16_t loop = here(program);
    counter_cell(program);
    select_column(program, 0xfd);
    emit2(program, 0x57, 0x02);     /* OFFI A,02h: skip the jump while held */
    size_t to_released = jmp_forward(program);
    blocks(program, 0xc4, 0xcc);
    jmp(program, loop);
    land(program, to_released);
    blocks(program, 0xee, 0x00);
    jmp(program, loop);
}

/* A cartridge that moves its block by itself; player 1 trigger 1 moves it
 * back while Right is not held. */
static void self_move_cart(Program *program)
{
    emit(program, 'H');
    clear_map(program);
    blocks(program, 0xee, 0x00);
    wait_vblank(program, 100);
    uint16_t loop = here(program);
    counter_cell(program);
    select_column(program, 0xfd);
    emit2(program, 0x57, 0x02);     /* OFFI A,02h: skip the jump while held */
    size_t to_trigger = jmp_forward(program);
    blocks(program, 0xc4, 0xcc);    /* Right held */
    jmp(program, loop);
    land(program, to_trigger);
    select_column(program, 0xfe);
    emit2(program, 0x57, 0x04);     /* OFFI A,04h: skip the jump while held */
    size_t to_self = jmp_forward(program);
    blocks(program, 0xc4, 0x00);    /* trigger 1 held, Right not */
    jmp(program, loop);
    land(program, to_self);
    blocks(program, 0xc4, 0xcc);    /* by itself */
    jmp(program, loop);
}

/* A cartridge whose video colour register changes only while player 1
 * trigger 1 is held: an idle run never reaches its play state. */
static void input_mode_cart(Program *program)
{
    emit(program, 'H');
    uint16_t loop = here(program);
    select_column(program, 0xfe);
    emit2(program, 0x57, 0x04);     /* OFFI A,04h: skip the jump while held */
    size_t to_released = jmp_forward(program);
    lxi_d(program, 0x3403);
    mvix_d(program, 0x5a);
    jmp(program, loop);
    land(program, to_released);
    lxi_d(program, 0x3403);
    mvix_d(program, 0x00);
    jmp(program, loop);
}

/* A cartridge that changes the video mode register at its 135th vblank count
 * and then loops: the end of a script is a different scene from its gameplay
 * shot, which is taken before that count. */
static void late_register_cart(Program *program)
{
    emit(program, 'H');
    wait_vblank(program, 135);
    lxi_d(program, 0x3400);
    mvix_d(program, 0x00);
    jmp(program, here(program));
}

/* CRC-32 as in zlib. */
static uint32_t crc32_of(const uint8_t *bytes, size_t size)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = crc >> 1 ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

/* Set the last four bytes, which the caller leaves zero, so that the CRC-32
 * of all of them is target. A CRC is affine over GF(2): each of the 32 patch
 * bits changes it by a fixed value, so the bits are found by elimination. */
static void patch_crc(uint8_t *bytes, size_t size, uint32_t target)
{
    uint8_t *patch = bytes + size - 4;
    for (int i = 0; i < 4; ++i)
        assert(patch[i] == 0);
    uint32_t base = crc32_of(bytes, size);
    /* effect[b] has b as its highest bit; made_by[b] are its patch bits. */
    uint32_t effect[32] = {0}, made_by[32] = {0};
    for (unsigned i = 0; i < 32; ++i) {
        patch[i / 8] = (uint8_t)(1u << i % 8);
        uint32_t change = crc32_of(bytes, size) ^ base;
        patch[i / 8] = 0;
        uint32_t bits = (uint32_t)1 << i;
        for (unsigned b = 32; b-- > 0;) {
            if (!(change >> b & 1u))
                continue;
            if (!effect[b]) {
                effect[b] = change;
                made_by[b] = bits;
                break;
            }
            change ^= effect[b];
            bits ^= made_by[b];
        }
    }
    uint32_t wanted = target ^ base, bits = 0;
    for (unsigned b = 32; b-- > 0;) {
        if (wanted >> b & 1u) {
            wanted ^= effect[b];
            bits ^= made_by[b];
        }
    }
    for (unsigned i = 0; i < 4; ++i)
        patch[i] = (uint8_t)(bits >> 8 * i & 0xffu);
    assert(crc32_of(bytes, size) == target);
}

/* Firmware that starts a PCM command, writes two data bytes and lowers PC3,
 * abandoning it: pcm_unfinished must be 1 and no terminator seen. */
static void pcm_abandon_firmware(Program *program)
{
    emit2(program, 0x69, 0xff);     /* MVI A,FFh */
    emit2(program, 0x4d, 0xc5);     /* MOV MC,A: port C out */
    emit2(program, 0x64, 0x9a);     /* ORI PC,08h: raise PC3 */
    emit(program, 0x08);
    lxi_d(program, MAPPY_SOUND_ADDRESS);
    mvix_d(program, 0x1f);          /* start PCM */
    mvix_d(program, 0x11);
    mvix_d(program, 0x22);
    emit2(program, 0x64, 0x8a);     /* ANI PC,F7h: lower PC3 */
    emit(program, 0xf7);
    jmp(program, here(program));    /* spin */
}

/* Firmware that starts a tone, writes two of its three payload bytes and lowers
 * PC3, abandoning it: the three bytes written must be counted in
 * sound_abandoned so the byte invariant still holds. */
static void tone_abandon_firmware(Program *program)
{
    emit2(program, 0x69, 0xff);     /* MVI A,FFh */
    emit2(program, 0x4d, 0xc5);     /* MOV MC,A: port C out */
    emit2(program, 0x64, 0x9a);     /* ORI PC,08h: raise PC3 */
    emit(program, 0x08);
    lxi_d(program, MAPPY_SOUND_ADDRESS);
    mvix_d(program, 0x02);          /* start a tone */
    mvix_d(program, 0x00);          /* timbre */
    mvix_d(program, 0x17);          /* period; the volume byte is never sent */
    emit2(program, 0x64, 0x8a);     /* ANI PC,F7h: lower PC3 */
    emit(program, 0xf7);
    jmp(program, here(program));    /* spin */
}

/* Firmware that starts a PCM command and spins without a terminator: the
 * command is still open at the end of the run. */
static void pcm_open_firmware(Program *program)
{
    emit2(program, 0x69, 0xff);
    emit2(program, 0x4d, 0xc5);
    emit2(program, 0x64, 0x9a);
    emit(program, 0x08);
    lxi_d(program, MAPPY_SOUND_ADDRESS);
    mvix_d(program, 0x1f);
    jmp(program, here(program));    /* spin */
}

/* Write one image to standard output. */
static int put(const uint8_t *bytes, size_t size)
{
#ifdef _WIN32
    /* The image is binary; text mode would rewrite its 0Ah bytes. */
    if (_setmode(_fileno(stdout), _O_BINARY) == -1)
        return 1;
#endif
    if (fwrite(bytes, 1, size, stdout) != size)
        return 1;
    return fclose(stdout) == 0 ? 0 : 1;
}

int main(int argc, char **argv)
{
    uint8_t image[MAPPY_IMAGE_SIZE] = {
        'M', 'H', 'D', 'G', 1, 1, 0, 0,
        0x24, 0x00, 0x20, /* LXI D, 2000h */
        0x69, 0x5a,       /* MVI A, 5Ah */
        0x3a,             /* STAX D */
        0x54, 0x06, 0x80  /* JMP 8006h */
    };

    if (argc != 2)
        return 2;
    /* The -known variants have the CRC-32 the adapter expects of the usual
     * files and still hold only authored bytes. */
    if (strcmp(argv[1], "firmware") == 0 ||
        strcmp(argv[1], "firmware-known") == 0) {
        uint8_t firmware[MAPPY_FIRMWARE_SIZE] = {0};
        Program program = {.code = firmware, .limit = sizeof(firmware)};
        firmware_program(&program);
        if (strcmp(argv[1], "firmware-known") == 0)
            patch_crc(firmware, sizeof(firmware), 0x7ac06182u);
        return put(firmware, sizeof(firmware));
    }
    if (strcmp(argv[1], "chr-known") == 0) {
        uint8_t chr[MAPPY_CHR_SIZE] = {0};
        patch_crc(chr, sizeof(chr), 0xdb521533u);
        return put(chr, sizeof(chr));
    }
    if (strcmp(argv[1], "pcm-abandon") == 0 ||
        strcmp(argv[1], "pcm-open") == 0 ||
        strcmp(argv[1], "tone-abandon") == 0) {
        uint8_t firmware[MAPPY_FIRMWARE_SIZE] = {0};
        Program program = {.code = firmware, .limit = sizeof(firmware)};
        if (strcmp(argv[1], "pcm-abandon") == 0)
            pcm_abandon_firmware(&program);
        else if (strcmp(argv[1], "tone-abandon") == 0)
            tone_abandon_firmware(&program);
        else
            pcm_open_firmware(&program);
        return put(firmware, sizeof(firmware));
    }
    if (strcmp(argv[1], "cart") == 0 ||
        strcmp(argv[1], "self-start") == 0 ||
        strcmp(argv[1], "self-move") == 0 ||
        strcmp(argv[1], "input-mode") == 0 ||
        strcmp(argv[1], "late-register") == 0) {
        uint8_t cart[MAPPY_CART_SIZE] = {0};
        Program program = cartridge_program(cart, 0);
        if (strcmp(argv[1], "cart") == 0)
            cartridge_stand_in(&program);
        else if (strcmp(argv[1], "self-start") == 0)
            self_start_cart(&program);
        else if (strcmp(argv[1], "self-move") == 0)
            self_move_cart(&program);
        else if (strcmp(argv[1], "input-mode") == 0)
            input_mode_cart(&program);
        else
            late_register_cart(&program);
        return put(cart, sizeof(cart));
    }
    if (strcmp(argv[1], "miss") == 0)
        image[MAPPY_HEADER_SIZE + 4] = 0x59;
    else if (strcmp(argv[1], "unsupported") == 0)
        image[5] = 2;
    else if (strcmp(argv[1], "fault") == 0)
        image[MAPPY_HEADER_SIZE + 5] = 0x06; /* no such opcode */
    else if (strcmp(argv[1], "diag") == 0 ||
             strcmp(argv[1], "nosound") == 0) {
        memset(image + MAPPY_HEADER_SIZE, 0, MAPPY_CART_SIZE);
        Program program =
            cartridge_program(image + MAPPY_HEADER_SIZE, 0);
        diagnostic_program(&program, strcmp(argv[1], "diag") == 0, NO_TRAP);
    } else if (strcmp(argv[1], "latefault") == 0 ||
               strcmp(argv[1], "latemode") == 0) {
        memset(image + MAPPY_HEADER_SIZE, 0, MAPPY_CART_SIZE);
        Program program =
            cartridge_program(image + MAPPY_HEADER_SIZE, 0);
        diagnostic_program(&program, 1, strcmp(argv[1], "latefault") == 0 ?
                                            FAULT_TRAP : MODE_TRAP);
    } else if (strcmp(argv[1], "badmode") == 0) {
        /* Selects a video mode that is not rendered, then loops. */
        memset(image + MAPPY_HEADER_SIZE, 0, MAPPY_CART_SIZE);
        Program program =
            cartridge_program(image + MAPPY_HEADER_SIZE, 0);
        lxi_d(&program, 0x3400);
        mvix_d(&program, 0x05);
        uint16_t loop = here(&program);
        emit(&program, 0x54); /* JMP loop */
        emit2(&program, (uint8_t)(loop & 0xff), (uint8_t)(loop >> 8));
    } else if (strcmp(argv[1], "blank") == 0) {
        /* Neither stops nor draws: a black background, then a loop. */
        memset(image + MAPPY_HEADER_SIZE, 0, MAPPY_CART_SIZE);
        Program program =
            cartridge_program(image + MAPPY_HEADER_SIZE, 0);
        lxi_d(&program, 0x3401);
        mvix_d(&program, 0x01);
        jmp(&program, here(&program));
    } else if (strcmp(argv[1], "witness") != 0)
        return 2;
    return put(image, sizeof(image));
}
