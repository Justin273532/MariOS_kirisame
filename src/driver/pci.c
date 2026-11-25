#include "header/driver/pci.h"
#include "header/cpu/portio.h"

#define PCI_CONFIG_ADDR 0x0CF8u
#define PCI_CONFIG_DATA 0x0CFCu

uint32_t pci_config_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    uint32_t address = (1u << 31)
                     | ((uint32_t)bus << 16)
                     | ((uint32_t)(slot & 0x1Fu) << 11)
                     | ((uint32_t)(func & 0x07u) << 8)
                     | ((uint32_t)(offset & 0xFCu));
    out32(PCI_CONFIG_ADDR, address);
    return in32(PCI_CONFIG_DATA);
}

void pci_config_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value) {
    uint32_t address = (1u << 31)
                     | ((uint32_t)bus << 16)
                     | ((uint32_t)(slot & 0x1Fu) << 11)
                     | ((uint32_t)(func & 0x07u) << 8)
                     | ((uint32_t)(offset & 0xFCu));
    out32(PCI_CONFIG_ADDR, address);
    out32(PCI_CONFIG_DATA, value);
}

/*
 * Scans PCI configuration space (buses 0..3, 32 slots, up to 8 functions on
 * multi-function devices) via ports 0xCF8/0xCFC for a matching Vendor/Device ID.
 * When found, populates `out_dev` with its bus/slot/func coordinates, BAR0 base
 * address, and assigned hardware IRQ line.
 */
bool pci_find_device(uint16_t vendor_id, uint16_t device_id, struct PCIDevice *out_dev) {
    if (!out_dev) return false;
    out_dev->found = false;
    for (uint16_t bus = 0; bus < 4u; ++bus) {
        for (uint8_t slot = 0; slot < 32u; ++slot) {
            uint32_t id = pci_config_read32((uint8_t)bus, slot, 0, 0x00u);
            if ((id & 0xFFFFu) == 0xFFFFu) continue;
            uint32_t hdr = pci_config_read32((uint8_t)bus, slot, 0, 0x0Cu);
            uint8_t funcs = ((hdr >> 16) & 0x80u) ? 8u : 1u;
            for (uint8_t func = 0; func < funcs; ++func) {
                uint32_t fid = pci_config_read32((uint8_t)bus, slot, func, 0x00u);
                uint16_t vid = (uint16_t)(fid & 0xFFFFu);
                uint16_t did = (uint16_t)(fid >> 16);
                if (vid == vendor_id && did == device_id) {
                    out_dev->bus = (uint8_t)bus;
                    out_dev->slot = slot;
                    out_dev->func = func;
                    out_dev->vendor_id = vid;
                    out_dev->device_id = did;
                    out_dev->bar0 = pci_config_read32((uint8_t)bus, slot, func, 0x10u);
                    out_dev->irq_line = (uint8_t)(pci_config_read32((uint8_t)bus, slot, func, 0x3Cu) & 0xFFu);
                    out_dev->found = true;
                    return true;
                }
            }
        }
    }
    return false;
}

void pci_enable_bus_master(const struct PCIDevice *dev) {
    if (!dev || !dev->found) return;
    uint32_t cmd = pci_config_read32(dev->bus, dev->slot, dev->func, 0x04u);
    cmd |= 0x00000007u; /* I/O Space + Memory Space + Bus Master */
    pci_config_write32(dev->bus, dev->slot, dev->func, 0x04u, cmd);
}
