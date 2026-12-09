#include "QnnProfiler.h"

#include <cstddef>
#include <cstdio>
#include <sched.h>
#include <unistd.h>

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

#define ROW_FIELD(member, type, unit) { #member, type, unit, offsetof(PeriodRow, member) }
            const FieldDesc kFields[] = {
                ROW_FIELD(renderStartNs, "u64", "ns"),
                ROW_FIELD(inputsReadyNs, "u64", "ns"),
                ROW_FIELD(modelStartNs, "u64", "ns"),
                ROW_FIELD(modelEndNs, "u64", "ns"),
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

            // CallProfile::present bit names; bit numbers come from the enum itself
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

        } // namespace

        QnnProfiler::QnnProfiler(const ProfilerOptions &initOptions) : opts_(initOptions) {}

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

        bool QnnProfiler::writeMetadata(size_t rowsWritten) const
        {
            const std::string &base = !opts_.timesPath.empty() ? opts_.timesPath : opts_.dumpPath;
            if (base.empty())
                return true;  // nothing written to disk, so nothing to describe
            const std::string path = base + ".meta";

            FILE *f = fopen(path.c_str(), "w");
            if (!f) {
                fprintf(stderr, "QnnProfiler: cannot open metadata file '%s'\n", path.c_str());
                return false;
            }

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
            fprintf(f, "times_path=%s\n", opts_.timesPath.c_str());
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
            fprintf(f, "dump_path=%s\n", opts_.dumpPath.c_str());
            fprintf(f, "dump_dtype=f32\n");
            fprintf(f, "dump_samples_per_period=%zu\n", dumpSamplesPerPeriod_);

            // anything the project added
            for (const auto &kv : extraMeta_)
                fprintf(f, "%s=%s\n", kv.first.c_str(), kv.second.c_str());

            const bool ok = !ferror(f);
            fclose(f);
            if (!ok)
                fprintf(stderr, "QnnProfiler: write error on metadata file '%s'\n", path.c_str());
            return ok;
        }

        
    } // namespace qnn
} // namespace ar
