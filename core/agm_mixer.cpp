/*
** Copyright (c) 2019, 2021, The Linux Foundation. All rights reserved.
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
** Copyright (c) 2022-2024 Qualcomm Innovation Center, Inc. All rights reserved.
** SPDX-License-Identifier: BSD-3-Clause-Clear
**
** Modifications by Victor Zappi, 2026
** SPDX-License-Identifier: BSD-3-Clause-Clear
*/

#include <expat.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>

#include <agm/agm_api.h>
#include "pcm_utils.h"
#include "agm_mixer.h"
#include "audioreach_mappings.h"


#define MODULE_ID_CODEC_DMA_SINK                    0x07001023       
#define MODULE_ID_ALSA_DEVICE_SINK                  0x18000002

#define PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT            0x08001024
#define PARAM_ID_ALSA_DEVICE_INTF_CFG               0x08FFFFF3
#define PARAM_ID_HW_EP_FRAME_SIZE_FACTOR            0x08001018
#define PARAM_ID_HW_EP_FRAME_DURATION               0x08001B2F
#define PARAM_ID_HW_EP_MF_CFG                       0x08001017
// custom ADSP firmware only (non-Qualcomm IDs)
#define PARAM_ID_CODEC_DMA_SYNC_START               0x18000101
#define PARAM_ID_CODEC_DMA_START_STATUS             0x18000102
#define PARAM_ID_CODEC_DMA_CPU_BUFFER               0x18000104

/* Payload of PARAM_ID_CODEC_DMA_SYNC_START (custom ADSP firmware). align and
   sink_delay_us need the sync-align change; without them the payload is 8 bytes. */
struct param_id_codec_dma_sync_start_t {
    uint32_t group_id;
    uint32_t num_members;
    uint32_t align;          // HW_EP_SYNC_ALIGN_*
    uint32_t sink_delay_us;  // with HW_EP_SYNC_ALIGN_SOURCE
};

/* Payload of PARAM_ID_CODEC_DMA_START_STATUS (custom ADSP firmware, read only). */
struct param_id_codec_dma_start_status_t {
    uint32_t sync_group_id;
    uint32_t intf_enable_ts_lsw;
    uint32_t intf_enable_ts_msw;
    uint32_t group_enable_spread_us;
    uint32_t first_intr_ts_valid;
    uint32_t first_intr_ts_lsw;
    uint32_t first_intr_ts_msw;
    uint32_t fifo_err_cnt;
    uint32_t bus_err_cnt;
};

/* Payload of PARAM_ID_CODEC_DMA_CPU_BUFFER (custom firmware, Codec DMA and I2S endpoints).
   Set sends enable and watermark; get fills all the fields. */
struct param_id_codec_dma_cpu_buffer_t {
    uint32_t enable;
    uint32_t watermark;
    uint32_t active;
    uint32_t buffer_addr;
    uint32_t buffer_size;
    uint32_t num_periods;
    uint32_t period_size;
    uint32_t bytes_per_sample;
    uint32_t num_channels;
    uint32_t regs_addr;
    uint32_t dma_type;
    uint32_t dma_idx;
    uint32_t bit_width;
    uint32_t data_align;
};

//-------------------------------
// moved from agm_mixer.cpp
//-------------------------------
struct device_config {
    char name[80];
    unsigned int rate;
    unsigned int ch;
    unsigned int bits;
    enum pcm_format format;
};

struct group_config {
    char name[80];
    unsigned int rate;
    unsigned int ch;
    unsigned int bits;
    unsigned int slot_mask;
    enum pcm_format format;
};
//-------------------------------

// front/back endpoint info for one direction (not the graph itself); the engine
// keeps one entry per active direction so playback and capture can coexist
struct agm_endpoints {
    char *frontend_name;
    char *backend_name;
    struct device_config backend_config;
};
#define AGM_MAX_ENDPOINTS 2

static struct mixer *g_mixer = NULL;
static struct agm_endpoints g_endpoints[AGM_MAX_ENDPOINTS];
static int g_num_endpoints = 0;

static bool g_verbose = false;

void set_agm_mixer_verbose(bool verbose)
{
    g_verbose = verbose;
}


enum {
    DEVICE = 1,
    GROUP,
};

enum pcm_channel_map
{
   PCM_CHANNEL_L = 1,
   PCM_CHANNEL_R = 2,
   PCM_CHANNEL_C = 3,
   PCM_CHANNEL_LS = 4,
   PCM_CHANNEL_RS = 5,
   PCM_CHANNEL_LFE = 6,
   PCM_CHANNEL_CS = 7,
   PCM_CHANNEL_CB = PCM_CHANNEL_CS,
   PCM_CHANNEL_LB = 8,
   PCM_CHANNEL_RB = 9,
   PCM_CHANNEL_TS = 10,
   PCM_CHANNEL_TFC = 11,
   PCM_CHANNEL_MS = 12,
   PCM_CHANNEL_FLC = 13,
   PCM_CHANNEL_FRC = 14,
   PCM_CHANNEL_RLC = 15,
   PCM_CHANNEL_RRC = 16,
};
/* Payload of the PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT parameter in the
 Media Format Converter Module. Following this will be the variable payload for channel_map. */
struct param_id_mfc_output_media_fmt_t
{
   int32_t sampling_rate;
   int16_t bit_width;
   int16_t num_channels;
   uint16_t channel_type[0];
}__attribute__((packed));

/* Payload of the PARAM_ID_ALSA_DEVICE_INTF_CFG parameter in the Alsa Sink Module.  */
struct param_id_alsa_device_intf_cfg_t
{
   int32_t card_id;
   int32_t device_id;
   int32_t period_count;
   int32_t start_threshold;
   int32_t stop_threshold;
   int32_t silence_threshold;
}__attribute__((packed));

/* Payload of the PARAM_ID_HW_EP_FRAME_SIZE_FACTOR parameter in the harware endpoint/Sink Modules.  */
struct param_id_hw_ep_frame_size_factor_t
{
   int32_t frame_size_factor;
}__attribute__((packed));

/* Payload of the PARAM_ID_HW_EP_FRAME_DURATION parameter (upstream AudioReach layout). */
struct param_id_hw_ep_frame_duration_t
{
    uint32_t frame_duration_in_us;
    uint32_t allow_frame_duration_normalization;
    uint32_t min_normalized_frame_dur_us;
    uint32_t max_normalized_frame_dur_us;
}__attribute__((packed));

/* Payload of the PARAM_ID_HW_EP_MF_CFG parameter in the hardware endpoint/Sink Modules. */
struct param_id_hw_ep_mf_cfg_t
{
    uint32_t sample_rate;
    uint16_t bit_width;
    uint16_t num_channels;
    uint32_t data_format;
} __attribute__((packed));

struct apm_module_param_data_t
{
   uint32_t module_instance_id;
   uint32_t param_id;
   uint32_t param_size;
   uint32_t error_code;
};

struct gsl_module_id_info_entry {
    uint32_t module_id; /**< module id */
    uint32_t module_iid; /**< globally unique module instance id */
};

/**
 * Structure mapping the tag_id to module info (mid and miid)
 */
struct gsl_tag_module_info_entry {
    uint32_t tag_id; /**< tag id of the module */
    uint32_t num_modules; /**< number of modules matching the tag_id */
    struct gsl_module_id_info_entry module_entry[0]; /**< module list */
};

struct gsl_tag_module_info {
    uint32_t num_tags; /**< number of tags */
    struct gsl_tag_module_info_entry tag_module_entry[0];
    /**< variable payload of type struct gsl_tag_module_info_entry */
};


#define PADDING_8BYTE_ALIGN(x)  ((((x) + 7) & 7) ^ 7)



// Helper function to print metadata debug info
static void print_metadata_info(const char *mixer_str,
                                struct agm_key_value *graph_kv, unsigned int num_graph_kv,
                                struct agm_key_value *calibraiton_kv, unsigned int num_ckv)
{
    if (!g_verbose)
        return;

    printf("---\tmixer ctl: %s", mixer_str);
    
    // Print graph_kv values
    if (graph_kv && num_graph_kv > 0) {
        printf(" graph_kv:");
        for (unsigned int i = 0; i < num_graph_kv; i++) {
            printf(" [0x%X (%s), 0x%X (%s)]", 
                   graph_kv[i].key,   
                   get_audioreach_name(graph_kv[i].key), 
                   graph_kv[i].value,
                   get_audioreach_name(graph_kv[i].value));
        }
    }
    
    // Print calibraiton_kv values as numbers
    if (calibraiton_kv && num_ckv > 0) {
        printf(", calibraiton_kv:");
        //TODO calibration define mapping?
        for (unsigned int i = 0; i < num_ckv; i++) {
            printf(" [0x%X, %d]", calibraiton_kv[i].key, calibraiton_kv[i].value);
        }
    }
    printf("\n");
}

// Helper function to get mixer value via an array, including metadata
static int get_mixer_ctl_array(const char *mixer_str,
                                void *payload, size_t payload_size)
{
    struct mixer_ctl *ctl;
    int ret = 0;

    ctl = mixer_get_ctl_by_name(g_mixer, mixer_str);
    if (!ctl) {
        if (g_verbose)
            printf("Could not find mixer ctl: %s\n", mixer_str);
        return -ENODEV;
    }

    ret = mixer_ctl_get_array(ctl, payload, payload_size);
    if (ret < 0 && g_verbose) {
        printf("Could not get mixer ctl array: %s, error %d (%s)\n", mixer_str, errno,
                strerror(errno < 0 ? -errno : errno));
    }

    return ret;
}

// Helper function to get mixer enum value as a string
int get_mixer_ctl_string(const char *mixer_str,
                         char *payload, size_t payload_size)
{
    struct mixer_ctl *ctl;
    unsigned int value;
    const char *enum_str;
    int ret = 0;

    ctl = mixer_get_ctl_by_name(g_mixer, mixer_str);
    if (!ctl) {
        if (g_verbose)
            printf("Could not find mixer ctl: %s\n", mixer_str);
        return -ENODEV;
    }

    value = mixer_ctl_get_value(ctl, 0);
    enum_str = mixer_ctl_get_enum_string(ctl, value);
    if (!enum_str) {
        if (g_verbose)
            printf("Could not get mixer ctl string: %s, error %d (%s)\n", mixer_str, errno,
                    strerror(errno < 0 ? -errno : errno));
        return -EINVAL;
    }

    strncpy(payload, enum_str, payload_size - 1);
    payload[payload_size - 1] = '\0';

    return ret;
}

// Helper function to set mixer value via an array, including metadata
static int set_mixer_ctl_array(const char *mixer_str,
                              const void *payload, size_t payload_size)
{
    struct mixer_ctl *ctl;
    int ret = 0;

    ctl = mixer_get_ctl_by_name(g_mixer, mixer_str);
    if (!ctl) {
        if (g_verbose)
            printf("Could not find mixer ctl: %s\n", mixer_str);
        return -ENODEV;
    }

    ret = mixer_ctl_set_array(ctl, payload, payload_size);
    if (ret < 0 && g_verbose) {
        printf("Could not set mixer ctl array: %s, error %d (%s)\n", mixer_str, errno,
                strerror(errno < 0 ? -errno : errno));
    }

    return ret;
}

// Helper function to set mixer enum via a string
int set_mixer_ctl_string(const char *mixer_str,
                            const char *payload)
{
    struct mixer_ctl *ctl;
    int ret = 0;

    ctl = mixer_get_ctl_by_name(g_mixer, mixer_str);
    if (!ctl) {
        if (g_verbose)
            printf("Could not find mixer ctl: %s\n", mixer_str);
        return -ENODEV;
    }

    ret = mixer_ctl_set_enum_by_string(ctl, (const char *)payload);
    if (ret < 0 && g_verbose) {
        printf("Could not set mixer ctl string: %s %s, error %d (%s)\n", mixer_str, payload, errno,
                strerror(errno < 0 ? -errno : errno));
    }

    return ret;
}

// Helper function to create metadata
// struct prop_data **props is the only double pointer argument because
// prop_data has a flexible array member (values[]), making it variable-sized.
// Variable-sized structs can't form regular arrays, so we use an array of pointers instead.
static uint8_t* create_metadata(struct agm_key_value *graph_kv, unsigned int num_graph_kv,
                                    struct agm_key_value *calibraiton_kv, unsigned int num_ckv,
                                    struct prop_data **props, unsigned int num_props,
                                    size_t *metadata_size)
{
    uint32_t graph_kv_size, ckv_size, prop_size;
    uint8_t *metadata = NULL;
    int offset = 0;
    
    graph_kv_size = num_graph_kv * sizeof(struct agm_key_value);
    ckv_size = num_ckv * sizeof(struct agm_key_value);
    prop_size = 0;
    for (unsigned int i = 0; i < num_props; i++) {
        prop_size += sizeof(struct prop_data) + props[i]->num_values * sizeof(uint32_t);
    }

    *metadata_size = sizeof(num_graph_kv) + sizeof(num_ckv) + graph_kv_size + ckv_size + prop_size;
    
    metadata = (uint8_t *)calloc(1, *metadata_size);
    if (!metadata)
        return NULL;
    
    // Copy num_graph_kv
    memcpy(metadata + offset, &num_graph_kv, sizeof(num_graph_kv));
    offset += sizeof(num_graph_kv);

    // Copy graph_kv data
    if (graph_kv && num_graph_kv > 0) {
        memcpy(metadata + offset, graph_kv, graph_kv_size);
        offset += graph_kv_size;
    }
    
    // Copy num_ckv
    memcpy(metadata + offset, &num_ckv, sizeof(num_ckv));
    offset += sizeof(num_ckv);
    
    // Copy calibraiton_kv data
    if (calibraiton_kv && num_ckv > 0) {
        memcpy(metadata + offset, calibraiton_kv, ckv_size);
        offset += ckv_size;
    }
    
    // Copy prop data
    for (unsigned int i = 0; i < num_props; i++) {
        size_t this_size = sizeof(struct prop_data) + props[i]->num_values * sizeof(uint32_t);
        memcpy(metadata + offset, props[i], this_size);
        offset += this_size;
    }
    
    return metadata;
}

// Helper function to build the mixer string containing device name and control
static char* build_mixer_control_string(const char *device_name, const char *control)
{
    int ctl_len = strlen(device_name) + 1 + strlen(control) + 1;
    char *mixer_str = (char *)calloc(1, ctl_len);
    if (!mixer_str) {
        if (g_verbose)
            printf("mixer_str calloc failed\n");
        return NULL;
    }
    snprintf(mixer_str, ctl_len, "%s %s", device_name, control);
    return mixer_str;
}

int set_agm_device_metadata(char* backend_name,
                            struct agm_key_value device_kv,
                            struct agm_key_value *calibraiton_kv, unsigned int num_ckv)
{
    if (g_verbose)
        printf("---set_agm_device_metadata\n");

    char *control = (char *)"metadata";
    char *mixer_str;
    uint8_t *metadata = NULL;
    size_t metadata_size;
    int ret = 0;
    struct prop_data **props = NULL;
    int num_dkv = 1, num_props = 0;
    
    // Create metadata using helper function
    // Pass &device_kv as graph_kv, NULL for props
    metadata = create_metadata(&device_kv, num_dkv, calibraiton_kv, num_ckv, props, num_props, &metadata_size);
    if (!metadata) {
        return -ENOMEM;
    }
    
    // Construct mixer control string
    mixer_str = build_mixer_control_string(backend_name, control);
    if (!mixer_str) {
        free(metadata);
        return -ENOMEM;
    }
        
    // Set the metadata using helper function
    ret = set_mixer_ctl_array(mixer_str, metadata, metadata_size);

    // Print success message with all key-value pairs
    if (ret == 0) {
        print_metadata_info(mixer_str, &device_kv, 1, calibraiton_kv, num_ckv);
    }
    
    free(mixer_str);
    free(metadata);
    return ret;
}

int set_agm_stream_metadata_type(char* frontend_name, char *metadata_type)
{
    if (g_verbose)
        printf("\t---set_agm_stream_metadata_type\n");
    
    char *control = (char *)"control";
    char *mixer_str;
    int ret = 0;

    // Construct mixer control string
    mixer_str = build_mixer_control_string(frontend_name, control);
    if (!mixer_str) {
        return -ENOMEM;
    }
 
    // Set the ctl enum via a string using helper function
    ret = set_mixer_ctl_string(mixer_str, metadata_type);

    // Print success message with the mixer control and the enum/string
    if (ret == 0 && g_verbose) {
        printf("---\t\tmixer ctl: %s %s\n", mixer_str, metadata_type);
    }

    free(mixer_str);
    return ret;
}

int set_agm_stream_metadata(char* frontend_name,
                            struct agm_key_value *stream_kv, unsigned int num_skv,
                            struct agm_key_value *calibraiton_kv, unsigned int num_ckv)
{
    if (g_verbose)
        printf("---set_agm_stream_metadata\n");

    char *control = (char *)"metadata";
    char *mixer_str;
    uint8_t *metadata = NULL;
    size_t metadata_size;
    int ret = 0;
    struct prop_data **props = NULL;
    int num_props = 0;
    char *type = (char *)"ZERO";

    ret = set_agm_stream_metadata_type(frontend_name, type);
    if (ret)
        return ret;

    // Create metadata using helper function
    // Pass &stream_kv as graph_kv, NULL for props
    metadata = create_metadata(stream_kv, num_skv, calibraiton_kv, num_ckv, props, num_props, &metadata_size);
    if (!metadata) {
        return -ENOMEM;
    }

    // Construct mixer control string
    mixer_str = build_mixer_control_string(frontend_name, control);
    if (!mixer_str) {
        free(metadata);
        return -ENOMEM;
    }

    // Set the metadata using helper function
    ret = set_mixer_ctl_array(mixer_str, metadata, metadata_size);

    // Print success message with all key-value pairs
    if (ret == 0) {
        print_metadata_info(mixer_str, stream_kv, num_skv, calibraiton_kv, num_ckv);
    }
    
    free(mixer_str);
    free(metadata);
    return ret;
} 

int set_agm_streamdevice_metadata(char* frontend_name, char* backend_name,
                                  struct agm_key_value *streamdevice_kv, unsigned int num_sdkv,
                                  struct agm_key_value *calibraiton_kv, unsigned int num_ckv)
{
    if (g_verbose)
        printf("---set_agm_streamdevice_metadata\n");

    char *control = (char *)"metadata";
    char *mixer_str;
    uint8_t *metadata = NULL;
    size_t metadata_size;
    int ret = 0;
    struct prop_data **props = NULL;
    int num_props = 0;
    char *type = backend_name;

    ret = set_agm_stream_metadata_type(frontend_name, type);
    if (ret)
        return ret;

    // Create metadata using helper function
    // Pass &stream_kv as graph_kv, NULL for props
    metadata = create_metadata(streamdevice_kv, num_sdkv, calibraiton_kv, num_ckv, props, num_props, &metadata_size);
    if (!metadata) {
        return -ENOMEM;
    }

    // Construct mixer control string
    mixer_str = build_mixer_control_string(frontend_name, control);
    if (!mixer_str) {
        free(metadata);
        return -ENOMEM;
    }

    // Set the metadata using helper function
    ret = set_mixer_ctl_array(mixer_str, metadata, metadata_size);

    // Print success message with all key-value pairs
    if (ret == 0) {
        print_metadata_info(mixer_str, streamdevice_kv, num_sdkv, calibraiton_kv, num_ckv);
    }
    
    free(mixer_str);
    free(metadata);
    return ret;

}

int set_agm_graph(char* frontend_name, struct agm_key_value *graph_kv, unsigned int num_graph_kv)
{
    if (g_verbose)
        printf("---set_agm_graph\n");

    struct agm_key_value *calibraiton_kv = NULL;
    unsigned int num_ckv = 0;

    // we can pass the whole graph_kv vector as stream metadata
    return set_agm_stream_metadata(frontend_name, graph_kv, num_graph_kv, calibraiton_kv, num_ckv);
}

int connect_agm_frontend_to_backend(char* frontend_name, char* backend_name, bool connect)
{
    if (g_verbose)
        printf("---connect_agm_frontend_to_backend\n");

    char *control;
    char *mixer_str;
    int ret = 0;

    if (connect)
        control = (char *)"connect";
    else
        control = (char *)"disconnect";

    // Construct mixer control string
    mixer_str = build_mixer_control_string(frontend_name, control);
    if (!mixer_str) {
        return -ENOMEM;
    }
 
    // Set the ctl enum via a string using helper function
    ret = set_mixer_ctl_string(mixer_str, backend_name);

    // Print success message with the mixer control and the enum/string
    if (ret == 0 && g_verbose) {
        printf("---\t\tmixer ctl: %s %s\n", mixer_str, backend_name);
    }

    free(mixer_str);
    return ret;
}

int set_agm_ecref_path(char* cp_frontend_name, char* pb_backend_name, bool enable)
{
    if (g_verbose)
        printf("---set_agm_ecref_path\n");

    char *control;
    char *mixer_str;
    char *mixer_enum;
    int ret = 0;

    control = (char *)"echoReference";

    // Construct mixer control string
    mixer_str = build_mixer_control_string(cp_frontend_name, control);
    if (!mixer_str) {
        return -ENOMEM;
    }
 
    if (enable)
        mixer_enum = pb_backend_name;
    else
        mixer_enum = (char *)"ZERO";
    
    // Set the ctl enum via a string using helper function
    ret = set_mixer_ctl_string(mixer_str, mixer_enum);

    // Print success message with the mixer control and the enum/string
    if (ret == 0 && g_verbose) {
        printf("---\t\tmixer ctl: %s %s\n", mixer_str, mixer_enum);
    }

    free(mixer_str);
    return ret;
}

void start_tag(void *userdata, const XML_Char *tag_name, const XML_Char **attr)
{
    struct device_config *config = (struct device_config *)userdata;
    enum pcm_format fmt;

    if (strncmp(tag_name, "device", strlen("device")) != 0)
        return;

    if (strcmp(attr[0], "name") != 0) {
        if (g_verbose)
            printf("name not found\n");
        return;
    }

    if (strcmp(attr[2], "rate") != 0) {
        if (g_verbose)
            printf("rate not found\n");
        return;
    }

    if (strcmp(attr[4], "ch") != 0) {
        if (g_verbose)
            printf("channels not found\n");
        return;
    }

    if (strcmp(attr[6], "bits") != 0) {
        if (g_verbose)
            printf("bits not found\n");
        return;
    }

    if (strncmp(config->name, attr[1], sizeof(config->name)))
        return;

    if (attr[8]) {
        if (strcmp(attr[8], "format") == 0) {
            // printf("PCM format found\n");
            fmt = get_pcm_format(attr[9]);
            if (fmt != PCM_FORMAT_INVALID && fmt < PCM_FORMAT_MAX)
                config->format = fmt;
        }
    } else {
           config->format = PCM_FORMAT_INVALID;
    }

    config->rate = atoi(attr[3]);
    config->ch = atoi(attr[5]);
    config->bits = atoi(attr[7]);
}

void start_group_tag(void *userdata, const XML_Char *tag_name, const XML_Char **attr)
{
    struct group_config *config = (struct group_config *)userdata;
    enum pcm_format fmt;

    if (strncmp(tag_name, "group_device", strlen("group_device")) != 0)
        return;

    if (strcmp(attr[0], "name") != 0) {
        printf("name not found\n");
        return;
    }

    if (strcmp(attr[2], "rate") != 0) {
        printf("rate not found\n");
        return;
    }

    if (strcmp(attr[4], "ch") != 0) {
        printf("channels not found\n");
        return;
    }

    if (strcmp(attr[6], "bits") != 0) {
        printf("bits not found\n");
        return;
    }

    if (strcmp(attr[8], "slot_mask") != 0) {
        printf("slot_mask not found\n");
        return;
    }

    if (strncmp(config->name, attr[1], sizeof(config->name)))
        return;

    if (attr[10]) {
        if (strcmp(attr[10], "format") == 0) {
            //printf("PCM format found\n");
            fmt = get_pcm_format(attr[11]);
            if (fmt != PCM_FORMAT_INVALID && fmt < PCM_FORMAT_MAX)
                config->format = fmt;
        }
    } else {
        config->format = PCM_FORMAT_INVALID;
    }
    config->rate = atoi(attr[3]);
    config->ch = atoi(attr[5]);
    config->bits = atoi(attr[7]);
    config->slot_mask = atoi(attr[9]);
}

int get_backend_config(const char* filename, char *backend_name, struct device_config *config)
{
    FILE *file = NULL;
    XML_Parser parser;
    int ret = 0;
    int bytes_read;
    void *buf = NULL;

    file = fopen(filename, "r");
    if (!file) {
        ret = -EINVAL;
        if (g_verbose)
            printf("Failed to open xml file name %s ret %d\n", filename, ret);
        goto done;
    }

    parser = XML_ParserCreate(NULL);
    if (!parser) {
        ret = -EINVAL;
        if (g_verbose)
            printf("Failed to create XML ret %d\n", ret);
        goto closeFile;
    }

    memset(config, 0, sizeof(*config));
    strlcpy(config->name, backend_name, sizeof(config->name));
    XML_SetElementHandler(parser, start_tag, NULL);
    XML_SetUserData(parser, config);

    while (1) {
        buf = XML_GetBuffer(parser, 1024);
        if (buf == NULL) {
            ret = -EINVAL;
            if (g_verbose)
                printf("XML_Getbuffer failed ret %d\n", ret);
            goto freeParser;
        }

        bytes_read = fread(buf, 1, 1024, file);
        if (bytes_read < 0) {
            ret = -EINVAL;
            if (g_verbose)
                printf("fread failed ret %d\n", ret);
            goto freeParser;
        }

        if (XML_ParseBuffer(parser, bytes_read, bytes_read == 0) == XML_STATUS_ERROR) {
            ret = -EINVAL;
            if (g_verbose)
                printf("XML ParseBuffer failed for %s file ret %d\n", filename, ret);
            goto freeParser;
        }
        if (bytes_read == 0 || config->rate != 0)
            break;
    }

    if (config->rate == 0) {
        ret = -EINVAL;
        if (g_verbose)
            printf("Entry not found\n");
    }
freeParser:
    XML_ParserFree(parser);
closeFile:
    fclose(file);
done:
    return ret;
}

int get_agm_backend_format(const char *filename, char *backend_name, unsigned int *rate,
                           unsigned int *channels, unsigned int *bits)
{
    struct device_config config;

    if (get_backend_config(filename, backend_name, &config) != 0)
        return -1;
    *rate = config.rate;
    *channels = config.ch;
    *bits = config.bits;
    return 0;
}

int set_agm_backend_config(char *backend_name, struct device_config *config)
{
    if (g_verbose)
        printf("---set_agm_backend_config\n");

    char *control = (char *)"rate ch fmt";
    char *mixer_str;
    long media_config[4];
    int ret = 0;

    // Create ctl values as array
    media_config[0] = config->rate;
    media_config[1] = config->ch;
    if (config->format == PCM_FORMAT_INVALID)
        media_config[2] = bits_to_sndrv_format(config->bits);
    else
        media_config[2] = alsa_to_sndrv_format(config->format);
    media_config[3] = AGM_DATA_FORMAT_FIXED_POINT;

    // Construct mixer control string
    mixer_str = build_mixer_control_string(backend_name, control);
    if (!mixer_str) {
        return -ENOMEM;
    }

    // Set the ctl values via an array using helper function
    ret = set_mixer_ctl_array(mixer_str, media_config, sizeof(media_config)/sizeof(media_config[0]));

    // Print success message with all key-value pairs
    if (ret == 0 && g_verbose) {
        printf("---\tmixer ctl: %s (data type) %ld %ld %ld %ld\n", mixer_str, media_config[0], media_config[1], media_config[2],
               media_config[3]);
    }
        
    free(mixer_str);
    return ret;
}

int get_agm_module_iid(char *frontend_name, char *backend_name, int tag_id,
                       uint32_t *miid, uint32_t *mid)
{
    if (g_verbose)
        printf("---get_agm_module_iid, searching for tag 0x%X (%s)\n", tag_id, get_tag_name(tag_id));

    char *control = (char *)"getTaggedInfo";
    char *mixer_str;
    int ret = 0, i;
    void *payload;
    int payload_size = 1024;
    struct gsl_tag_module_info *tag_info;
    struct gsl_tag_module_info_entry *tag_entry;
    char *tag_entry_ptr;
    char *type = backend_name;

    ret = set_agm_stream_metadata_type(frontend_name, type);
    if (ret)
        return ret;

    // Construct mixer control string
    mixer_str = build_mixer_control_string(frontend_name, control);
    if (!mixer_str) {
        return -ENOMEM;
    }

    // Prepare container for ctl array
    payload = calloc(payload_size, sizeof(char));
    if (!payload) {
        free(mixer_str);
        return -ENOMEM;
    }

    // Get the ctl array using helper function
    ret = get_mixer_ctl_array(mixer_str, payload, payload_size);
    if (ret < 0) {
        free(payload);
        free(mixer_str);
        return ret;
    }

    if (g_verbose)
        printf("---\t%s\n", mixer_str);

    tag_info = (struct gsl_tag_module_info *)payload;
    ret = -1;
    tag_entry_ptr = (char *)&tag_info->tag_module_entry[0]; // cast useful to apply byte offset in between entries

    if (g_verbose)
        printf("---\tnum_tags: %d\n", tag_info->num_tags);

    int found=0;
    for (i = 0; i < (int)tag_info->num_tags; i++) {
        tag_entry = (struct gsl_tag_module_info_entry *)tag_entry_ptr; // current tag_entry, variable-length struct
        tag_entry_ptr += sizeof(struct gsl_tag_module_info_entry) +
           (tag_entry->num_modules * sizeof(struct gsl_module_id_info_entry)); // move poitner to next entry via byte offset

        if (g_verbose)
            printf("---\t\ttag_entry %d, id: 0x%X (%s)\n", i, tag_entry->tag_id, get_tag_name(tag_entry->tag_id));

        if(found)
            continue; // or beak if we don't want to see other modules's iids!

        if (tag_entry->tag_id == (u_int32_t)tag_id) {
            if (g_verbose)
                printf("---\t\t\tfound tag id 0x%X (%s)\n", tag_entry->tag_id, get_tag_name(tag_id));
            struct gsl_module_id_info_entry *mod_info_entry;

            if (tag_entry->num_modules) {
                if (g_verbose)
                    printf("---\t\t\ttag_entry[%d].num_modules: %d\n", i, tag_entry->num_modules);
                 mod_info_entry = &tag_entry->module_entry[0];
                 *mid = mod_info_entry->module_id;
                 *miid = mod_info_entry->module_iid;
                 if (g_verbose) {
                     printf("---\t\t\ttag_entry[%d].module_entry[0].id: 0x%X\n", i, mod_info_entry->module_id);
                     printf("---\t\t\ttag_entry[%d].module_entry[0].iid: 0x%X\n", i, mod_info_entry->module_iid);
                 }
                 ret = 0;
                 found=1;
            }
        }
    }

    if (found == 0) {
        if (g_verbose)
            printf("---\tCould not find tag 0x%X (%s)\n", tag_id, get_tag_name(tag_id));
        ret = 1;
    }

    free(payload);
    free(mixer_str);
    return ret;
}

int set_agm_param(char *frontend_name, void *payload, uint32_t size)
{
    char *control = (char *)"setParam";
    char *mixer_str;
    int ret = 0;

    // Construct mixer control string
    mixer_str = build_mixer_control_string(frontend_name, control);
    if (!mixer_str) {
        return -ENOMEM;
    }

    // Set the param using helper function
    ret = set_mixer_ctl_array(mixer_str, payload, size);

    // Print success message with all key-value pairs
    if (ret == 0 && g_verbose) {
        printf("---\tmixer ctl: %s payload\n", mixer_str);
    }

    free(mixer_str);
    return ret;
}

int get_agm_param(char *frontend_name, void *payload, uint32_t size)
{
    char *control = (char *)"getParam";
    char *mixer_str;
    int ret = 0;

    mixer_str = build_mixer_control_string(frontend_name, control);
    if (!mixer_str) {
        return -ENOMEM;
    }

    // Write the query header (module_instance_id + param_id + size + error_code)
    ret = set_mixer_ctl_array(mixer_str, payload, size);
    if (ret != 0) {
        goto out;
    }

    memset(payload, 0xAA, size);   // sentinel

    // Read the response back into the same buffer.
    // AGM populates the bytes after the header with the actual param value.
    ret = get_mixer_ctl_array(mixer_str, payload, size);
    if (ret == 0 && g_verbose) {
        printf("---\tmixer ctl: %s payload (get)\n", mixer_str);
    }

out:
    free(mixer_str);
    return ret;
}

void populateChannelMap(uint16_t *pcmChannel, uint8_t numChannel)
{
    if (numChannel == 1) {
        pcmChannel[0] = PCM_CHANNEL_C;
    } else if (numChannel == 2) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
    } else if (numChannel == 3) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
    } else if (numChannel == 4) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_LB;
        pcmChannel[3] = PCM_CHANNEL_RB;
    }  else if (numChannel == 5) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
        pcmChannel[3] = PCM_CHANNEL_LB;
        pcmChannel[4] = PCM_CHANNEL_RB;
    }  else if (numChannel == 6) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
        pcmChannel[3] = PCM_CHANNEL_LFE;
        pcmChannel[4] = PCM_CHANNEL_LB;
        pcmChannel[5] = PCM_CHANNEL_RB;
    }  else if (numChannel == 7) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
        pcmChannel[3] = PCM_CHANNEL_LFE;
        pcmChannel[4] = PCM_CHANNEL_LB;
        pcmChannel[5] = PCM_CHANNEL_RB;
        pcmChannel[6] = PCM_CHANNEL_CS;
    }  else if (numChannel == 8) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
        pcmChannel[3] = PCM_CHANNEL_LFE;
        pcmChannel[4] = PCM_CHANNEL_LB;
        pcmChannel[5] = PCM_CHANNEL_RB;
        pcmChannel[6] = PCM_CHANNEL_LS;
        pcmChannel[7] = PCM_CHANNEL_RS;
    } else if (numChannel == 10) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
        pcmChannel[3] = PCM_CHANNEL_LS;
        pcmChannel[4] = PCM_CHANNEL_RS;
        pcmChannel[5] = PCM_CHANNEL_LFE;
        pcmChannel[6] = PCM_CHANNEL_CS;
        pcmChannel[7] = PCM_CHANNEL_LB;
        pcmChannel[8] = PCM_CHANNEL_RB;
        pcmChannel[9] = PCM_CHANNEL_TS;
    } else if (numChannel == 12) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
        pcmChannel[3] = PCM_CHANNEL_LS;
        pcmChannel[4] = PCM_CHANNEL_RS;
        pcmChannel[5] = PCM_CHANNEL_LFE;
        pcmChannel[6] = PCM_CHANNEL_CS;
        pcmChannel[7] = PCM_CHANNEL_LB;
        pcmChannel[8] = PCM_CHANNEL_RB;
        pcmChannel[9] = PCM_CHANNEL_TS;
        pcmChannel[10] = PCM_CHANNEL_TFC;
        pcmChannel[11] = PCM_CHANNEL_MS;
    } else if (numChannel == 14) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
        pcmChannel[3] = PCM_CHANNEL_LS;
        pcmChannel[4] = PCM_CHANNEL_RS;
        pcmChannel[5] = PCM_CHANNEL_LFE;
        pcmChannel[6] = PCM_CHANNEL_CS;
        pcmChannel[7] = PCM_CHANNEL_LB;
        pcmChannel[8] = PCM_CHANNEL_RB;
        pcmChannel[9] = PCM_CHANNEL_TS;
        pcmChannel[10] = PCM_CHANNEL_TFC;
        pcmChannel[11] = PCM_CHANNEL_MS;
        pcmChannel[12] = PCM_CHANNEL_FLC;
        pcmChannel[13] = PCM_CHANNEL_FRC;
    } else if (numChannel == 16) {
        pcmChannel[0] = PCM_CHANNEL_L;
        pcmChannel[1] = PCM_CHANNEL_R;
        pcmChannel[2] = PCM_CHANNEL_C;
        pcmChannel[3] = PCM_CHANNEL_LS;
        pcmChannel[4] = PCM_CHANNEL_RS;
        pcmChannel[5] = PCM_CHANNEL_LFE;
        pcmChannel[6] = PCM_CHANNEL_CS;
        pcmChannel[7] = PCM_CHANNEL_LB;
        pcmChannel[8] = PCM_CHANNEL_RB;
        pcmChannel[9] = PCM_CHANNEL_TS;
        pcmChannel[10] = PCM_CHANNEL_TFC;
        pcmChannel[11] = PCM_CHANNEL_MS;
        pcmChannel[12] = PCM_CHANNEL_FLC;
        pcmChannel[13] = PCM_CHANNEL_FRC;
        pcmChannel[14] = PCM_CHANNEL_RLC;
        pcmChannel[15] = PCM_CHANNEL_RRC;
    }
}

// Helper function to create AGM parameter payload with proper alignment
static uint8_t* create_agm_param_payload(size_t param_size, 
                                          size_t *payload_size_out, 
                                          size_t *pad_bytes_out)
{
    uint8_t* payload = NULL;
    size_t payloadSize = 0, padBytes = 0;
    
    // Calculate total payload size (header + parameter data)
    payloadSize = sizeof(struct apm_module_param_data_t) + param_size;
    
    // Calculate padding for 8-byte alignment
    padBytes = PADDING_8BYTE_ALIGN(payloadSize);
    
    // Allocate zeroed memory for payload + padding
    payload = (uint8_t*) calloc(1, payloadSize + padBytes);
    if (!payload) {
        return NULL;
    }
    
    // Return sizes via output parameters
    if (payload_size_out) {
        *payload_size_out = payloadSize;
    }
    if (pad_bytes_out) {
        *pad_bytes_out = padBytes;
    }
    
    return payload;
}

int configure_agm_mfc(char *frontend_name, unsigned int rate, unsigned int channels,
                  unsigned int bits, uint32_t miid)
{
    if (g_verbose)
        printf("---configure_agm_mfc\n");

    int ret = 0;
    struct apm_module_param_data_t* header = NULL;
    struct param_id_mfc_output_media_fmt_t *mfc_outMediaFmt;
    uint16_t* pcmChannel = NULL;
    uint8_t* payload = NULL;
    size_t payloadSize = 0, padBytes = 0, paramSize, paddedSize;

    /* set PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT */
    
    // Create payload container
    paramSize = sizeof(struct param_id_mfc_output_media_fmt_t) + 
                    sizeof(uint16_t)*channels;
    payload = create_agm_param_payload(paramSize, &payloadSize, &padBytes);
    if (!payload) {
        return -ENOMEM;
    }

    // Fill header
    header = (struct apm_module_param_data_t*)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT;
    header->error_code = 0x0;
    header->param_size = paramSize;

    // Fill actual param's components
    mfc_outMediaFmt = (struct param_id_mfc_output_media_fmt_t*)(payload +
               sizeof(struct apm_module_param_data_t));
    mfc_outMediaFmt->sampling_rate = rate;
    mfc_outMediaFmt->bit_width = bits;
    mfc_outMediaFmt->num_channels = channels;

    pcmChannel = (uint16_t*)(payload + sizeof(struct apm_module_param_data_t) +
                                       sizeof(struct param_id_mfc_output_media_fmt_t));
    populateChannelMap(pcmChannel, channels);
    
    paddedSize = payloadSize + padBytes;

    if (g_verbose) {
        printf("---\tpayload:\n");
        printf("---\t\theader->module_instance_id: 0x%X\n", header->module_instance_id);
        printf("---\t\theader->param_id: 0x%X (PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT)\n", header->param_id);
        printf("---\t\tmfc_outMediaFmt->sampling_rate: %d\n", rate);
        printf("---\t\tmfc_outMediaFmt->bit_width: %d\n", bits);
        printf("---\t\tmfc_outMediaFmt->num_channels: %d\n", channels);
    }

    ret = set_agm_param(frontend_name, (void *)payload, paddedSize);

    free(payload);
    return ret;
}

// sends PARAM_ID_HW_EP_FRAME_DURATION (operating block in us) to the hardware endpoint
// miid. allow_norm lets the firmware round the duration to whole samples. needs the
// custom ADSP firmware
static int send_agm_hw_ep_frame_duration(char *frontend_name, uint32_t miid, uint32_t duration_us,
                                         bool allow_norm)
{
    struct apm_module_param_data_t *header = NULL;
    struct param_id_hw_ep_frame_duration_t *frm_dur;
    uint8_t *payload = NULL;
    size_t payloadSize = 0, padBytes = 0, paramSize;
    int ret;

    paramSize = sizeof(struct param_id_hw_ep_frame_duration_t);
    payload = create_agm_param_payload(paramSize, &payloadSize, &padBytes);
    if (!payload)
        return -ENOMEM;

    header = (struct apm_module_param_data_t *)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_HW_EP_FRAME_DURATION;
    header->error_code = 0x0;
    header->param_size = paramSize;

    // with normalization the rounded duration must still be this one, so the firmware
    // lands on the same number of samples
    frm_dur = (struct param_id_hw_ep_frame_duration_t *)(payload + sizeof(struct apm_module_param_data_t));
    frm_dur->frame_duration_in_us = duration_us;
    frm_dur->allow_frame_duration_normalization = allow_norm ? 1 : 0;
    frm_dur->min_normalized_frame_dur_us = duration_us;
    frm_dur->max_normalized_frame_dur_us = duration_us;

    ret = set_agm_param(frontend_name, (void *)payload, payloadSize + padBytes);
    free(payload);
    return ret;
}

int configure_agm_dma_sink(char *frontend_name, unsigned int frame_size_fcr, uint32_t miid)
{
    if (g_verbose)
        printf("---configure_agm_dma_sink\n");

    int ret = 0;
    struct apm_module_param_data_t* header = NULL;
    struct param_id_hw_ep_frame_size_factor_t *dmaSink_frmSizeFcr;
    // struct param_id_hw_ep_mf_cfg_t *dmaSink_mfCfg;
    uint8_t* payload = NULL;
    size_t payloadSize = 0, padBytes = 0, paramSize, paddedSize;


    /* set PARAM_ID_HW_EP_FRAME_SIZE_FACTOR */
    
    paramSize = sizeof(struct param_id_hw_ep_frame_size_factor_t);
    payload = create_agm_param_payload(paramSize, &payloadSize, &padBytes);
    if (!payload) {
        return -ENOMEM;
    }

    // Fill header
    header = (struct apm_module_param_data_t*)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_HW_EP_FRAME_SIZE_FACTOR;
    header->error_code = 0x0;
    header->param_size = paramSize;

    dmaSink_frmSizeFcr = (struct param_id_hw_ep_frame_size_factor_t*)(payload +
               sizeof(struct apm_module_param_data_t));
    dmaSink_frmSizeFcr->frame_size_factor = frame_size_fcr;
    
    paddedSize = payloadSize + padBytes;

    if (g_verbose) {
        printf("---\tpayload:\n");
        printf("---\t\theader->module_instance_id: 0x%X\n", header->module_instance_id);
        printf("---\t\theader->param_id: 0x%X (PARAM_ID_HW_EP_FRAME_SIZE_FACTOR)\n", header->param_id);
        printf("---\t\tdmaSink_frmSizeFcr->frame_size_factor: %d\n", frame_size_fcr);
    }

    ret = set_agm_param(frontend_name, (void *)payload, paddedSize);

    free(payload);

    // if (ret != 0) {
    //     return ret;  // Exit early if first param fails
    // }


    // /* set PARAM_ID_HW_EP_MF_CFG */

    // paramSize = sizeof(struct param_id_hw_ep_mf_cfg_t);
    // payload = create_agm_param_payload(paramSize, &payloadSize, &padBytes);
    // if (!payload) {
    //     return -ENOMEM;
    // }

    // header = (struct apm_module_param_data_t*)payload;
    // header->module_instance_id = miid;
    // header->param_id = PARAM_ID_HW_EP_MF_CFG;
    // header->error_code = 0x0;
    // header->param_size = paramSize;

    // dmaSink_mfCfg = (struct param_id_hw_ep_mf_cfg_t*)(payload +
    //            sizeof(struct apm_module_param_data_t));
    // dmaSink_mfCfg->sample_rate  = 44100;
    // dmaSink_mfCfg->bit_width    = 32;
    // dmaSink_mfCfg->num_channels = 1;
    // dmaSink_mfCfg->data_format  = 1;

    // paddedSize = payloadSize + padBytes;

    // printf("---\tpayload:\n");
    // printf("---\t\theader->module_instance_id: 0x%X\n", header->module_instance_id);
    // printf("---\t\theader->param_id: 0x%X (PARAM_ID_HW_EP_MF_CFG)\n", header->param_id);
    // printf("---\t\tdmaSink_mfCfg->sample_rate:  %u\n", dmaSink_mfCfg->sample_rate);
    // printf("---\t\tdmaSink_mfCfg->bit_width:    %u\n", dmaSink_mfCfg->bit_width);
    // printf("---\t\tdmaSink_mfCfg->num_channels: %u\n", dmaSink_mfCfg->num_channels);
    // printf("---\t\tdmaSink_mfCfg->data_format:  %u\n", dmaSink_mfCfg->data_format);

    // ret = set_agm_param(frontend_name, (void *)payload, paddedSize);

    // free(payload);

    return ret;
}

// sets the block of the playback (module tagged DEVICE_HW_ENDPOINT_RX) or capture
// (DEVICE_HW_ENDPOINT_TX) hardware endpoint to period_frames. a block of whole ms goes as
// PARAM_ID_HW_EP_FRAME_SIZE_FACTOR, which any Codec DMA firmware takes; any other block as
// PARAM_ID_HW_EP_FRAME_DURATION (us), which needs the custom ADSP firmware. < 0 on error
int configure_agm_hw_ep_block(char *frontend_name, char *backend_name, unsigned int period_frames,
                              unsigned int rate, bool capture)
{
    uint32_t miid = 0, mid = 0;
    int ret;
    int tag = capture ? DEVICE_HW_ENDPOINT_TX : DEVICE_HW_ENDPOINT_RX;

    if (get_agm_module_iid(frontend_name, backend_name, tag, &miid, &mid) != 0) {
        fprintf(stderr, "hardware endpoint block: no module tagged %s\n", get_tag_name(tag));
        return -1;
    }

    // whole ms, the way the Codec DMA driver counts them: (rate / 1000) * factor samples
    unsigned int frames_per_ms = rate / 1000;
    if (frames_per_ms != 0 && period_frames % frames_per_ms == 0 &&
        period_frames / frames_per_ms >= 1 && period_frames / frames_per_ms <= 40) {
        ret = configure_agm_dma_sink(frontend_name, period_frames / frames_per_ms, miid);
        if (ret != 0)
            fprintf(stderr, "hardware endpoint block: frame size factor %u refused (%d)\n",
                    period_frames / frames_per_ms, ret);
        else if (g_verbose)
            printf("hardware endpoint block: %u frames = %u ms (frame size factor)\n",
                   period_frames, period_frames / frames_per_ms);
        return ret;
    }

    // anything else in us, to the nearest us; the firmware rounds it back to whole samples
    uint64_t frames_us = (uint64_t)period_frames * 1000000;
    uint32_t duration_us = (uint32_t)((frames_us + rate / 2) / rate);
    bool exact = (frames_us % rate) == 0;
    ret = send_agm_hw_ep_frame_duration(frontend_name, miid, duration_us, !exact);
    if (ret != 0)
        fprintf(stderr, "hardware endpoint block: a %u-frame block (%u us) was refused (%d); blocks "
                        "that are not whole ms need the custom ADSP firmware\n",
                period_frames, duration_us, ret);
    else if (g_verbose)
        printf("hardware endpoint block: %u frames = %u us%s (frame duration)\n",
               period_frames, duration_us, exact ? "" : ", rounded");
    return ret;
}

int set_agm_hw_ep_sync_start(char *frontend_name, char *backend_name, bool capture,
                             uint32_t group_id, uint32_t num_members, uint32_t align,
                             uint32_t sink_delay_us)
{
    int tag = capture ? DEVICE_HW_ENDPOINT_TX : DEVICE_HW_ENDPOINT_RX;
    uint32_t miid = 0, mid = 0;
    struct apm_module_param_data_t *header;
    struct param_id_codec_dma_sync_start_t *cfg;
    uint8_t *payload;
    size_t payloadSize = 0, padBytes = 0;
    int ret;

    if (get_agm_module_iid(frontend_name, backend_name, tag, &miid, &mid) != 0) {
        fprintf(stderr, "sync start: no module tagged %s\n", get_tag_name(tag));
        return -1;
    }

    // without an aligned start, the 8-byte payload every custom firmware takes
    bool aligned = group_id != 0 && align != HW_EP_SYNC_ALIGN_NONE;
    size_t cfg_size = aligned ? sizeof(*cfg) : 2 * sizeof(uint32_t);

    payload = create_agm_param_payload(cfg_size, &payloadSize, &padBytes);
    if (!payload)
        return -ENOMEM;

    header = (struct apm_module_param_data_t *)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_CODEC_DMA_SYNC_START;
    header->error_code = 0x0;
    header->param_size = cfg_size;

    cfg = (struct param_id_codec_dma_sync_start_t *)(payload + sizeof(struct apm_module_param_data_t));
    cfg->group_id = group_id;
    cfg->num_members = num_members;
    if (aligned) {
        cfg->align = align;
        cfg->sink_delay_us = sink_delay_us;
    }

    ret = set_agm_param(frontend_name, (void *)payload, payloadSize + padBytes);
    free(payload);

    if (ret != 0)
        fprintf(stderr, "sync start: %s (module 0x%X) refused group %u (%d); needs the custom "
                        "Codec DMA firmware\n", get_tag_name(tag), miid, group_id, ret);
    else if (g_verbose && aligned)
        printf("sync start: %s (module 0x%X) in group %u of %u, aligned start, playback %u us "
               "after the capture DMA's first word\n",
               get_tag_name(tag), miid, group_id, num_members, sink_delay_us);
    else if (g_verbose)
        printf("sync start: %s (module 0x%X) in group %u of %u\n",
               get_tag_name(tag), miid, group_id, num_members);
    return ret;
}

int get_agm_hw_ep_start_status(char *frontend_name, char *backend_name, bool capture,
                               struct hw_ep_start_status *status)
{
    int tag = capture ? DEVICE_HW_ENDPOINT_TX : DEVICE_HW_ENDPOINT_RX;
    uint32_t miid = 0, mid = 0;
    struct apm_module_param_data_t *header;
    struct param_id_codec_dma_start_status_t *st;
    uint8_t *payload;
    size_t payloadSize = 0, padBytes = 0;
    int ret;

    if (get_agm_module_iid(frontend_name, backend_name, tag, &miid, &mid) != 0) {
        fprintf(stderr, "start status: no module tagged %s\n", get_tag_name(tag));
        return -1;
    }

    payload = create_agm_param_payload(sizeof(*st), &payloadSize, &padBytes);
    if (!payload)
        return -ENOMEM;

    header = (struct apm_module_param_data_t *)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_CODEC_DMA_START_STATUS;
    header->error_code = 0x0;
    header->param_size = sizeof(*st);

    ret = get_agm_param(frontend_name, (void *)payload, payloadSize + padBytes);
    header = (struct apm_module_param_data_t *)payload;
    if (ret == 0 && (header->error_code != 0 || header->param_size < sizeof(*st)))
        ret = -EINVAL;
    if (ret != 0) {
        fprintf(stderr, "start status: %s (module 0x%X) did not answer (%d); needs the custom "
                        "Codec DMA firmware\n", get_tag_name(tag), miid, ret);
        free(payload);
        return ret;
    }

    st = (struct param_id_codec_dma_start_status_t *)(payload + sizeof(struct apm_module_param_data_t));
    status->sync_group_id = st->sync_group_id;
    status->intf_enable_ts_us = ((uint64_t)st->intf_enable_ts_msw << 32) | st->intf_enable_ts_lsw;
    status->group_enable_spread_us = st->group_enable_spread_us;
    status->first_intr_ts_valid = st->first_intr_ts_valid != 0;
    status->first_intr_ts_us = ((uint64_t)st->first_intr_ts_msw << 32) | st->first_intr_ts_lsw;
    status->fifo_err_cnt = st->fifo_err_cnt;
    status->bus_err_cnt = st->bus_err_cnt;

    free(payload);
    return 0;
}

int set_agm_hw_ep_cpu_buffer(char *frontend_name, char *backend_name, bool capture, bool enable,
                             uint32_t watermark)
{
    int tag = capture ? DEVICE_HW_ENDPOINT_TX : DEVICE_HW_ENDPOINT_RX;
    uint32_t miid = 0, mid = 0;
    struct apm_module_param_data_t *header;
    struct param_id_codec_dma_cpu_buffer_t *cfg;
    uint8_t *payload;
    size_t payloadSize = 0, padBytes = 0;
    int ret;

    if (get_agm_module_iid(frontend_name, backend_name, tag, &miid, &mid) != 0) {
        fprintf(stderr, "CPU buffer: no module tagged %s\n", get_tag_name(tag));
        return -1;
    }

    payload = create_agm_param_payload(sizeof(*cfg), &payloadSize, &padBytes);
    if (!payload)
        return -ENOMEM;

    header = (struct apm_module_param_data_t *)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_CODEC_DMA_CPU_BUFFER;
    header->error_code = 0x0;
    header->param_size = sizeof(*cfg);

    cfg = (struct param_id_codec_dma_cpu_buffer_t *)(payload + sizeof(struct apm_module_param_data_t));
    cfg->enable = enable ? 1 : 0;
    cfg->watermark = watermark;

    ret = set_agm_param(frontend_name, (void *)payload, payloadSize + padBytes);
    free(payload);

    if (ret != 0)
        fprintf(stderr, "CPU buffer: %s (module 0x%X) refused CPU-buffer mode (%d); needs the "
                        "custom ADSP firmware\n", get_tag_name(tag), miid, ret);
    else if (g_verbose)
        printf("CPU buffer: %s (module 0x%X) %s\n", get_tag_name(tag), miid, enable ? "on" : "off");
    return ret;
}

int get_agm_hw_ep_cpu_buffer(char *frontend_name, char *backend_name, bool capture,
                             struct hw_ep_cpu_buffer *info)
{
    int tag = capture ? DEVICE_HW_ENDPOINT_TX : DEVICE_HW_ENDPOINT_RX;
    uint32_t miid = 0, mid = 0;
    struct apm_module_param_data_t *header;
    struct param_id_codec_dma_cpu_buffer_t *st;
    uint8_t *payload;
    size_t payloadSize = 0, padBytes = 0;
    int ret;

    if (get_agm_module_iid(frontend_name, backend_name, tag, &miid, &mid) != 0) {
        fprintf(stderr, "CPU buffer: no module tagged %s\n", get_tag_name(tag));
        return -1;
    }

    payload = create_agm_param_payload(sizeof(*st), &payloadSize, &padBytes);
    if (!payload)
        return -ENOMEM;

    header = (struct apm_module_param_data_t *)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_CODEC_DMA_CPU_BUFFER;
    header->error_code = 0x0;
    header->param_size = sizeof(*st);

    ret = get_agm_param(frontend_name, (void *)payload, payloadSize + padBytes);
    header = (struct apm_module_param_data_t *)payload;
    if (ret == 0 && (header->error_code != 0 || header->param_size < sizeof(*st)))
        ret = -EINVAL;
    if (ret != 0) {
        fprintf(stderr, "CPU buffer: %s (module 0x%X) did not answer (%d); needs the custom "
                        "Codec DMA firmware\n", get_tag_name(tag), miid, ret);
        free(payload);
        return ret;
    }

    st = (struct param_id_codec_dma_cpu_buffer_t *)(payload + sizeof(struct apm_module_param_data_t));
    info->active = st->active != 0;
    info->buffer_addr = st->buffer_addr;
    info->buffer_size = st->buffer_size;
    info->num_periods = st->num_periods;
    info->period_size = st->period_size;
    info->bytes_per_sample = st->bytes_per_sample;
    info->num_channels = st->num_channels;
    info->regs_addr = st->regs_addr;
    info->dma_type = st->dma_type;
    info->dma_idx = st->dma_idx;
    info->watermark = st->watermark;
    info->bit_width = st->bit_width;
    info->data_align = st->data_align;

    free(payload);
    return 0;
}

int configure_agm_alsa_sink(char *frontend_name, unsigned int card_id, unsigned int device_id,
                            unsigned int period_cnt, unsigned int frame_size_fcr, uint32_t miid)
{
    if (g_verbose)
        printf("---configure_agm_alsa_sink\n");

    int ret = 0;
    struct apm_module_param_data_t* header = NULL;
    struct param_id_alsa_device_intf_cfg_t *alsaSink_devIntfCfg;
    struct param_id_hw_ep_frame_size_factor_t *alsaSink_frmSizeFcr;
    uint8_t* payload = NULL;
    size_t payloadSize = 0, padBytes = 0, paramSize, paddedSize;


    /* set PARAM_ID_ALSA_DEVICE_INTF_CFG */

    // Create payload container
    paramSize =  sizeof(struct param_id_alsa_device_intf_cfg_t);
    payload = create_agm_param_payload(paramSize, &payloadSize, &padBytes);
    if (!payload) {
        return -ENOMEM;
    }

    // Fill header
    header = (struct apm_module_param_data_t*)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_ALSA_DEVICE_INTF_CFG;
    header->error_code = 0x0;
    header->param_size = paramSize;

    // Fill actual param's components
    alsaSink_devIntfCfg = (struct param_id_alsa_device_intf_cfg_t*)(payload +
               sizeof(struct apm_module_param_data_t));
    alsaSink_devIntfCfg->card_id = card_id;
    alsaSink_devIntfCfg->device_id = device_id;
    alsaSink_devIntfCfg->period_count = period_cnt;
    alsaSink_devIntfCfg->start_threshold = 0;    // auto
    alsaSink_devIntfCfg->stop_threshold = 0;     // auto
    alsaSink_devIntfCfg->silence_threshold = 0;  // auto
    
    paddedSize = payloadSize + padBytes;

    if (g_verbose) {
        printf("---\tpayload:\n");
        printf("---\t\theader->module_instance_id: 0x%X\n", header->module_instance_id);
        printf("---\t\theader->param_id: 0x%X (PARAM_ID_ALSA_DEVICE_INTF_CFG)\n", header->param_id);
        printf("---\t\talsaSink_devIntfCfg->card_id: %d\n", card_id);
        printf("---\t\talsaSink_devIntfCfg->device_id: %d\n", device_id);
        printf("---\t\talsaSink_devIntfCfg->period_count: %d\n", period_cnt);
        printf("---\t\talsaSink_devIntfCfg->start_threshold: %d\n", 0);
        printf("---\t\talsaSink_devIntfCfg->stop_threshold: %d\n", 0);
        printf("---\t\talsaSink_devIntfCfg->silence_threshold: %d\n", 0);
    }

    ret = set_agm_param(frontend_name, (void *)payload, paddedSize);

    free(payload);

    if (ret != 0) {
        return ret;  // Exit early if first param fails
    }


    /* set PARAM_ID_HW_EP_FRAME_SIZE_FACTOR */

    paramSize = sizeof(struct param_id_hw_ep_frame_size_factor_t);
    payload = create_agm_param_payload(paramSize, &payloadSize, &padBytes);
    if (!payload) {
        return -ENOMEM;
    }

    // Fill header
    header = (struct apm_module_param_data_t*)payload;
    header->module_instance_id = miid;
    header->param_id = PARAM_ID_HW_EP_FRAME_SIZE_FACTOR;
    header->error_code = 0x0;
    header->param_size = paramSize;

    alsaSink_frmSizeFcr = (struct param_id_hw_ep_frame_size_factor_t*)(payload +
               sizeof(struct apm_module_param_data_t));
    alsaSink_frmSizeFcr->frame_size_factor = frame_size_fcr;
    
    paddedSize = payloadSize + padBytes;

    if (g_verbose) {
        printf("---\tpayload:\n");
        printf("---\t\theader->module_instance_id: 0x%X\n", header->module_instance_id);
        printf("---\t\theader->param_id: 0x%X (PARAM_ID_HW_EP_FRAME_SIZE_FACTOR)\n", header->param_id);
        printf("---\t\talsaSink_frmSizeFcr->frame_size_factor: %d\n", frame_size_fcr);
    }

    ret = set_agm_param(frontend_name, (void *)payload, paddedSize);

    free(payload);

    return ret;
}

int inspect_agm_mfc(char *frontend_name, uint32_t miid)
{
    if (g_verbose)
        printf("---inspect_agm_mfc\n");

    int ret = 0;
    struct apm_module_param_data_t *get_header = NULL;
    struct param_id_mfc_output_media_fmt_t *mfc_fmt = NULL;
    uint8_t *get_payload = NULL;
    size_t get_paramSize, get_payloadSize = 0, get_padBytes = 0, get_paddedSize;

    /* get PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT */
    get_paramSize = sizeof(struct param_id_mfc_output_media_fmt_t) + sizeof(uint16_t) * 16;
    get_payload = create_agm_param_payload(get_paramSize, &get_payloadSize, &get_padBytes);
    if (!get_payload) {
        return -ENOMEM;
    }

    get_header = (struct apm_module_param_data_t *)get_payload;
    get_header->module_instance_id = miid;
    get_header->param_id            = PARAM_ID_MFC_OUTPUT_MEDIA_FORMAT;
    get_header->error_code          = 0x0;
    get_header->param_size          = get_paramSize;

    get_paddedSize = get_payloadSize + get_padBytes;

    ret = get_agm_param(frontend_name, (void *)get_payload, get_paddedSize);
    if (ret == 0 && g_verbose) {
        get_header = (struct apm_module_param_data_t *)get_payload;
        printf("---\tresponse header:\n");
        printf("---\t\tmodule_instance_id: 0x%X\n", get_header->module_instance_id);
        printf("---\t\tparam_id:           0x%X\n", get_header->param_id);
        printf("---\t\tparam_size:         %u\n",   get_header->param_size);
        printf("---\t\terror_code:         0x%X\n", get_header->error_code);

        if (get_header->error_code == 0 && get_header->param_size > 0) {
            mfc_fmt = (struct param_id_mfc_output_media_fmt_t *)(get_payload +
                        sizeof(struct apm_module_param_data_t));
            printf("---\tPARAM_ID_MFC_OUTPUT_MEDIA_FORMAT:\n");
            printf("---\t\tsampling_rate: %d\n", mfc_fmt->sampling_rate);
            printf("---\t\tbit_width:     %d\n", mfc_fmt->bit_width);
            printf("---\t\tnum_channels:  %d\n", mfc_fmt->num_channels);
        } else {
            printf("---\tget failed: error_code=0x%X, param_size=%u\n",
                get_header->error_code, get_header->param_size);
        }
    }

    free(get_payload);

    return ret;
}

int inspect_agm_dma_sink(char *frontend_name, uint32_t miid)
{
    if (g_verbose)
        printf("---inspect_agm_dma_sink\n");

    int ret = 0;
    
    
    /* get PARAM_ID_HW_EP_FRAME_SIZE_FACTOR */
    {
        struct apm_module_param_data_t *get_header = NULL;
        struct param_id_hw_ep_frame_size_factor_t *fsf = NULL;
        uint8_t *get_payload = NULL;
        size_t get_paramSize, get_payloadSize = 0, get_padBytes = 0, get_paddedSize;

        get_paramSize = sizeof(struct param_id_hw_ep_frame_size_factor_t);
        get_payload = create_agm_param_payload(get_paramSize, &get_payloadSize, &get_padBytes);
        if (!get_payload) {
            return -ENOMEM;
        }

        get_header = (struct apm_module_param_data_t *)get_payload;
        get_header->module_instance_id = miid;
        get_header->param_id            = PARAM_ID_HW_EP_FRAME_SIZE_FACTOR;
        get_header->error_code          = 0x0;
        get_header->param_size          = get_paramSize;

        get_paddedSize = get_payloadSize + get_padBytes;

        ret = get_agm_param(frontend_name, (void *)get_payload, get_paddedSize);
        if (ret == 0 && g_verbose) {
            get_header = (struct apm_module_param_data_t *)get_payload;
            printf("---\tresponse header (FRAME_SIZE_FACTOR):\n");
            printf("---\t\tmodule_instance_id: 0x%X\n", get_header->module_instance_id);
            printf("---\t\tparam_id:           0x%X\n", get_header->param_id);
            printf("---\t\tparam_size:         %u\n",   get_header->param_size);
            printf("---\t\terror_code:         0x%X\n", get_header->error_code);

            if (get_header->error_code == 0 && get_header->param_size > 0) {
                fsf = (struct param_id_hw_ep_frame_size_factor_t *)(get_payload +
                       sizeof(struct apm_module_param_data_t));
                printf("---\tPARAM_ID_HW_EP_FRAME_SIZE_FACTOR:\n");
                printf("---\t\tframe_size_factor: %d\n", fsf->frame_size_factor);
            } else {
                printf("---\tget failed: error_code=0x%X, param_size=%u\n",
                       get_header->error_code, get_header->param_size);
            }
        }

        free(get_payload);
    }


    /* get PARAM_ID_HW_EP_MF_CFG */
    {
        struct apm_module_param_data_t *get_header = NULL;
        struct param_id_hw_ep_mf_cfg_t *mf_cfg = NULL;
        uint8_t *get_payload = NULL;
        size_t get_paramSize, get_payloadSize = 0, get_padBytes = 0, get_paddedSize;

        get_paramSize = sizeof(struct param_id_hw_ep_mf_cfg_t);
        get_payload = create_agm_param_payload(get_paramSize, &get_payloadSize, &get_padBytes);
        if (!get_payload) {
            return -ENOMEM;
        }

        get_header = (struct apm_module_param_data_t *)get_payload;
        get_header->module_instance_id = miid;
        get_header->param_id            = PARAM_ID_HW_EP_MF_CFG;
        get_header->error_code          = 0x0;
        get_header->param_size          = get_paramSize;

        get_paddedSize = get_payloadSize + get_padBytes;

        // Issues the get request and reads the response into the same buffer.
        ret = get_agm_param(frontend_name, (void *)get_payload, get_paddedSize);
        if (ret == 0 && g_verbose) {
            get_header = (struct apm_module_param_data_t *)get_payload;
            printf("---\tresponse header:\n");
            printf("---\t\tmodule_instance_id: 0x%X\n", get_header->module_instance_id);
            printf("---\t\tparam_id:           0x%X\n", get_header->param_id);
            printf("---\t\tparam_size:         %u\n",   get_header->param_size);
            printf("---\t\terror_code:         0x%X\n", get_header->error_code);

            if (get_header->error_code == 0 && get_header->param_size > 0) {
                mf_cfg = (struct param_id_hw_ep_mf_cfg_t *)(get_payload +
                        sizeof(struct apm_module_param_data_t));
                printf("---\tPARAM_ID_HW_EP_MF_CFG:\n");
                printf("---\t\tsample_rate:  0x%08X (%u)\n", mf_cfg->sample_rate, mf_cfg->sample_rate);
                printf("---\t\tbit_width:    0x%04X (%u)\n", mf_cfg->bit_width, mf_cfg->bit_width);
                printf("---\t\tnum_channels: 0x%04X (%u)\n", mf_cfg->num_channels, mf_cfg->num_channels);
                printf("---\t\tdata_format:  0x%08X\n", mf_cfg->data_format);
            } else {
                printf("---\tget failed: error_code=0x%X, param_size=%u\n",
                    get_header->error_code, get_header->param_size);
            }
        }

        free(get_payload);
    }


    return ret;
}









// open the mixer on the virtual card; the per-direction graphs are built later by
// setup_agm_mixer_graph()
int init_agm_mixer(unsigned int virtual_card)
{
    g_mixer = mixer_open(virtual_card);
    if (!g_mixer) {
        if (g_verbose)
            printf("Failed to open mixer\n");
        return -1;
    }
    return 0;
}

// build and connect one direction's graph (frontend<->backend), recording its
// endpoint info in g_endpoints so cleanup_agm_mixer can tear it down. requires
// the mixer to be open (init_agm_mixer) first. called once per active direction.
int setup_agm_mixer_graph(char *frontend_name, char *backend_name, const char *backend_xml,
                          struct agm_key_value stream_kv, struct agm_key_value instance_kv,
                          struct agm_key_value streampp_kv, struct agm_key_value devicepp_kv,
                          struct agm_key_value device_kv)
{
    struct agm_key_value *graph_kv = NULL;
    int num_graph_kv = 0;
    int idx = 0;
    int ret = 0;
    char *fe = NULL;
    char *be = NULL;
    struct device_config backend_config;

    if (!g_mixer) {
        if (g_verbose)
            printf("Mixer not open; call init_agm_mixer() first\n");
        return -1;
    }
    if (g_num_endpoints >= AGM_MAX_ENDPOINTS) {
        if (g_verbose)
            printf("Too many graphs set up (max %d)\n", AGM_MAX_ENDPOINTS);
        return -1;
    }

    fe = strdup(frontend_name);
    be = strdup(backend_name);

    // retrieve standard configuration of backend card
    if (get_backend_config(backend_xml, be, &backend_config)) {
        if (g_verbose)
            printf("Invalid backend card, entry not found for: %s\n", be);
        ret = -1;
        goto done;
    }
    if (backend_config.format != PCM_FORMAT_INVALID) {
        // format is optional, but if provided let's make sure that the num of bits matches the format!
        backend_config.bits = format_to_signed_pcm_bits(backend_config.format); // inverse of signed_pcm_bits_to_format()
    }

    // intialize backend via mixer with its standard configuration
    if (set_agm_backend_config(be, &backend_config)) {
        if (g_verbose)
            printf("Failed to configure backend %s\n", be);
        ret = -1;
        goto done;
    }
    if (g_verbose)
        printf("\n");


    // let's build the graph!

    // Count non-zero key-value pairs
    if (stream_kv.value != 0)
        num_graph_kv++;
    if (instance_kv.value != 0)
        num_graph_kv++;
    if (streampp_kv.value != 0)
        num_graph_kv++;
    if (devicepp_kv.value != 0)
        num_graph_kv++;
    if (device_kv.value != 0)
        num_graph_kv++;

    // Allocate array if we have any non-zero values
    if (num_graph_kv == 0) {
        if (g_verbose)
            printf("Empty graph key-value vector, no use case can be loaded\n");
        ret = -1;
        goto done;
    }

    graph_kv = (struct agm_key_value *)calloc(num_graph_kv, sizeof(struct agm_key_value));
    if (!graph_kv) {
        fprintf(stderr, "Failed to allocate memory for graph_kv array\n");
        ret = -ENOMEM;
        goto done;
    }

    // Copy non-zero key-value pairs to the array
    if (stream_kv.value != 0) {
        graph_kv[idx].key = stream_kv.key;
        graph_kv[idx].value = stream_kv.value;
        idx++;
    }
    if (instance_kv.value != 0) {
        graph_kv[idx].key = instance_kv.key;
        graph_kv[idx].value = instance_kv.value;
        idx++;
    }
    if (streampp_kv.value != 0) {
        graph_kv[idx].key = streampp_kv.key;
        graph_kv[idx].value = streampp_kv.value;
        idx++;
    }
    if (devicepp_kv.value != 0) {
        graph_kv[idx].key = devicepp_kv.key;
        graph_kv[idx].value = devicepp_kv.value;
        idx++;
    }
    if (device_kv.value != 0) {
        graph_kv[idx].key = device_kv.key;
        graph_kv[idx].value = device_kv.value;
        idx++;
    }

    // build graph
    if (set_agm_graph(fe, graph_kv, num_graph_kv)) {
        if (g_verbose)
            printf("Failed to build graph for use case\n");
        ret = -1;
        goto done;
    }

    // connect frontend and backend to graph
    if (connect_agm_frontend_to_backend(fe, be, true)) {
        if (g_verbose)
            printf("Failed to connect pcm to audio interface\n");
        ret = -1;
        goto done;
    }
    if (g_verbose)
        printf("\n");

    // commit: ownership of fe/be transfers to g_endpoints
    g_endpoints[g_num_endpoints].frontend_name = fe;
    g_endpoints[g_num_endpoints].backend_name = be;
    g_endpoints[g_num_endpoints].backend_config = backend_config;
    g_num_endpoints++;
    fe = NULL;
    be = NULL;

done:
    free(graph_kv);
    free(fe); // freed only if not committed above
    free(be);
    return ret;
}



static bool is_alsa_pcm_open(unsigned int card_id, unsigned int device_id)
{
    char path[64];
    char line[64];

    snprintf(path, sizeof(path), "/proc/asound/card%u/pcm%up/sub0/status", card_id, device_id);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;

    bool open = false;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "state:", 6) == 0) {
            open = strstr(line, "closed") == NULL;
            break;
        }
    }

    fclose(f);
    return open;
}

// LEGACY / currently unused: kept as the reference for per-direction (RX/TX)
// endpoint configuration to be reintroduced later. Operates on the playback
// endpoint (g_endpoints[0]); RX-hardcoded.
int configure_agm_modules(unsigned int physical_card, unsigned int physical_device, unsigned int period_count,
                         unsigned int frame_size_fcr)
{
    uint32_t miid = 0;
    uint32_t mid = 0;

    // retrieve the instance id of the PSPD MFC module...
    if (get_agm_module_iid(g_endpoints[0].frontend_name, g_endpoints[0].backend_name, PER_STREAM_PER_DEVICE_MFC, &miid, &mid) == 0) {
        if (g_verbose)
            printf("\n");
        // ...and use it to configure one of its params
        if (configure_agm_mfc(g_endpoints[0].frontend_name, g_endpoints[0].backend_config.rate,
                              g_endpoints[0].backend_config.ch, g_endpoints[0].backend_config.bits, miid)) {
            if (g_verbose)
                printf("Failed to configure pspd mfc\n");
            return -1;
        }
    }
    else {
        if (g_verbose)
            printf("MFC not present in this graph\n");
        //return -1; //VIC we can live without an MFC module
    }
    if (g_verbose)
        printf("\n");


    // same with the device hardware endpoint rx (sink) module found in the device subgraph...
    // skip if the physical PCM is already open by another instance (can only be configured once, before pcm_start)
    if (!is_alsa_pcm_open(physical_card, physical_device)) {
        if (get_agm_module_iid(g_endpoints[0].frontend_name, g_endpoints[0].backend_name, DEVICE_HW_ENDPOINT_RX, &miid, &mid) == 0) {
            if (g_verbose)
                printf("\n");

            // different configurations for different sink modules
            if(mid == MODULE_ID_CODEC_DMA_SINK)  {
                if (configure_agm_dma_sink(g_endpoints[0].frontend_name, frame_size_fcr, miid)) {
                    if (g_verbose)
                        printf("Failed to configure Coced DMA Sink\n");
                    return -1;
                }
            }
            // if the module is Alsa Device Sink
            else if(mid == MODULE_ID_ALSA_DEVICE_SINK) {
                // ...we configure two of its params
                if (configure_agm_alsa_sink(g_endpoints[0].frontend_name, physical_card, physical_device,
                                            period_count, frame_size_fcr, miid)) {
                    if (g_verbose)
                        printf("Failed to configure Alsa Device Sink\n");
                    return -1;
                }
            }
        }
        else {
            if (g_verbose)
                printf("Device Hardware Endpoint Rx not present in this graph!\n");
            return -1; //VIC a module tagged as DEVICE_HW_ENDPOINT_RX is absolutely needed for playback
        }
    }
    else {
        if (g_verbose)
            printf("Skipping Hardware Endpoint Rx configuration: physical PCM %u:%u already open\n", physical_card, physical_device);
    }
    if (g_verbose)
        printf("\n");


    return 0;
}

// LEGACY / currently unused: reference for per-direction inspection. Operates on
// the playback endpoint (g_endpoints[0]); RX-hardcoded.
int inspect_agm_modules()
{
    uint32_t miid = 0;
    uint32_t mid = 0;

    // retrieve the instance id of the PSPD MFC module...
    if (get_agm_module_iid(g_endpoints[0].frontend_name, g_endpoints[0].backend_name, PER_STREAM_PER_DEVICE_MFC, &miid, &mid) == 0) {
        if (g_verbose)
            printf("\n");
        if (inspect_agm_mfc(g_endpoints[0].frontend_name, miid)) {
            if (g_verbose)
                printf("Failed to configure pspd mfc\n");
            return -1;
        }
    }
    else {
        if (g_verbose)
            printf("MFC not present in this graph\n");
        //return -1; //VIC we can live without an MFC module
    }
    if (g_verbose)
        printf("\n");


    // same with the device hardware endpoint rx (sink) module found in the device subgraph...
    if (get_agm_module_iid(g_endpoints[0].frontend_name, g_endpoints[0].backend_name, DEVICE_HW_ENDPOINT_RX, &miid, &mid) == 0) {
        if (g_verbose)
            printf("\n");
        if(mid == MODULE_ID_CODEC_DMA_SINK) {
            // ...and use it to configure one of its params
            if (inspect_agm_dma_sink(g_endpoints[0].frontend_name, miid)) {
                if (g_verbose)
                    printf("Failed to inspect Coced DMA Sink\n");
                return -1;
            }
        }
        else {
            return 0; //VIC for now we don't inspect anything else
        }
    }
    else {
        if (g_verbose)
            printf("Device Hardware Endpoint Rx not present in this graph!\n");
        return -1; //VIC a module tagged as DEVICE_HW_ENDPOINT_RX is absolutely needed for playback
    }
    if (g_verbose)
        printf("\n");
 
    return 0;
}

void cleanup_agm_mixer(void)
{
    if (g_mixer != NULL) {
        // disconnect every direction's frontend/backend, then close the shared mixer
        for (int d = 0; d < g_num_endpoints; d++)
            connect_agm_frontend_to_backend(g_endpoints[d].frontend_name,
                                            g_endpoints[d].backend_name, false);
        mixer_close(g_mixer);
        g_mixer = NULL;
    }

    for (int d = 0; d < g_num_endpoints; d++) {
        free(g_endpoints[d].frontend_name);
        free(g_endpoints[d].backend_name);
        g_endpoints[d].frontend_name = NULL;
        g_endpoints[d].backend_name = NULL;
    }
    g_num_endpoints = 0;
}