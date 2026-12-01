CXX ?= c++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic
TARGET := build/kilnsh
TEST_TARGET := build/test_kilnsh

LIB_SRCS := src/lexer.cpp src/parser.cpp src/builtins.cpp src/executor.cpp src/explain.cpp
MAIN_SRC := src/main.cpp
TEST_SRC := tests/test_kilnsh.cpp

.PHONY: all test install clean

all: $(TARGET)

$(TARGET): $(LIB_SRCS) $(MAIN_SRC)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -Isrc $^ -o $@

$(TEST_TARGET): $(LIB_SRCS) $(TEST_SRC)
	@mkdir -p build
	$(CXX) $(CXXFLAGS) -Isrc $^ -o $@

test: $(TEST_TARGET) $(TARGET)
	./$(TEST_TARGET)

install: $(TARGET)
	@mkdir -p $(HOME)/.local/bin
	cp $(TARGET) $(HOME)/.local/bin/kilnsh
	chmod +x $(HOME)/.local/bin/kilnsh
	@echo "Installed kilnsh to $(HOME)/.local/bin/kilnsh"

clean:
	rm -rf build
