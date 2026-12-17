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
    MAPPY_OP_MVI,
    MAPPY_OP_INR,
    MAPPY_OP_DCR,
    MAPPY_OP_INRW,
    MAPPY_OP_DCRW,
    MAPPY_OP_DAA,
    MAPPY_OP_SHIFT, /* rotate or shift of A or C, chosen by the second byte */
    MAPPY_OP_CALL,
    MAPPY_OP_RET,
    MAPPY_OP_RETS,
    MAPPY_OP_CALB,
    MAPPY_OP_CALF,
    MAPPY_OP_CALT,
    MAPPY_OP_JB,
    MAPPY_OP_JR,
    MAPPY_OP_JRE,
    MAPPY_OP_MOV_A_R,
    MAPPY_OP_MOV_R_A,
    MAPPY_OP_MOV_R_WORD,
    MAPPY_OP_MOV_WORD_R,
    MAPPY_OP_MVIW,
    MAPPY_OP_LDAW,
    MAPPY_OP_STAW,
    MAPPY_OP_INX,
    MAPPY_OP_DCX,
    MAPPY_OP_EX,
    MAPPY_OP_EXX,
    MAPPY_OP_LOAD_PAIR,  /* LSPD LBCD LDED LHLD */
    MAPPY_OP_STORE_PAIR, /* SSPD SBCD SDED SHLD */
    MAPPY_OP_PUSH,
    MAPPY_OP_POP,
    MAPPY_OP_CARRY,      /* CLC or STC, chosen by the second byte */
    MAPPY_OP_SKIP_FLAG,  /* SKC SKZ SKNC SKNZ */
    MAPPY_OP_BIT,
    MAPPY_OP_DIGIT,      /* RLD or RRD */
    MAPPY_OP_BLOCK,
    MAPPY_OP_TABLE,
    MAPPY_OP_IN,
    MAPPY_OP_OUT,
    MAPPY_OP_SIO,
    MAPPY_OP_MOV_A_S,
    MAPPY_OP_MOV_S_A,
    MAPPY_OP_PEN,
    MAPPY_OP_PEX,
    MAPPY_OP_PER,
    MAPPY_OP_STM,
    MAPPY_OP_RETI,
    MAPPY_OP_EI,
    MAPPY_OP_DI,
    MAPPY_OP_HLT,
    MAPPY_OP_SOFTI,
    MAPPY_OP_SKIT,
    MAPPY_OP_SKNIT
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
    MAPPY_ARG_WORD,
    MAPPY_ARG_R_A,      /* register, A */
    MAPPY_ARG_A_R,      /* A, register */
    MAPPY_ARG_A_RPA,    /* A, memory addressed by a register pair */
    MAPPY_ARG_A_WA,     /* A, working register */
    MAPPY_ARG_SR2_BYTE, /* PA, PB, PC or MK, immediate byte */
    MAPPY_ARG_WA_BYTE,  /* working register, immediate byte */
    MAPPY_ARG_R,        /* register */
    MAPPY_ARG_WA,       /* working register */
    MAPPY_ARG_RP,       /* register pair */
    MAPPY_ARG_R_WORD,   /* register, memory at an immediate address */
    MAPPY_ARG_RP_MEM,   /* register pair, memory at an immediate address */
    MAPPY_ARG_OFFSET,   /* a distance from PC */
    MAPPY_ARG_FLAG,     /* a PSW flag */
    MAPPY_ARG_BIT_WA,   /* a bit of a working register */
    MAPPY_ARG_EXTERNAL, /* B and a byte as an external bus address */
    MAPPY_ARG_A_S,      /* A, serial register */
    MAPPY_ARG_S_A,      /* serial register, A */
    MAPPY_ARG_IRF       /* an interrupt request flag */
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
    /* Immediate working register, increments, decrements, decimal adjust. */
    {0x00, 0x05, 0x15, 0x10, MAPPY_OP_ALU, MAPPY_ARG_WA_BYTE, 3, 16, S, D},
    {0x00, 0x25, 0x75, 0x10, MAPPY_OP_ALU, MAPPY_ARG_WA_BYTE, 3, 13, S, D},
    {0x00, 0x20, 0x20, 1, MAPPY_OP_INRW, MAPPY_ARG_WA, 2, 13, S, D},
    {0x00, 0x30, 0x30, 1, MAPPY_OP_DCRW, MAPPY_ARG_WA, 2, 13, S, D},
    {0x00, 0x41, 0x43, 1, MAPPY_OP_INR, MAPPY_ARG_R, 1, 4, S, D},
    {0x00, 0x51, 0x53, 1, MAPPY_OP_DCR, MAPPY_ARG_R, 1, 4, S, D},
    {0x00, 0x61, 0x61, 1, MAPPY_OP_DAA, MAPPY_ARG_NONE, 1, 4, S, D},
    /* Register pairs */
    {0x00, 0x02, 0x32, 0x10, MAPPY_OP_INX, MAPPY_ARG_RP, 1, 7, S, D},
    {0x00, 0x03, 0x33, 0x10, MAPPY_OP_DCX, MAPPY_ARG_RP, 1, 7, S, D},
    {0x00, 0x04, 0x34, 0x10, MAPPY_OP_LXI, MAPPY_ARG_RP_WORD, 3, 10, S, D},
    {0x00, 0x10, 0x10, 1, MAPPY_OP_EX, MAPPY_ARG_NONE, 1, 4, E, D},
    {0x00, 0x11, 0x11, 1, MAPPY_OP_EXX, MAPPY_ARG_NONE, 1, 4, E, D},
    /* Data movement */
    {0x00, 0x0a, 0x0f, 1, MAPPY_OP_MOV_A_R, MAPPY_ARG_A_R, 1, 4, S, D},
    {0x00, 0x1a, 0x1f, 1, MAPPY_OP_MOV_R_A, MAPPY_ARG_R_A, 1, 4, S, D},
    {0x00, 0x68, 0x68, 1, MAPPY_OP_MVI, MAPPY_ARG_R_BYTE, 2, 7, E, D},
    {0x00, 0x69, 0x6f, 1, MAPPY_OP_MVI, MAPPY_ARG_R_BYTE, 2, 7, S, D},
    {0x00, 0x71, 0x71, 1, MAPPY_OP_MVIW, MAPPY_ARG_WA_BYTE, 3, 13, E, D},
    {0x00, 0x28, 0x28, 1, MAPPY_OP_LDAW, MAPPY_ARG_A_WA, 2, 10, S, D},
    {0x00, 0x38, 0x38, 1, MAPPY_OP_STAW, MAPPY_ARG_WA, 2, 10, S, D},
    {0x00, 0x29, 0x2f, 1, MAPPY_OP_LDAX, MAPPY_ARG_RPA, 1, 7, S, D},
    {0x00, 0x39, 0x3f, 1, MAPPY_OP_STAX, MAPPY_ARG_RPA, 1, 7, S, D},
    {0x00, 0x49, 0x4b, 1, MAPPY_OP_MVIX, MAPPY_ARG_RPA_BYTE, 2, 10, E, D},
    {0x00, 0x31, 0x31, 1, MAPPY_OP_BLOCK, MAPPY_ARG_NONE, 1, 13, E, D},
    {0x00, 0x21, 0x21, 1, MAPPY_OP_TABLE, MAPPY_ARG_NONE, 1, 19, E, D},
    /* Jumps, calls and returns */
    {0x00, 0x54, 0x54, 1, MAPPY_OP_JMP, MAPPY_ARG_WORD, 3, 10, S, D},
    {0x00, 0x73, 0x73, 1, MAPPY_OP_JB, MAPPY_ARG_NONE, 1, 4, S, D},
    {0x00, 0xc0, 0xff, 1, MAPPY_OP_JR, MAPPY_ARG_OFFSET, 1, 13, S, D},
    {0x00, 0x4e, 0x4f, 1, MAPPY_OP_JRE, MAPPY_ARG_OFFSET, 2, 13, S, D},
    {0x00, 0x44, 0x44, 1, MAPPY_OP_CALL, MAPPY_ARG_WORD, 3, 16, S, D},
    {0x00, 0x63, 0x63, 1, MAPPY_OP_CALB, MAPPY_ARG_NONE, 1, 13, E, D},
    {0x00, 0x78, 0x7f, 1, MAPPY_OP_CALF, MAPPY_ARG_WORD, 2, 16, S, D},
    {0x00, 0x80, 0xbf, 1, MAPPY_OP_CALT, MAPPY_ARG_NONE, 1, 19, S, D},
    {0x00, 0x08, 0x08, 1, MAPPY_OP_RET, MAPPY_ARG_NONE, 1, 11, S, D},
    {0x00, 0x18, 0x18, 1, MAPPY_OP_RETS, MAPPY_ARG_NONE, 1, 11, S, D},
    /* Halt, timer and interrupts */
    {0x00, 0x01, 0x01, 1, MAPPY_OP_HLT, MAPPY_ARG_NONE, 1, 6, E, D},
    {0x00, 0x72, 0x72, 1, MAPPY_OP_SOFTI, MAPPY_ARG_NONE, 1, 19, E, D},
    {0x48, 0x00, 0x04, 1, MAPPY_OP_SKIT, MAPPY_ARG_IRF, 2, 8, E, D},
    {0x48, 0x10, 0x12, 1, MAPPY_OP_SKNIT, MAPPY_ARG_IRF, 2, 8, S, D},
    {0x48, 0x13, 0x14, 1, MAPPY_OP_SKNIT, MAPPY_ARG_IRF, 2, 8, E, D},
    {0x00, 0x19, 0x19, 1, MAPPY_OP_STM, MAPPY_ARG_NONE, 1, 4, S, D},
    {0x00, 0x62, 0x62, 1, MAPPY_OP_RETI, MAPPY_ARG_NONE, 1, 15, S, D},
    {0x48, 0x20, 0x20, 1, MAPPY_OP_EI, MAPPY_ARG_NONE, 2, 8, S, D},
    {0x48, 0x24, 0x24, 1, MAPPY_OP_DI, MAPPY_ARG_NONE, 2, 8, S, D},
    /* Bit test */
    {0x00, 0x58, 0x5f, 1, MAPPY_OP_BIT, MAPPY_ARG_BIT_WA, 2, 10, E, D},
    /* External bus */
    {0x4c, 0x00, 0xbf, 1, MAPPY_OP_IN, MAPPY_ARG_EXTERNAL, 2, 10, E, D},
    {0x4d, 0x00, 0xbf, 1, MAPPY_OP_OUT, MAPPY_ARG_EXTERNAL, 2, 10, E, D},
    /* Ports */
    {0x4c, 0xc0, 0xc3, 1, MAPPY_OP_MOV_A_PORT, MAPPY_ARG_A_PORT, 2, 10, S, D},
    {0x4d, 0xc0, 0xc4, 1, MAPPY_OP_MOV_PORT_A, MAPPY_ARG_PORT_A, 2, 10, S, D},
    {0x4d, 0xc5, 0xc7, 2, MAPPY_OP_MOV_PORT_A, MAPPY_ARG_PORT_A, 2, 10, E, D},
    {0x4d, 0xc6, 0xc6, 1, MAPPY_OP_MOV_PORT_A, MAPPY_ARG_PORT_A, 2, 10, S, D},
    /* Serial interface and port E */
    {0x00, 0x09, 0x09, 1, MAPPY_OP_SIO, MAPPY_ARG_NONE, 1, 4, S, D},
    {0x4c, 0xc8, 0xc8, 1, MAPPY_OP_MOV_A_S, MAPPY_ARG_A_S, 2, 10, S, D},
    {0x4d, 0xc8, 0xc8, 1, MAPPY_OP_MOV_S_A, MAPPY_ARG_S_A, 2, 10, S, D},
    {0x48, 0x2c, 0x2c, 1, MAPPY_OP_PEN, MAPPY_ARG_NONE, 2, 11, E, D},
    {0x48, 0x2d, 0x2d, 1, MAPPY_OP_PEX, MAPPY_ARG_NONE, 2, 11, S, D},
    {0x48, 0x3c, 0x3c, 1, MAPPY_OP_PER, MAPPY_ARG_NONE, 2, 11, S, D},
    /* Rotates and shifts */
    {0x48, 0x30, 0x31, 1, MAPPY_OP_SHIFT, MAPPY_ARG_NONE, 2, 8, S, D},
    {0x48, 0x32, 0x37, 1, MAPPY_OP_SHIFT, MAPPY_ARG_NONE, 2, 8, E, D},
    /* Flags, stack and nibble rotates */
    {0x48, 0x0a, 0x0c, 2, MAPPY_OP_SKIP_FLAG, MAPPY_ARG_FLAG, 2, 8, E, D},
    {0x48, 0x1a, 0x1c, 2, MAPPY_OP_SKIP_FLAG, MAPPY_ARG_FLAG, 2, 8, S, D},
    {0x48, 0x2a, 0x2b, 1, MAPPY_OP_CARRY, MAPPY_ARG_FLAG, 2, 8, S, D},
    {0x48, 0x0e, 0x3e, 0x10, MAPPY_OP_PUSH, MAPPY_ARG_RP, 2, 17, S, D},
    {0x48, 0x0f, 0x3f, 0x10, MAPPY_OP_POP, MAPPY_ARG_RP, 2, 15, S, D},
    {0x48, 0x38, 0x39, 1, MAPPY_OP_DIGIT, MAPPY_ARG_NONE, 2, 17, S, D},
    /* Words and registers at an immediate address */
    {0x70, 0x0e, 0x3e, 0x10, MAPPY_OP_STORE_PAIR, MAPPY_ARG_RP_MEM, 4, 20, S, D},
    {0x70, 0x0f, 0x3f, 0x10, MAPPY_OP_LOAD_PAIR, MAPPY_ARG_RP_MEM, 4, 20, S, D},
    {0x70, 0x68, 0x68, 1, MAPPY_OP_MOV_R_WORD, MAPPY_ARG_R_WORD, 4, 17, E, D},
    {0x70, 0x69, 0x6f, 1, MAPPY_OP_MOV_R_WORD, MAPPY_ARG_R_WORD, 4, 17, S, D},
    {0x70, 0x78, 0x78, 1, MAPPY_OP_MOV_WORD_R, MAPPY_ARG_R_WORD, 4, 17, E, D},
    {0x70, 0x79, 0x7f, 1, MAPPY_OP_MOV_WORD_R, MAPPY_ARG_R_WORD, 4, 17, S, D},
    /* Register, memory and immediate forms of the ALU */
    {0x60, 0x08, 0x47, 1, MAPPY_OP_ALU, MAPPY_ARG_R_A, 2, 8, E, D},
    {0x60, 0x50, 0x57, 1, MAPPY_OP_ALU, MAPPY_ARG_R_A, 2, 8, E, D},
    {0x60, 0x60, 0x7f, 1, MAPPY_OP_ALU, MAPPY_ARG_R_A, 2, 8, E, D},
    {0x60, 0x89, 0x8f, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0x91, 0x97, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0x99, 0x9f, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xa1, 0xa7, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xa9, 0xaf, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xb1, 0xb7, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xb9, 0xbf, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xc1, 0xc7, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xd1, 0xd7, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xe1, 0xe7, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xe9, 0xef, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xf1, 0xf7, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0xf9, 0xff, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, S, D},
    {0x60, 0x88, 0xc0, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, E, D},
    {0x60, 0xd0, 0xd0, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, E, D},
    {0x60, 0xe0, 0xf8, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, E, D},
    {0x60, 0xc8, 0xcf, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, E, D},
    {0x60, 0xd8, 0xdf, 1, MAPPY_OP_ALU, MAPPY_ARG_A_R, 2, 8, E, D},
    {0x64, 0x08, 0x7f, 1, MAPPY_OP_ALU, MAPPY_ARG_R_BYTE, 3, 11, E, D},
    {0x64, 0x88, 0x8b, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, S, D},
    {0x64, 0x90, 0x93, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, E, D},
    {0x64, 0x98, 0x9b, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, S, D},
    {0x64, 0xa0, 0xa3, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, E, D},
    {0x64, 0xa8, 0xab, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 14, E, D},
    {0x64, 0xb0, 0xb3, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, E, D},
    {0x64, 0xb8, 0xbb, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 14, E, D},
    {0x64, 0xc0, 0xc3, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, E, D},
    {0x64, 0xc8, 0xcb, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 14, S, D},
    {0x64, 0xd0, 0xd3, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, E, D},
    {0x64, 0xd8, 0xdb, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 14, S, D},
    {0x64, 0xe0, 0xe3, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, E, D},
    {0x64, 0xe8, 0xeb, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 14, E, D},
    {0x64, 0xf0, 0xf3, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 17, E, D},
    {0x64, 0xf8, 0xfb, 1, MAPPY_OP_ALU, MAPPY_ARG_SR2_BYTE, 3, 14, E, D},
    {0x70, 0x89, 0xf9, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_RPA, 2, 11, S, D},
    {0x70, 0x8a, 0xfa, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_RPA, 2, 11, S, D},
    {0x70, 0x8b, 0xfb, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_RPA, 2, 11, S, D},
    {0x70, 0x8c, 0xfc, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_RPA, 2, 11, S, D},
    {0x70, 0x8d, 0xfd, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_RPA, 2, 11, S, D},
    {0x70, 0x8e, 0xfe, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_RPA, 2, 11, S, D},
    {0x70, 0x8f, 0xff, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_RPA, 2, 11, S, D},
    {0x74, 0x88, 0xf8, 0x08, MAPPY_OP_ALU, MAPPY_ARG_A_WA, 3, 14, E, D}
};
#undef S
#undef E
#undef D

enum {
    MAPPY_CPU_ROW_COUNT = sizeof(mappy_cpu_rows) / sizeof(mappy_cpu_rows[0])
};

#endif
