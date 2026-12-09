#pragma once
#include "QnnModel.h"
#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>
#include <ctime>

// TODO: node times for 400

namespace ar {
    namespace qnn {

        // option struct to pass to profiler, taken from command line args
        struct ProfilerOptions {
            float seconds = 0;       // --profile <SEC>, 0 = off
            std::string outPrefix;   // --out <DIR>: creates DIR, files are DIR/<name>.times/.dump/.meta
                                     // (<name> = last part of DIR, e.g. runs/w8a16 → runs/w8a16/w8a16.times)
            bool writeTimes = false; // --times: write the per-period rows (binary)
            bool writeDump = false;  // --dump: write the model output (f32)
            std::string label;       // --label <name> (goes in metadata)
        };

        //the format of a period row
        struct PeriodRow {
            uint64_t renderStartNs = 0;     // render() entry      → gaps between periods = scheduling (8)
            uint64_t executeStartNs = 0;    // before QnnModel::execute() → input prep = this − renderStart (1)
            uint64_t executeEndNs = 0;      // after QnnModel::execute()  → whole model call (2–6)
            uint64_t renderEndNs = 0;       // render() exit       → output handling (7)
            int32_t  cpu = 0;               // sched_getcpu()
            ar::qnn::CallProfile qnn;   // copied from model.lastProfile()
        };
        // rows are written to the --times file with a raw fwrite
        static_assert(std::is_trivially_copyable_v<PeriodRow>, "PeriodRow must be trivially copyable");

        // ExecuteStart/End surround QnnModel::execute() (quantize + graphExecute + event
        // read), not core.graphExecute() alone (that is qnn.graphExecuteNs)
        enum class Mark {
            RenderStart,
            ExecuteStart,
            ExecuteEnd,
            RenderEnd
        };

        class QnnProfiler {
            public:
                QnnProfiler(const ProfilerOptions &initOptions);
                QnnProfiler(const QnnProfiler&) = delete;
                QnnProfiler &operator=(const QnnProfiler &) = delete;
                ~QnnProfiler();  // closes any output file finish() didn't
                
                // Allocates the rows/dump and opens the output files, so a bad path fails
                // here instead of after the run. Creates the --out directory (and parents), then
                // opens <out>/<name>.times (--times), <out>/<name>.dump (--dump), and
                // <out>/<name>.meta whenever either is written.
                // Returns false if a file can't be opened.
                bool setup(unsigned int sampleRate, unsigned int periodSize, size_t dumpSamplesPerPeriod);
                // Writes the recorded rows, dump and metadata into the open files and closes them.
                bool finish();
                bool recording() const;

                // things used in render loop

                void mark(Mark when);
                void recordQnn(const CallProfile &lastProfile);
                void dumpOutput(const float *out);
                void endPeriod();

                // metadata (all stored, written by writeMetadata() at the end)

                void setLoadNs(uint64_t loadNs);
                void setWarmupNs(uint64_t warmupNs);
                void setModelInfo(const std::string &model, const std::string &backend, ProfileLevel level);
                void addMetadata(const std::string &key, const std::string &value);  // any extra key=value line

            private:
                // Writes the metadata (key=value per line) to f. Called from finish(), on the
                // audio thread, so it also records that thread's affinity and scheduler.
                bool writeMetadata(FILE *f, size_t rowsWritten) const;
                void closeFiles();

                ProfilerOptions opts_;
                bool isRecording_ = false;
                std::vector<PeriodRow> rows_;
                std::vector<float> dump_;
                unsigned int maxRows_ = 0;
                unsigned int row_ = 0;
                unsigned int sampleRate_ = 0;
                unsigned int periodSize_ = 0;
                // output files, opened in setup(), written and closed in finish()
                FILE *timesFile_ = nullptr;
                FILE *dumpFile_ = nullptr;
                FILE *metaFile_ = nullptr;
                std::string outBase_;  // "<out>/<name>", set in setup(); files add .times/.dump/.meta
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
