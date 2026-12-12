# Build and test targets for the bladder fracture solver and HTTP service.
CXX      ?= g++
CC       := gcc
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra
AR       ?= ar

SOLVER_SRC := solver/solver.cpp
SOLVER_HDR := solver/solver.h
SOLVER_OBJ := solver/solver.o
STATIC_LIB := solver/libbladder.a
SHARED_LIB := service/libbladder.so
SERVER     := service/bladderd
HEALTH     := service/healthcheck
BENCH      := solver/test_benchmark
CABI       := tests/cabi_smoke

.PHONY: all libs service test cabi-test api-test clean run

all: libs service $(BENCH)

$(SOLVER_OBJ): $(SOLVER_SRC) $(SOLVER_HDR)
	$(CXX) $(CXXFLAGS) -c $(SOLVER_SRC) -o $@

$(STATIC_LIB): $(SOLVER_OBJ)
	$(AR) rcs $@ $^

$(SHARED_LIB): $(SOLVER_SRC) $(SOLVER_HDR)
	$(CXX) $(CXXFLAGS) -shared -fPIC $(SOLVER_SRC) -o $@

libs: $(STATIC_LIB) $(SHARED_LIB)

service: $(SERVER) $(HEALTH)

$(SERVER): service/server.cpp $(SOLVER_OBJ) $(SOLVER_HDR)
	$(CXX) $(CXXFLAGS) -I solver service/server.cpp $(SOLVER_OBJ) -o $@

$(HEALTH): service/healthcheck.cpp
	$(CXX) $(CXXFLAGS) service/healthcheck.cpp -o $@

$(BENCH): solver/test_benchmark.cpp $(SOLVER_OBJ)
	$(CXX) $(CXXFLAGS) solver/test_benchmark.cpp $(SOLVER_OBJ) -o $@

# C-ABI smoke test linked against the shared library (bench can dlopen too).
$(CABI): tests/cabi_smoke.c $(SHARED_LIB)
	gcc -std=c11 -Wall -Wextra -I solver tests/cabi_smoke.c \
		-L service -lbladder -o $@

cabi-test: $(CABI)
	LD_LIBRARY_PATH=service ./$(CABI)

test: $(BENCH)
	./$(BENCH)

# End-to-end HTTP checks; start the service first (make run) or set BLADDER_URL.
api-test:
	python3 -I tests/api_check.py

run: $(SERVER)
	PORT=$${PORT:-8080} ./$(SERVER)

clean:
	rm -f $(SOLVER_OBJ) $(STATIC_LIB) $(SHARED_LIB) $(SERVER) $(HEALTH) \
		$(BENCH) $(CABI)
