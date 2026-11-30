CXX = g++
CXXFLAGS = -std=c++17 -pthread -Wall -Wextra -Wpedantic -O2 -static-libstdc++ -static-libgcc
TARGET = pipegrep
SOURCES = pipegrep.cpp
HEADERS = BoundedBuffer.h

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SOURCES) $(HEADERS)
	$(CXX) $(CXXFLAGS) $(SOURCES) -o $(TARGET)

clean:
	rm -f $(TARGET)
