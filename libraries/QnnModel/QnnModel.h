/*
 * Copyright 2026 Victor Zappi, Avery Huang
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// QnnModel: load a Qualcomm model -- either a Deep Learning Container (.dlc) or a
// precompiled context binary (.bin) -- and run its graph(s) through the public QNN API.
//
// This is an original clean-room implementation written against the public QNN
// interface only (QnnInterface / QnnSystemInterface, QnnSystemDlc,
// QnnSystemContext, QnnContext, QnnGraph, QnnTensor, QnnLog) plus <dlfcn.h>. It
// does not use or derive from Qualcomm's SDK sample sources.
//
// The public header intentionally exposes no QNN types (it is pimpl'd), so a
// project can include it without the QNN SDK headers on its include path.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>


namespace ar
{
    namespace qnn
    {
        // Shape/identity of one graph input or output tensor.
        struct TensorInfo
        {
            std::string name;
            std::vector<uint32_t> dims; // size of each dimension, outermost first
            size_t numElements = 0;     // product of dims
        };

        enum class ProfileLevel { Off, Basic, Detailed };
        enum class HtpPowerSettings { Performance, Default, No_HTP };

        // TODO: expand HTP power settings
        // logLevel is the QNN log level: 1=ERROR, 2=WARN, 3=INFO, 4=VERBOSE,
        // 5=DEBUG.
        // ProfileLevel is a QNN timing profile level, off, basic, and detailed
        struct LoadOptions {
            int logLevel = 1;
            ProfileLevel profile = ProfileLevel::Off;
            HtpPowerSettings htpPowerSetting = HtpPowerSettings::No_HTP;
        };

        // Bits of CallProfile::present: which QNN profile values were reported by the
        // backend on the last execute(). A field whose bit is clear was not reported
        // (its value is 0 but means "missing", not "zero time"). Our own bit numbers,
        // independent of QNN's event type ids.
        enum ProfileField : uint32_t {
            // basic level (HTP reports all six; CPU and GPU report only PF_QnnExecute)
            PF_QnnExecute    = 1u << 0,  // 400
            PF_HostRpc       = 1u << 1,  // 3001
            PF_HtpRpc        = 1u << 2,  // 3002
            PF_Accel         = 1u << 3,  // 3004
            PF_AccelExclWait = 1u << 4,  // 3012
            PF_HvxThreads    = 1u << 5,  // 8001
            // detailed level (HTP)
            PF_AccelCycles   = 1u << 6,  // 3003
            PF_MiscAccel     = 1u << 7,  // 3005
            PF_VtcmAcquire   = 1u << 8,  // 3010
            PF_PowerUp       = 1u << 9,  // 3011
            PF_YieldCount    = 1u << 10, // 3009
        };

        struct CallProfile {
            uint64_t quantizeNs = 0;      // time in QnnModel spent on quantization 
            uint64_t graphExecuteNs = 0;  // time spent in graphExecute, in QnnModel->execute()
            uint32_t present = 0;         // ProfileField bits: which fields below were reported this call

            // QNN basic-level events (us; 0 if not reported)
            uint32_t qnnExecuteUs = 0;    // 400
            uint32_t hostRpcUs = 0;       // 3001
            uint32_t htpRpcUs = 0;        // 3002
            uint32_t accelUs = 0;         // 3004
            uint32_t accelExclWaitUs = 0; // 3012
            uint32_t hvxThreads = 0;      // 8001

            //detailed only
            uint64_t accelCycles = 0;      // 3003
            uint32_t miscAccelUs = 0;      // 3005
            uint32_t vtcmAcquireUs = 0;    // 3010
            uint32_t powerUpUs = 0;        // 3011
            uint32_t yieldCount = 0;       // 3009
        };


        // Loads a model and runs its graphs. One instance owns one backend +
        // context; not copyable. All heavy resources are released in the destructor.
        class QnnModel
        {
        public:
            // backendLibPath: QNN backend library (e.g. libQnnCpu.so / libQnnGpu.so).
            // modelPath:      a ".dlc" (composed at load) or a ".bin" context binary
            //                 (precompiled); the format is chosen from the extension.
            // systemLibPath:  the QNN System library (libQnnSystem.so).
            QnnModel(std::string backendLibPath,
                     std::string modelPath,
                     std::string systemLibPath
                    );
            ~QnnModel();

            QnnModel(const QnnModel &) = delete;
            QnnModel &operator=(const QnnModel &) = delete;

            // Load both libraries and the model, prepare graphs and I/O tensors.
            // takes input describing logLevel and ProfileLevel
            // Returns false on any failure (details are logged). Call once
            // before execute().
            bool load(const LoadOptions &opts = {});

            uint32_t numGraphs() const;

            // I/O tensor descriptors for a graph (valid after a successful load()).
            const std::vector<TensorInfo> &inputs(uint32_t graphIdx = 0) const;
            const std::vector<TensorInfo> &outputs(uint32_t graphIdx = 0) const;

            // Run one graph: inputBuffers[i] feeds input i (sized to
            // inputs(graphIdx)[i].numElements floats), outputBuffers[i] receives
            // output i (sized to outputs(graphIdx)[i].numElements floats). Buffers
            // are always float32: inputs the model stores as scale/offset fixed point
            // are quantized internally into a staging buffer allocated by load()
            // (outputs must be float32 in the model). Returns false on failure.
            bool execute(uint32_t graphIdx,
                         const float *const *inputBuffers,
                         float *const *outputBuffers, bool printEvents = false);

            // profiling struct for dumping
            const CallProfile &lastProfile() const;
        private:
            struct Impl;
            std::unique_ptr<Impl> p_;
        };

    } // namespace qnn
} // namespace ar
