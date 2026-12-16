/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

#include <stdio.h>
#include <string.h>

/* A minimal assembler for the instructions the diagnostic uses. */
typedef struct {
    uint8_t *code;
    size_t at;
} Program;

static void emit(Program *program, uint8_t byte)
{
    program->code[program->at++] = byte;
}

static void emit2(Program *program, uint8_t first, uint8_t second)
{
    emit(program, first);
    emit(program, second);
}

static uint16_t here(const Program *program)
{
    return (uint16_t)(MAPPY_CART_BASE + program->at);
}

static void lxi_d(Program *program, uint16_t word)
{
    emit(program, 0x24);
    emit2(program, (uint8_t)(word & 0xff), (uint8_t)(word >> 8));
}

static void mvix_d(Program *program, uint8_t value)
{
    emit2(program, 0x4a, value);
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

/* A holds port B for the selected column; a clear bit is a held control. The
 * two skips never store the unlit value over a held control. */
static void indicator(Program *program, uint16_t cell, uint8_t bit, uint8_t lit)
{
    lxi_d(program, cell);
    emit2(program, 0x57, bit); /* OFFI A,bit */
    mvix_d(program, 0xee);
    emit2(program, 0x47, bit); /* ONI A,bit */
    mvix_d(program, lit);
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
static void cue(Program *program)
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
        mvix_d(program, tone[i]);
    size_t to_after_start = jmp_forward(program);

    land(program, to_released);
    lxi_d(program, 0x30b7);
    emit(program, 0x2a);        /* LDAX D */
    emit2(program, 0x77, 0x44); /* EQI A,44h: skip the jump if sounding */
    size_t to_after_quiet = jmp_forward(program);
    mvix_d(program, 0xee);
    lxi_d(program, 0x3600);
    mvix_d(program, 0x00);

    land(program, to_after_held);
    land(program, to_after_start);
    land(program, to_after_quiet);
}

/* Block graphics over a black background. No character ROM is needed. */
static void diagnostic_program(Program *program)
{
    lxi_d(program, 0x3400);
    mvix_d(program, 0x03);
    lxi_d(program, 0x3401);
    mvix_d(program, 0x01);
    lxi_d(program, 0x30b7);
    mvix_d(program, 0xee);

    uint16_t loop = here(program);
    select_column(program, 0xfe);
    indicator(program, 0x3089, 0x04, 0xcc); /* P1 trigger 1 */
    cue(program);
    emit(program, 0x54); /* JMP loop */
    emit2(program, (uint8_t)(loop & 0xff), (uint8_t)(loop >> 8));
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
    if (strcmp(argv[1], "miss") == 0)
        image[MAPPY_HEADER_SIZE + 4] = 0x59;
    else if (strcmp(argv[1], "unsupported") == 0)
        image[5] = 2;
    else if (strcmp(argv[1], "fault") == 0)
        image[MAPPY_HEADER_SIZE + 5] = 0x01;
    else if (strcmp(argv[1], "diag") == 0) {
        memset(image + MAPPY_HEADER_SIZE, 0, MAPPY_CART_SIZE);
        Program program = {.code = image + MAPPY_HEADER_SIZE};
        diagnostic_program(&program);
    } else if (strcmp(argv[1], "witness") != 0)
        return 2;
    if (fwrite(image, 1, sizeof(image), stdout) != sizeof(image))
        return 1;
    return fclose(stdout) == 0 ? 0 : 1;
}
