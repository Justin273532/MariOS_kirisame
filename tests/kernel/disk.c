#include "test_support.h"
#define TRANSFER_BYTES (255u * BLOCK_SIZE)
static uint8_t receive[TRANSFER_BYTES + 2];
static uint8_t transmit[TRANSFER_BYTES + 2];
static uint8_t marker[BLOCK_SIZE];
static const char disk_marker[] = "MARIOS-DISK-PERSIST";

static uint8_t disk_pattern(uint32_t offset) {
    return (uint8_t)(offset * 37u + 11u);
}

static void check_pattern(uint32_t lba, uint8_t count) {
    uint32_t bytes = count * BLOCK_SIZE;
    memset(receive, 0xC7, bytes + 2);
    read_blocks(receive + 1, lba, count);
    require(!disk_has_error(), "FAIL disk pattern read");
    require(receive[0] == 0xC7 && receive[bytes + 1] == 0xC7,
            "FAIL disk buffer canary");
    for (uint32_t i = 0; i < bytes; ++i)
        require(receive[i + 1] == disk_pattern(i), "FAIL disk exact bytes");
}

static void check_guards(void) {
    read_blocks(receive, 16, 1);
    require(!disk_has_error(), "FAIL guard16 read");
    for (uint32_t i = 0; i < BLOCK_SIZE; ++i)
        require(receive[i] == 0xA6, "FAIL neighboring sector16");
    read_blocks(receive, 20, 1);
    require(!disk_has_error(), "FAIL guard20 read");
    for (uint32_t i = 0; i < BLOCK_SIZE; ++i)
        require(receive[i] == 0xB7, "FAIL neighboring sector20");
}

void kernel_test_run(void) {
    read_blocks(marker, 4000, 1);
    require(!disk_has_error(), "FAIL marker read");
    bool reopen = memcmp(marker, disk_marker, sizeof(disk_marker)) == 0;
    if (!reopen) {
        memset(receive, 0xC7, 3 * BLOCK_SIZE + 2);
        read_blocks(receive + 1, 17, 3);
        require(!disk_has_error(), "FAIL known-data read");
        require(receive[0] == 0xC7 && receive[3 * BLOCK_SIZE + 1] == 0xC7,
                "FAIL known-data buffer canary");
        for (uint32_t i = 0; i < BLOCK_SIZE; ++i) {
            require(receive[1 + i] == i % 16, "FAIL known LBA17 bytes");
            require(receive[1 + BLOCK_SIZE + i] == (uint8_t)(i * 3),
                    "FAIL known LBA18 bytes");
            require(receive[1 + 2 * BLOCK_SIZE + i] == (uint8_t)(i * 7 + 3),
                    "FAIL known LBA19 bytes");
        }
        read_blocks(receive, 17, 1);
        require(!disk_has_error(), "FAIL aligned read");
        for (uint32_t i = 0; i < BLOCK_SIZE; ++i)
            require(receive[i] == i % 16, "FAIL aligned known bytes");
        check_guards();
        log_line("PASS ATA known-data aligned/unaligned offsets/canaries");
        for (uint32_t i = 0; i < TRANSFER_BYTES; ++i)
            transmit[i + 1] = disk_pattern(i);
        write_blocks(transmit + 1, 17, 3);
        require(!disk_has_error(), "FAIL three-sector write");
        check_pattern(17, 3);
        check_guards();
        write_blocks(transmit + 1, 100, 255);
        require(!disk_has_error(), "FAIL 255-sector write");
        check_pattern(100, 255);
        write_blocks(transmit + 1, 8191, 1);
        require(!disk_has_error(), "FAIL last-sector write");
        check_pattern(8191, 1);
        log_line("PASS ATA three-sector/255-sector/last-sector transfers");
        read_blocks(receive, 17, 0);
        require(disk_has_error(), "FAIL zero read count accepted");
        write_blocks(transmit, 17, 0);
        require(disk_has_error(), "FAIL zero write count accepted");
        read_blocks(receive, 0x10000000u, 1);
        require(disk_has_error(), "FAIL invalid LBA28 accepted");
        read_blocks(0, 17, 1);
        require(disk_has_error(), "FAIL null buffer accepted");
        read_blocks(receive, 8192, 1);
        require(disk_has_error(), "FAIL out-of-image read accepted");
        memset(receive, 0xC7, 2 * BLOCK_SIZE);
        read_blocks(receive, 8191, 2);
        require(disk_has_error(), "FAIL disk-crossing read accepted");
        for (uint32_t i = 0; i < 2 * BLOCK_SIZE; ++i)
            require(receive[i] == 0xC7, "FAIL disk-crossing read changed buffer");
        memset(transmit, 0xEA, 2 * BLOCK_SIZE);
        write_blocks(transmit, 8191, 2);
        require(disk_has_error(), "FAIL disk-crossing write accepted");
        check_pattern(8191, 1);
        write_blocks(transmit, 8192, 1);
        require(disk_has_error(), "FAIL out-of-image write accepted");
        log_line("PASS ATA capacity preflight preserves last sector and read buffer");
        /* Cause an actual ATA ABRT, then verify a new command clears it. */
        out(0x1F7, 0xFF);
        uint8_t status = ATA_STATUS_BSY;
        for (uint32_t i = 0; i < 1000000; ++i) {
            status = in(0x1F7);
            if (!(status & ATA_STATUS_BSY) && (status & ATA_STATUS_ERR)) break;
        }
        require(!(status & ATA_STATUS_BSY) && (status & ATA_STATUS_ERR),
                "FAIL unsupported ATA command did not report ABRT");
        check_pattern(17, 3);
        log_line("PASS ATA invalid requests/device error/recovery");
        memset(marker, 0, sizeof(marker));
        memcpy(marker, disk_marker, sizeof(disk_marker));
        write_blocks(marker, 4000, 1);
        require(!disk_has_error(), "FAIL marker write");
        log_line("PASS DISK FIRST BOOT");
    } else {
        check_pattern(17, 3);
        check_pattern(100, 255);
        check_pattern(8191, 1);
        check_guards();
        log_line("PASS DISK PERSISTENCE");
    }
    finish(true);
}

