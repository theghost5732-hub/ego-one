# Host benchmark for the face engine: update + render, microseconds per frame.
# The number is a host number (-O2 on the CI machine), not an ESP32 number; it
# is here so a change to the rasterizer can be compared like for like.
CXX      ?= g++
CXXFLAGS ?= -std=c++11 -O2 -Wall -Wextra
SRC_DIR   = ../../firmware/EGO_One_Alpha_v0_9_0/src
BIN       = bench

all: $(BIN)

$(BIN): bench.cpp $(SRC_DIR)/ego_faces.cpp $(SRC_DIR)/ego_faces.h
	$(CXX) $(CXXFLAGS) -I$(SRC_DIR) bench.cpp $(SRC_DIR)/ego_faces.cpp -o $(BIN)

clean:
	rm -f $(BIN)

.PHONY: all clean
