CXX = g++
CXXFLAGS = -std=c++17 -pthread -Wall -Wextra -Wpedantic -O2
LDFLAGS = -pthread

.PHONY: all clean test benchmark

all: pipegrep

pipegrep: pipegrep.o
	$(CXX) $(CXXFLAGS) pipegrep.o -o pipegrep $(LDFLAGS)

pipegrep.o: pipegrep.cpp BoundedBuffer.h
	$(CXX) $(CXXFLAGS) -c pipegrep.cpp -o pipegrep.o

test: pipegrep
	python3 tests/test_pipegrep.py ./pipegrep

benchmark: pipegrep
	python3 tests/benchmark.py ./pipegrep --output benchmark_results.md

clean:
	rm -f pipegrep pipegrep.o
