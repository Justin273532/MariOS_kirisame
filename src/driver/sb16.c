#include "header/driver/sb16.h"
#include "header/cpu/portio.h"
#include "header/cpu/interrupt.h"
#include "header/memory/paging.h"
#include "header/memory/kheap.h"
#include "header/stdlib/string.h"

/* Sound Blaster 16 standard ISA base 0x220, IRQ 5, 8-bit DMA Channel 1 */
#define SB_BASE        0x220u
#define SB_MIXER_ADDR  (SB_BASE + 0x04u)
#define SB_MIXER_DATA  (SB_BASE + 0x05u)
#define SB_DSP_RESET   (SB_BASE + 0x06u)
#define SB_DSP_READ    (SB_BASE + 0x0Au)
#define SB_DSP_WRITE   (SB_BASE + 0x0Cu)
#define SB_DSP_STATUS  (SB_BASE + 0x0Eu)
#define SB_IRQ         5u

#define SB_DMA_HALF    2048u
#define SB_DMA_TOTAL   (SB_DMA_HALF * 2u) /* 4096 B = 1 page inside 64 KiB ISA DMA window */
#define SB_FIFO_SIZE   65536u             /* 64 KiB software PCM ring buffer (~6 sec @ 11025 Hz) */

static bool     sb_present = false;
static bool     sb_playing = false;
static uint8_t *dma_buf = NULL;
static uint32_t dma_phys = 0;
static uint8_t *pcm_fifo = NULL;
static volatile uint32_t fifo_head = 0;
static volatile uint32_t fifo_tail = 0;
static volatile uint32_t fifo_count = 0;
static volatile uint8_t  dma_half_idx = 0;

static bool dsp_write(uint8_t val) {
    for (uint32_t i = 0; i < 100000u; ++i) {
        if ((in(SB_DSP_WRITE) & 0x80u) == 0) {
            out(SB_DSP_WRITE, val);
            return true;
        }
    }
    return false;
}

static bool dsp_read(uint8_t *out_val) {
    for (uint32_t i = 0; i < 100000u; ++i) {
        if (in(SB_DSP_STATUS) & 0x80u) {
            *out_val = in(SB_DSP_READ);
            return true;
        }
    }
    return false;
}

static bool dsp_reset(void) {
    out(SB_DSP_RESET, 1u);
    for (int i = 0; i < 16; ++i) io_wait();
    out(SB_DSP_RESET, 0u);
    uint8_t resp = 0;
    return dsp_read(&resp) && resp == 0xAAu;
}

/*
 * Refills one 2 KiB half (`half` = 0 or 1) of the 4 KiB ISA DMA double buffer
 * from the 64 KiB software PCM ring buffer. Pops queued unsigned 8-bit samples
 * and pads any remaining underrun bytes with `0x80` (digital silence) so the
 * audio hardware never replays stale noise.
 */
static void fill_dma_half(uint8_t half) {
    if (!dma_buf || !pcm_fifo) return;
    uint8_t *dst = dma_buf + (uint32_t)half * SB_DMA_HALF;
    uint32_t avail = fifo_count;
    uint32_t take = avail < SB_DMA_HALF ? avail : SB_DMA_HALF;
    for (uint32_t i = 0; i < take; ++i) {
        dst[i] = pcm_fifo[fifo_tail];
        fifo_tail = (fifo_tail + 1u) % SB_FIFO_SIZE;
    }
    fifo_count -= take;
    /* Pad underrun with silence (0x80 for unsigned 8-bit PCM) */
    if (take < SB_DMA_HALF)
        memset(dst + take, 0x80, SB_DMA_HALF - take);
}

/*
 * setup_isa_dma_ch1: Programs the legacy 8237 ISA DMA controller (Channel 1)
 * in auto-init mode over a 4 KiB physically contiguous buffer below 16 MiB so
 * the Sound Blaster 16 streams PCM audio continuously without per-byte CPU I/O.
 */
static void setup_isa_dma_ch1(uint32_t phys_addr, uint16_t length_bytes) {
    uint16_t count = (uint16_t)(length_bytes - 1u);
    out(0x0Au, 0x05u);                                    /* Mask DMA channel 1 */
    out(0x0Cu, 0x00u);                                    /* Clear flip-flop */
    out(0x0Bu, 0x59u);                                    /* Single transfer, auto-init, read (mem->dev), ch 1 */
    out(0x83u, (uint8_t)((phys_addr >> 16) & 0xFFu));     /* Page register for ch 1 */
    out(0x02u, (uint8_t)(phys_addr & 0xFFu));             /* Base address low */
    out(0x02u, (uint8_t)((phys_addr >> 8) & 0xFFu));      /* Base address high */
    out(0x03u, (uint8_t)(count & 0xFFu));                 /* Count low */
    out(0x03u, (uint8_t)((count >> 8) & 0xFFu));          /* Count high */
    out(0x0Au, 0x01u);                                    /* Unmask DMA channel 1 */
}

/*
 * Detects and initializes the Sound Blaster 16 ISA audio card at base 0x220.
 * Resets the DSP (expecting 0xAA), allocates a 4 KiB ISA-DMA-safe buffer below
 * 16 MiB plus a 64 KiB software PCM FIFO, configures the mixer for IRQ 5 / DMA
 * Channel 1 at full volume, and unmasks IRQ 5 on PIC1.
 */
bool sb16_init(void) {
    if (!dsp_reset()) {
        sb_present = false;
        return false;
    }
    dma_buf = (uint8_t *)paging_alloc_isa_dma_frames(1u);
    pcm_fifo = (uint8_t *)kmalloc(SB_FIFO_SIZE);
    if (!dma_buf || !pcm_fifo) {
        if (dma_buf) { paging_free_kernel_frames(dma_buf, 1u); dma_buf = NULL; }
        if (pcm_fifo) { kfree(pcm_fifo); pcm_fifo = NULL; }
        sb_present = false;
        return false;
    }
    dma_phys = paging_virt_to_phys(dma_buf);
    memset(dma_buf, 0x80, SB_DMA_TOTAL);
    memset(pcm_fifo, 0x80, SB_FIFO_SIZE);

    /* Configure SB16 Mixer: IRQ 5 (0x80=0x02), DMA ch 1 (0x81=0x02), Max Master & Voice Vol */
    out(SB_MIXER_ADDR, 0x80u); out(SB_MIXER_DATA, 0x02u);
    out(SB_MIXER_ADDR, 0x81u); out(SB_MIXER_DATA, 0x02u);
    out(SB_MIXER_ADDR, 0x22u); out(SB_MIXER_DATA, 0xFFu); /* Master vol */
    out(SB_MIXER_ADDR, 0x04u); out(SB_MIXER_DATA, 0xFFu); /* Voice vol */

    /* Unmask IRQ 5 on PIC1 */
    out(PIC1_DATA, in(PIC1_DATA) & ~(1u << SB_IRQ));

    sb_present = true;
    sb_playing = false;
    return true;
}

bool sb16_is_present(void) { return sb_present; }

/*
 * sb16_start: Arms ISA DMA Channel 1 and commands the SB16 DSP (`0x41` sample
 * rate, `0xC6` 8-bit auto-init unsigned mono) to fire IRQ5 every half-buffer (2 KiB).
 */
bool sb16_start(uint32_t sample_rate) {
    if (!sb_present) return false;
    if (sample_rate < 4000u || sample_rate > 44100u) sample_rate = 11025u;

    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");

    if (sb_playing) {
        (void)dsp_write(0xD0u); /* Pause 8-bit DMA */
        (void)dsp_write(0xDAu); /* Exit auto-init */
    }
    fifo_head = fifo_tail = fifo_count = 0;
    dma_half_idx = 0;
    memset(dma_buf, 0x80, SB_DMA_TOTAL);

    /* Program ISA DMA ch 1 for 4096-byte auto-init loop */
    setup_isa_dma_ch1(dma_phys, SB_DMA_TOTAL);

    /* Turn speaker ON, set output sample rate (DSP 0x41), start 8-bit auto-init unsigned mono (DSP 0xC6) */
    (void)dsp_write(0xD1u);
    (void)dsp_write(0x41u);
    (void)dsp_write((uint8_t)((sample_rate >> 8) & 0xFFu));
    (void)dsp_write((uint8_t)(sample_rate & 0xFFu));

    uint16_t half_cnt = (uint16_t)(SB_DMA_HALF - 1u);
    (void)dsp_write(0xC6u); /* 8-bit output, auto-init, FIFO on */
    (void)dsp_write(0x00u); /* unsigned mono */
    (void)dsp_write((uint8_t)(half_cnt & 0xFFu));
    (void)dsp_write((uint8_t)((half_cnt >> 8) & 0xFFu));

    sb_playing = true;
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
    return true;
}

void sb16_stop(void) {
    if (!sb_present || !sb_playing) return;
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    (void)dsp_write(0xD0u); /* Pause 8-bit DMA */
    (void)dsp_write(0xDAu); /* Exit auto-init 8-bit DMA */
    (void)dsp_write(0xD3u); /* Speaker OFF */
    out(0x0Au, 0x05u);      /* Mask DMA ch 1 */
    (void)in(SB_DSP_STATUS);/* Clear any pending 8-bit IRQ */
    fifo_head = fifo_tail = fifo_count = 0;
    sb_playing = false;
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

/*
 * Appends up to `length` unsigned 8-bit PCM audio samples into the 64 KiB
 * kernel software ring buffer with IRQs disabled so the ISR cannot race on
 * `fifo_count`. Returns the number of bytes accepted (short write if full).
 */
uint32_t sb16_write_pcm(const uint8_t *samples, uint32_t length) {
    if (!sb_present || !sb_playing || !samples || !length) return 0;
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    uint32_t free_sp = SB_FIFO_SIZE - fifo_count;
    uint32_t put = length < free_sp ? length : free_sp;
    for (uint32_t i = 0; i < put; ++i) {
        pcm_fifo[fifo_head] = samples[i];
        fifo_head = (fifo_head + 1u) % SB_FIFO_SIZE;
    }
    fifo_count += put;
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
    return put;
}

uint32_t sb16_queued_bytes(void) {
    return fifo_count;
}

/*
 * IRQ5 interrupt handler fired by the Sound Blaster 16 DSP after finishing each
 * 2 KiB half-buffer. Reads `SB_DSP_STATUS` to acknowledge the 8-bit DSP IRQ,
 * refills the just-completed DMA half while hardware plays the other half, flips
 * `dma_half_idx`, and sends EOI to the PIC.
 */
void sb16_isr(void) {
    if (sb_present) {
        (void)in(SB_DSP_STATUS); /* Acknowledge 8-bit SB16 interrupt */
        if (sb_playing) {
            fill_dma_half(dma_half_idx);
            dma_half_idx ^= 1u;
        }
    }
    pic_ack(SB_IRQ);
}
