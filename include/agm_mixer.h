/*
** Copyright (c) 2019, The Linux Foundation. All rights reserved.
**
** Redistribution and use in source and binary forms, with or without
** modification, are permitted provided that the following conditions are
** met:
**   * Redistributions of source code must retain the above copyright
**     notice, this list of conditions and the following disclaimer.
**   * Redistributions in binary form must reproduce the above
**     copyright notice, this list of conditions and the following
**     disclaimer in the documentation and/or other materials provided
**     with the distribution.
**   * Neither the name of The Linux Foundation nor the names of its
**     contributors may be used to endorse or promote products derived
**     from this software without specific prior written permission.
**
** THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
** WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
** MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
** ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
** BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
** CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
** SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
** BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
** WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
** OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
** IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
**
** Changes from Qualcomm Innovation Center are provided under the following license:
** Copyright (c) 2022-2023 Qualcomm Innovation Center, Inc. All rights reserved.
** SPDX-License-Identifier: BSD-3-Clause-Clear
*/

#ifndef __AGM_MIXER_H__
#define __AGM_MIXER_H__

#include <kvh2xml.h> // for the graph keys and  values 
#include <agm/agm_api.h> // for struct agm_key_value


// gate this module's informational printf() output; error/warning fprintf(stderr, ...)
// output is always printed regardless. call once, before any other agm_mixer function.
void set_agm_mixer_verbose(bool verbose);

// open the mixer on the virtual card (shared by both directions)
int init_agm_mixer(unsigned int virtual_card);

// build+connect one direction's graph; call once per direction after init_agm_mixer
int setup_agm_mixer_graph(char *frontend_name, char *backend_name, const char *backend_xml,
                          struct agm_key_value stream_kv, struct agm_key_value instance_kv,
                          struct agm_key_value streampp_kv, struct agm_key_value devicepp_kv,
                          struct agm_key_value device_kv);

int configure_agm_modules(unsigned int physical_card, unsigned int physical_device, unsigned int period_count, 
                  unsigned int frame_size_fcr);

int inspect_agm_modules();

int configure_agm_hw_ep_block(char *frontend_name, char *backend_name, unsigned int period_frames,
                              unsigned int rate, bool capture);

int set_agm_ecref_path(char* cp_frontend_name, char* pb_backend_name, bool enable);

// a backend's format as the backend config file (backend_conf.xml) gives it: the format its
// Codec DMA runs in. < 0 if the backend is not in the file
int get_agm_backend_format(const char *filename, char *backend_name, unsigned int *rate,
                           unsigned int *channels, unsigned int *bits);

// how the last member of a sync-start group enables the interfaces
#define HW_EP_SYNC_ALIGN_NONE   0  // all together, back to back
#define HW_EP_SYNC_ALIGN_SOURCE 1  // capture first; playback sink_delay_us after the capture
                                   // DMA's first word (needs the sync-align firmware change)

// sync start of the Codec DMA endpoints (needs the custom Codec DMA build): endpoints set
// to the same non-zero group with the same member count leave their interface disabled at
// start, and the last one to start enables them all, as align says (HW_EP_SYNC_ALIGN_*).
// applies to the next start only; group 0 cancels it. capture selects the
// DEVICE_HW_ENDPOINT_TX module of the frontend, else DEVICE_HW_ENDPOINT_RX. < 0 on error
int set_agm_hw_ep_sync_start(char *frontend_name, char *backend_name, bool capture,
                             uint32_t group_id, uint32_t num_members, uint32_t align,
                             uint32_t sink_delay_us);

// last start of a Codec DMA endpoint, as the custom Codec DMA build reports it
struct hw_ep_start_status {
    uint32_t sync_group_id;          // 0 if it started on its own
    uint64_t intf_enable_ts_us;      // DSP AV timer right after the interface was enabled
    uint32_t group_enable_spread_us; // sync start: first to last interface enable of the group
    bool first_intr_ts_valid;
    uint64_t first_intr_ts_us;       // latched timestamp of the first DMA interrupt
    uint32_t fifo_err_cnt;
    uint32_t bus_err_cnt;
};
int get_agm_hw_ep_start_status(char *frontend_name, char *backend_name, bool capture,
                               struct hw_ep_start_status *status);

// CPU-buffer mode of a Codec DMA endpoint (needs the custom Codec DMA build): the DSP
// leaves the DMA's own buffer to the application processor and does nothing per block.
// set before the start; applies to every later start until it is turned off. watermark:
// the DMA FIFO watermark in 32-bit words, 0 for one frame (the firmware default). < 0 on
// error
int set_agm_hw_ep_cpu_buffer(char *frontend_name, char *backend_name, bool capture, bool enable,
                             uint32_t watermark);

// where a running endpoint's DMA buffer and DMA channel registers are (physical addresses
// in LPASS) and how the buffer is laid out, as the custom firmware's Codec DMA and I2S
// endpoints report them in CPU-buffer mode
struct hw_ep_cpu_buffer {
    bool active;                // the endpoint runs in CPU-buffer mode; the rest is valid only then
    uint32_t buffer_addr;       // DMA buffer
    uint32_t buffer_size;       // bytes, num_periods * period_size
    uint32_t num_periods;       // 2: a double buffer
    uint32_t period_size;       // bytes per period (one DSP block)
    uint32_t bytes_per_sample;  // interleaved samples; the DMA moves 32-bit words: 2: two 16-bit
                                // samples share a word (first one in the lower half), 4: one per word
    uint32_t num_channels;      // channels in the DMA buffer; can be more than the stream's
                                // (the I2S DMA carries an even number, mono as 2)
    uint32_t regs_addr;         // DMA channel registers; CURR_ADDR at +0x0C
    uint32_t dma_type;
    uint32_t dma_idx;
    uint32_t watermark;         // DMA FIFO watermark, 32-bit words
    uint32_t bit_width;         // bits of one sample: 16, 24 or 32
    uint32_t data_align;        // HW_EP_CPU_BUFFER_ALIGN_*: where a sample shorter than its
                                // bytes sits in them
};
#define HW_EP_CPU_BUFFER_ALIGN_MSB 0   // in the upper bits, the lower bits 0
#define HW_EP_CPU_BUFFER_ALIGN_LSB 1   // in the lower bits
int get_agm_hw_ep_cpu_buffer(char *frontend_name, char *backend_name, bool capture,
                             struct hw_ep_cpu_buffer *info);

void cleanup_agm_mixer(void);


//-------------------------------
// moved to agm_mixer.cpp
//-------------------------------
// struct device_config {
//     char name[80];
//     unsigned int rate;
//     unsigned int ch;
//     unsigned int bits;
//     enum pcm_format format;
// };

// struct group_config {
//     char name[80];
//     unsigned int rate;
//     unsigned int ch;
//     unsigned int bits;
//     unsigned int slot_mask;
//     enum pcm_format format;
// };
//-------------------------------


//-------------------------------
// for now unused
//-------------------------------
// enum usecase_type{
//     PLAYBACK,
//     CAPTURE,
//     LOOPBACK,
//     HAPTICS,
// };

// enum stream_type {
//     STREAM_PCM,
//     STREAM_COMPRESS,
// };

// typedef enum {
//    SLOT_MASK1  = 1,
//    SLOT_MASK3  = 3,
//    SLOT_MASK7  = 7,
//    SLOT_MASK15 = 15,
// } slot_mask_t;
//-------------------------------


//-------------------------------
// now not need to be exposed
//-------------------------------
// int convert_char_to_hex(char *char_num);

// int set_agm_graph(struct mixer *mixer, char* frontend_name, struct agm_key_value *graph_kv, unsigned int num_graph_kv);
// int set_agm_device_metadata(struct mixer *mixer, char* backend_name, struct agm_key_value `, struct agm_key_value *calibraiton_kv, unsigned int num_ckv);
// int set_agm_stream_metadata(struct mixer *mixer, char* frontend_name, struct agm_key_value *stream_kv, unsigned int num_skv, struct agm_key_value *calibraiton_kv, 
//                             unsigned int num_ckv);
// int set_agm_streamdevice_metadata(struct mixer *mixer, char* frontend_name, char* backend_name, struct agm_key_value *streamdevice_kv, unsigned int num_sdkv, 
//                                   struct agm_key_value *calibraiton_kv, unsigned int num_ckv);
// int connect_agm_frontend_to_backend(struct mixer *mixer, char* frontend_name, char* backend_name, bool connect);
// int get_backend_config(char* filename, char *backend_name, struct device_config *config);
// int set_agm_backend_config(struct mixer *mixer, char *backend_name, struct device_config *config);
// int get_agm_module_iid(struct mixer *mixer, char *frontend_name, char *backend_name, int tag_id, uint32_t *miid);
// int set_agm_param(struct mixer *mixer, char *frontend_name, void *payload, uint32_t size);
// int configure_agm_mfc(struct mixer *mixer, char *frontend_name, unsigned int rate, unsigned int channels, 
//                       unsigned int bits, uint32_t miid);
// int configure_agm_alsa_sink(struct mixer *mixer, char *frontend_name, unsigned int card_id, unsigned int device_id, 
//                             unsigned int period_cnt, unsigned int frame_size_fcr, uint32_t miid);

//VIC re-implemented
// int configure_alsa_sink(struct mixer *mixer, int device, char *intf_name, /*int tag,*/ enum stream_type stype, unsigned int card_id,
//                         unsigned int device_id, unsigned int period_cnt, unsigned int frame_size_fcr, uint32_t miid);
// int configure_mfc(struct mixer *mixer, int device, char *intf_name, /*int tag,*/ enum stream_type stype, unsigned int rate,
//                       unsigned int channels, unsigned int bits, uint32_t miid);
// int agm_mixer_set_param(struct mixer *mixer, int device, enum stream_type stype, void *payload, int size);
// int agm_mixer_get_miid(struct mixer *mixer, int device, char *intf_name, enum stream_type stype, int tag_id, uint32_t *miid);
// int set_agm_device_media_config(struct mixer *mixer, char *intf_name, struct device_config *config);
// int get_device_media_config(char* filename, char *intf_name, struct device_config *config);
// int set_agm_audio_intf_metadata(struct mixer *mixer, char *intf_name, unsigned int device_kv, enum usecase_type, int rate, int bitwidth, unsigned int stream_kv);
// int set_agm_streamdevice_metadata(struct mixer *mixer, int device, uint32_t val, enum usecase_type usecase, enum stream_type stype,
//                                   char *intf_name, unsigned int devicepp_kv);
// int set_agm_stream_metadata(struct mixer *mixer, int device, uint32_t val, enum usecase_type utype, enum stream_type stype,
//                             unsigned int instance_kv);
// int set_agm_capture_stream_metadata(struct mixer *mixer, int device, uint32_t val, enum usecase_type utype, enum stream_type stype,
//                             unsigned int instance_kv);
// int connect_agm_audio_intf_to_stream(struct mixer *mixer, unsigned int device,
//                                   char *intf_name, enum stream_type, bool connect);

//VIC temporarily removed
// int agm_mixer_set_param_with_file(struct mixer *mixer, int device,
//                                   enum stream_type stype, char *path);
// int set_agm_group_device_config(struct mixer *mixer, char *intf_name, struct group_config *config);
// int set_agm_group_mux_config(struct mixer *mixer, unsigned int device, struct group_config *config, char *intf_name, unsigned int channels);
// int connect_play_pcm_to_cap_pcm(struct mixer *mixer, unsigned int p_device, unsigned int c_device);
// int agm_mixer_register_event(struct mixer *mixer, int device, enum stream_type stype, uint32_t miid, uint8_t is_register);
// int agm_mixer_set_ecref_path(struct mixer *mixer, unsigned int device, enum stream_type stype, char *intf_name);
// int agm_mixer_get_event_param(struct mixer *mixer, int device, enum stream_type stype,uint32_t miid);
// int agm_mixer_get_buf_tstamp(struct mixer *mixer, int device, enum stream_type stype, uint64_t *tstamp);
// int get_group_device_info(char* filename, char *intf_name, struct group_config *config);
//-------------------------------

#endif //__AGM_MIXER_H__
