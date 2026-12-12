// Water-bladder strap-fracture solver.
//
// PDE on the unit square membrane (0,1)^2, w=0 on all four edges:
//     -Delta w + k(x) w = p        (p uniform)
//
// Four full-height straps (y direction), each of width 1/8, centred at
// x = 1/8, 3/8, 5/8, 7/8. Inside an intact strap k = K, elsewhere k = 0.
// Total liquid volume (including the 0.01*p hose term):
//     V = integral(w) + 0.01 p
//
// A strap breaks permanently once its in-strap average deflection reaches
// its (positive) threshold. Multiple straps that reach the limit together
// break in the same round; breakage keeps V fixed and chains are allowed.
//
// The core elliptic solve uses a y-direction sine spectral expansion
// coupled with a tridiagonal (Thomas) solve in x. An independent 2-D
// finite-difference conjugate-gradient solver provides convergence
// cross-checking. Both solvers route every allocation through a tracked
// allocator so peak working memory can be reported and bounded (32 MiB).
#ifndef BLADDER_SOLVER_H
#define BLADDER_SOLVER_H

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bladder {

// Maximum peak working memory permitted for the solver (32 MiB).
constexpr std::size_t MEMORY_LIMIT_BYTES = 32ull * 1024ull * 1024ull;

// Number of straps (1..4), arranged along x and spanning all of y.
constexpr int NUM_STRAPS = 4;

struct Params {
    double K = 100.0;                       // stiffness inside intact straps
    double threshold[NUM_STRAPS] = {0.4, 0.6, 0.7, 0.4};
    double hoseCoeff = 0.01;                // V = integral(w) + hoseCoeff * p
    // Piecewise-linear target sequence of total volumes V in [0, 2].
    std::vector<double> targets;
    // Spectral grid sizes (x: N intervals, y: M modes), largest first.
    std::vector<int> levelsN = {1024, 512, 256};
    int fdCheckN = 256;                     // FD cross-check grid intervals
    // Relative tolerance grouping straps that reach the limit "together".
    double breakTolRel = 1e-9;
};

struct FractureEvent {
    std::vector<int> straps;        // 1-based strap numbers broken this round
    double V = 0.0;                 // volume held fixed while breaking
    double pressureBefore = 0.0;    // equilibrium p just before this round
    double pressureAfter = 0.0;     // equilibrium p immediately after
};

struct TargetPoint {
    double V = 0.0;
    double pressure = 0.0;          // equilibrium pressure at that target
    std::vector<int> intact;        // 1-based straps still intact there
};

struct RunResult {
    std::vector<FractureEvent> events;
    std::vector<TargetPoint> targetPoints;
    std::vector<double> finalIntegral;   // per level, integral(w) at end
};

struct ConvergenceRow {
    int levelN = 0;
    std::vector<double> breakV;          // event fracture volumes
    std::vector<double> pBefore;         // event pre-break pressures
    std::vector<double> pAfter;          // event post-break pressures
    std::vector<double> targetP;         // equilibrium pressures at targets
    double fdMaxAbsPressure = 0.0;       // max |p_spectral - p_FD| on configs
    int fdMaxIterations = 0;
    std::size_t peakMemoryBytes = 0;
};

struct FullResult {
    RunResult primary;                   // finest-level run
    std::vector<ConvergenceRow> convergence;
    std::size_t peakMemoryBytes = 0;
    std::string error;                   // empty on success
};

// Tracked allocator: throws std::bad_alloc (via a custom exception message)
// if cumulative live usage would exceed the 32 MiB working-memory limit.
class MemoryTracker {
public:
    static MemoryTracker& instance();
    void* allocate(std::size_t bytes);
    void deallocate(void* p, std::size_t bytes);
    std::size_t peakBytes() const { return peak_; }
    std::size_t liveBytes() const { return live_; }
    void reset();

private:
    std::size_t live_ = 0;
    std::size_t peak_ = 0;
};

template <class T>
struct TrackedAllocator {
    using value_type = T;
    TrackedAllocator() = default;
    template <class U>
    TrackedAllocator(const TrackedAllocator<U>&) {}
    T* allocate(std::size_t n) {
        return static_cast<T*>(MemoryTracker::instance().allocate(n * sizeof(T)));
    }
    void deallocate(T* p, std::size_t n) {
        MemoryTracker::instance().deallocate(p, n * sizeof(T));
    }
    template <class U>
    bool operator==(const TrackedAllocator<U>&) const { return true; }
    template <class U>
    bool operator!=(const TrackedAllocator<U>&) const { return false; }
};

template <class T>
using TrackedVector = std::vector<T, TrackedAllocator<T>>;

// Run the complete fill/drain simulation described by p.
FullResult simulate(const Params& p);

}  // namespace bladder
#endif  // __cplusplus

// ---- C ABI: the same library can be linked / dlopen'd from other runtimes.
#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>

// Returns an opaque handle; *err is set to a static message on failure (else
// left untouched). Call bladder_free_result on the handle when finished.
typedef struct BladderFullResult BladderFullResult;

BladderFullResult* bladder_simulate(
    double K, const double* thresholds, int nThresholds,
    double hoseCoeff, const double* targets, int nTargets,
    const int* levelsN, int nLevels, int fdCheckN, const char** err);

void bladder_free_result(BladderFullResult* h);

// Accessors (return 0 / -1 sentinels for out-of-range indices).
int bladder_event_count(BladderFullResult* h);
int bladder_event_strap_count(BladderFullResult* h, int ev);
int bladder_event_strap(BladderFullResult* h, int ev, int i);  // 1-based
double bladder_event_V(BladderFullResult* h, int ev);
double bladder_event_p_before(BladderFullResult* h, int ev);
double bladder_event_p_after(BladderFullResult* h, int ev);

int bladder_target_count(BladderFullResult* h);
double bladder_target_V(BladderFullResult* h, int i);
double bladder_target_pressure(BladderFullResult* h, int i);
int bladder_target_intact_count(BladderFullResult* h, int i);
int bladder_target_intact(BladderFullResult* h, int i, int j);  // 1-based

int bladder_convergence_rows(BladderFullResult* h);
int bladder_convergence_level_N(BladderFullResult* h, int row);
double bladder_convergence_fd_max_pressure(BladderFullResult* h, int row);
size_t bladder_peak_memory_bytes(BladderFullResult* h);
const char* bladder_error(BladderFullResult* h);

#ifdef __cplusplus
}
#endif

#endif  // BLADDER_SOLVER_H
