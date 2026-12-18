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
// The model isn't loaded from a fixed path in the source -- it's passed at
// runtime with --nam-model, so one build runs any NAM model:
//
//   ./ar_audioengine [engine options] --nam-model <file.nam> [--nam-size <0..1>]
//
// A slimmable model, such as an A2 file that holds an A2-Lite and an A2-Full
// submodel, runs its largest size unless --nam-size picks a smaller one
// (0 is the smallest, 1 the largest).
//
// NAM models are not bundled with the source: download one, for example
// "Full Rig Peavey 5150 No boost Mesa OS SM57" from TONE3000
// (https://www.tone3000.com), and copy it to the device.
//
// This code example uses this sound from freesound:
// Clean Electric Guitar by guitarman213 -- https://freesound.org/s/715794/ -- License: Creative Commons 0
// the original file has been normalized, exported as a mono track and
// resampled at 48 kHz
//
// The audio file is expected in the current working directory you launch
// the engine from (not necessarily the executable's own directory -- see
// kInputFile below).

#include "render.h"
#include "AudioFile.h"
#include "NAM/get_dsp.h"
#include "NAM/slimmable.h"
#include "optparse.h"

#include <cstdio>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// the guitar recording has to have the same sample rate as the project!
static const char *kInputFile = "715794__guitarman213__clean-electric-guitar_mono_norm_48k.wav";

static const float kVolume = 0.75f;

// set by --nam-model
static std::string modelPath;
// set by --nam-size; negative when not given
static double modelSize = -1.0;

static std::vector<float> sampleBuffer;
static unsigned int readPos = 0;

static std::unique_ptr<nam::DSP> model;

// one period of NAM input and output, in NAM's own sample type
static std::vector<NAM_SAMPLE> inputBuffer;
static std::vector<NAM_SAMPLE> outputBuffer;

static void printUsage()
{
    fprintf(stderr, "nam: usage: ar_audioengine [engine options] --nam-model <file.nam> [--nam-size <0..1>]\n");
}

// parse the arguments the engine forwards to the project. returns 0 on
// success, -1 on error. the engine has already opened the PCMs when setup()
// runs, so errors are returned to it (it then closes them) instead of exiting.
static int processCommandLine(char **argv)
{
    // long-only option ids: start past the ASCII range so optparse treats them as
    // long-form only, i.e. there are no single-char short options
    // short-form may easily clash with the many arguments dealt with by main
    enum {
        OPT_NAM_MODEL = 256,
        OPT_NAM_SIZE,
    };

    int c;
    struct optparse opts;
    struct optparse_long long_options[] = {
        {"nam-model", OPT_NAM_MODEL, OPTPARSE_REQUIRED},
        {"nam-size", OPT_NAM_SIZE, OPTPARSE_REQUIRED},
        {0, 0, OPTPARSE_NONE}};

    optparse_init(&opts, argv);
    while ((c = optparse_long(&opts, long_options, NULL)) != -1) {
        switch (c) {
        case OPT_NAM_MODEL:
            modelPath = opts.optarg;
            break;
        case OPT_NAM_SIZE:
            if (sscanf(opts.optarg, "%lf", &modelSize) != 1 || modelSize < 0.0 || modelSize > 1.0) {
                fprintf(stderr, "nam: invalid size '%s' (must be between 0 and 1)\n", opts.optarg);
                printUsage();
                return -1;
            }
            break;
        case '?':
            fprintf(stderr, "nam: %s\n", opts.errmsg);
            printUsage();
            return -1;
        }
    }

    if (modelPath.empty()) {
        fprintf(stderr, "nam: no model given\n");
        printUsage();
        return -1;
    }

    return 0;
}

int setup(struct audio_ctx *ctx, void *user_data)
{
    if (processCommandLine((char **)user_data) != 0)
        return -1;

    sampleBuffer = AudioFileUtilities::loadMono(kInputFile);
    if (sampleBuffer.empty()) {
        fprintf(stderr, "nam: failed to load audio file '%s' (expected in the current working directory)\n", kInputFile);
        return -1;
    }

    readPos = 0;

    // get_dsp throws if the file is missing or malformed
    try {
        model = nam::get_dsp(std::filesystem::path(modelPath));
    } catch (const std::exception &e) {
        fprintf(stderr, "nam: failed to load model '%s': %s\n", modelPath.c_str(), e.what());
        return -1;
    }
    if (model == nullptr) {
        fprintf(stderr, "nam: failed to load model '%s'\n", modelPath.c_str());
        return -1;
    }

    // size the model's internal buffers for one period; Reset() also
    // prewarms the model, so its state settles before the first real block
    model->Reset(ctx->sample_rate, ctx->period_size);

    // pick the size of a slimmable model; the switch resets and prewarms the
    // chosen submodel
    auto *slimmable = dynamic_cast<nam::SlimmableModel *>(model.get());
    if (slimmable != nullptr) {
        if (modelSize >= 0.0)
            slimmable->SetSlimmableSize(modelSize);
        printf("nam: slimmable model, sizes split at");
        for (double breakpoint : slimmable->GetSlimmableSizeBreakpoints())
            printf(" %.2f", breakpoint);
        printf("; running size %.2f\n", modelSize >= 0.0 ? modelSize : 1.0);
    } else if (modelSize >= 0.0) {
        fprintf(stderr, "nam: --nam-size given, but model '%s' has only one size\n", modelPath.c_str());
        return -1;
    }

    inputBuffer.assign(ctx->period_size, 0);
    outputBuffer.assign(ctx->period_size, 0);

    printf("nam: loaded '%s' (%zu frames)\n", kInputFile, sampleBuffer.size());
    printf("nam: loaded model '%s' (%u Hz, %u-frame periods)\n", modelPath.c_str(), ctx->sample_rate, ctx->period_size);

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
