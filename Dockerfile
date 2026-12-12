# Multi-stage build keeps the runtime image minimal; the service is a single
# C++ binary that directly links the solver library object.
FROM gcc:12-bookworm AS build
WORKDIR /src
COPY solver ./solver
COPY service ./service
RUN g++ -std=c++17 -O2 -Wall -Wextra -shared -fPIC solver/solver.cpp \
        -o service/libbladder.so && \
    g++ -std=c++17 -O2 -Wall -Wextra -c solver/solver.cpp -o solver/solver.o && \
    g++ -std=c++17 -O2 -Wall -Wextra -I solver service/server.cpp \
        solver/solver.o -o service/bladderd && \
    g++ -std=c++17 -O2 -Wall -Wextra service/healthcheck.cpp \
        -o service/healthcheck

# Minimal runtime; only the binaries and shared library are needed.
FROM debian:bookworm-slim
WORKDIR /app
COPY --from=build /src/service/bladderd /app/bladderd
COPY --from=build /src/service/healthcheck /app/healthcheck
COPY --from=build /src/service/libbladder.so /app/libbladder.so
RUN chmod +x /app/bladderd /app/healthcheck
ENV PORT=8080
EXPOSE 8080
# Container memory is capped to the 32 MiB working-memory budget in compose.
USER nobody
ENTRYPOINT ["/app/bladderd"]
