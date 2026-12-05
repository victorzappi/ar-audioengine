/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// cpu_buffer.h
#ifndef CPU_BUFFER_H
#define CPU_BUFFER_H

#include <stddef.h>
#include <stdint.h>
#include "agm_mixer.h"

// CPU-buffer route: the engine reads the capture endpoint's DMA buffer and writes the
// playback endpoint's DMA buffer itself, in LPASS on-chip memory, and follows each DMA
// through its current-address register (CURR_ADDR). The DSP does nothing per block
// (custom ADSP firmware, PARAM_ID_CODEC_DMA_CPU_BUFFER, on Codec DMA and I2S endpoints).
// The buffers and registers are mapped through the ar_lpass_map kernel module
// (kernel/ar_lpass_map).
//
// Buffer layout, as the firmware reports it: num_periods periods (2: a double buffer) of
// interleaved frames. The DMA moves 32-bit words, and a frame is a whole number of words:
// - bytes_per_sample 4: one sample per word (16-bit samples on Codec DMA, 24- and 32-bit
//   samples on both), in the upper bits (MSB-aligned) or the lower bits (LSB-aligned)
// - bytes_per_sample 2: two 16-bit samples per word, the first in the lower half (16-bit
//   on I2S: a stereo frame per word)
// The DMA can carry more channels than the stream (I2S: an even number, mono as 2): the
// extra ones are skipped on capture and written as 0 on playback.

struct cpu_buffer_dma {
    volatile uint32_t *buf;          // the DMA buffer, all periods, accessed in 32-bit words
    volatile const uint32_t *curr;   // the DMA's CURR_ADDR register: next address it reads/writes
    uint32_t buf_addr;               // physical address of buf
    unsigned int num_periods;
    unsigned int period_frames;
    unsigned int channels;           // the stream's channels (the engine's buffers)
    unsigned int dma_channels;       // channels in the DMA buffer, >= channels
    unsigned int bytes_per_sample;   // 2 or 4
    unsigned int frame_bytes;        // dma_channels * bytes_per_sample, a multiple of 4
    unsigned int buffer_frames;
    unsigned int watermark;          // DMA FIFO watermark, 32-bit words
    unsigned int lsb_shift;          // bytes_per_sample 4: left shift that MSB-aligns a sample
                                     // (32 - bit_width if LSB-aligned, else 0)
    float write_scale;               // bytes_per_sample 4: full scale of a written sample,
    unsigned int write_shift;        // and its left shift in the word
    void *buf_map;                   // the mappings, for cpu_buffer_unmap
    size_t buf_map_len;
    void *regs_map;
    size_t regs_map_len;
};

// map the buffer (writable for playback) and the registers of a running endpoint's DMA,
// as get_agm_hw_ep_cpu_buffer() reported them. checks the layout against the stream:
// period_frames frames of channels samples (the DMA may carry more channels), and that a
// frame is a whole number of 32-bit words. returns 0, or -1 (error printed)
int cpu_buffer_map(struct cpu_buffer_dma *dma, const struct hw_ep_cpu_buffer *info, bool playback,
                   unsigned int period_frames, unsigned int channels);
void cpu_buffer_unmap(struct cpu_buffer_dma *dma);

// the period the DMA writes now (capture): the one CURR_ADDR is in
static inline unsigned int cpu_buffer_period(const struct cpu_buffer_dma *dma)
{
    uint32_t frame = (*dma->curr - dma->buf_addr) / dma->frame_bytes;
    return (frame % dma->buffer_frames) / dma->period_frames;
}

// the period the DMA read its last word from (playback): the one before CURR_ADDR. when
// CURR_ADDR is at the start of a period, that period is not read yet and can still be
// written
static inline unsigned int cpu_buffer_fetched_period(const struct cpu_buffer_dma *dma)
{
    uint32_t words = dma->buffer_frames * dma->frame_bytes / 4;
    uint32_t word = (*dma->curr - dma->buf_addr) / 4;
    uint32_t last = (word % words + words - 1) % words;
    return (last * 4 / dma->frame_bytes) / dma->period_frames;
}

// order the buffer reads after the position read that found the period complete, and
// the buffer writes before the position read that checks they were in time
static inline void cpu_buffer_read_barrier(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dmb oshld" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

static inline void cpu_buffer_write_barrier(void)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#else
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

// capture period -> normalized float samples (num_samples = period_frames * channels)
void cpu_buffer_read(const struct cpu_buffer_dma *dma, unsigned int period, float *out);

// float samples -> playback period, clipped to [-1, 1]
void cpu_buffer_write(struct cpu_buffer_dma *dma, unsigned int period, const float *in);

#endif // CPU_BUFFER_H
