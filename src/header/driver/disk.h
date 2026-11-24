#ifndef _DISK_H
#define _DISK_H
#include <stdint.h>
#include <stdbool.h>

#define ATA_STATUS_BSY 0x80
#define ATA_STATUS_RDY 0x40
#define ATA_STATUS_DRQ 0x08
#define ATA_STATUS_DF  0x20
#define ATA_STATUS_ERR 0x01
#define ATA_SECTOR_SIZE 512
/* This course edition uses one ATA sector per filesystem block. */
#define BLOCK_SIZE ATA_SECTOR_SIZE
#define HALF_BLOCK_SIZE (BLOCK_SIZE / 2)

struct BlockBuffer { uint8_t buf[BLOCK_SIZE]; } __attribute__((packed));

/* Blocking primary-master LBA28 PIO. Counts 1..255; zero is rejected.
 * Caller owns a buffer of at least block_count * BLOCK_SIZE bytes.
 * Check disk_has_error immediately after an operation. An error may follow a
 * partial transfer on device failure; the caller must not treat it as complete.
 * Invalid ranges are rejected before any transfer using IDENTIFY capacity. */
void read_blocks(void *ptr, uint32_t logical_block_address, uint8_t block_count);
void write_blocks(const void *ptr, uint32_t logical_block_address, uint8_t block_count);
bool disk_has_error(void);
/* Optional primary-slave raw swap device, never used by the filesystem. */
uint32_t disk_swap_capacity(void);
void read_swap_blocks(void *ptr, uint32_t lba, uint8_t count);
void write_swap_blocks(const void *ptr, uint32_t lba, uint8_t count);
/* Optional secondary-slave raw WAD device (IDE index=3) for real DOOM 1993. */
uint32_t disk_wad_capacity(void);
void read_wad_blocks(void *ptr, uint32_t lba, uint8_t count);
#endif
