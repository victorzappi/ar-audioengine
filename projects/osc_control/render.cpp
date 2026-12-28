/*
 * Copyright 2026 Victor Zappi
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// osc_control: a sine tone controlled over the network with Open Sound Control
// (OSC) messages, for example from Pure Data on a laptop or an OSC app on a phone
// ("OSC" here is the protocol, not an oscillator).
//
// The board listens on port 7562 for:
//
//   /frequency <Hz>    from 20 to 20000 (starts at 440)
//   /volume <0..1>     (starts at 0.2)
//
// With --osc-target it also sends the output's peak level, ten times per second, as
// /level <0..1> to port 7563 of that address:
//
//   ./ar_audioengine [engine options] --osc-target 192.168.1.5
//
// The messages arrive on the receiver's own thread, which passes the values to
// render() through atomics. render() sends /level itself: OscSender only queues it.

#include "render.h"
#include "OscReceiver.h"
#include "OscSender.h"
#include "optparse.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>

static const int kReceivePort = 7562;
static const int kSendPort = 7563;
static const float kLevelsPerSecond = 10.0f;
static const float kSmoothingMs = 10.0f;  // of the volume, against clicks

// set by --osc-target; no messages are sent when it is empty
static std::string targetAddress;

static OscReceiver receiver;
static OscSender sender;

// written by the receiver's thread, read by render()
static std::atomic<float> frequency{440.0f};
static std::atomic<float> volume{0.2f};

static float phase = 0.0f;
static float currentVolume = 0.0f;
static float smoothing;
static float peak = 0.0f;
static unsigned int framesPerLevel;
static unsigned int levelFrames = 0;

// parse the arguments the engine forwards to the project. returns 0 on success,
// -1 on error
static int processCommandLine(char **argv)
{
    enum { OPT_OSC_TARGET = 256 };  // long-only: past the ASCII range

    int c;
    struct optparse opts;
    struct optparse_long long_options[] = {
        {"osc-target", OPT_OSC_TARGET, OPTPARSE_REQUIRED},
        {0, 0, OPTPARSE_NONE}};

    optparse_init(&opts, argv);
    while ((c = optparse_long(&opts, long_options, NULL)) != -1) {
        if (c != OPT_OSC_TARGET) {
            fprintf(stderr, "osc_control: %s\n", opts.errmsg);
            fprintf(stderr, "osc_control: usage: ar_audioengine [engine options] [--osc-target <address>]\n");
            return -1;
        }
        targetAddress = opts.optarg;
    }
    return 0;
}

// called on the receiver's thread, once per message
static void onMessage(oscpkt::Message *msg, const char *from, void *arg)
{
    float value;
    if (msg->match("/frequency").popNumber(value).isOkNoMoreArgs() && value >= 20.0f && value <= 20000.0f)
        frequency = value;
    else if (msg->match("/volume").popNumber(value).isOkNoMoreArgs() && value >= 0.0f && value <= 1.0f)
        volume = value;
    else
        printf("osc_control: ignored %s from %s\n", msg->addressPattern().c_str(), from);
}

int setup(struct audio_ctx *ctx, void *user_data)
{
    if (processCommandLine((char **)user_data) != 0)
        return -1;

    smoothing = 1.0f - expf(-1000.0f / (kSmoothingMs * ctx->sample_rate));
    framesPerLevel = (unsigned int)(ctx->sample_rate / kLevelsPerSecond);

    if (receiver.setup(kReceivePort, onMessage) != 0)
        return -1;
    printf("osc_control: listening on port %d for /frequency and /volume\n", kReceivePort);

    if (!targetAddress.empty()) {
        if (sender.setup(kSendPort, targetAddress.c_str()) != 0)
            return -1;
        printf("osc_control: sending /level to %s, port %d\n", targetAddress.c_str(), kSendPort);
    }

    return 0;
}

void render(struct audio_ctx *ctx, void *user_data)
{
    const float phaseInc = 2.0f * (float)M_PI * frequency / ctx->sample_rate;
    const float targetVolume = volume;

    for (unsigned int n = 0; n < ctx->period_size; n++) {
        currentVolume += (targetVolume - currentVolume) * smoothing;
        const float sample = currentVolume * sinf(phase);
        phase += phaseInc;
        if (phase > 2.0f * (float)M_PI)
            phase -= 2.0f * (float)M_PI;

        peak = fmaxf(peak, fabsf(sample));
        for (unsigned int c = 0; c < ctx->channels; c++)
            ctx->audio_out[n * ctx->channels + c] = sample;
    }

    levelFrames += ctx->period_size;
    if (levelFrames >= framesPerLevel) {
        if (!targetAddress.empty())
            sender.newMessage("/level").add(peak).send();
        peak = 0.0f;
        levelFrames = 0;
    }
}

void cleanup(struct audio_ctx *ctx, void *user_data)
{
    receiver.stop();
    sender.stop();
}
