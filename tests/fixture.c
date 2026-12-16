/* SPDX-License-Identifier: Apache-2.0 */
#include "machine.h"

#include <stdio.h>
#include <string.h>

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
    else if (strcmp(argv[1], "witness") != 0)
        return 2;
    if (fwrite(image, 1, sizeof(image), stdout) != sizeof(image))
        return 1;
    return fclose(stdout) == 0 ? 0 : 1;
}
