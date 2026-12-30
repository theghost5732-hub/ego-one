# Host build of the face engine + preview generator.
# Uses the firmware's own src/ego_faces.cpp — no copy, no redrawing.
CXX      ?= g++
CXXFLAGS ?= -std=c++11 -O2 -Wall -Wextra
SRC_DIR   = ../../firmware/EGO_One_Alpha_v0_9_0/src
BIN       = preview

all: $(BIN)

$(BIN): preview_main.cpp $(SRC_DIR)/ego_faces.cpp $(SRC_DIR)/ego_faces.h
	$(CXX) $(CXXFLAGS) -I$(SRC_DIR) preview_main.cpp $(SRC_DIR)/ego_faces.cpp -o $(BIN)

clean:
	rm -f $(BIN)

.PHONY: all clean
