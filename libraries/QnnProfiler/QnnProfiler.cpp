#include "QnnProfiler.h"
#include "MonotonicClock.h"
#include <cstddef>
#include <sched.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <sys/stat.h>
#include <algorithm>


namespace ar {
    namespace qnn {

        namespace {

            // bump when PeriodRow's layout changes meaning (field offsets are written anyway)
            constexpr int kFormatVersion = 1;

            // one entry per PeriodRow field: name, numpy-style type, unit, byte offset
            struct FieldDesc {
                const char *name;
                const char *type;
                const char *unit;
                size_t offset;
            };

// for NumPy datatype comprehension
#define ROW_FIELD(member, type, unit) { #member, type, unit, offsetof(PeriodRow, member) }
            const FieldDesc kFields[] = {
                ROW_FIELD(renderStartNs, "u64", "ns"),
                ROW_FIELD(executeStartNs, "u64", "ns"),
                ROW_FIELD(executeEndNs, "u64", "ns"),
                ROW_FIELD(renderEndNs, "u64", "ns"),
                ROW_FIELD(cpu, "i32", "cpu"),
                ROW_FIELD(qnn.quantizeNs, "u64", "ns"),
                ROW_FIELD(qnn.graphExecuteNs, "u64", "ns"),
                ROW_FIELD(qnn.present, "u32", "bits"),
                ROW_FIELD(qnn.qnnExecuteUs, "u32", "us"),
                ROW_FIELD(qnn.hostRpcUs, "u32", "us"),
                ROW_FIELD(qnn.htpRpcUs, "u32", "us"),
                ROW_FIELD(qnn.accelUs, "u32", "us"),
                ROW_FIELD(qnn.accelExclWaitUs, "u32", "us"),
                ROW_FIELD(qnn.hvxThreads, "u32", "count"),
                ROW_FIELD(qnn.accelCycles, "u64", "cycles"),
                ROW_FIELD(qnn.miscAccelUs, "u32", "us"),
                ROW_FIELD(qnn.vtcmAcquireUs, "u32", "us"),
                ROW_FIELD(qnn.powerUpUs, "u32", "us"),
                ROW_FIELD(qnn.yieldCount, "u32", "count"),
            };
#undef ROW_FIELD

            // CallProfile::present bit names; bit numbers come from the enum in `QnnModel.h`
            struct BitDesc {
                const char *name;
                uint32_t mask;
            };
            const BitDesc kPresentBits[] = {
                {"QnnExecute", PF_QnnExecute}, {"HostRpc", PF_HostRpc},
                {"HtpRpc", PF_HtpRpc},         {"Accel", PF_Accel},
                {"AccelExclWait", PF_AccelExclWait}, {"HvxThreads", PF_HvxThreads},
                {"AccelCycles", PF_AccelCycles}, {"MiscAccel", PF_MiscAccel},
                {"VtcmAcquire", PF_VtcmAcquire}, {"PowerUp", PF_PowerUp},
                {"YieldCount", PF_YieldCount},
            };

            const char *levelName(ProfileLevel level)
            {
                switch (level) {
                    case ProfileLevel::Basic: return "basic";
                    case ProfileLevel::Detailed: return "detailed";
                    default: return "off";
                }
            }

            const char *policyName(int policy)
            {
                switch (policy) {
                    case SCHED_FIFO: return "SCHED_FIFO";
                    case SCHED_RR: return "SCHED_RR";
                    case SCHED_OTHER: return "SCHED_OTHER";
                    default: return "other";
                }
            }

            // CPUs the calling thread may run on, e.g. "7" or "0,1,2,3,4,5,6,7"
            std::string affinityList()
            {
                cpu_set_t set;
                CPU_ZERO(&set);
                if (sched_getaffinity(0, sizeof(set), &set) != 0)
                    return "unknown";
                std::string s;
                for (int c = 0; c < CPU_SETSIZE; ++c) {
                    if (CPU_ISSET(c, &set)) {
                        if (!s.empty())
                            s += ',';
                        s += std::to_string(c);
                    }
                }
                return s;
            }

            // cpufreq governor of every online CPU, e.g. "performance,performance,..."
            std::string governorList()
            {
                const long n = sysconf(_SC_NPROCESSORS_CONF);
                std::string s;
                for (long c = 0; c < n; ++c) {
                    char path[96];
                    snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%ld/cpufreq/scaling_governor", c);
                    char gov[64] = "unknown";
                    if (FILE *f = fopen(path, "r")) {
                        if (fscanf(f, "%63s", gov) != 1)
                            snprintf(gov, sizeof(gov), "unknown");
                        fclose(f);
                    }
                    if (c > 0)
                        s += ',';
                    s += gov;
                }
                return s;
            }

            // mkdir -p: creates dir and any missing parents; true if it exists as a directory afterwards
            bool makeDirs(const std::string &dir)
            {
                for (size_t pos = 1; pos <= dir.size(); ++pos) {
                    if (pos != dir.size() && dir[pos] != '/')
                        continue;
                    const std::string part = dir.substr(0, pos);
                    if (mkdir(part.c_str(), 0755) != 0 && errno != EEXIST) {
                        fprintf(stderr, "QnnProfiler: cannot create directory '%s': %s\n", part.c_str(), strerror(errno));
                        return false;
                    }
                }
                struct stat st;
                if (stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                    fprintf(stderr, "QnnProfiler: '%s' exists but is not a directory\n", dir.c_str());
                    return false;
                }
                return true;
            }

            // Opens one output file for writing; warns if it already exists (it gets overwritten).
            // Returns nullptr (and prints why) if it can't be opened.
            FILE *openOutput(const std::string &path, const char *what)
            {
                if (access(path.c_str(), F_OK) == 0)
                    fprintf(stderr, "QnnProfiler: %s file '%s' already exists, overwriting\n", what, path.c_str());
                FILE *f = fopen(path.c_str(), "wb");
                if (!f)
                    fprintf(stderr, "QnnProfiler: cannot open %s file '%s': %s\n", what, path.c_str(), strerror(errno));
                return f;
            }

        } // namespace

        QnnProfiler::QnnProfiler(const ProfilerOptions &initOptions) : opts_(initOptions) {}

        QnnProfiler::~QnnProfiler() { closeFiles(); }

        // closes whatever is still open (setup() failure, or finish() not reached)
        void QnnProfiler::closeFiles()
        {
            for (FILE **f : {&timesFile_, &dumpFile_, &metaFile_}) {
                if (*f) {
                    fclose(*f);
                    *f = nullptr;
                }
            }
        }

        bool QnnProfiler::setup(unsigned int sampleRate, unsigned int periodSize, size_t dumpSamplesPerPeriod) {
            if (!sampleRate || !periodSize) return false;
            sampleRate_ = sampleRate;
            periodSize_ = periodSize;
            const float secs = opts_.seconds > 0 ? opts_.seconds : 0.0f;
            maxRows_ = (unsigned)(opts_.seconds * sampleRate / periodSize);
            rows_.assign(maxRows_, PeriodRow{});

            if (!opts_.writeDump) {
                dumpSamplesPerPeriod_ = 0;
            }
            else { 
                dumpSamplesPerPeriod_ = dumpSamplesPerPeriod;
                if (dumpSamplesPerPeriod == 0) fprintf(stderr, "QnnProfiler: --dump given but dumpSamplesPerPeriod is 0, no dump file will be written\n");
                dump_.assign((size_t)maxRows_ * dumpSamplesPerPeriod, 0.0f); 
            }
            row_ = 0;

            // open the output files now, so a bad path fails before the run, not after it
            closeFiles();  // in case setup() is called twice
            const bool times = opts_.writeTimes;
            const bool dump = dumpSamplesPerPeriod_ > 0;
            if (maxRows_ == 0 || (!times && !dump))
                return true;  // nothing will be written
            // --out runs/w8a16 → directory runs/w8a16, files runs/w8a16/w8a16.*
            std::string dir = opts_.outPrefix;
            
            while (dir.size() > 1 && dir.back() == '/')
                dir.pop_back();  // "out/" → "out"
        
            const std::string name = dir.substr(dir.find_last_of('/') + 1);  // npos + 1 == 0
        
            if (name.empty() || name == "." || name == "..") {
                fprintf(stderr, "QnnProfiler: --times/--dump need --out <DIR> (got '%s')\n", opts_.outPrefix.c_str());
                maxRows_ = 0;
                return false;
            }

            if (!makeDirs(dir)) {maxRows_ = 0; return false;}
            outBase_ = dir + "/" + name;
            const std::string &base = outBase_;
            
            if ((times && !(timesFile_ = openOutput(base + ".times", "times"))) ||
                (dump && !(dumpFile_ = openOutput(base + ".dump", "dump"))) ||
                !(metaFile_ = openOutput(base + ".meta", "metadata"))) {
                closeFiles();
                maxRows_= 0;
                return false;
            }

            return true;
        }

        void QnnProfiler::endPeriod() { if (recording()) ++row_; }

        bool QnnProfiler::finish() {
            bool ok = true;
            if (maxRows_ == 0) return ok;

            if (timesFile_) {
                if (fwrite(rows_.data(), sizeof(PeriodRow), row_, timesFile_) != row_) {
                    fprintf(stderr, "QnnProfiler: short write to times file\n");
                    ok = false;
                }
                
                if (fclose(timesFile_) != 0) {
                    fprintf(stderr, "QnnProfiler: failed to close times file\n");
                    ok = false;
                }
                timesFile_ = nullptr;
            }

            if (dumpFile_) {
                const size_t dumpCount = (size_t)row_ * dumpSamplesPerPeriod_;
                if (fwrite(dump_.data(), sizeof(float), dumpCount, dumpFile_) != dumpCount) {
                    fprintf(stderr, "QnnProfiler: short write to dump file\n");
                    ok = false;
                }

                if (fclose(dumpFile_) != 0) {
                    fprintf(stderr, "QnnProfiler: failed to close dump file\n");
                    ok = false;
                } 
                dumpFile_ = nullptr;
            }
            if (metaFile_) {
                if (!writeMetadata(metaFile_, (size_t)row_)) ok = false;
            
                if (fclose(metaFile_) != 0) {
                    fprintf(stderr, "QnnProfiler: failed to close metadata file\n");
                    ok = false;
                }
                metaFile_ = nullptr;     
            }
            // summary line
            const double budgetNs = 1e9 * periodSize_ / sampleRate_;
            uint64_t maxRender = 0, sumRender = 0, maxGap = 0;
            unsigned over100 = 0;
            
            for (unsigned i = 0; i < row_; ++i) {
                const uint64_t t = rows_[i].renderEndNs - rows_[i].renderStartNs;
                sumRender += t;
                maxRender = std::max(maxRender, t);
                over100 += t > budgetNs;
                if (i > 0)
                    maxGap = std::max(maxGap, rows_[i].renderStartNs - rows_[i - 1].renderStartNs);
            }
            printf("[profile] label=%s periods=%u budget_us=%.1f render_mean_us=%.1f render_max_us=%.1f over100=%u max_gap_us=%.1f\n",
                    opts_.label.c_str(), row_, budgetNs / 1e3,
                    row_ ? sumRender / 1e3 / row_ : 0.0, maxRender / 1e3, over100, maxGap / 1e3);
           
            return ok;
        }
        
        bool QnnProfiler::recording() const { return row_ < maxRows_; }

        // called in render() loop

        void QnnProfiler::mark(Mark when) {
            // TODO: this may be able to be optimized by representing mark timing in an array rather than struct fields
            
            if (!recording()) return;
            const uint64_t t = ar::qnn::nowNs();
            PeriodRow &r = rows_[row_];

            switch (when) {
                case Mark::RenderStart: r.renderStartNs = t; r.cpu = sched_getcpu(); break;
                case Mark::ExecuteStart: r.executeStartNs = t; break;
                case Mark::ExecuteEnd: r.executeEndNs = t; break;
                case Mark::RenderEnd: r.renderEndNs = t; break;
            }           
        }

        // copies internal `QnnModel` and backend timing info, written to file in `finish()`
        void QnnProfiler::recordQnn(const CallProfile &lastProfile) {
            if (!recording()) return;
            PeriodRow &r = rows_[row_];
            r.qnn = lastProfile;
        }

        // Copies model output floats to dump vector, written to .dump file in `finish()`
        void QnnProfiler::dumpOutput(const float *out) {
            const size_t n = dumpSamplesPerPeriod_;
            if (n == 0 || !recording()) return;
            memcpy(&dump_[row_ * n], out, n * sizeof(float));
        }

        // metadata before render() loop

        void QnnProfiler::setLoadNs(uint64_t loadNs) { loadNs_ = loadNs; }

        void QnnProfiler::setWarmupNs(uint64_t warmupNs) { warmupNs_ = warmupNs; }

        void QnnProfiler::setModelInfo(const std::string &model, const std::string &backend, ProfileLevel level)
        {
            model_ = model;
            backend_ = backend;
            level_ = level;
        }

        void QnnProfiler::addMetadata(const std::string &key, const std::string &value)
        {
            extraMeta_.emplace_back(key, value);
        }

        bool QnnProfiler::writeMetadata(FILE *f, size_t rowsWritten) const
        {

            // run info
            fprintf(f, "format_version=%d\n", kFormatVersion);
            fprintf(f, "label=%s\n", opts_.label.c_str());
            fprintf(f, "model=%s\n", model_.c_str());
            fprintf(f, "backend=%s\n", backend_.c_str());
            fprintf(f, "profile_level=%s\n", levelName(level_));

            // audio setup info
            fprintf(f, "sample_rate=%u\n", sampleRate_);
            fprintf(f, "period_size=%u\n", periodSize_);
            fprintf(f, "budget_us=%.3f\n", sampleRate_ ? 1e6 * periodSize_ / sampleRate_ : 0.0);
            fprintf(f, "profile_seconds=%g\n", opts_.seconds);
            fprintf(f, "max_rows=%u\n", maxRows_);

            // one-off timings
            fprintf(f, "load_ns=%llu\n", (unsigned long long)loadNs_);
            fprintf(f, "warmup_ns=%llu\n", (unsigned long long)warmupNs_);

            // engine state, read from the calling (audio) thread and sysfs
            int policy = sched_getscheduler(0);
            struct sched_param sp = {};
            sched_getparam(0, &sp);
            fprintf(f, "sched_policy=%s\n", policy >= 0 ? policyName(policy) : "unknown");
            fprintf(f, "sched_priority=%d\n", sp.sched_priority);
            fprintf(f, "cpu_affinity=%s\n", affinityList().c_str());
            fprintf(f, "governors=%s\n", governorList().c_str());

            // --times file layout
            fprintf(f, "times_path=%s\n", opts_.writeTimes ? (outBase_ + ".times").c_str() : "");
            fprintf(f, "clock=CLOCK_MONOTONIC\n");
            fprintf(f, "rows=%zu\n", rowsWritten);
            fprintf(f, "row_bytes=%zu\n", sizeof(PeriodRow)); //compiler insers padding before CallProfile
            fprintf(f, "fields=");  // name:type:unit@offset, comma-separated
            for (size_t i = 0; i < sizeof(kFields) / sizeof(kFields[0]); ++i)
                fprintf(f, "%s%s:%s:%s@%zu", i ? "," : "", kFields[i].name, kFields[i].type,
                        kFields[i].unit, kFields[i].offset);
            fprintf(f, "\npresent_bits=");  // name:bit
            for (size_t i = 0; i < sizeof(kPresentBits) / sizeof(kPresentBits[0]); ++i)
                fprintf(f, "%s%s:%d", i ? "," : "", kPresentBits[i].name, __builtin_ctz(kPresentBits[i].mask));
            fprintf(f, "\n");

            // --dump file layout
            fprintf(f, "dump_path=%s\n", dumpSamplesPerPeriod_ ? (outBase_ + ".dump").c_str() : "");
            fprintf(f, "dump_dtype=f32\n");
            fprintf(f, "dump_samples_per_period=%zu\n", dumpSamplesPerPeriod_);

            // anything the project added
            for (const auto &kv : extraMeta_)
                fprintf(f, "%s=%s\n", kv.first.c_str(), kv.second.c_str());

            // the caller (finish()) closes f
            if (ferror(f)) {
                fprintf(stderr, "QnnProfiler: write error on metadata file\n");
                return false;
            }
            return true;
        }
    } // namespace qnn
} // namespace ar
