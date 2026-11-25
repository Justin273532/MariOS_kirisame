#include "header/driver/rtl8139.h"
#include "header/driver/pci.h"
#include "header/cpu/portio.h"
#include "header/cpu/interrupt.h"
#include "header/memory/paging.h"
#include "header/stdlib/string.h"

#define RTL_VENDOR_ID 0x10ECu
#define RTL_DEVICE_ID 0x8139u

#define RTL_REG_IDR0    0x00u
#define RTL_REG_TSD0    0x10u
#define RTL_REG_TSAD0   0x20u
#define RTL_REG_RBSTART 0x30u
#define RTL_REG_CMD     0x37u
#define RTL_REG_CAPR    0x38u
#define RTL_REG_IMR     0x3Cu
#define RTL_REG_ISR     0x3Eu
#define RTL_REG_RCR     0x44u
#define RTL_REG_CONFIG1 0x52u

#define RTL_RX_BUF_SIZE 8192u
#define RTL_RX_ALLOC_PAGES 4u  /* 16 KiB physically contiguous (> 8192 + 16 + 1500) */
#define RTL_TX_SLOTS    4u
#define RTL_TX_SLOT_SZ  2048u

extern void net_handle_rx_frame(const uint8_t *frame, uint16_t length) __attribute__((weak));

static bool     nic_present = false;
static uint16_t nic_iobase = 0;
static uint8_t  nic_irq = 0;
static uint8_t  nic_mac[6];
static uint8_t *rx_ring = NULL;
static uint32_t rx_offset = 0;
static uint8_t *tx_bufs = NULL; /* 4 * 2048 = 8 KiB = 2 frames */
static uint8_t  tx_cur = 0;
static bool     tx_used[RTL_TX_SLOTS];

static uint32_t rtl_irq_save(void) {
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void rtl_irq_restore(uint32_t flags) {
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

/*
 * rtl8139_init: Discovers the Realtek RTL8139 NIC on PCI, enables bus mastering,
 * allocates physically contiguous RX (16 KiB) and TX (8 KiB) buffers, resets the
 * chip, reads its 6-byte MAC, programs RBSTART/IMR/RCR, and unmasks the NIC IRQ.
 */
bool rtl8139_init(void) {
    struct PCIDevice dev;
    if (!pci_find_device(RTL_VENDOR_ID, RTL_DEVICE_ID, &dev))
        return false;

    pci_enable_bus_master(&dev);
    nic_iobase = (uint16_t)(dev.bar0 & ~0x3u);
    nic_irq = dev.irq_line;
    if (!nic_iobase) return false;

    rx_ring = (uint8_t *)paging_alloc_kernel_frames(RTL_RX_ALLOC_PAGES);
    if (!rx_ring) return false;
    tx_bufs = (uint8_t *)paging_alloc_kernel_frames(2u);
    if (!tx_bufs) {
        paging_free_kernel_frames(rx_ring, RTL_RX_ALLOC_PAGES);
        rx_ring = NULL;
        return false;
    }

    uint32_t flags = rtl_irq_save();

    /* Power on & software reset */
    out((uint16_t)(nic_iobase + RTL_REG_CONFIG1), 0x00u);
    out((uint16_t)(nic_iobase + RTL_REG_CMD), 0x10u);
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((in((uint16_t)(nic_iobase + RTL_REG_CMD)) & 0x10u) == 0) break;
    }

    /* Read 6-byte hardware MAC address */
    for (uint8_t i = 0; i < 6u; ++i)
        nic_mac[i] = in((uint16_t)(nic_iobase + RTL_REG_IDR0 + i));

    /* Program RX ring physical address */
    uint32_t rx_phys = paging_virt_to_phys(rx_ring);
    out32((uint16_t)(nic_iobase + RTL_REG_RBSTART), rx_phys);

    /* Configure IMR (ROK | TOK) and RCR (Accept Broadcast+Multicast+Physical+Promisc+WRAP, 8K ring) */
    out16((uint16_t)(nic_iobase + RTL_REG_IMR), 0x0005u);
    out32((uint16_t)(nic_iobase + RTL_REG_RCR), 0x0000008Fu);

    /* Enable Receiver & Transmitter */
    out((uint16_t)(nic_iobase + RTL_REG_CMD), 0x0Cu);

    rx_offset = 0;
    tx_cur = 0;
    memset(tx_used, 0, sizeof(tx_used));
    nic_present = true;

    /* Unmask NIC IRQ on PIC if valid */
    if (nic_irq < 8u) {
        out(PIC1_DATA, in(PIC1_DATA) & ~(1u << nic_irq));
    } else if (nic_irq < 16u) {
        out(PIC1_DATA, in(PIC1_DATA) & ~(1u << IRQ_CASCADE));
        out(PIC2_DATA, in(PIC2_DATA) & ~(1u << (nic_irq - 8u)));
    }
    rtl_irq_restore(flags);
    return true;
}

bool rtl8139_is_present(void) { return nic_present; }
uint8_t rtl8139_get_irq(void) { return nic_irq; }
void rtl8139_get_mac(uint8_t mac_out[6]) {
    if (mac_out) memcpy(mac_out, nic_mac, 6u);
}

/*
 * Transmits one raw Ethernet frame (up to 1518 bytes) through the RTL8139's
 * 4-slot round-robin TX descriptor ring. Waits for the selected slot to finish
 * any prior send, pads short frames to the 60-byte Ethernet minimum, writes the
 * buffer's physical address to TSADn, and kicks DMA by writing length to TSDn.
 */
bool rtl8139_send_frame(const void *frame, uint16_t length) {
    if (!nic_present || !frame || length == 0 || length > 1518u)
        return false;
    uint32_t flags = rtl_irq_save();
    uint8_t slot = tx_cur;
    if (tx_used[slot]) {
        bool ready = false;
        for (uint32_t i = 0; i < 100000u; ++i) {
            if (in32((uint16_t)(nic_iobase + RTL_REG_TSD0 + slot * 4u)) & 0x2000u) {
                ready = true;
                break;
            }
        }
        if (!ready) {
            rtl_irq_restore(flags);
            return false;
        }
    }
    tx_cur = (uint8_t)((tx_cur + 1u) & 3u);

    uint8_t *slot_buf = tx_bufs + (uint32_t)slot * RTL_TX_SLOT_SZ;
    uint16_t send_len = length < 60u ? 60u : length;
    memset(slot_buf, 0, send_len);
    memcpy(slot_buf, frame, length);

    uint32_t phys = paging_virt_to_phys(slot_buf);
    out32((uint16_t)(nic_iobase + RTL_REG_TSAD0 + slot * 4u), phys);
    out32((uint16_t)(nic_iobase + RTL_REG_TSD0 + slot * 4u), (uint32_t)send_len);
    tx_used[slot] = true;
    rtl_irq_restore(flags);
    return true;
}

/*
 * rtl8139_poll: Drains all received Ethernet frames from the 8 KiB RX ring
 * buffer with IRQs masked, validates packet length, strips the 4-byte hardware
 * CRC, dispatches to `net_handle_rx_frame()`, and updates CAPR with 4-byte alignment.
 */
void rtl8139_poll(void) {
    if (!nic_present) return;
    uint32_t flags = rtl_irq_save();
    while ((in((uint16_t)(nic_iobase + RTL_REG_CMD)) & 0x01u) == 0) {
        const uint8_t *pkt = rx_ring + rx_offset;
        uint16_t status = (uint16_t)(pkt[0] | ((uint16_t)pkt[1] << 8));
        uint16_t pkt_len = (uint16_t)(pkt[2] | ((uint16_t)pkt[3] << 8));

        if (pkt_len < 4u || pkt_len > 1522u) {
            rx_offset = 0;
            out16((uint16_t)(nic_iobase + RTL_REG_CAPR), (uint16_t)(rx_offset - 16u));
            break;
        }

        if ((status & 0x01u) && pkt_len >= 18u) {
            if (net_handle_rx_frame)
                net_handle_rx_frame(pkt + 4u, (uint16_t)(pkt_len - 4u)); /* strip 4-byte CRC */
        }

        rx_offset = ((rx_offset + pkt_len + 4u + 3u) & ~3u) % RTL_RX_BUF_SIZE;
        out16((uint16_t)(nic_iobase + RTL_REG_CAPR), (uint16_t)(rx_offset - 16u));
    }
    rtl_irq_restore(flags);
}

/*
 * PCI IRQ handler for the Realtek RTL8139 network card. Reads and writes back
 * the NIC's Interrupt Status Register (ISR) to clear pending TX/RX flags, drains
 * any newly arrived packets via `rtl8139_poll()`, and sends EOI to the 8259 PIC.
 */
void rtl8139_isr(void) {
    if (nic_present) {
        uint16_t status = in16((uint16_t)(nic_iobase + RTL_REG_ISR));
        if (status)
            out16((uint16_t)(nic_iobase + RTL_REG_ISR), status);
        rtl8139_poll();
    }
    if (nic_irq < 16u)
        pic_ack(nic_irq);
}
