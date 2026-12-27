#pragma once
// OblivionBenchmarkStats.h
// Benchmark-owned math/report helpers. No renderer/gameplay dependencies.
// Keeps frame-time statistics deterministic and testable.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace ob::benchstats {

struct SampleStats {
    double avg = 0.0;
    double median = 0.0;
    double min = 0.0;
    double max = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;
    double onePercentLowFps = 0.0; // FPS of frames slower than 99th-percentile frame time
    uint64_t count = 0;
};

inline double SafeFinite(double v) {
    return (std::isfinite(v) ? v : 0.0);
}

inline double PercentileSorted(const std::vector<double>& sorted, double p) {
    // Nearest-rank on sorted ascending values, clamped. p in [0,1].
    if (sorted.empty()) return 0.0;
    if (p <= 0.0) return sorted.front();
    if (p >= 1.0) return sorted.back();
    const size_t idx = static_cast<size_t>(std::floor(p * static_cast<double>(sorted.size() - 1)));
    return sorted[(std::min)(idx, sorted.size() - 1)];
}

inline double MedianSorted(const std::vector<double>& sorted) {
    if (sorted.empty()) return 0.0;
    const size_t n = sorted.size();
    const size_t mid = n / 2;
    if ((n % 2) == 1) return sorted[mid];
    return (sorted[mid - 1] + sorted[mid]) * 0.5;
}

inline SampleStats ComputeSampleStats(const std::vector<double>& samples) {
    SampleStats s;
    s.count = static_cast<uint64_t>(samples.size());
    if (samples.empty()) return s;
    std::vector<double> sorted;
    sorted.reserve(samples.size());
    double sum = 0.0;
    s.min = std::numeric_limits<double>::infinity();
    s.max = -std::numeric_limits<double>::infinity();
    for (double v : samples) {
        v = SafeFinite(v);
        sorted.push_back(v);
        sum += v;
        s.min = (std::min)(s.min, v);
        s.max = (std::max)(s.max, v);
    }
    std::sort(sorted.begin(), sorted.end());
    s.avg = sum / static_cast<double>(sorted.size());
    s.median = MedianSorted(sorted);
    s.p95 = PercentileSorted(sorted, 0.95);
    s.p99 = PercentileSorted(sorted, 0.99);
    // 1% low FPS: use p99 frame-time (worst 1% by frame time). Higher ms => lower FPS.
    // Explicit definition: FPS = 1000 / p99_frame_time_ms when p99 > 0.
    s.onePercentLowFps = (s.p99 > 0.0) ? (1000.0 / s.p99) : 0.0;
    if (!std::isfinite(s.min)) s.min = 0.0;
    if (!std::isfinite(s.max)) s.max = 0.0;
    return s;
}

struct GpuSampleValidity {
    uint64_t attempted = 0;   // frames where a GPU timing sample was evaluated
    uint64_t accepted = 0;    // valid samples used in stats
    uint64_t rejected = 0;    // not accepted (any reason)
    uint64_t unavailable = 0; // timing not available / not ready
    uint64_t stale = 0;       // age > maxAcceptedAgeFrames
    uint64_t zeroOrInvalid = 0; // <=0 or non-finite
    uint64_t disjoint = 0;    // disjoint timestamp query result (renderer-reported or probe-observed)
    uint64_t readbackError = 0; // timestamp readback failure/corruption
    // Renderer currently does not expose disjoint/error counters in RenderStats.
    // When unavailable from renderer, keep 0 and report semantics as "not_exposed_by_renderer".
    bool disjointCounterExposed = false;
};

// Classify a RenderStats-style GPU timing sample without blocking.
// Renderer currently exposes availability/age/value; disjoint/error counters are unavailable
// unless renderer reports them. We never count unavailable as accepted.
inline void ClassifyGpuTimingSample(bool gpuTimingAvailable,
                                    uint32_t gpuTimingAgeFrames,
                                    float gpuRenderTimeMs,
                                    uint32_t maxAcceptedAgeFrames,
                                    GpuSampleValidity& out) {
    ++out.attempted;
    if (!gpuTimingAvailable) {
        ++out.unavailable;
        ++out.rejected;
        return;
    }
    if (gpuTimingAgeFrames > maxAcceptedAgeFrames) {
        ++out.stale;
        ++out.rejected;
        return;
    }
    const double ms = static_cast<double>(gpuRenderTimeMs);
    if (!(ms > 0.0) || !std::isfinite(ms)) {
        ++out.zeroOrInvalid;
        ++out.rejected;
        return;
    }
    ++out.accepted;
}

// Extended classifier for code paths that can observe disjoint/readback errors
// (e.g. custom probe query loops or future renderer counters).
inline void ClassifyGpuTimingSampleEx(bool gpuTimingAvailable,
                                      bool disjointSeen,
                                      bool readbackErrorSeen,
                                      uint32_t gpuTimingAgeFrames,
                                      float gpuRenderTimeMs,
                                      uint32_t maxAcceptedAgeFrames,
                                      GpuSampleValidity& out) {
    ++out.attempted;
    out.disjointCounterExposed = true;
    if (disjointSeen) {
        ++out.disjoint;
        ++out.rejected;
        return;
    }
    if (readbackErrorSeen) {
        ++out.readbackError;
        ++out.rejected;
        return;
    }
    if (!gpuTimingAvailable) {
        ++out.unavailable;
        ++out.rejected;
        return;
    }
    if (gpuTimingAgeFrames > maxAcceptedAgeFrames) {
        ++out.stale;
        ++out.rejected;
        return;
    }
    const double ms = static_cast<double>(gpuRenderTimeMs);
    if (!(ms > 0.0) || !std::isfinite(ms)) {
        ++out.zeroOrInvalid;
        ++out.rejected;
        return;
    }
    ++out.accepted;
}

inline std::string JsonEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(c));
                out += buf;
            } else {
                out += static_cast<char>(c);
            }
            break;
        }
    }
    return out;
}

} // namespace ob::benchstats

