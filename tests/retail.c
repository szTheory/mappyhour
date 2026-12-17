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

/* A retail machine whose firmware is the given bytes, the rest NOP. */
static void load_program(MappyMachine *machine, const uint8_t *program,
                         size_t size, const uint8_t *cart)
{
    static uint8_t firmware[MAPPY_FIRMWARE_SIZE];
    assert(size <= sizeof(firmware));
    memset(firmware, 0, sizeof(firmware));
    memcpy(firmware, program, size);
    load(machine, firmware, cart);
}

/* Every refusal has its own value and leaves a running machine untouched. */
static void check_refusals(void)
{
    static MappyMachine machine, before;
    static uint8_t firmware[MAPPY_FIRMWARE_SIZE + 1];
    static uint8_t chr[MAPPY_CHR_SIZE + 1];
    static uint8_t cart[MAPPY_CART_SIZE + 1];
    const struct {
        const uint8_t *firmware;
        size_t firmware_size;
        const uint8_t *chr;
        size_t chr_size;
        const uint8_t *cart;
        size_t cart_size;
        MappyLoad expected;
    } cases[] = {
        {NULL, MAPPY_FIRMWARE_SIZE, NULL, 0, cart, MAPPY_CART_SIZE,
         MAPPY_LOAD_FIRMWARE_MISSING},
        {firmware, MAPPY_FIRMWARE_SIZE - 1, NULL, 0, cart, MAPPY_CART_SIZE,
         MAPPY_LOAD_FIRMWARE_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE + 1, NULL, 0, cart, MAPPY_CART_SIZE,
         MAPPY_LOAD_FIRMWARE_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, chr, MAPPY_CHR_SIZE - 1, cart,
         MAPPY_CART_SIZE, MAPPY_LOAD_CHR_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, chr, MAPPY_CHR_SIZE + 1, cart,
         MAPPY_CART_SIZE, MAPPY_LOAD_CHR_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, NULL, MAPPY_CHR_SIZE, cart,
         MAPPY_CART_SIZE, MAPPY_LOAD_CHR_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, NULL, 0, cart, MAPPY_CART_SIZE - 1,
         MAPPY_LOAD_CART_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, NULL, 0, cart, MAPPY_CART_SIZE + 1,
         MAPPY_LOAD_CART_SIZE},
        {firmware, MAPPY_FIRMWARE_SIZE, NULL, 0, NULL, MAPPY_CART_SIZE,
         MAPPY_LOAD_CART_SIZE}
    };

    load(&machine, stand_in_firmware, stand_in_cart);
    assert(mappy_run(&machine, 100).reason == MAPPY_STOP_BUDGET);
    assert(machine.cycles > 0);
    memcpy(&before, &machine, sizeof(machine));
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        MappyLoad result = mappy_load_retail(
            &machine, cases[i].firmware, cases[i].firmware_size, cases[i].chr,
            cases[i].chr_size, cases[i].cart, cases[i].cart_size);
        assert(result == cases[i].expected);
        assert(memcmp(&before, &machine, sizeof(machine)) == 0);
    }
    /* A whole character ROM is taken and kept. */
    chr[0] = 0x3c;
    assert(mappy_load_retail(&machine, firmware, MAPPY_FIRMWARE_SIZE, chr,
                             MAPPY_CHR_SIZE, cart,
                             MAPPY_CART_SIZE) == MAPPY_LOAD_OK);
    assert(machine.chr_present && machine.chr[0] == 0x3c);
}

/* The cartridge repeats every 8 KiB and the internal RAM covers its end. */
static void check_mirrors(void)
{
    static const uint16_t from[] = {0x8000, 0xa000, 0xc000, 0xe000, 0xff7f,
                                    0xff80};
    static const uint8_t expected[] = {0x21, 0x21, 0x21, 0x21, 0x43, 0x65};
    static uint8_t cart[MAPPY_CART_SIZE];
    static MappyMachine machine;
    uint8_t program[64] = {0x24, 0x80, 0xff, 0x4a, 0x65}; /* FF80h = 65h */
    size_t at = 5;
    for (size_t i = 0; i < sizeof(from) / sizeof(from[0]); ++i) {
        program[at++] = 0x24; /* LXI D,from */
        program[at++] = (uint8_t)(from[i] & 0xff);
        program[at++] = (uint8_t)(from[i] >> 8);
        program[at++] = 0x2a; /* LDAX D */
        program[at++] = 0x34; /* LXI H,FFA0h+i */
        program[at++] = (uint8_t)(0xa0 + i);
        program[at++] = 0xff;
        program[at++] = 0x3b; /* STAX H */
    }
    program[at] = 0x54; /* JMP to itself */
    program[at + 1] = (uint8_t)at;

    cart[0] = 0x21;
    cart[0x1f7f] = 0x43;
    cart[0x1f80] = 0x99;
    load_program(&machine, program, sizeof(program), cart);
    assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
    assert(memcmp(machine.ram + 0x20, expected, sizeof(expected)) == 0);
}

/* A write to either ROM is taken, changes nothing and is counted. */
static void check_rom_writes(void)
{
    static const uint8_t program[] = {
        0x24, 0x10, 0x00, 0x4a, 0x77, /* (0010h) = 77h */
        0x24, 0x00, 0xa0, 0x4a, 0x77, /* (A000h) = 77h */
        0x54, 0x0a, 0x00              /* JMP to itself */
    };
    static MappyMachine machine;
    load_program(&machine, program, sizeof(program), stand_in_cart);
    assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
    assert(machine.cpu.pc == 0x000a);
    assert(machine.firmware[0x10] == 0x00);
    assert(memcmp(machine.cart, stand_in_cart, sizeof(machine.cart)) == 0);
    assert(machine.counters.firmware_writes == 1);
    assert(machine.counters.cart_writes == 1);
    load(&machine, stand_in_firmware, stand_in_cart);
    assert(machine.counters.firmware_writes == 0);
    assert(machine.counters.cart_writes == 0);
}

/* There is no open bus: what is not mapped stops and names the access. */
static void check_unmapped(void)
{
    static const struct {
        uint16_t address;
        uint8_t write;
    } cases[] = {
        {0x1000, 0}, {0x1fff, 0}, {0x3404, 0}, {0x3600, 0},
        {0x1000, 1}, {0x1fff, 1}, {0x3404, 1}
    };
    static MappyMachine machine;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint8_t program[5] = {0x24, (uint8_t)(cases[i].address & 0xff),
                              (uint8_t)(cases[i].address >> 8), 0x2a, 0x00};
        if (cases[i].write)
            program[3] = 0x4a; /* MVIX D,00h */
        load_program(&machine, program, sizeof(program), stand_in_cart);
        MappyRun run = mappy_run(&machine, 1000);
        assert(run.reason ==
               (cases[i].write ? MAPPY_STOP_WRITE : MAPPY_STOP_READ));
        assert(run.address == cases[i].address && run.pc == 3);
    }
}

/* The same store: a stop for the diagnostic, ignored by the retail board. */
static void check_profiles_differ(void)
{
    static const uint8_t store[] = {
        0x24, 0x00, 0x80, 0x4a, 0x01, /* (8000h) = 01h */
        0x54, 0x05, 0x80              /* JMP to itself */
    };
    static const uint8_t enter[] = {0x54, 0x00, 0x80}; /* JMP 8000h */
    static uint8_t image[MAPPY_IMAGE_SIZE] = {'M', 'H', 'D', 'G', 1, 1, 0, 0};
    static MappyMachine machine;

    memcpy(image + MAPPY_HEADER_SIZE, store, sizeof(store));
    assert(mappy_load(&machine, image, sizeof(image)) == MAPPY_LOAD_OK);
    MappyRun run = mappy_run(&machine, 1000);
    assert(run.reason == MAPPY_STOP_WRITE && run.address == 0x8000);

    load_program(&machine, enter, sizeof(enter), image + MAPPY_HEADER_SIZE);
    assert(mappy_run(&machine, 1000).reason == MAPPY_STOP_BUDGET);
    assert(machine.counters.cart_writes == 1);
}

static void check_cart_instructions(void)
{
    static const uint8_t enter[] = {0x00, 0x54, 0x00, 0x80}; /* NOP, JMP */
    static uint8_t cart[MAPPY_CART_SIZE] = {0x00, 0x00, 0x54, 0x02, 0x80};
    static MappyMachine machine;
    load_program(&machine, enter, sizeof(enter), cart);
    for (int i = 0; i < 2; ++i)
        (void)checkpoint_step(&machine, CHECKPOINT_STEP_STATES);
    assert(machine.cpu.pc == 0x8000);
    assert(machine.counters.cart_instructions == 0);
    for (int i = 0; i < 4; ++i)
        (void)checkpoint_step(&machine, CHECKPOINT_STEP_STATES);
    assert(machine.counters.cart_instructions == 4);
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    read_image(argv[1], stand_in_firmware, sizeof(stand_in_firmware));
    read_image(argv[2], stand_in_cart, sizeof(stand_in_cart));
    check_boot();
    check_not_entered();
    check_refusals();
    check_mirrors();
    check_rom_writes();
    check_unmapped();
    check_profiles_differ();
    check_cart_instructions();
    return 0;
}
