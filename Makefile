CXX ?= c++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Wpedantic
TARGET := build/achsh
TEST_TARGET := build/test_achsh

LIB_SRCS := src/lexer.cpp src/parser.cpp src/structured.cpp src/builtins.cpp src/executor.cpp src/explain.cpp src/line_editor.cpp
MAIN_SRC := src/main.cpp
TEST_SRC := tests/test_achsh.cpp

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
	cp $(TARGET) $(HOME)/.local/bin/achsh
	chmod +x $(HOME)/.local/bin/achsh
	@echo "Installed achsh to $(HOME)/.local/bin/achsh"

clean:
	rm -rf build
