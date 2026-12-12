#include "solver.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

namespace bladder {

// ---------------------------------------------------------------------------
// Tracked memory
// ---------------------------------------------------------------------------
MemoryTracker& MemoryTracker::instance() {
    static MemoryTracker inst;
    return inst;
}

void MemoryTracker::reset() {
    live_ = 0;
    peak_ = 0;
}

void* MemoryTracker::allocate(std::size_t bytes) {
    if (bytes == 0) bytes = 1;
    if (live_ + bytes > MEMORY_LIMIT_BYTES) {
        throw std::bad_alloc();
    }
    void* p = std::malloc(bytes);
    if (!p) throw std::bad_alloc();
    live_ += bytes;
    peak_ = std::max(peak_, live_);
    return p;
}

void MemoryTracker::deallocate(void* p, std::size_t bytes) {
    if (!p) return;
    std::free(p);
    live_ = (live_ >= bytes) ? live_ - bytes : 0;
}

// ---------------------------------------------------------------------------
// Configuration: which straps are intact
// ---------------------------------------------------------------------------
struct Config {
    bool intact[NUM_STRAPS] = {true, true, true, true};
    // Vertex-centred discretisation: interior node j (j = 1..N-1) sits at
    // x = j*h with w = 0 on the boundary nodes. Internally the unknown array
    // is indexed i = 0..N-2 with node index j = i+1.
    //
    // Strap s has width 1/8 and is centred at c_s = (2s+1)/8; it occupies
    // cell range [N/16 + s*N/4, N/16 + s*N/4 + N/8). The standard grid
    // assignment uses that cell range directly as the unknown-array index
    // range (the node j = i+1 lying in cell i+1).
    int cellStart[NUM_STRAPS];
    int cellEnd[NUM_STRAPS];

    explicit Config(int N) {
        const int width = N / 8;   // strap width in cells / array nodes
        const int first = N / 16;  // first strap's first cell
        for (int s = 0; s < NUM_STRAPS; ++s) {
            cellStart[s] = first + s * (N / 4);
            cellEnd[s] = cellStart[s] + width;
        }
    }
};

// Pointwise stiffness k for unknown-array index i (node j = i+1).
static inline double kAt(int i, const Config& cfg, double K) {
    for (int s = 0; s < NUM_STRAPS; ++s) {
        if (cfg.intact[s] && i >= cfg.cellStart[s] && i < cfg.cellEnd[s])
            return K;
    }
    return 0.0;
}

// ---------------------------------------------------------------------------
// Spectral solver (y sine modes, tridiagonal in x).
//
// w(x,y) = sum_m phi_m(x) sin(m pi y), m = 1..M (M = N).
// Only odd m are forced by the uniform pressure; the even-m tridiagonal
// systems have zero right-hand side and therefore zero solution.
// ---------------------------------------------------------------------------
struct SpectralResult {
    double compliance;                 // integral(w) per unit pressure
    double strapMean[NUM_STRAPS];      // in-strap average w per unit pressure
};

static SpectralResult solveSpectral(int N, const Config& cfg, double K) {
    const int M = N;
    const double h = 1.0 / N;
    // Interior nodes j = 1..N-1 (boundary nodes carry w = 0).
    const int n = N - 1;
    TrackedVector<double> lower(n), diag(n), upper(n);
    TrackedVector<double> rhs(n), phi(n);

    SpectralResult out{};
    double integral = 0.0;
    double strapIntegral[NUM_STRAPS] = {0, 0, 0, 0};
    const double invH2 = 1.0 / (h * h);

    for (int m = 1; m <= M; m += 2) {
        const double mpi = m * M_PI;
        const double mpi2 = mpi * mpi;
        const double bm = 4.0 / mpi;  // 2 * integral_0^1 sin(m pi y) dy

        // Arrays are indexed 0..n-1 for interior nodes 1..N-1.
        for (int i = 0; i < n; ++i) {
            diag[i] = 2.0 * invH2 + mpi2 + kAt(i, cfg, K);
            lower[i] = -invH2;
            upper[i] = -invH2;
            rhs[i] = bm;
        }

        // Thomas algorithm (in-place elimination + back substitution).
        for (int i = 1; i < n; ++i) {
            const double f = lower[i] / diag[i - 1];
            diag[i] -= f * upper[i - 1];
            rhs[i] -= f * rhs[i - 1];
        }
        phi[n - 1] = rhs[n - 1] / diag[n - 1];
        for (int i = n - 2; i >= 0; --i)
            phi[i] = (rhs[i] - upper[i] * phi[i + 1]) / diag[i];

        // integral of sin(m pi y) over (0,1) = 2/(m pi)
        const double yInt = 2.0 / mpi;
        // Trapezoidal x integral of phi (boundary values are zero).
        double xInt = 0.0;
        for (int i = 0; i < n; ++i) xInt += phi[i];
        xInt *= h;
        integral += xInt * yInt;

        for (int s = 0; s < NUM_STRAPS; ++s) {
            if (!cfg.intact[s]) continue;
            double sx = 0.0;
            for (int i = cfg.cellStart[s]; i < cfg.cellEnd[s]; ++i)
                sx += phi[i];
            sx *= h;  // integral over the strap width in x
            strapIntegral[s] += sx * yInt;
        }
    }

    out.compliance = integral;
    for (int s = 0; s < NUM_STRAPS; ++s) {
        // Mean over a strap = integral / strap area (strap width = 1/8).
        out.strapMean[s] = cfg.intact[s] ? strapIntegral[s] / (1.0 / 8.0) : 0.0;
    }
    return out;
}

// Equilibrium pressure for a prescribed total volume V under a config.
// V = p * compliance + hoseCoeff * p  =>  p = V / (compliance + hoseCoeff).
static inline double equilibriumPressure(double V, const SpectralResult& r,
                                         double hoseCoeff) {
    return V / (r.compliance + hoseCoeff);
}

// ---------------------------------------------------------------------------
// Independent cross-check: 2-D five-point finite differences with CG.
// Unknowns u_{i,j}, i,j = 1..N-1, natural row-major ordering.
// (A u)_k = (4/h^2 + k_i) u_k - (1/h^2)(neighbours), Dirichlet edges = 0.
// ---------------------------------------------------------------------------
struct FdResult {
    double compliance;
    double strapMean[NUM_STRAPS];
    int iterations;
};

static double dotV(const TrackedVector<double>& a,
                   const TrackedVector<double>& b) {
    double s = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i) s += a[i] * b[i];
    return s;
}

static FdResult solveFdCG(int N, const Config& cfg, double K, int maxIter,
                          double tol) {
    // Vertex-centred interior unknowns (N-1) x (N-1); w = 0 on boundary.
    const int n = N - 1;
    const std::size_t total = static_cast<std::size_t>(n) * n;
    const double h = 1.0 / N;
    const double invH2 = 1.0 / (h * h);

    TrackedVector<double> u(total, 0.0), r(total), p(total), Ap(total),
        kcell(total);
    for (int i = 0; i < n; ++i)
        for (int j = 0; j < n; ++j)
            kcell[i * n + j] = kAt(i, cfg, K);

    auto applyA = [&](const TrackedVector<double>& x,
                      TrackedVector<double>& y) {
        for (int i = 0; i < n; ++i) {
            for (int j = 0; j < n; ++j) {
                const std::size_t idx = i * n + j;
                double v = (4.0 * invH2 + kcell[idx]) * x[idx];
                // Neighbours outside the interior are the zero boundary.
                if (i > 0) v -= invH2 * x[(i - 1) * n + j];
                if (i < n - 1) v -= invH2 * x[(i + 1) * n + j];
                if (j > 0) v -= invH2 * x[i * n + (j - 1)];
                if (j < n - 1) v -= invH2 * x[i * n + (j + 1)];
                y[idx] = v;
            }
        }
    };

    for (std::size_t k = 0; k < total; ++k) r[k] = 1.0;  // RHS = p = 1
    double rnorm2 = dotV(r, r);
    const double rnorm0 = std::sqrt(rnorm2);
    p = r;
    int iter = 0;
    for (; iter < maxIter && std::sqrt(rnorm2) > tol * rnorm0; ++iter) {
        applyA(p, Ap);
        const double pAp = dotV(p, Ap);
        const double alpha = rnorm2 / pAp;
        for (std::size_t k = 0; k < total; ++k) {
            u[k] += alpha * p[k];
            r[k] -= alpha * Ap[k];
        }
        const double rnew2 = dotV(r, r);
        const double beta = rnew2 / rnorm2;
        for (std::size_t k = 0; k < total; ++k)
            p[k] = r[k] + beta * p[k];
        rnorm2 = rnew2;
    }

    // Trapezoidal integral over the unit square (boundary values are zero).
    double integral = 0.0;
    for (std::size_t k = 0; k < total; ++k) integral += u[k];
    integral *= h * h;

    FdResult out{};
    out.compliance = integral;
    double strapIntegral[NUM_STRAPS] = {0, 0, 0, 0};
    for (int s = 0; s < NUM_STRAPS; ++s) {
        if (!cfg.intact[s]) continue;
        double acc = 0.0;
        for (int i = cfg.cellStart[s]; i < cfg.cellEnd[s]; ++i)
            for (int jj = 0; jj < n; ++jj)
                acc += u[i * n + jj];
        strapIntegral[s] = acc * h * h;
        out.strapMean[s] = strapIntegral[s] / (1.0 / 8.0);
    }
    out.iterations = iter;
    return out;
}

// ---------------------------------------------------------------------------
// Simulation on a single spectral level.
// ---------------------------------------------------------------------------
namespace {

struct LevelState {
    SpectralResult spec;
    double pressure;  // equilibrium pressure at current V
};

}  // namespace

static void validateParams(const Params& p, std::string& err) {
    if (!(p.K >= 50.0 && p.K <= 200.0)) { err = "K must lie in [50,200]"; return; }
    if (p.hoseCoeff < 0.0) { err = "hose coefficient must be non-negative"; return; }
    for (int s = 0; s < NUM_STRAPS; ++s)
        if (!(p.threshold[s] > 0.0)) { err = "thresholds must be positive"; return; }
    if (p.targets.empty()) { err = "target sequence is empty"; return; }
    for (double v : p.targets)
        if (!(v >= 0.0 && v <= 2.0)) { err = "target volumes must lie in [0,2]"; return; }
    for (int n : p.levelsN)
        if (n < 16 || n % 16 != 0) { err = "grid N must be a positive multiple of 16"; return; }
    if (p.fdCheckN < 16 || p.fdCheckN % 16 != 0) {
        err = "FD check grid must be a positive multiple of 16";
        return;
    }
}

// Compute spectral equilibrium info for the current intact configuration.
static LevelState equilibrium(int N, const Config& cfg, const Params& par,
                              double V) {
    LevelState st;
    st.spec = solveSpectral(N, cfg, par.K);
    st.pressure = equilibriumPressure(V, st.spec, par.hoseCoeff);
    return st;
}

struct LevelRun {
    RunResult result;
    std::vector<std::vector<bool>> configAtEvent;  // intact flags BEFORE event
};

static LevelRun runLevel(int N, const Params& par) {
    LevelRun run;
    Config cfg(N);
    double V = 0.0;
    LevelState state = equilibrium(N, cfg, par, V);

    for (std::size_t ti = 0; ti < par.targets.size(); ++ti) {
        const double Vt = par.targets[ti];
        const bool increasing = Vt > V;

        if (increasing) {
            // Walk the volume up, resolving every fracture crossed.
            while (true) {
                const double denom =
                    state.spec.compliance + par.hoseCoeff;

                // Critical volume at which each intact strap reaches its
                // threshold under the current configuration.
                std::vector<double> Vcrit(NUM_STRAPS,
                                          std::numeric_limits<double>::infinity());
                for (int q = 0; q < NUM_STRAPS; ++q) {
                    if (!cfg.intact[q]) continue;
                    Vcrit[q] = par.threshold[q] * denom /
                               state.spec.strapMean[q];
                }
                // Earliest critical volume among intact straps.
                double VcritMin = std::numeric_limits<double>::infinity();
                for (int q = 0; q < NUM_STRAPS; ++q)
                    if (cfg.intact[q]) VcritMin = std::min(VcritMin, Vcrit[q]);

                std::vector<int> breaking;
                double Vbreak;
                double pBefore;
                if (VcritMin <= V) {
                    // Chained fracture: after the previous break the pressure
                    // rose at fixed V and another strap is already at/over its
                    // limit. Break at the held volume V.
                    Vbreak = V;
                    pBefore = state.pressure;
                    for (int q = 0; q < NUM_STRAPS; ++q) {
                        if (!cfg.intact[q]) continue;
                        // Always include the earliest strap; group straps with
                        // coincident critical volumes within tolerance.
                        if (Vcrit[q] <= VcritMin * (1.0 + par.breakTolRel))
                            breaking.push_back(q + 1);
                    }
                } else {
                    // Evaluate the fractions that would hold at the target.
                    const double pAtTarget = Vt / denom;
                    int worst = -1;
                    double fWorst = -1.0;
                    for (int s = 0; s < NUM_STRAPS; ++s) {
                        if (!cfg.intact[s]) continue;
                        const double frac =
                            state.spec.strapMean[s] * pAtTarget /
                            par.threshold[s];
                        if (frac > fWorst) { fWorst = frac; worst = s; }
                    }
                    // Nothing reaches its limit before the target: done.
                    if (worst < 0 || fWorst <= 1.0 + par.breakTolRel) break;

                    // Path fracture at the earliest critical volume (capped by
                    // the target).
                    Vbreak = std::min(Vt, VcritMin);
                    pBefore = Vbreak / denom;
                    for (int q = 0; q < NUM_STRAPS; ++q) {
                        if (!cfg.intact[q]) continue;
                        if (std::abs(Vcrit[q] - VcritMin) <=
                            par.breakTolRel *
                                std::max(1.0, std::abs(VcritMin)))
                            breaking.push_back(q + 1);
                    }
                }
                if (breaking.empty()) break;  // defensive; should not happen

                FractureEvent ev;
                ev.straps = breaking;
                ev.V = Vbreak;
                ev.pressureBefore = pBefore;
                for (int q : breaking) cfg.intact[q - 1] = false;

                // V is held fixed across the break; re-equilibrate. Chain.
                state = equilibrium(N, cfg, par, Vbreak);
                ev.pressureAfter = state.pressure;
                run.result.events.push_back(ev);
                V = Vbreak;
            }
        }

        // Drain (or fill to final target) and record the target equilibrium.
        V = Vt;
        state = equilibrium(N, cfg, par, V);
        TargetPoint tp;
        tp.V = Vt;
        tp.pressure = state.pressure;
        for (int s = 0; s < NUM_STRAPS; ++s)
            if (cfg.intact[s]) tp.intact.push_back(s + 1);
        run.result.targetPoints.push_back(tp);
    }

    run.result.finalIntegral.push_back(state.spec.compliance);
    return run;
}

// ---------------------------------------------------------------------------
// Orchestration: multiple spectral levels + FD cross-check.
// ---------------------------------------------------------------------------
FullResult simulate(const Params& parIn) {
    FullResult full;
    MemoryTracker::instance().reset();
    try {
        Params par = parIn;
        std::string err;
        validateParams(par, err);
        if (!err.empty()) { full.error = err; return full; }

        // Sort levels finest first, de-duplicated.
        std::vector<int> levels = par.levelsN;
        std::sort(levels.begin(), levels.end(), std::greater<int>());
        levels.erase(std::unique(levels.begin(), levels.end()), levels.end());

        std::vector<LevelRun> runs;
        runs.reserve(levels.size());
        for (int N : levels) runs.push_back(runLevel(N, par));
        full.primary = runs.front().result;

        // FD cross-check at the first target volume's starting configuration
        // family: evaluate every distinct intact configuration actually
        // visited during the finest run, plus the all-intact config.
        Config fdCfg(par.fdCheckN);
        // Reconstruct distinct configs by replaying event strap sets.
        std::vector<std::vector<bool>> seenCfgs;
        std::vector<bool> cur(NUM_STRAPS, true);
        seenCfgs.push_back(cur);
        for (const auto& ev : full.primary.events) {
            for (int s : ev.straps) cur[s - 1] = false;
            seenCfgs.push_back(cur);
        }

        double fdMaxAbs = 0.0;
        int fdMaxIter = 0;
        for (const auto& flags : seenCfgs) {
            Config c(par.fdCheckN);
            for (int s = 0; s < NUM_STRAPS; ++s) c.intact[s] = flags[s];
            SpectralResult sp = solveSpectral(par.fdCheckN, c, par.K);
            FdResult fd = solveFdCG(par.fdCheckN, c, par.K, 20000, 1e-10);
            fdMaxAbs = std::max(fdMaxAbs,
                                std::abs(sp.compliance - fd.compliance));
            fdMaxIter = std::max(fdMaxIter, fd.iterations);
        }

        for (std::size_t li = 0; li < runs.size(); ++li) {
            ConvergenceRow row;
            row.levelN = levels[li];
            for (const auto& ev : runs[li].result.events) {
                row.breakV.push_back(ev.V);
                row.pBefore.push_back(ev.pressureBefore);
                row.pAfter.push_back(ev.pressureAfter);
            }
            for (const auto& tp : runs[li].result.targetPoints)
                row.targetP.push_back(tp.pressure);
            row.fdMaxAbsPressure = fdMaxAbs;
            row.fdMaxIterations = fdMaxIter;
            row.peakMemoryBytes = MemoryTracker::instance().peakBytes();
            full.convergence.push_back(row);
        }
        full.peakMemoryBytes = MemoryTracker::instance().peakBytes();
    } catch (const std::exception& e) {
        full.error = std::string("solver failure: ") + e.what();
    }
    return full;
}

}  // namespace bladder

// ---------------------------------------------------------------------------
// C ABI wrapper
// ---------------------------------------------------------------------------
struct BladderFullResult {
    bladder::FullResult data;
};

extern "C" BladderFullResult* bladder_simulate(
    double K, const double* thresholds, int nThresholds,
    double hoseCoeff, const double* targets, int nTargets,
    const int* levelsN, int nLevels, int fdCheckN, const char** err) {
    try {
        bladder::Params par;
        par.K = K;
        par.hoseCoeff = hoseCoeff;
        for (int i = 0; i < bladder::NUM_STRAPS; ++i)
            par.threshold[i] = (i < nThresholds && thresholds)
                                   ? thresholds[i]
                                   : par.threshold[i];
        par.targets.assign(targets, targets + nTargets);
        if (levelsN && nLevels > 0)
            par.levelsN.assign(levelsN, levelsN + nLevels);
        par.fdCheckN = fdCheckN;

        auto* h = new BladderFullResult();
        h->data = bladder::simulate(par);
        if (!h->data.error.empty() && err) *err = h->data.error.c_str();
        return h;
    } catch (const std::exception& e) {
        if (err) {
            static thread_local char msg[256];
            std::snprintf(msg, sizeof(msg), "exception: %s", e.what());
            *err = msg;
        }
        return nullptr;
    }
}

extern "C" void bladder_free_result(BladderFullResult* h) { delete h; }

extern "C" int bladder_event_count(BladderFullResult* h) {
    return h ? static_cast<int>(h->data.primary.events.size()) : -1;
}
extern "C" int bladder_event_strap_count(BladderFullResult* h, int ev) {
    if (!h || ev < 0 || ev >= bladder_event_count(h)) return -1;
    return static_cast<int>(h->data.primary.events[ev].straps.size());
}
extern "C" int bladder_event_strap(BladderFullResult* h, int ev, int i) {
    if (!h || ev < 0 || ev >= bladder_event_count(h)) return -1;
    const auto& s = h->data.primary.events[ev].straps;
    if (i < 0 || i >= static_cast<int>(s.size())) return -1;
    return s[i];
}
extern "C" double bladder_event_V(BladderFullResult* h, int ev) {
    return h ? h->data.primary.events.at(ev).V : 0.0;
}
extern "C" double bladder_event_p_before(BladderFullResult* h, int ev) {
    return h ? h->data.primary.events.at(ev).pressureBefore : 0.0;
}
extern "C" double bladder_event_p_after(BladderFullResult* h, int ev) {
    return h ? h->data.primary.events.at(ev).pressureAfter : 0.0;
}
extern "C" int bladder_target_count(BladderFullResult* h) {
    return h ? static_cast<int>(h->data.primary.targetPoints.size()) : -1;
}
extern "C" double bladder_target_V(BladderFullResult* h, int i) {
    return h ? h->data.primary.targetPoints.at(i).V : 0.0;
}
extern "C" double bladder_target_pressure(BladderFullResult* h, int i) {
    return h ? h->data.primary.targetPoints.at(i).pressure : 0.0;
}
extern "C" int bladder_target_intact_count(BladderFullResult* h, int i) {
    if (!h || i < 0 || i >= bladder_target_count(h)) return -1;
    return static_cast<int>(h->data.primary.targetPoints[i].intact.size());
}
extern "C" int bladder_target_intact(BladderFullResult* h, int i, int j) {
    if (!h || i < 0 || i >= bladder_target_count(h)) return -1;
    const auto& v = h->data.primary.targetPoints[i].intact;
    if (j < 0 || j >= static_cast<int>(v.size())) return -1;
    return v[j];
}
extern "C" int bladder_convergence_rows(BladderFullResult* h) {
    return h ? static_cast<int>(h->data.convergence.size()) : -1;
}
extern "C" int bladder_convergence_level_N(BladderFullResult* h, int row) {
    return h ? h->data.convergence.at(row).levelN : -1;
}
extern "C" double bladder_convergence_fd_max_pressure(BladderFullResult* h,
                                                      int row) {
    return h ? h->data.convergence.at(row).fdMaxAbsPressure : 0.0;
}
extern "C" std::size_t bladder_peak_memory_bytes(BladderFullResult* h) {
    return h ? h->data.peakMemoryBytes : 0;
}
extern "C" const char* bladder_error(BladderFullResult* h) {
    return h ? h->data.error.c_str() : "";
}
