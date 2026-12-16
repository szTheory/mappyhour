/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MAPPY_MACHINE_H
#define MAPPY_MACHINE_H

#include <stddef.h>
#include <stdint.h>

enum {
    MAPPY_CLOCK_HZ = 4000000,
    MAPPY_CART_BASE = 0x8000,
    MAPPY_CART_SIZE = 8192,
    MAPPY_HEADER_SIZE = 8,
    MAPPY_IMAGE_SIZE = MAPPY_HEADER_SIZE + MAPPY_CART_SIZE,
    MAPPY_VIDEO_BASE = 0x2000,
    MAPPY_VIDEO_SIZE = 0x1404
};

typedef enum {
    MAPPY_LOAD_OK,
    MAPPY_LOAD_MALFORMED,
    MAPPY_LOAD_UNSUPPORTED
} MappyLoad;

typedef enum {
    MAPPY_STOP_BUDGET,
    MAPPY_STOP_UNLOADED,
    MAPPY_STOP_OPCODE,
    MAPPY_STOP_FETCH,
    MAPPY_STOP_WRITE,
    MAPPY_STOP_CLOCK_LIMIT
} MappyStop;

typedef struct {
    MappyStop reason;
    uint64_t cycles;
    uint16_t pc;
    uint16_t address;
    uint8_t opcode;
} MappyRun;

typedef struct {
    uint8_t cart[MAPPY_CART_SIZE];
    uint8_t video[MAPPY_VIDEO_SIZE];
    uint64_t cycles;
    uint16_t pc;
    uint16_t de;
    uint8_t a;
    int loaded;
    int faulted;
    MappyRun fault;
} MappyMachine;

/* Zero-initialize once. Admission copies the image and resets guest state.
 * A refused load preserves the instance. Image storage must not overlap it. */
MappyLoad mappy_load(MappyMachine *machine, const uint8_t *image, size_t size);

/* Run complete instructions within the supplied CPU cycle budget. Guest
 * faults retain their first PC, cycle counter and access until reload. */
MappyRun mappy_run(MappyMachine *machine, uint32_t budget);

#endif
