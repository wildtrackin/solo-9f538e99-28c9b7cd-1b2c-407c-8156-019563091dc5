#include "solver.h"
#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
    using namespace bladder;
    Params p;
    p.K = 100.0;
    p.threshold[0] = 0.4;
    p.threshold[1] = 0.6;
    p.threshold[2] = 0.7;
    p.threshold[3] = 0.4;
    p.targets = {1.1, 0.5};
    if (argc > 1) {
        // optional: K t1 t2 t3 t4 V1 V2
        p.K = std::atof(argv[1]);
        for (int i = 0; i < 4; ++i) p.threshold[i] = std::atof(argv[2 + i]);
        p.targets = {std::atof(argv[6]), std::atof(argv[7])};
    }

    FullResult r = simulate(p);
    if (!r.error.empty()) { std::printf("ERROR: %s\n", r.error.c_str()); return 1; }

    std::printf("=== events (%zu) ===\n", r.primary.events.size());
    for (const auto& ev : r.primary.events) {
        std::printf("break straps");
        for (int s : ev.straps) std::printf(" %d", s);
        std::printf(" | V=%.6f | p %.4f -> %.4f\n", ev.V,
                    ev.pressureBefore, ev.pressureAfter);
    }
    std::printf("=== target points ===\n");
    for (const auto& tp : r.primary.targetPoints) {
        std::printf("V=%.4f p=%.4f intact", tp.V, tp.pressure);
        for (int s : tp.intact) std::printf(" %d", s);
        std::printf("\n");
    }
    std::printf("=== convergence ===\n");
    for (const auto& c : r.convergence) {
        std::printf("N=%d  breakV:", c.levelN);
        for (double v : c.breakV) std::printf(" %.4f", v);
        std::printf(" | pBefore:");
        for (double v : c.pBefore) std::printf(" %.4f", v);
        std::printf(" | pAfter:");
        for (double v : c.pAfter) std::printf(" %.4f", v);
        std::printf(" | targetP:");
        for (double v : c.targetP) std::printf(" %.4f", v);
        std::printf(" | FD max|d compliance|=%.3e iters=%d peak=%zu B\n",
                    c.fdMaxAbsPressure, c.fdMaxIterations, c.peakMemoryBytes);
    }
    std::printf("peak working memory: %.1f KiB\n", r.peakMemoryBytes / 1024.0);
    return 0;
}
