/* SPDX-License-Identifier: Apache-2.0 */
/* The instruction rows, read by the decoder and by the test sweep. An encoding
 * that no row covers is illegal.
 *
 * Grades name the source of a row's encoding and of its timing:
 * DATASHEET  NEC 1984 Microcomputer Catalog, uPD7801/7802
 * SIBLING    NEC uPD78C06 product description, which prints binary opcodes
 * EMULATOR   MAME's BSD-3-Clause uPD7801 tables
 * ASSUMED    none of these
 * Zero means a grade was left unset. */
#ifndef MAPPY_CPU_TABLE_H
#define MAPPY_CPU_TABLE_H

#include <stdint.h>

typedef enum {
    MAPPY_OP_NOP,
    MAPPY_OP_LXI,
    MAPPY_OP_LDAX,
    MAPPY_OP_STAX,
    MAPPY_OP_ALU, /* the operation index k is part of the opcode */
    MAPPY_OP_MVIX,
    MAPPY_OP_MOV_A_PORT,
    MAPPY_OP_MOV_PORT_A,
    MAPPY_OP_JMP,
    MAPPY_OP_MVI
} MappyCpuMnemonic;

typedef enum {
    MAPPY_ARG_NONE,
    MAPPY_ARG_RP_WORD,  /* register pair, immediate word */
    MAPPY_ARG_RPA,      /* memory addressed by a register pair */
    MAPPY_ARG_A_BYTE,   /* A, immediate byte */
    MAPPY_ARG_RPA_BYTE, /* memory addressed by a register pair, byte */
    MAPPY_ARG_R_BYTE,   /* register, immediate byte */
    MAPPY_ARG_A_PORT,
    MAPPY_ARG_PORT_A,
    MAPPY_ARG_WORD
} MappyCpuOperand;

typedef enum {
    MAPPY_GRADE_UNSET,
    MAPPY_GRADE_DATASHEET,
    MAPPY_GRADE_SIBLING,
    MAPPY_GRADE_EMULATOR,
    MAPPY_GRADE_ASSUMED
} MappyCpuGrade;

typedef struct {
    uint8_t page;  /* prefix byte, or zero for the first byte */
    uint8_t first; /* opcode bytes first, first + step, ... up to last */
    uint8_t last;
    uint8_t step;
    MappyCpuMnemonic mnemonic;
    MappyCpuOperand operand;
    uint8_t length; /* bytes, prefix included */
    uint8_t states;
    MappyCpuGrade encoding;
    MappyCpuGrade timing;
} MappyCpuRow;

#define S MAPPY_GRADE_SIBLING
#define E MAPPY_GRADE_EMULATOR
#define D MAPPY_GRADE_DATASHEET
static const MappyCpuRow mappy_cpu_rows[] = {
    {0x00, 0x00, 0x00, 1, MAPPY_OP_NOP, MAPPY_ARG_NONE, 1, 4, S, D},
    /* The immediate A forms: odd and even operation indices. */
    {0x00, 0x07, 0x77, 0x10, MAPPY_OP_ALU, MAPPY_ARG_A_BYTE, 2, 7, S, D},
    {0x00, 0x16, 0x76, 0x10, MAPPY_OP_ALU, MAPPY_ARG_A_BYTE, 2, 7, S, D},
    {0x00, 0x24, 0x24, 1, MAPPY_OP_LXI, MAPPY_ARG_RP_WORD, 3, 10, S, D},
    {0x00, 0x2a, 0x2a, 1, MAPPY_OP_LDAX, MAPPY_ARG_RPA, 1, 7, S, D},
    {0x00, 0x3a, 0x3a, 1, MAPPY_OP_STAX, MAPPY_ARG_RPA, 1, 7, S, D},
    {0x00, 0x4a, 0x4a, 1, MAPPY_OP_MVIX, MAPPY_ARG_RPA_BYTE, 2, 10, E, D},
    {0x00, 0x54, 0x54, 1, MAPPY_OP_JMP, MAPPY_ARG_WORD, 3, 10, S, D},
    {0x00, 0x69, 0x69, 1, MAPPY_OP_MVI, MAPPY_ARG_R_BYTE, 2, 7, S, D},
    {0x4c, 0xc1, 0xc2, 1, MAPPY_OP_MOV_A_PORT, MAPPY_ARG_A_PORT, 2, 10, S, D},
    {0x4d, 0xc0, 0xc0, 1, MAPPY_OP_MOV_PORT_A, MAPPY_ARG_PORT_A, 2, 10, S, D}
};
#undef S
#undef E
#undef D

enum {
    MAPPY_CPU_ROW_COUNT = sizeof(mappy_cpu_rows) / sizeof(mappy_cpu_rows[0])
};

#endif
