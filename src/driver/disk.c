#include "header/driver/disk.h"
#include "header/cpu/portio.h"

#define ATA_PRIMARY_BASE   0x1F0
#define ATA_PRIMARY_CTRL   0x3F6
#define ATA_SECONDARY_BASE 0x170
#define ATA_SECONDARY_CTRL 0x376
#define ATA_POLL_LIMIT     1000000u

static bool last_error;
static uint32_t device_sectors[3];
static uint8_t active_device;
static uint16_t active_base = ATA_PRIMARY_BASE;
static uint16_t active_ctrl = ATA_PRIMARY_CTRL;
static uint8_t active_slave;

#define ATA_DATA    active_base
#define ATA_STATUS  ((uint16_t)(active_base + 7))
#define ATA_CONTROL active_ctrl

static uint32_t disk_irq_save(void) {
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void disk_irq_restore(uint32_t flags) {
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

bool disk_has_error(void) { return last_error; }

static void settle(void) {
    for (unsigned i = 0; i < 4; ++i)
        (void)in(ATA_CONTROL);
}

/* Do not confuse drive-ready (RDY) with data-request (DRQ). */
/*
 * wait_status: Polls ATA status register (0x1F7/0x177) until BSY clears and
 * DRQ matches `data` (true=ready to transfer 512B sector, false=idle/command done),
 * aborting on ERR/DF if `check_error` is set.
 */
static bool wait_status(bool data, bool check_error) {
    uint8_t status = 0;
    for (uint32_t i = 0; i < ATA_POLL_LIMIT; ++i) {
        status = in(ATA_STATUS);
        /* Firmware may leave an absent slave selected. A zero idle status
         * must allow selecting our master; command/data waits still reject it. */
        if (status == 0 && !check_error)
            return true;
        if (status == 0 || status == 0xFF)
            break;
        if (status & ATA_STATUS_BSY)
            continue;
        if (check_error && (status & (ATA_STATUS_ERR | ATA_STATUS_DF)))
            break;
        if (data ? (status & ATA_STATUS_DRQ) : !(status & ATA_STATUS_DRQ))
            return true;
    }
#if KERNEL_TEST_MODE > 0
    const char *hex = "0123456789ABCDEF";
    const char *message = "ATA wait failed: status=";
    while (*message) out(0xE9, *message++);
    out(0xE9, hex[status >> 4]);
    out(0xE9, hex[status & 15]);
    out(0xE9, data ? 'D' : 'I');
    out(0xE9, check_error ? 'C' : 'S');
    out(0xE9, '\n');
#endif
    last_error = true;
    return false;
}

static bool select_device(uint32_t lba) {
    /* Polling driver: suppress device IRQs, select target drive. */
    out(ATA_CONTROL, 2);
    if (!wait_status(false, false))
        return false;
    out((uint16_t)(active_base + 6), 0xE0 | (active_slave << 4) | ((lba >> 24) & 0x0F));
    settle();
    if (!wait_status(false, false))
        return false;
    return true;
}

/* IDENTIFY words 60/61 give the LBA28 sector count. Checking the whole range
 * before READ/WRITE prevents a crossing request from changing its valid prefix.
 * This fixed driver does not support hot swapping devices. */
/*
 * identify_capacity: Sends ATA IDENTIFY (0xEC) to the active drive, reads 256
 * words of metadata, and caches its total 512-byte LBA28 sector count (words 60..61).
 */
static bool identify_capacity(void) {
    if (device_sectors[active_device] != 0) return true;
    if (!select_device(0)) return false;
    out((uint16_t)(active_base + 2), 0);
    out((uint16_t)(active_base + 3), 0);
    out((uint16_t)(active_base + 4), 0);
    out((uint16_t)(active_base + 5), 0);
    out(ATA_STATUS, 0xEC);
    settle();
    if (!wait_status(true, true)) return false;
    uint16_t identify[256];
    for (uint32_t word = 0; word < 256; ++word)
        identify[word] = in16(ATA_DATA);
    settle();
    if (!wait_status(false, true)) return false;
    uint32_t sectors = identify[60] | ((uint32_t)identify[61] << 16);
    /* The interface transfers 512-byte logical sectors only. */
    bool long_sector = (identify[106] & 0xD000) == 0x5000 &&
                       (identify[117] != 256 || identify[118] != 0);
    if (!(identify[49] & (1u << 9)) || sectors == 0 ||
        sectors > 0x10000000u || long_sector) {
        last_error = true;
        return false;
    }
    device_sectors[active_device] = sectors;
    return true;
}

/*
 * begin: Validates LBA28 bounds, selects the target master/slave drive, writes
 * sector count + 28-bit LBA to ATA task-file registers, and issues `command` (0x20/0x30).
 */
static bool begin(const void *ptr, uint32_t lba, uint8_t count, uint8_t command) {
    last_error = false;
    if (!ptr || !count || lba > 0x0FFFFFFFu ||
        (uint32_t)(count - 1) > 0x0FFFFFFFu - lba) {
        last_error = true;
        return false;
    }
    if (!identify_capacity()) return false;
    if (lba >= device_sectors[active_device] || count > device_sectors[active_device] - lba) {
        last_error = true;
        return false;
    }
    if (!select_device(lba)) return false;
    out((uint16_t)(active_base + 1), 0);
    out((uint16_t)(active_base + 2), count);
    out((uint16_t)(active_base + 3), (uint8_t)lba);
    out((uint16_t)(active_base + 4), (uint8_t)(lba >> 8));
    out((uint16_t)(active_base + 5), (uint8_t)(lba >> 16));
    out(ATA_STATUS, command);
    settle();
    return true;
}

/*
 * device_read: Reads `count` 512-byte sectors starting at `lba` using ATA PIO
 * (`0x20`), polling DRQ per sector and transferring 256 words via `rep insw`.
 */
static void device_read(void *ptr, uint32_t lba, uint8_t count) {
    if (!begin(ptr, lba, count, 0x20))
        return;
    uint8_t *bytes = ptr;
    uint16_t port = ATA_DATA;
    for (uint32_t sector = 0; sector < count; ++sector) {
        if (!wait_status(true, true))
            return;
        uint32_t words = HALF_BLOCK_SIZE;
        __asm__ volatile("cld; rep insw" : "+D"(bytes), "+c"(words) : "d"(port) : "memory");
        settle();
    }
    (void)wait_status(false, true);
}

/*
 * device_write: Writes `count` 512-byte sectors starting at `lba` using ATA PIO
 * (`0x30`) and issues FLUSH CACHE (`0xE7`) so data is persisted before returning.
 */
static void device_write(const void *ptr, uint32_t lba, uint8_t count) {
    if (!begin(ptr, lba, count, 0x30))
        return;
    const uint8_t *bytes = ptr;
    for (uint32_t sector = 0; sector < count; ++sector) {
        if (!wait_status(true, true))
            return;
        for (uint32_t word = 0; word < HALF_BLOCK_SIZE; ++word) {
            uint16_t value = bytes[0] | ((uint16_t)bytes[1] << 8);
            out16(ATA_DATA, value);
            bytes += 2;
        }
        settle();
    }
    if (!wait_status(false, true))
        return;
    out(ATA_STATUS, 0xE7); /* FLUSH CACHE: completion precedes API return. */
    settle();
    (void)wait_status(false, true);
}

static void bind_device(uint8_t slot) {
    active_device = slot;
    if (slot == 2) {
        active_base = ATA_SECONDARY_BASE;
        active_ctrl = ATA_SECONDARY_CTRL;
        active_slave = 1;
    } else {
        active_base = ATA_PRIMARY_BASE;
        active_ctrl = ATA_PRIMARY_CTRL;
        active_slave = slot;
    }
}

/* Primary-master: filesystem; primary-slave: swap; secondary-slave: raw WAD. */
void read_blocks(void *ptr, uint32_t lba, uint8_t count) {
    uint32_t flags = disk_irq_save();
    bind_device(0);
    device_read(ptr, lba, count);
    disk_irq_restore(flags);
}
void write_blocks(const void *ptr, uint32_t lba, uint8_t count) {
    uint32_t flags = disk_irq_save();
    bind_device(0);
    device_write(ptr, lba, count);
    disk_irq_restore(flags);
}
void read_swap_blocks(void *ptr, uint32_t lba, uint8_t count) {
    uint32_t flags = disk_irq_save();
    bind_device(1);
    device_read(ptr, lba, count);
    disk_irq_restore(flags);
}
void write_swap_blocks(const void *ptr, uint32_t lba, uint8_t count) {
    uint32_t flags = disk_irq_save();
    bind_device(1);
    device_write(ptr, lba, count);
    disk_irq_restore(flags);
}
uint32_t disk_swap_capacity(void) {
    uint32_t flags = disk_irq_save();
    bind_device(1);
    last_error = false;
    uint32_t result = identify_capacity() ? device_sectors[1] : 0;
    disk_irq_restore(flags);
    return result;
}
uint32_t disk_wad_capacity(void) {
    uint32_t flags = disk_irq_save();
    bind_device(2);
    last_error = false;
    uint32_t result = identify_capacity() ? device_sectors[2] : 0;
    disk_irq_restore(flags);
    return result;
}
void read_wad_blocks(void *ptr, uint32_t lba, uint8_t count) {
    uint32_t flags = disk_irq_save();
    bind_device(2);
    device_read(ptr, lba, count);
    disk_irq_restore(flags);
}
