/*
 * Copyright 2026 Victor Zappi, Avery Huang
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// qnn_osc: batches a running phase (and optionally amplitude) over a whole
// period into a QNN model that approximates a sinusoidal oscillator, and writes
// the result to every channel. Two input layouts are accepted, read from the model:
//   [period, 2]: (amplitude, phase) per sample; the model applies the amplitude
//   [period, 1]: phase per sample; the amplitude is applied to the model output
//
// Unlike the other examples, the model isn't loaded from a fixed path in
// the source -- it's passed at runtime via --qnn-model (plus --qnn-backend
// and --qnn-system), so it must be present on the target device when you
// run it. Two variants are bundled here, full_oscillator_256x2.dlc and
// full_oscillator_512x2.dlc, each with a fixed batch size (256 or 512)
// baked in at export time; pick the one whose batch size matches the
// engine's --period-size.

#include <iostream>
#include <memory>
#include <string>
#include <vector>
#include <math.h>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>

// clean-room QNN wrapper (public-API only)
#include "QnnModel.h"
#include "MonotonicClock.h"

// per-period timing, QNN profile events and output dump (--profile / --out)
#include "QnnProfiler.h"
// AR includes
#include "optparse.h"
#include "render.h"

// App parameters set by CLI args
std::string backendPath;
std::string systemLibraryPath;
std::string modelPath;
// QnnModel::load() options: QNN log level, QNN profiling level
ar::qnn::LoadOptions loadOpts;
std::string htpPowerName = "none"; // --htp-power as given, for the .meta file
// QnnProfiler options: recording window, output directory, which files to write
ar::qnn::ProfilerOptions profOpts;

std::unique_ptr<ar::qnn::QnnModel> model;
std::unique_ptr<ar::qnn::QnnProfiler> prof;

// App-specific variables
// This project assumes a graph with a single model which has only one input and one output,
// though that isn't always the case.
const uint32_t g_graphIdx = 0;
const int g_inputIdx = 0;
const int g_outputIdx = 0;
// input features per sample, from the model's input shape: 2 = (amplitude, phase), 1 = phase
uint32_t g_numFeatures = 0;

// One flattened float buffer per input/output tensor of the graph.
float **g_inputDataBuffers = nullptr;
float **g_outputDataBuffers = nullptr;
size_t g_numInputs = 0;
size_t g_numOutputs = 0;

// This project uses the model to generate a periodic wave.
float frequency = 440;
float amplitude = 0.8;
float phase = 0.0;
float phase_inc;

void showHelp()
{
    std::cout
        << "\nDESCRIPTION:\n"
        << "------------\n"
        << "Sample application demonstrating how to load and execute a neural network\n"
        << "using QNN APIs.\n"
        << "\n\n"
        << "REQUIRED ARGUMENTS:\n"
        << "-------------------\n"
        << "  --qnn-backend      <FILE>   Path to a QNN backend to execute the model.\n"
        << "\n"
        << "  --qnn-model        <FILE>   Path to the model: a .dlc container or a\n"
        << "                              .bin context binary. Requires --qnn-system.\n"
        << "\n"
        << "  --qnn-system       <FILE>   Path to the QNN System library (libQnnSystem.so),\n"
        << "                              needed when loading a model from a DLC.\n"
        << "\n\n"
        << "OPTIONAL ARGUMENTS:\n"
        << "-------------------\n"
        << "  --freq             <VAL>    Set oscillator frequency in Hz. Defaults to 440.\n"
        << "\n"
        << "  --amp              <VAL>    Set oscillator amplitude (0.0-1.0). Defaults to 0.8.\n"
        << "\n"
        << "  --log-level        <1-5>    QNN log level: 1=ERROR, 2=WARN, 3=INFO,\n"
        << "                              4=VERBOSE, 5=DEBUG. Defaults to ERROR.\n"
        << "\n"
        << "  --qnn-profile-level <off|basic|detailed>\n"
        << "                              QNN backend profiling level passed to load().\n"
        << "                              Defaults to off.\n"
        << "\n"
        << "  --htp-power        <performance|default|none>\n"
        << "                              HTP power vote passed to load() (HTP backend only).\n"
        << "                              Defaults to none (no vote; QNN's own defaults).\n"
        << "\n"
        << "  --profile          <SEC>    Record timestamps (and QNN profile events, see\n"
        << "                              --qnn-profile-level) for every period of the first\n"
        << "                              SEC seconds; prints a summary line at exit.\n"
        << "\n"
        << "  --out              <DIR>    Output directory for --times/--dump; created if\n"
        << "                              missing. Files are DIR/<name>.times, .dump and\n"
        << "                              .meta, where <name> is the last part of DIR.\n"
        << "\n"
        << "  --times                     Write every recorded period (timestamps + QNN\n"
        << "                              events) to <name>.times. Requires --profile, --out.\n"
        << "\n"
        << "  --dump                      Write the model output of the recorded periods to\n"
        << "                              <name>.dump as raw float32. Requires --profile, --out.\n"
        << "\n"
        << "  --label            <NAME>   Free-form run name, written to the summary and .meta.\n"
        << "\n"
        << "  --project-help              Show this help message.\n"
        << std::endl;
}

void processCommandLine(char **argv)
{
    // long-only option ids: start past the ASCII range so optparse treats them as
    // long-form only, i.e. there are no single-char short options
    // short-form may easily clash with the many arguments dealt with by main
    enum {
        OPT_QNN_MODEL = 256,
        OPT_QNN_BACKEND,
        OPT_QNN_SYSTEM,
        OPT_LOG_LEVEL,
        OPT_FREQ,
        OPT_AMP,
        OPT_PROFILE,
        OPT_OUT,
        OPT_DUMP,
        OPT_TIMES,
        OPT_LABEL,
        OPT_QNN_PROFILE_LEVEL,
        OPT_HTP_POWER,
        OPT_PROJECT_HELP,
    };

    int c;
    struct optparse opts;
    struct optparse_long long_options[] = {
        {"qnn-model", OPT_QNN_MODEL, OPTPARSE_REQUIRED},
        {"qnn-backend", OPT_QNN_BACKEND, OPTPARSE_REQUIRED},
        {"qnn-system", OPT_QNN_SYSTEM, OPTPARSE_REQUIRED},
        {"log-level", OPT_LOG_LEVEL, OPTPARSE_REQUIRED},
        {"freq", OPT_FREQ, OPTPARSE_REQUIRED},
        {"amp", OPT_AMP, OPTPARSE_REQUIRED},
        {"profile", OPT_PROFILE, OPTPARSE_REQUIRED},
        {"out", OPT_OUT, OPTPARSE_REQUIRED},
        {"dump", OPT_DUMP, OPTPARSE_NONE},
        {"times", OPT_TIMES, OPTPARSE_NONE},
        {"label", OPT_LABEL, OPTPARSE_REQUIRED},
        {"qnn-profile-level", OPT_QNN_PROFILE_LEVEL, OPTPARSE_REQUIRED},
        {"htp-power", OPT_HTP_POWER, OPTPARSE_REQUIRED},
        {"project-help", OPT_PROJECT_HELP, OPTPARSE_NONE},
        {0, 0, OPTPARSE_NONE}};

    optparse_init(&opts, argv);
    while ((c = optparse_long(&opts, long_options, NULL)) != -1) {
        switch (c) {
        case OPT_QNN_MODEL: {
            char *modelPathC = strdup(opts.optarg);
            if (modelPathC == NULL) {
                fprintf(stderr, "failed parsing model path '%s'\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            modelPath = modelPathC;
            break;
        }
        case OPT_QNN_BACKEND: {
            char *backendPathC = strdup(opts.optarg);
            if (backendPathC == NULL) {
                fprintf(stderr, "failed parsing QNN backend path '%s'\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            backendPath = backendPathC;
            break;
        }
        case OPT_QNN_SYSTEM: {
            char *systemPathC = strdup(opts.optarg);
            if (systemPathC == NULL) {
                fprintf(stderr, "failed parsing system library path '%s'\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            systemLibraryPath = systemPathC;
            break;
        }
        case OPT_LOG_LEVEL: {
            // accept any QNN log level directly (1=ERROR .. 5=DEBUG)
            unsigned int logLevel_i;
            if (sscanf(opts.optarg, "%u", &logLevel_i) != 1) {
                fprintf(stderr, "failed parsing log level '%s'\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            if (logLevel_i < 1 || logLevel_i > 5) {
                fprintf(stderr, "invalid log level '%u' (must be 1=ERROR .. 5=DEBUG)\n", logLevel_i);
                std::exit(EXIT_FAILURE);
            }
            loadOpts.logLevel = (int)logLevel_i;
            break;
        }
        case OPT_FREQ: {
            if (sscanf(opts.optarg, "%f", &frequency) != 1) {
                fprintf(stderr, "failed parsing frequency '%s'\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            break;
        }
        case OPT_AMP: {
            if (sscanf(opts.optarg, "%f", &amplitude) != 1) {
                fprintf(stderr, "failed parsing amplitude '%s'\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            break;
        }
        case OPT_PROFILE: {
            if (sscanf(opts.optarg, "%f", &profOpts.seconds) != 1 || profOpts.seconds <= 0) {
                fprintf(stderr, "failed parsing profile duration '%s'\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            break;
        }
        case OPT_OUT:
            profOpts.outPrefix = opts.optarg;
            break;
        case OPT_DUMP:
            profOpts.writeDump = true;
            break;
        case OPT_TIMES:
            profOpts.writeTimes = true;
            break;
        case OPT_LABEL:
            profOpts.label = opts.optarg;
            break;
        case OPT_QNN_PROFILE_LEVEL: {
            const std::string level = opts.optarg;
            if (level == "off")
                loadOpts.profile = ar::qnn::ProfileLevel::Off;
            else if (level == "basic")
                loadOpts.profile = ar::qnn::ProfileLevel::Basic;
            else if (level == "detailed")
                loadOpts.profile = ar::qnn::ProfileLevel::Detailed;
            else {
                fprintf(stderr, "invalid QNN profile level '%s' (must be off, basic or detailed)\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            break;
        }
        case OPT_HTP_POWER: {
            const std::string power = opts.optarg;
            if (power == "performance")
                loadOpts.htpPowerSetting = ar::qnn::HtpPowerSettings::Performance;
            else if (power == "default")
                loadOpts.htpPowerSetting = ar::qnn::HtpPowerSettings::Default;
            else if (power == "none")
                loadOpts.htpPowerSetting = ar::qnn::HtpPowerSettings::No_HTP;
            else {
                fprintf(stderr, "invalid HTP power setting '%s' (must be performance, default or none)\n", opts.optarg);
                std::exit(EXIT_FAILURE);
            }
            htpPowerName = power;
            break;
        }
        case OPT_PROJECT_HELP:
            showHelp();
            std::exit(EXIT_SUCCESS);
            break;
        case '?':
            std::cerr << "ERROR: Invalid argument passed: " << argv[opts.optind - 1]
                      << "\nPlease check the Arguments section in the description below.\n";
            showHelp();
            std::exit(EXIT_FAILURE);
            break;
        }
    }
}

int setup(struct audio_ctx *ctx, void *user_data)
{
    processCommandLine((char **)user_data);

    if (modelPath.empty() || backendPath.empty() || systemLibraryPath.empty()) {
        std::cerr << "qnn_osc: --qnn-model, --qnn-backend and --qnn-system are all required\n";
        return EXIT_FAILURE;
    }
    if ((profOpts.writeDump || profOpts.writeTimes) && profOpts.seconds <= 0) {
        std::cerr << "qnn_osc: --dump and --times require --profile\n";
        return EXIT_FAILURE;
    }

    // set up the profiler first: it opens its output files now, so a bad --out
    // fails here instead of after the run. The dump holds the one output channel.
    prof.reset(new ar::qnn::QnnProfiler(profOpts));
    if (!prof->setup(ctx->sample_rate, ctx->period_size, ctx->period_size)) {
        std::cerr << "qnn_osc: failed to set up the profiler\n";
        return EXIT_FAILURE;
    }
    prof->setModelInfo(modelPath, backendPath, loadOpts.profile);
    prof->addMetadata("htp_power", htpPowerName);

    model.reset(new ar::qnn::QnnModel(backendPath, modelPath, systemLibraryPath));
    const uint64_t loadStart = ar::qnn::nowNs();
    if (!model->load(loadOpts)) {
        std::cerr << "qnn_osc: failed to load model\n";
        return EXIT_FAILURE;
    }
    prof->setLoadNs(ar::qnn::nowNs() - loadStart);

    const std::vector<ar::qnn::TensorInfo> &inputs = model->inputs(g_graphIdx);
    const std::vector<ar::qnn::TensorInfo> &outputs = model->outputs(g_graphIdx);

    /*
        Make sure the model's IO dimensions are what we expect.
        This specific project expects a model to take inputs in batches of period_size:
        either amplitude and phase (dimension [period_size, 2]) or phase only
        (dimension [period_size, 1]), and to output an equal batch of samples
        (dimension [period_size, 1]). This will vary depending on the model you use.
    */
    const std::vector<uint32_t> &inDims = inputs[g_inputIdx].dims;
    const std::vector<uint32_t> &outDims = outputs[g_outputIdx].dims;

    if (inDims.size() != 2 || inDims[0] != ctx->period_size || (inDims[1] != 1 && inDims[1] != 2)) {
        std::cerr << "Given model has incorrect input dimensions (expected [" << ctx->period_size
                  << ", 2] or [" << ctx->period_size << ", 1]): [ ";
        for (uint32_t dim : inDims)
            std::cerr << dim << " ";
        std::cerr << "]\n";
        return EXIT_FAILURE;
    }
    g_numFeatures = inDims[1];
    if (outDims.size() != 2 || outDims[0] != ctx->period_size || outDims[1] != 1) {
        std::cerr << "Given model has incorrect output dimensions (expected [" << ctx->period_size << ", 1]): [ ";
        for (uint32_t dim : outDims)
            std::cerr << dim << " ";
        std::cerr << "]\n";
        return EXIT_FAILURE;
    }

    // Allocate one flat float buffer per input/output tensor.
    g_numInputs = inputs.size();
    g_numOutputs = outputs.size();
    g_inputDataBuffers = (float **)calloc(g_numInputs, sizeof(float *));
    g_outputDataBuffers = (float **)calloc(g_numOutputs, sizeof(float *));
    if (!g_inputDataBuffers || !g_outputDataBuffers)
        return EXIT_FAILURE;
    for (size_t i = 0; i < g_numInputs; ++i)
        g_inputDataBuffers[i] = (float *)calloc(inputs[i].numElements, sizeof(float));
    for (size_t i = 0; i < g_numOutputs; ++i)
        g_outputDataBuffers[i] = (float *)calloc(outputs[i].numElements, sizeof(float));

    phase_inc = 2.0f * M_PI * frequency / (float)(ctx->sample_rate);

    // warmup execution, because first execute on .bin files on GPU has unusually high latency:
    // (the input buffer is calloc'd, so it is already all zeros)
    const uint64_t warmupStart = ar::qnn::nowNs();
    const bool ok = model->execute(g_graphIdx, g_inputDataBuffers, g_outputDataBuffers);
    prof->setWarmupNs(ar::qnn::nowNs() - warmupStart);

    if (!ok) { return EXIT_FAILURE; }
    return EXIT_SUCCESS;
}

// The prof-> calls do nothing once the --profile window is over (or without --profile).
void render(struct audio_ctx *ctx, void *user_data)
{
    // 1. write float inputs into the input buffer, row-major (the features of one
    //    sample are next to each other): (amplitude, phase) or phase only
    float *in = g_inputDataBuffers[g_inputIdx];
    for (size_t frame = 0; frame < ctx->period_size; ++frame) {
        if (g_numFeatures == 2) {
            in[frame * 2] = amplitude;
            in[frame * 2 + 1] = phase;
        } else {
            in[frame] = phase;
        }
        phase = fmod(phase + phase_inc, 2.0f * M_PI);
    }

    // 2. run the model
    const bool ok = model->execute(g_graphIdx, g_inputDataBuffers, g_outputDataBuffers);
    prof->recordQnn(model->lastProfile());
    prof->dumpOutput(g_outputDataBuffers[g_outputIdx]);
    if (!ok) {
        // still close the row, so a failed period shows up in the data
        prof->endPeriod();
        return;
    }

    // 3. write the model outputs to the audio buffer (same sample to every channel);
    //    a phase-only model outputs a unit sine, so the amplitude is applied here
    const float gain = (g_numFeatures == 1) ? amplitude : 1.0f;
    for (size_t frame = 0; frame < ctx->period_size; ++frame) {
        const float sample = gain * g_outputDataBuffers[g_outputIdx][frame];
        for (unsigned int channel = 0; channel < ctx->channels; ++channel)
            ctx->audio_out[(frame * ctx->channels) + channel] = sample;
    }

    prof->endPeriod();
}

void cleanup(struct audio_ctx *ctx, void *user_data)
{
    // writes the --times/--dump/.meta files and prints the summary line
    if (prof) {
        prof->finish();
        prof.reset();
    }

    if (g_inputDataBuffers != nullptr) {
        for (size_t i = 0; i < g_numInputs; ++i)
            free(g_inputDataBuffers[i]);
        free(g_inputDataBuffers);
        g_inputDataBuffers = nullptr;
    }
    if (g_outputDataBuffers != nullptr) {
        for (size_t i = 0; i < g_numOutputs; ++i)
            free(g_outputDataBuffers[i]);
        free(g_outputDataBuffers);
        g_outputDataBuffers = nullptr;
    }

    // releases the backend, context, model and libraries (see QnnModel destructor)
    model.reset();
}
