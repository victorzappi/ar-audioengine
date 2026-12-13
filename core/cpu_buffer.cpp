/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// CPU-buffer route: mapping of the endpoints' DMA buffers and registers (Codec DMA or I2S),
// and the sample conversion to and from the layout the firmware reports. See cpu_buffer.h.

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "cpu_buffer.h"

// the ar_lpass_map kernel module: the mmap() offset is the physical address
#define CPU_BUFFER_MEM_DEV  "/dev/ar_lpass_mem"
#define CPU_BUFFER_REGS_DEV "/dev/ar_lpass_regs"

// CURR_ADDR register of an LPAIF DMA channel (upstream Linux:
// sound/soc/qcom/lpass-lpaif-reg.h, LPAIF_*DMACURR_REG)
#define CPU_BUFFER_CURR_ADDR_OFFSET 0x0C

// maps len bytes at physical address pa from dev; *map/*map_len get the whole pages
static void *map_phys(const char *dev, uint32_t pa, size_t len, bool writable,
                      void **map, size_t *map_len)
{
    long page = sysconf(_SC_PAGESIZE);
    uint32_t base = pa & ~(uint32_t)(page - 1);
    size_t off = pa - base;
    size_t total = (off + len + page - 1) & ~(size_t)(page - 1);

    int fd = open(dev, writable ? O_RDWR : O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "CPU buffer: cannot open %s (%s); load the ar_lpass_map kernel module "
                        "(kernel/ar_lpass_map)\n", dev, strerror(errno));
        return nullptr;
    }
    void *p = mmap(nullptr, total, writable ? PROT_READ | PROT_WRITE : PROT_READ, MAP_SHARED, fd, base);
    int err = errno;
    close(fd);
    if (p == MAP_FAILED) {
        fprintf(stderr, "CPU buffer: cannot map 0x%08x + %zu from %s (%s)\n", pa, len, dev, strerror(err));
        // ar_lpass_map refuses whole pages that fall outside the windows it was loaded with
        if (err == EPERM)
            fprintf(stderr, "CPU buffer: pages 0x%08x to 0x%08zx are outside the windows of %s; check the "
                            "ar_lpass_map module parameters %s for this board\n",
                    base, (size_t)base + total, dev, writable ? "mem_base and mem_size" : "regs_base and regs_size");
        return nullptr;
    }
    *map = p;
    *map_len = total;
    return (char *)p + off;
}

int cpu_buffer_map(struct cpu_buffer_dma *dma, const struct hw_ep_cpu_buffer *info, bool playback,
                   unsigned int period_frames, unsigned int channels)
{
    const char *name = playback ? "playback" : "capture";

    memset(dma, 0, sizeof(*dma));
    if (!info->active) {
        fprintf(stderr, "CPU buffer: the %s endpoint is not in CPU-buffer mode\n", name);
        return -1;
    }
    // sample format: 2 bytes (two 16-bit samples per word) or 4 (one sample per word)
    bool fmt_ok = (info->bytes_per_sample == 2 && info->bit_width == 16) ||
                  (info->bytes_per_sample == 4 &&
                   (info->bit_width == 16 || info->bit_width == 24 || info->bit_width == 32));
    if (!fmt_ok || info->data_align > HW_EP_CPU_BUFFER_ALIGN_LSB || info->num_periods < 2 ||
        info->buffer_size != info->num_periods * info->period_size) {
        fprintf(stderr, "CPU buffer: %s DMA buffer layout not supported (%u-bit samples in %u bytes, "
                        "alignment %u, %u periods of %u bytes, %u bytes)\n", name, info->bit_width,
                info->bytes_per_sample, info->data_align, info->num_periods, info->period_size,
                info->buffer_size);
        return -1;
    }
    // the DMA may carry more channels than the stream (I2S: mono as 2), not fewer
    if (info->num_channels < channels) {
        fprintf(stderr, "CPU buffer: the %s DMA has %u channel(s), the backend config %u\n", name,
                info->num_channels, channels);
        return -1;
    }
    // the DMA moves whole 32-bit words: frames sharing a word (e.g. 16-bit mono packed) would
    // move in steps of several sampling periods
    unsigned int frame_bytes = info->num_channels * info->bytes_per_sample;
    if (frame_bytes % 4 != 0) {
        fprintf(stderr, "CPU buffer: %s DMA frames share 32-bit words (%u channel(s) of %u bytes), "
                        "not supported\n", name, info->num_channels, info->bytes_per_sample);
        return -1;
    }
    if (info->period_size != period_frames * frame_bytes) {
        fprintf(stderr, "CPU buffer: the %s DMA period is %u frames, the stream's %u\n", name,
                info->period_size / frame_bytes, period_frames);
        return -1;
    }

    dma->buf_addr = info->buffer_addr;
    dma->num_periods = info->num_periods;
    dma->period_frames = period_frames;
    dma->channels = channels;
    dma->dma_channels = info->num_channels;
    dma->bytes_per_sample = info->bytes_per_sample;
    dma->frame_bytes = frame_bytes;
    dma->buffer_frames = info->num_periods * period_frames;
    dma->watermark = info->watermark;

    // one sample per word: reads shift LSB-aligned samples up to the top; writes put 24 bits at
    // the top (exact in float, and as many as any codec here takes), or bit_width bits at the
    // bottom when LSB-aligned
    bool lsb = info->bytes_per_sample == 4 && info->data_align == HW_EP_CPU_BUFFER_ALIGN_LSB &&
               info->bit_width < 32;
    dma->lsb_shift = lsb ? 32 - info->bit_width : 0;
    dma->write_scale = lsb ? (float)((1u << (info->bit_width - 1)) - 1) : 8388607.0f;
    dma->write_shift = lsb ? 0 : 8;

    dma->buf = (volatile uint32_t *)map_phys(CPU_BUFFER_MEM_DEV, info->buffer_addr, info->buffer_size,
                                             playback, &dma->buf_map, &dma->buf_map_len);
    if (dma->buf == nullptr)
        return -1;
    const char *regs = (const char *)map_phys(CPU_BUFFER_REGS_DEV, info->regs_addr,
                                              CPU_BUFFER_CURR_ADDR_OFFSET + 4, false,
                                              &dma->regs_map, &dma->regs_map_len);
    if (regs == nullptr) {
        cpu_buffer_unmap(dma);
        return -1;
    }
    dma->curr = (volatile const uint32_t *)(regs + CPU_BUFFER_CURR_ADDR_OFFSET);

    // the DMA must be inside its buffer: else the registers are not this DMA's
    uint32_t curr = *dma->curr;
    if (curr < info->buffer_addr || curr >= info->buffer_addr + info->buffer_size) {
        fprintf(stderr, "CPU buffer: the %s DMA is at 0x%08x, outside its buffer 0x%08x + %u\n",
                name, curr, info->buffer_addr, info->buffer_size);
        cpu_buffer_unmap(dma);
        return -1;
    }
    return 0;
}

void cpu_buffer_unmap(struct cpu_buffer_dma *dma)
{
    if (dma->buf_map)
        munmap(dma->buf_map, dma->buf_map_len);
    if (dma->regs_map)
        munmap(dma->regs_map, dma->regs_map_len);
    dma->buf_map = dma->regs_map = nullptr;
    dma->buf = nullptr;
    dma->curr = nullptr;
}

// the buffer is read and written in whole 32-bit words: the DMA moves words, and LPASS memory
// need not take narrower accesses

void cpu_buffer_read(const struct cpu_buffer_dma *dma, unsigned int period, float *out)
{
    const unsigned int frames = dma->period_frames, ch = dma->channels;
    const unsigned int frame_words = dma->frame_bytes / 4;
    const volatile uint32_t *in = dma->buf + period * frames * frame_words;

    if (dma->bytes_per_sample == 4) {
        const unsigned int shift = dma->lsb_shift;
        for (unsigned int f = 0; f < frames; f++, in += frame_words, out += ch)
            for (unsigned int c = 0; c < ch; c++)
                out[c] = (float)(int32_t)(in[c] << shift) * (1.0f / 2147483648.0f);
    } else {
        // two 16-bit samples per word, the first in the lower half; the DMA carries an even channel count
        for (unsigned int f = 0; f < frames; f++, in += frame_words, out += ch)
            for (unsigned int c = 0; c < ch; c++) {
                uint32_t w = in[c / 2];
                int16_t s = (int16_t)((c & 1) ? (w >> 16) : (w & 0xFFFF));
                out[c] = (float)s * (1.0f / 32768.0f);
            }
    }
}

void cpu_buffer_write(struct cpu_buffer_dma *dma, unsigned int period, const float *in)
{
    const unsigned int frames = dma->period_frames, ch = dma->channels, dch = dma->dma_channels;
    const unsigned int frame_words = dma->frame_bytes / 4;
    volatile uint32_t *out = dma->buf + period * frames * frame_words;

    if (dma->bytes_per_sample == 4) {
        const float scale = dma->write_scale;
        const unsigned int shift = dma->write_shift;
        for (unsigned int f = 0; f < frames; f++, out += frame_words, in += ch) {
            unsigned int c = 0;
            for (; c < ch; c++) {
                float x = in[c] > 1.0f ? 1.0f : (in[c] < -1.0f ? -1.0f : in[c]);
                out[c] = (uint32_t)((int32_t)(x * scale)) << shift;
            }
            for (; c < dch; c++)   // channels the DMA carries beyond the stream's
                out[c] = 0;
        }
    } else {
        // two 16-bit samples per word, the first in the lower half; the DMA carries an even channel count
        for (unsigned int f = 0; f < frames; f++, out += frame_words, in += ch)
            for (unsigned int w = 0; w < frame_words; w++) {
                uint32_t half[2] = { 0, 0 };
                for (unsigned int k = 0; k < 2; k++) {
                    unsigned int c = 2 * w + k;
                    if (c < ch) {
                        float x = in[c] > 1.0f ? 1.0f : (in[c] < -1.0f ? -1.0f : in[c]);
                        half[k] = (uint16_t)(int16_t)(x * 32767.0f);
                    }
                }
                out[w] = half[0] | (half[1] << 16);
            }
    }
}
