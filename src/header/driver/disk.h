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

/* Book 2.1: blocking primary-master LBA28 PIO, 512 bytes per block.
 * Caller supplies a valid disk range, a count of 1..255 and a buffer of
 * at least block_count * BLOCK_SIZE bytes. The Book's void interface does
 * not report device errors or support invalid requests. */
void read_blocks(void *ptr, uint32_t logical_block_address, uint8_t block_count);
void write_blocks(const void *ptr, uint32_t logical_block_address, uint8_t block_count);
#endif
