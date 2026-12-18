/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// nam: loops a clean guitar recording through a Neural Amp Modeler (NAM)
// WaveNet model and copies the result to every output channel.
//
// NeuralAmpModelerCore loads the .nam file and runs the model on a whole
// period per call (the model is purely convolutional, with no recurrence).
//
// Model: Full Rig Peavey 5150 No boost Mesa OS SM57
// Source: TONE3000 (https://www.tone3000.com)
// NAM models are not bundled with the source: download the model and copy it
// into the current working directory you launch the engine from.
//
// This code example uses this sound from freesound:
// Clean Electric Guitar by guitarman213 -- https://freesound.org/s/715794/ -- License: Creative Commons 0
// the original file has been normalized, exported as a mono track and
// resampled at 48 kHz
//
// Both files are expected in the current working directory you launch the
// engine from (not necessarily the executable's own directory -- see
// kInputFile and kModelFile below).

#include "render.h"
#include "AudioFile.h"
#include "NAM/get_dsp.h"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <vector>

// the guitar recording has to have the same sample rate as the project!
static const char *kInputFile = "715794__guitarman213__clean-electric-guitar_mono_norm_48k.wav";
static const char *kModelFile = "Full Rig Peavey 5150 No boost Mesa OS SM57 - jp_is_out_of_tune.nam";

static const float kVolume = 0.75f;

static std::vector<float> sampleBuffer;
static unsigned int readPos = 0;

static std::unique_ptr<nam::DSP> model;

// one period of NAM input and output, in NAM's own sample type
static std::vector<NAM_SAMPLE> inputBuffer;
static std::vector<NAM_SAMPLE> outputBuffer;

int setup(struct audio_ctx *ctx, void *user_data)
{
    sampleBuffer = AudioFileUtilities::loadMono(kInputFile);
    if (sampleBuffer.empty()) {
        fprintf(stderr, "nam: failed to load audio file '%s' (expected in the current working directory)\n", kInputFile);
        return -1;
    }

    readPos = 0;

    // get_dsp throws if the file is missing or malformed
    try {
        model = nam::get_dsp(std::filesystem::path(kModelFile));
    } catch (const std::exception &e) {
        fprintf(stderr, "nam: failed to load model '%s': %s\n", kModelFile, e.what());
        return -1;
    }
    if (model == nullptr) {
        fprintf(stderr, "nam: failed to load model '%s'\n", kModelFile);
        return -1;
    }

    // size the model's internal buffers for one period; Reset() also
    // prewarms the model, so its state settles before the first real block
    model->Reset(ctx->sample_rate, ctx->period_size);

    inputBuffer.assign(ctx->period_size, 0);
    outputBuffer.assign(ctx->period_size, 0);

    printf("nam: loaded '%s' (%zu frames)\n", kInputFile, sampleBuffer.size());
    printf("nam: loaded model '%s' (%u Hz, %u-frame periods)\n", kModelFile, ctx->sample_rate, ctx->period_size);

    return 0;
}

void render(struct audio_ctx *ctx, void *user_data)
{
    unsigned int pos = readPos;
    unsigned int size = (unsigned int)sampleBuffer.size();

    for (unsigned int n = 0; n < ctx->period_size; n++) {
        inputBuffer[n] = sampleBuffer[pos];
        if (++pos == size)
            pos = 0;
    }

    readPos = pos;

    // NAM takes one buffer per channel; the model is mono
    NAM_SAMPLE *in = inputBuffer.data();
    NAM_SAMPLE *out = outputBuffer.data();
    model->process(&in, &out, ctx->period_size);

    for (unsigned int n = 0; n < ctx->period_size; n++) {
        float sample = (float)outputBuffer[n] * kVolume;

        for (unsigned int c = 0; c < ctx->channels; c++)
            ctx->audio_out[n * ctx->channels + c] = sample;
    }
}

void cleanup(struct audio_ctx *ctx, void *user_data)
{
    model.reset();
}
