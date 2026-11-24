#ifndef _PCI_H
#define _PCI_H

#include <stdint.h>
#include <stdbool.h>

struct PCIDevice {
    uint8_t  bus;
    uint8_t  slot;
    uint8_t  func;
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t bar0;
    uint8_t  irq_line;
    bool     found;
};

uint32_t pci_config_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void     pci_config_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value);
bool     pci_find_device(uint16_t vendor_id, uint16_t device_id, struct PCIDevice *out_dev);
void     pci_enable_bus_master(const struct PCIDevice *dev);

#endif
