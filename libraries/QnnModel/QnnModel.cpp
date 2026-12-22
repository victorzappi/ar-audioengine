/*
 * Copyright 2026 Victor Zappi, Avery Huang
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 */

// Original clean-room implementation written against the public QNN API only
// (QnnInterface / QnnSystemInterface, QnnSystemDlc, QnnSystemContext, QnnContext,
// QnnGraph, QnnTensor, QnnLog) plus <dlfcn.h>. It does not use or derive from
// Qualcomm's SDK sample sources (IOTensor, SampleApp, qnn_wrapper_api, PAL, etc.).
//
// Supports two model sources, chosen by file extension:
//   .dlc -> composed at load via QnnSystemDlc_composeGraphs (+ graph finalize)
//   .bin -> precompiled context binary via QnnContext_createFromBinary (no finalize)
// Both paths converge on the same graph-retrieve / tensor-setup / execute code.

#include "QnnModel.h"

#include <dlfcn.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <ctime>
#include "MonotonicClock.h"
#include "QnnInterface.h"
#include "QnnTypes.h"
#include "QnnLog.h"
#include "QnnProfile.h"
#include "System/QnnSystemInterface.h"
#include "System/QnnSystemContext.h"
#include "System/QnnSystemDlc.h"
#include "System/QnnSystemProfile.h"
#include "HTP/QnnHtpProfile.h"
#include "HTP/QnnHtpCommon.h"
#include "HTP/QnnHtpDevice.h"
#include "HTP/QnnHtpPerfInfrastructure.h"
#include "CPU/QnnCpuCommon.h"

// TODO: include RPC power settings, HTP power settings

namespace ar
{
    namespace qnn
    {
        namespace
        {
            // ----- logging -----------------------------------------------------

            void logMsg(const char *fmt, ...)
            {
                va_list ap;
                va_start(ap, fmt);
                fprintf(stderr, "[QnnModel] ");
                vfprintf(stderr, fmt, ap);
                fprintf(stderr, "\n");
                va_end(ap);
            }

            void qnnLogCallback(const char *fmt, QnnLog_Level_t level, uint64_t /*timestamp*/, va_list argp)
            {
                const char *tag = "UNKNOWN";
                switch (level)
                {
                case QNN_LOG_LEVEL_ERROR:   tag = "ERROR";   break;
                case QNN_LOG_LEVEL_WARN:    tag = "WARN";    break;
                case QNN_LOG_LEVEL_INFO:    tag = "INFO";    break;
                case QNN_LOG_LEVEL_VERBOSE: tag = "VERBOSE"; break;
                case QNN_LOG_LEVEL_DEBUG:   tag = "DEBUG";   break;
                default: break;
                }
                fprintf(stderr, "[QNN %s] ", tag);
                vfprintf(stderr, fmt, argp);
                fprintf(stderr, "\n");
            }

            // ----- version-safe Qnn_Tensor_t accessors -------------------------

            uint32_t tensorRank(const Qnn_Tensor_t &t)
            {
                return t.version == QNN_TENSOR_VERSION_1 ? t.v1.rank : t.v2.rank;
            }
            const uint32_t *tensorDims(const Qnn_Tensor_t &t)
            {
                return t.version == QNN_TENSOR_VERSION_1 ? t.v1.dimensions : t.v2.dimensions;
            }
            Qnn_DataType_t tensorDataType(const Qnn_Tensor_t &t)
            {
                return t.version == QNN_TENSOR_VERSION_1 ? t.v1.dataType : t.v2.dataType;
            }
            const Qnn_QuantizeParams_t &tensorQuantParams(const Qnn_Tensor_t &t)
            {
                return t.version == QNN_TENSOR_VERSION_1 ? t.v1.quantizeParams : t.v2.quantizeParams;
            }
            const char *tensorName(const Qnn_Tensor_t &t)
            {
                const char *n = t.version == QNN_TENSOR_VERSION_1 ? t.v1.name : t.v2.name;
                return n ? n : "";
            }
            void tensorSetRawBuffer(Qnn_Tensor_t &t, void *data, uint32_t dataSize)
            {
                if (t.version == QNN_TENSOR_VERSION_1)
                {
                    t.v1.memType = QNN_TENSORMEMTYPE_RAW;
                    t.v1.clientBuf.data = data;
                    t.v1.clientBuf.dataSize = dataSize;
                }
                else
                {
                    t.v2.memType = QNN_TENSORMEMTYPE_RAW;
                    t.v2.clientBuf.data = data;
                    t.v2.clientBuf.dataSize = dataSize;
                }
            }

            // ----- version-safe QnnSystemContext_GraphInfo_t accessors ---------

            const char *graphName(const QnnSystemContext_GraphInfo_t &g)
            {
                switch (g.version)
                {
                case QNN_SYSTEM_CONTEXT_GRAPH_INFO_VERSION_1: return g.graphInfoV1.graphName;
                case QNN_SYSTEM_CONTEXT_GRAPH_INFO_VERSION_2: return g.graphInfoV2.graphName;
                default:                                      return g.graphInfoV3.graphName;
                }
            }
            void graphTensors(const QnnSystemContext_GraphInfo_t &g,
                              Qnn_Tensor_t **inputs, uint32_t *numInputs,
                              Qnn_Tensor_t **outputs, uint32_t *numOutputs)
            {
                switch (g.version)
                {
                case QNN_SYSTEM_CONTEXT_GRAPH_INFO_VERSION_1:
                    *inputs = g.graphInfoV1.graphInputs;   *numInputs = g.graphInfoV1.numGraphInputs;
                    *outputs = g.graphInfoV1.graphOutputs; *numOutputs = g.graphInfoV1.numGraphOutputs;
                    break;
                case QNN_SYSTEM_CONTEXT_GRAPH_INFO_VERSION_2:
                    *inputs = g.graphInfoV2.graphInputs;   *numInputs = g.graphInfoV2.numGraphInputs;
                    *outputs = g.graphInfoV2.graphOutputs; *numOutputs = g.graphInfoV2.numGraphOutputs;
                    break;
                default:
                    *inputs = g.graphInfoV3.graphInputs;   *numInputs = g.graphInfoV3.numGraphInputs;
                    *outputs = g.graphInfoV3.graphOutputs; *numOutputs = g.graphInfoV3.numGraphOutputs;
                    break;
                }
            }

            // extract the graph array from a context binary's BinaryInfo (version-safe)
            void binaryInfoGraphs(const QnnSystemContext_BinaryInfo_t *b,
                                  QnnSystemContext_GraphInfo_t **graphs, uint32_t *numGraphs)
            {
                switch (b->version)
                {
                case QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_1:
                    *graphs = b->contextBinaryInfoV1.graphs; *numGraphs = b->contextBinaryInfoV1.numGraphs;
                    break;
                case QNN_SYSTEM_CONTEXT_BINARY_INFO_VERSION_2:
                    *graphs = b->contextBinaryInfoV2.graphs; *numGraphs = b->contextBinaryInfoV2.numGraphs;
                    break;
                default:
                    *graphs = b->contextBinaryInfoV3.graphs; *numGraphs = b->contextBinaryInfoV3.numGraphs;
                    break;
                }
            }

            //helper function for setting range and size of quantized input based on datatype
            bool fixedPointRange(Qnn_DataType_t dt, size_t &bytes, int32_t &qmin, int32_t &qmax)
            {
                switch(dt)
                {
                    case QNN_DATATYPE_UFIXED_POINT_8: bytes = 1; qmin = 0; qmax = 255; return true;
                    case QNN_DATATYPE_SFIXED_POINT_8: bytes = 1; qmin = -128; qmax = 127; return true;
                    case QNN_DATATYPE_UFIXED_POINT_16: bytes = 2; qmin = 0; qmax = 65535; return true;
                    case QNN_DATATYPE_SFIXED_POINT_16: bytes = 2; qmin = -32768; qmax = 32767; return true;
                    default: return false;
                }
            }

            // structure for each input tensor to give us the quantization parameters
            struct InputConvert {
                bool quantized = false;
                Qnn_DataType_t dtype = QNN_DATATYPE_FLOAT_32;
                float invScale = 1.f;
                int32_t offset = 0, qmin = 0, qmax = 0;
                std::vector<uint8_t> staging; // numElements * bytes, sized in load()
            };

            // template for bitwidth agnostic quantization
            template <typename T>
            void quantize(const float *in, T *out, size_t n, const InputConvert &c)
            {
                for (size_t k = 0; k < n; ++k)
                {
                    long q = lrintf(in[k] * c.invScale) - c.offset;     // float -> nearest int, applying offset. q = float / scale - offset
                    q = q < c.qmin ? c.qmin : (q > c.qmax ? c.qmax : q);       // clamp to quantization range
                    out[k] = (T)q;                                      // type conversion after clamp 
                }
            }

            size_t productDims(const uint32_t *dims, uint32_t rank)
            {
                size_t n = (rank == 0) ? 0 : 1;
                for (uint32_t i = 0; i < rank; ++i)
                    n *= dims[i];
                return n;
            }

            bool endsWith(const std::string &s, const char *suffix)
            {
                size_t n = strlen(suffix);
                return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
            }

            bool readFile(const std::string &path, std::vector<uint8_t> &out)
            {
                FILE *f = fopen(path.c_str(), "rb");
                if (!f)
                    return false;
                fseek(f, 0, SEEK_END);
                long n = ftell(f);
                fseek(f, 0, SEEK_SET);
                if (n <= 0)
                {
                    fclose(f);
                    return false;
                }
                out.resize((size_t)n);
                size_t rd = fread(out.data(), 1, (size_t)n, f);
                fclose(f);
                return rd == (size_t)n;
            }

            // convert ProfileLevel type to QnnProfile_Level_t. Needed to keep header free of Qnn code
            QnnProfile_Level_t toQnnProfileLevel(ProfileLevel p) {
                switch (p)
                {
                case ProfileLevel::Basic: return QNN_PROFILE_LEVEL_BASIC;
                case ProfileLevel::Detailed: return QNN_PROFILE_LEVEL_DETAILED;
                default: return QNN_PROFILE_LEVEL_BASIC;
                }
            }
        } // namespace

        // =====================================================================
        // Impl
        // =====================================================================

        struct QnnModel::Impl
        {
            std::string backendLibPath;
            std::string modelPath;
            std::string systemLibPath;

            void *backendLib = nullptr;
            void *systemLib = nullptr;
            const QnnInterface_t *iface = nullptr;
            const QnnSystemInterface_t *sysIface = nullptr;

            Qnn_LogHandle_t logHandle = nullptr;
            Qnn_BackendHandle_t backend = nullptr;
            Qnn_ContextHandle_t context = nullptr;
            Qnn_ProfileHandle_t profileHandle = nullptr;
            QnnHtpDevice_PerfInfrastructure_t htpPerf = QNN_HTP_DEVICE_PERF_INFRASTRUCTURE_INIT;
            uint32_t powerConfigId = 0;
            bool hasPowerConfig = false;

            // .dlc source
            QnnSystemDlc_Handle_t dlc = nullptr;
            QnnSystemContext_GraphInfo_t *dlcGraphs = nullptr; // owned by us; free() at teardown

            // .bin source
            QnnSystemContext_Handle_t sysCtx = nullptr; // owns the BinaryInfo (+ its tensors/dims)
            std::vector<uint8_t> binaryBuffer;

            uint32_t numGraphs = 0;

            std::vector<Qnn_GraphHandle_t> graphHandles;
            std::vector<std::vector<TensorInfo>> inInfos;
            std::vector<std::vector<TensorInfo>> outInfos;
            std::vector<std::vector<Qnn_Tensor_t>> inTensors;
            std::vector<std::vector<InputConvert>> inConvert; // quantized input info
            std::vector<std::vector<Qnn_Tensor_t>> outTensors;

            CallProfile lastProfile;
            bool loaded = false;
            bool setupHtpPower(const QNN_INTERFACE_VER_TYPE &core);

            ~Impl() { teardown(); }
            void teardown();
        };

        bool QnnModel::Impl::setupHtpPower(const QNN_INTERFACE_VER_TYPE &core)
        {
            

            QnnDevice_Infrastructure_t infra = nullptr;
            if (core.deviceGetInfrastructure(&infra) != QNN_SUCCESS || !infra) 
            { logMsg("could not get device infrastructure!"); return false; }
            auto *htpInfra = static_cast<QnnHtpDevice_Infrastructure_t *>(infra);
            if (htpInfra->infraType != QNN_HTP_DEVICE_INFRASTRUCTURE_TYPE_PERF)
            { logMsg("Infrastructure is not PERF"); return false; }
            htpPerf = htpInfra->perfInfra;
            if(htpPerf.createPowerConfigId(0, 0, &powerConfigId) != QNN_SUCCESS) 
            { logMsg("Could not create powerConfigId"); return false; }
            hasPowerConfig = true;
            
            QnnHtpPerfInfrastructure_PowerConfig_t dcvs = QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIG_INIT;
            dcvs.option = QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIGOPTION_DCVS_V3;
            auto &d = dcvs.dcvsV3Config;
            
            d.contextId =     powerConfigId;
            d.setDcvsEnable = 1; d.dcvsEnable = 0;
            d.powerMode =     QNN_HTP_PERF_INFRASTRUCTURE_POWERMODE_PERFORMANCE_MODE;
            d.setSleepLatency=1; d.sleepLatency=40;
            d.setSleepDisable=1; d.sleepDisable=1;
            d.setBusParams  = 1;
            d.busVoltageCornerMin = d.busVoltageCornerTarget = d.busVoltageCornerMax = DCVS_VOLTAGE_VCORNER_MAX_VOLTAGE_CORNER;
            d.setCoreParams = 1;
            d.coreVoltageCornerMin = d.coreVoltageCornerTarget = d.coreVoltageCornerMax = DCVS_VOLTAGE_VCORNER_MAX_VOLTAGE_CORNER;
            
            // lambda to apply power settings
            auto apply = [&](const QnnHtpPerfInfrastructure_PowerConfig_t &cfg, const char *name)
            {
                const QnnHtpPerfInfrastructure_PowerConfig_t *cfgs[] = {&cfg, nullptr};
                Qnn_ErrorHandle_t err = htpPerf.setPowerConfig(powerConfigId, cfgs);
                if (err != QNN_SUCCESS) logMsg("setPowerConfig(%s) failed: %lu", name, (unsigned long)err);
                return err == QNN_SUCCESS;
            };

            bool ok = apply(dcvs, "DCVS_V3");

            QnnHtpPerfInfrastructure_PowerConfig_t rpcLat = QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIG_INIT;
            rpcLat.option = QNN_HTP_PERF_INFRASTRUCTURE_POWER_CONFIGOPTION_RPC_CONTROL_LATENCY;
            rpcLat.rpcControlLatencyConfig = 100;
            
            ok &= apply(rpcLat, "RPC_CONTROL_LATENCY");

            return ok;
        }

        void QnnModel::Impl::teardown()
        {
            if (iface)
            {
                auto &core = iface->QNN_INTERFACE_VER_NAME;
                if (hasPowerConfig && htpPerf.destroyPowerConfigId)
                    htpPerf.destroyPowerConfigId(powerConfigId);
                if (context && core.contextFree)
                    core.contextFree(context, nullptr);
                if (profileHandle && core.profileFree)
                    core.profileFree(profileHandle);
               
                if (backend && core.backendFree)
                    core.backendFree(backend);
                if (logHandle && core.logFree)
                    core.logFree(logHandle);
            }
            context = nullptr;
            backend = nullptr;
            logHandle = nullptr;
            profileHandle = nullptr;
            hasPowerConfig = false;
            powerConfigId = 0;

            if (sysIface)
            {
                auto &sys = sysIface->QNN_SYSTEM_INTERFACE_VER_NAME;
                if (dlc && sys.systemDlcFree)
                    sys.systemDlcFree(dlc);
                if (sysCtx && sys.systemContextFree)
                    sys.systemContextFree(sysCtx); // frees the BinaryInfo it owns
            }
            dlc = nullptr;
            sysCtx = nullptr;

            if (dlcGraphs)
            {
                free(dlcGraphs); // composeGraphs: "Memory allocated in graphs is owned by clients"
                dlcGraphs = nullptr;
            }
            numGraphs = 0;

            graphHandles.clear();
            inInfos.clear();
            outInfos.clear();
            inTensors.clear();
            inConvert.clear();
            outTensors.clear();
            binaryBuffer.clear();

            if (systemLib)
            {
                dlclose(systemLib);
                systemLib = nullptr;
            }
            if (backendLib)
            {
                dlclose(backendLib);
                backendLib = nullptr;
            }
            iface = nullptr;
            sysIface = nullptr;
            loaded = false;
        }

        // =====================================================================
        // QnnModel
        // =====================================================================

        QnnModel::QnnModel(std::string backendLibPath, std::string modelPath, std::string systemLibPath)
            : p_(new Impl())
        {
            p_->backendLibPath = std::move(backendLibPath);
            p_->modelPath = std::move(modelPath);
            p_->systemLibPath = std::move(systemLibPath);
        }

        QnnModel::~QnnModel() = default;

        bool QnnModel::load(const LoadOptions &opts)
        {
            if (p_->loaded)
                return true;

            // choose the source format from the file extension
            bool isBinary;
            if (endsWith(p_->modelPath, ".bin"))
                isBinary = true;
            else if (endsWith(p_->modelPath, ".dlc"))
                isBinary = false;
            else
            {
                logMsg("unknown model format for '%s' (expected .dlc or .bin)", p_->modelPath.c_str());
                return false;
            }

            // --- resolve the backend interface -------------------------------
            p_->backendLib = dlopen(p_->backendLibPath.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!p_->backendLib)
            {
                logMsg("dlopen backend '%s' failed: %s", p_->backendLibPath.c_str(), dlerror());
                return false;
            }
            {
                typedef Qnn_ErrorHandle_t (*GetProvidersFn)(const QnnInterface_t ***, uint32_t *);
                auto getProviders = (GetProvidersFn)dlsym(p_->backendLib, "QnnInterface_getProviders");
                if (!getProviders)
                {
                    logMsg("backend missing QnnInterface_getProviders: %s", dlerror());
                    return false;
                }
                const QnnInterface_t **providers = nullptr;
                uint32_t numProviders = 0;
                if (getProviders(&providers, &numProviders) != QNN_SUCCESS || numProviders == 0 || !providers)
                {
                    logMsg("QnnInterface_getProviders returned no providers");
                    return false;
                }
                p_->iface = providers[0];
            }

            // --- resolve the system interface --------------------------------
            p_->systemLib = dlopen(p_->systemLibPath.c_str(), RTLD_NOW | RTLD_LOCAL);
            if (!p_->systemLib)
            {
                logMsg("dlopen system lib '%s' failed: %s", p_->systemLibPath.c_str(), dlerror());
                return false;
            }
            {
                typedef Qnn_ErrorHandle_t (*GetSysProvidersFn)(const QnnSystemInterface_t ***, uint32_t *);
                auto getProviders = (GetSysProvidersFn)dlsym(p_->systemLib, "QnnSystemInterface_getProviders");
                if (!getProviders)
                {
                    logMsg("system lib missing QnnSystemInterface_getProviders: %s", dlerror());
                    return false;
                }
                const QnnSystemInterface_t **providers = nullptr;
                uint32_t numProviders = 0;
                if (getProviders(&providers, &numProviders) != QNN_SUCCESS || numProviders == 0 || !providers)
                {
                    logMsg("QnnSystemInterface_getProviders returned no providers");
                    return false;
                }
                p_->sysIface = providers[0];
            }

            auto &core = p_->iface->QNN_INTERFACE_VER_NAME;
            auto &sys = p_->sysIface->QNN_SYSTEM_INTERFACE_VER_NAME;

            // --- log + backend -----------------------------------------------
            QnnLog_Level_t level = (QnnLog_Level_t)(opts.logLevel < QNN_LOG_LEVEL_ERROR ? QNN_LOG_LEVEL_ERROR
                                                    : opts.logLevel > QNN_LOG_LEVEL_DEBUG ? QNN_LOG_LEVEL_DEBUG
                                                                                     : opts.logLevel);
            if (core.logCreate)
                core.logCreate(qnnLogCallback, level, &p_->logHandle);

            if (core.backendCreate(p_->logHandle, nullptr, &p_->backend) != QNN_SUCCESS)
            {
                logMsg("backendCreate failed");
                return false;
            }

            // --- create timing profiler (backend-specific)
            if (opts.profile != ProfileLevel::Off)
            {
                if (!core.profileCreate)
                {
                    logMsg("backend has no profileCreate");
                    return false;
                }
                else if (core.profileCreate(p_->backend, toQnnProfileLevel(opts.profile), &p_->profileHandle) != QNN_SUCCESS)
                {
                    logMsg("profileCreate failed");
                    return false;
                }
            }

            // --- create the context + obtain graph metadata (source-specific) -
            QnnSystemContext_GraphInfo_t *graphs = nullptr;
            uint32_t numGraphs = 0;
            bool needFinalize = false;

            if (!isBinary)
            {
                // .dlc: create an empty context, then compose the DLC's graphs into it
                if (core.contextCreate(p_->backend, nullptr, nullptr, &p_->context) != QNN_SUCCESS)
                {
                    logMsg("contextCreate failed");
                    return false;
                }
                if (sys.systemDlcCreateFromFile(nullptr, p_->modelPath.c_str(), &p_->dlc) != QNN_SUCCESS)
                {
                    logMsg("systemDlcCreateFromFile('%s') failed", p_->modelPath.c_str());
                    return false;
                }
                if (sys.systemDlcComposeGraphs(p_->dlc, nullptr, 0,
                                               p_->backend, p_->context, *p_->iface,
                                               QNN_SYSTEM_CONTEXT_GRAPH_INFO_VERSION_1,
                                               &p_->dlcGraphs, &numGraphs) != QNN_SUCCESS ||
                    p_->dlcGraphs == nullptr || numGraphs == 0)
                {
                    logMsg("systemDlcComposeGraphs failed");
                    return false;
                }
                graphs = p_->dlcGraphs;
                needFinalize = true; // composed graphs must be finalized before execute
            }
            else
            {
                // .bin: read graph metadata from the binary, then create the context from it
                if (!readFile(p_->modelPath, p_->binaryBuffer))
                {
                    logMsg("failed to read context binary '%s'", p_->modelPath.c_str());
                    return false;
                }
                if (sys.systemContextCreate(&p_->sysCtx) != QNN_SUCCESS)
                {
                    logMsg("systemContextCreate failed");
                    return false;
                }
                const QnnSystemContext_BinaryInfo_t *binInfo = nullptr;
                Qnn_ContextBinarySize_t binInfoSize = 0;
                if (sys.systemContextGetBinaryInfo(p_->sysCtx,
                                                   p_->binaryBuffer.data(),
                                                   (uint64_t)p_->binaryBuffer.size(),
                                                   &binInfo, &binInfoSize) != QNN_SUCCESS ||
                    binInfo == nullptr)
                {
                    logMsg("systemContextGetBinaryInfo failed");
                    return false;
                }
                binaryInfoGraphs(binInfo, &graphs, &numGraphs); // owned by sysCtx (kept alive)
                if (graphs == nullptr || numGraphs == 0)
                {
                    logMsg("context binary reports no graphs");
                    return false;
                }
                if (core.contextCreateFromBinary(p_->backend, nullptr, nullptr,
                                                 p_->binaryBuffer.data(),
                                                 (Qnn_ContextBinarySize_t)p_->binaryBuffer.size(),
                                                 &p_->context, 
                                                 p_->profileHandle) != QNN_SUCCESS)
                {
                    logMsg("contextCreateFromBinary failed");
                    return false;
                }
                needFinalize = false; // a context binary is already finalized
            }

            // --- per graph: retrieve handle, (finalize for DLC), prep IO tensors
            p_->numGraphs = numGraphs;
            p_->graphHandles.assign(numGraphs, nullptr);
            p_->inInfos.resize(numGraphs);
            p_->outInfos.resize(numGraphs);
            p_->inTensors.resize(numGraphs);
            p_->inConvert.resize(numGraphs);
            p_->outTensors.resize(numGraphs);

            // htp power settings
            if (p_->iface->backendId == QNN_BACKEND_ID_HTP && opts.htpPowerSetting == HtpPowerSettings::Performance) 
            {
                if (!p_->setupHtpPower(core))
                {
                    logMsg("setupHtpPower failed");
                    return false;
                }
            }
            else if (p_->iface->backendId != QNN_BACKEND_ID_HTP && (opts.htpPowerSetting != HtpPowerSettings::No_HTP))
            {
                logMsg("Backend is not HTP, HTP power settings will be ignored");
            }

            for (uint32_t g = 0; g < numGraphs; ++g)
            {
                const char *name = graphName(graphs[g]);
                if (core.graphRetrieve(p_->context, name, &p_->graphHandles[g]) != QNN_SUCCESS)
                {
                    logMsg("graphRetrieve('%s') failed", name ? name : "");
                    return false;
                }
                if (needFinalize &&
                    core.graphFinalize(p_->graphHandles[g], p_->profileHandle, nullptr) != QNN_SUCCESS)
                {
                    logMsg("graphFinalize('%s') failed", name ? name : "");
                    return false;
                }

                Qnn_Tensor_t *ins = nullptr, *outs = nullptr;
                uint32_t nIn = 0, nOut = 0;
                graphTensors(graphs[g], &ins, &nIn, &outs, &nOut);

                auto prepare = [&](Qnn_Tensor_t *src, uint32_t n,
                                   std::vector<TensorInfo> &infos,
                                   std::vector<Qnn_Tensor_t> &clients,
                                   std::vector<InputConvert> *conv) -> bool
                {
                    infos.resize(n);
                    clients.resize(n);
                    if (conv) conv->resize(n);

                    for (uint32_t i = 0; i < n; ++i)
                    {
                        // move these up here because we need NumElements for the staging buffer
                        const uint32_t rank = tensorRank(src[i]);
                        const uint32_t *dims = tensorDims(src[i]);
                        infos[i].name = tensorName(src[i]);
                        infos[i].dims.assign(dims, dims + rank);
                        infos[i].numElements = productDims(dims, rank);

                        if (tensorDataType(src[i]) == QNN_DATATYPE_FLOAT_32)
                        {
                            // if element is input and float32, it is not quantized
                            if (conv != nullptr) {
                                (*conv)[i].quantized = false;
                            }
                        }
                        else {
                            // if conv is null, it is output: output must be FLOAT32
                            // TODO: compare speed of in-graph conversion to F32 on DSP to CPU
                            if (conv == nullptr) {
                                logMsg("output tensors must be FLOAT32! If you want other outputs, add validation");
                                return false;
                            }
                            // otherwise, validate datatype
                            else {
                                // make conv assignments more readable
                                InputConvert &c = (*conv)[i];
                                size_t bytes; int32_t qMin; int32_t qMax;
                                
                                if (!fixedPointRange(tensorDataType(src[i]), bytes, qMin, qMax))
                                {
                                    logMsg("Input '%s': Unsupported input data type %d!", infos[i].name.c_str(), (int)tensorDataType(src[i]));
                                    return false;
                                }

                                // get quantization parameters
                                const Qnn_QuantizeParams_t &qp = tensorQuantParams(src[i]);
                                if (qp.encodingDefinition != QNN_DEFINITION_DEFINED) {
                                    logMsg("Input '%s': Encoding is not defined!", infos[i].name.c_str());
                                    return false;
                                }
                                if (qp.quantizationEncoding != QNN_QUANTIZATION_ENCODING_SCALE_OFFSET) {
                                    logMsg("Input '%s': Scale/offset encoding for is %d, need SCALE_OFFSET", infos[i].name.c_str(), (int)qp.quantizationEncoding);
                                    return false;
                                }

                                if (qp.scaleOffsetEncoding.scale <= 0)
                                {
                                    logMsg("Input '%s': Scale must be > 0!", infos[i].name.c_str());
                                    return false;
                                }

                                c.quantized = true;
                                c.dtype = tensorDataType(src[i]);
                                c.invScale = 1.0f / qp.scaleOffsetEncoding.scale;
                                c.offset = qp.scaleOffsetEncoding.offset;
                                c.qmin = qMin;
                                c.qmax = qMax;
                                c.staging.resize(infos[i].numElements * bytes);
                                logMsg("input '%s': dtype %d scale=%g offset=%d qmin=%d qmax=%d", infos[i].name.c_str(), (int)c.dtype, qp.scaleOffsetEncoding.scale, c.offset, c.qmin, c.qmax);
                            }

                        }

                        // client tensor: shallow copy of the descriptor (shares the
                        // name/dimensions owned by the DLC graphs array or the system
                        // context, both kept alive for our lifetime), switched to a
                        // RAW client buffer we point at execute time.
                        clients[i] = src[i];
                        tensorSetRawBuffer(clients[i], nullptr, 0);
                    }
                    return true;
                };

                if (!prepare(ins, nIn, p_->inInfos[g], p_->inTensors[g], &p_->inConvert[g]))
                    return false;
                if (!prepare(outs, nOut, p_->outInfos[g], p_->outTensors[g], nullptr))
                    return false;
            }
            p_->loaded = true;
            return true;
        }

        uint32_t QnnModel::numGraphs() const
        {
            return p_->numGraphs;
        }

        const std::vector<TensorInfo> &QnnModel::inputs(uint32_t graphIdx) const
        {
            return p_->inInfos.at(graphIdx);
        }

        const std::vector<TensorInfo> &QnnModel::outputs(uint32_t graphIdx) const
        {
            return p_->outInfos.at(graphIdx);
        }

        bool QnnModel::execute(uint32_t graphIdx,
                               const float *const *inputBuffers,
                               float *const *outputBuffers, bool printEvents)
        {
            if (!p_->loaded || graphIdx >= p_->numGraphs)
                return false;

            auto &core = p_->iface->QNN_INTERFACE_VER_NAME;
            auto &inT = p_->inTensors[graphIdx];
            auto &outT = p_->outTensors[graphIdx];
            auto &inI = p_->inInfos[graphIdx];
            auto &convert = p_->inConvert[graphIdx];
            auto &outI = p_->outInfos[graphIdx];

            // per-call timings, see CallProfile in QnnModel.h. Reset first so a failed
            // call never leaves the previous call's values.
            CallProfile &cp = p_->lastProfile;
            cp = CallProfile{};


            // input preparation: quantization into staging (or zero-copy pointer setup)
            const uint64_t prepStart = nowNs();
            for (size_t i = 0; i < inT.size(); ++i)
            {
                InputConvert &c = convert[i];
                if (!c.quantized) 
                {
                    // fp32 zero-copy: point the client buffers straight at the caller's
                    // float arrays (QNN only reads inputs, so the const_cast is safe).

                    tensorSetRawBuffer(inT[i], const_cast<float *>(inputBuffers[i]),
                                       (uint32_t)(inI[i].numElements * sizeof(float)));
                    continue;
                }
                const float *in = inputBuffers[i];
                size_t n = inI[i].numElements;
                void *buf = c.staging.data(); // staging sized in load() to numElements * bytes
                
                // match template to input layer buffer type
                switch(c.dtype)
                {
                    case QNN_DATATYPE_UFIXED_POINT_8: quantize(in, (uint8_t *)buf, n, c);   break;
                    case QNN_DATATYPE_SFIXED_POINT_8: quantize(in, (int8_t *)buf, n, c);    break;
                    case QNN_DATATYPE_UFIXED_POINT_16: quantize(in, (uint16_t *)buf, n, c); break;
                    case QNN_DATATYPE_SFIXED_POINT_16: quantize(in, (int16_t *)buf, n, c);  break;
                    default: return false;
                }
                tensorSetRawBuffer(inT[i], buf, (uint32_t)c.staging.size());
                

            }
            cp.quantizeNs = nowNs() - prepStart;
            
            for (size_t i = 0; i < outT.size(); ++i)
                tensorSetRawBuffer(outT[i], outputBuffers[i],
                                   (uint32_t)(outI[i].numElements * sizeof(float)));

            const uint64_t execStart = nowNs();
            Qnn_ErrorHandle_t err = core.graphExecute(p_->graphHandles[graphIdx],
                                                      inT.data(), (uint32_t)inT.size(),
                                                      outT.data(), (uint32_t)outT.size(),
                                                      p_->profileHandle, nullptr);
            cp.graphExecuteNs = nowNs() - execStart;
            
            // QNN profile events of this call (each graphExecute replaces the previous
            // call's events, so they must be read now). Read with the plain getEventData,
            // which the HTP and GPU backends support (the CPU backend only supports the
            // extended form and isn't profiled). Events are matched on type; unknown types
            // and events that can't be read are skipped.
            

            if (err == QNN_SUCCESS && p_->profileHandle && core.profileGetEvents)
            {
                const QnnProfile_EventId_t *events = nullptr;
                uint32_t numEvents = 0;
                if (core.profileGetEvents(p_->profileHandle, &events, &numEvents) == QNN_SUCCESS)
                {
                    for (uint32_t i = 0; i < numEvents; ++i)
                    {
                        QnnProfile_EventType_t type = 0;
                        uint64_t value = 0;
                        QnnProfile_EventData_t d = QNN_PROFILE_EVENT_DATA_INIT;
                        if (!core.profileGetEventData ||
                            core.profileGetEventData(events[i], &d) != QNN_SUCCESS)
                            continue;
                        type = d.type;
                        value = d.value;

                        // if this has sub-events
                        // // TODO: decide when we want to do anything with this
                        if (type == QNN_PROFILE_EVENTTYPE_EXECUTE) {
                            const QnnProfile_EventId_t *subEvents = nullptr;
                            uint32_t numSubEvents = 0;
                            core.profileGetSubEvents(events[i], &subEvents, &numSubEvents);
                            for (unsigned int j = 0; j < numSubEvents; ++j) {
                                QnnProfile_EventType_t subType = 0;
                                uint64_t subValue = 0;
                                QnnProfile_EventData_t sd = QNN_PROFILE_EVENT_DATA_INIT; 
                                if (!core.profileGetEventData || core.profileGetEventData(subEvents[j], &sd) != QNN_SUCCESS) {
                                    logMsg("failed to get subevent data for event type=%u", type);
                                    continue;
                                }
                                subType = sd.type;
                                subValue = sd.value;
                            }
                        }

                        // TODO: remove when dumping is complete
                        if (printEvents)
                            logMsg("  event type=%u value=%llu", type, (unsigned long long)value);

                        switch (type)
                        {
                        case QNN_PROFILE_EVENTTYPE_EXECUTE:
                            cp.qnnExecuteUs = (uint32_t)value; cp.present |= PF_QnnExecute; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_HOST_RPC_TIME_MICROSEC:
                            cp.hostRpcUs = (uint32_t)value; cp.present |= PF_HostRpc; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_HTP_RPC_TIME_MICROSEC:
                            cp.htpRpcUs = (uint32_t)value; cp.present |= PF_HtpRpc; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_ACCEL_TIME_MICROSEC:
                            cp.accelUs = (uint32_t)value; cp.present |= PF_Accel; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_ACCEL_EXCL_WAIT_TIME_MICROSEC:
                            cp.accelExclWaitUs = (uint32_t)value; cp.present |= PF_AccelExclWait; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_NUMBER_OF_HVX_THREADS:
                            cp.hvxThreads = (uint32_t)value; cp.present |= PF_HvxThreads; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_ACCEL_TIME_CYCLE:
                            cp.accelCycles = value; cp.present |= PF_AccelCycles; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_MISC_ACCEL_TIME_MICROSEC:
                            cp.miscAccelUs = (uint32_t)value; cp.present |= PF_MiscAccel; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_VTCM_ACQUIRE_TIME:
                            cp.vtcmAcquireUs = (uint32_t)value; cp.present |= PF_VtcmAcquire; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_RESOURCE_POWER_UP_TIME:
                            cp.powerUpUs = (uint32_t)value; cp.present |= PF_PowerUp; break;
                        case QNN_HTP_PROFILE_EVENTTYPE_GRAPH_EXECUTE_YIELD_COUNT:
                            cp.yieldCount = (uint32_t)value; cp.present |= PF_YieldCount; break;
                        default:
                            break; // other events (and node sub-events, not read here yet)
                        }
                    }
                }
            }

            if (err != QNN_SUCCESS)
            {
                logMsg("graphExecute failed (err=%lld)", (long long)err);
                return false;
            }
            return true;
        }

        const CallProfile &QnnModel::lastProfile() const { return p_->lastProfile; }
    } // namespace qnn
} // namespace ar
