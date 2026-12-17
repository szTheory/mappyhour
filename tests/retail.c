/* SPDX-License-Identifier: Apache-2.0 */
/* The retail profile, on authored stand-ins only. The arguments are the
 * stand-in firmware and cartridge that tests/fixture.c writes. */
#include "checkpoint.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Far more states than the stand-ins need to reach their loop. */
enum { BOOT_BUDGET = 10000 };

static uint8_t stand_in_firmware[MAPPY_FIRMWARE_SIZE];
static uint8_t stand_in_cart[MAPPY_CART_SIZE];

static void read_image(const char *path, uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    size_t got = fread(bytes, 1, size, file);
    assert(got == size); /* a short read leaves nothing more to ask for */
    int more = fgetc(file);
    int closed = fclose(file);
    assert(more == EOF && closed == 0);
}

static void load(MappyMachine *machine, const uint8_t *firmware,
                 const uint8_t *cart)
{
    MappyLoad result = mappy_load_retail(
        machine, firmware, MAPPY_FIRMWARE_SIZE, NULL, 0, cart,
        MAPPY_CART_SIZE);
    assert(result == MAPPY_LOAD_OK);
}

static int booted(const MappyMachine *machine)
{
    return machine->ram[0] == 0xa5;
}

static int entered(const MappyMachine *machine)
{
    return machine->cpu.pc >= MAPPY_CART_BASE &&
           machine->cpu.pc < MAPPY_RAM_BASE;
}

static int drawn(const MappyMachine *machine)
{
    return machine->video[0] == 0x5a;
}

static const Checkpoint boot[] = {
    {"booted", booted}, {"entered", entered}, {"drawn", drawn}
};

enum { BOOT_COUNT = sizeof(boot) / sizeof(boot[0]) };

static void check_boot(void)
{
    static MappyMachine machine;
    load(&machine, stand_in_firmware, stand_in_cart);
    assert(machine.cpu.pc == 0);
    CheckpointResult result =
        checkpoint_run(&machine, boot, BOOT_COUNT, BOOT_BUDGET);
    if (result.reached != BOOT_COUNT) {
        char message[CHECKPOINT_MESSAGE_SIZE];
        checkpoint_miss(&result, message, sizeof(message));
        (void)fprintf(stderr, "%s\n", message);
    }
    assert(result.reached == BOOT_COUNT);
    assert(result.run.reason == MAPPY_STOP_BUDGET);
}

/* Negative control: a cartridge that does not start with 'H' is never run. */
static void check_not_entered(void)
{
    static MappyMachine machine;
    static uint8_t cart[MAPPY_CART_SIZE];
    memcpy(cart, stand_in_cart, sizeof(cart));
    cart[0] = 'h';
    load(&machine, stand_in_firmware, cart);
    CheckpointResult result =
        checkpoint_run(&machine, boot, BOOT_COUNT, BOOT_BUDGET);
    char message[CHECKPOINT_MESSAGE_SIZE];
    checkpoint_miss(&result, message, sizeof(message));
    assert(result.reached == 1);
    assert(result.run.reason == MAPPY_STOP_BUDGET);
    assert(strstr(message, "last=booted stop=0"));
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    read_image(argv[1], stand_in_firmware, sizeof(stand_in_firmware));
    read_image(argv[2], stand_in_cart, sizeof(stand_in_cart));
    check_boot();
    check_not_entered();
    return 0;
}
