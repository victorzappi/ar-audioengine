#pragma once
#include "QnnModel.h"
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

// TODO: node times for 400

namespace ar {
    namespace qnn {

        // option struct to pass to profiler, taken from command line args
        struct ProfilerOptions {
            float seconds = 0;       // --profile <SEC>, 0 = off
            std::string timesPath;   // --times <FILE> (binary rows)
            std::string dumpPath;    // --dump <FILE> (model output, f32)
            std::string label;       // --label <name> (goes in metadata)
        };

        //the format of a period row
        struct PeriodRow {
            uint64_t renderStartNs = 0;     // render() entry      → gaps between periods = scheduling (8)
            uint64_t inputsReadyNs = 0;     // after input prep    → (1)
            uint64_t modelStartNs = 0;      // before execute()
            uint64_t modelEndNs = 0;        // after execute()     → whole model call (2–6)
            uint64_t renderEndNs = 0;       // render() exit       → output handling (7)
            int32_t  cpu = 0;               // sched_getcpu()
            ar::qnn::CallProfile qnn;   // copied from model.lastProfile()
        };
        // rows are written to the --times file with a raw fwrite
        static_assert(std::is_trivially_copyable_v<PeriodRow>, "PeriodRow must be trivially copyable");

        enum class Mark {
            RenderStart,
            InputsReady,
            ModelStart,
            ModelEnd,
            RenderEnd
        };

        class QnnProfiler {
            public:
                QnnProfiler(const ProfilerOptions &initOptions);
                QnnProfiler(const QnnProfiler&) = delete;
                QnnProfiler &operator=(const QnnProfiler &) = delete;
                bool setup(unsigned int sampleRate, unsigned int periodSize, size_t dumpSamplesPerPeriod);
                bool recording(bool isRecording);
                // metadata (all stored, written by writeMetadata() at the end)
                void setLoadNs(uint64_t loadNs);
                void setWarmupNs(uint64_t warmupNs);
                void setModelInfo(const std::string &model, const std::string &backend, ProfileLevel level);
                void addMetadata(const std::string &key, const std::string &value);  // any extra key=value line
                void mark(Mark when);
            private:
                // Writes "<times or dump path>.meta" (key=value per line). Called from finish(),
                // on the audio thread, so it also records that thread's affinity and scheduler.
                bool writeMetadata(size_t rowsWritten) const;

                ProfilerOptions opts_;
                bool isRecording_;
                std::vector<PeriodRow> rows_;
                std::vector<float> dump_;
                unsigned int maxRows_;
                unsigned int row_;
                unsigned int sampleRate_;
                unsigned int periodSize_;
                size_t dumpSamplesPerPeriod_ = 0;
                uint64_t loadNs_ = 0;
                uint64_t warmupNs_ = 0;
                std::string model_;
                std::string backend_;
                ProfileLevel level_ = ProfileLevel::Off;
                std::vector<std::pair<std::string, std::string>> extraMeta_;
        };

    }
}
