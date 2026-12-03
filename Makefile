CXX ?= g++
CXXFLAGS := -std=c++20 -O2 -Wall -Wextra -Wpedantic -Werror -Wshadow -Iinclude
LDFLAGS := -pthread

CORE_SRCS := \
	src/json.cpp \
	src/sse_parser.cpp \
	src/diff.cpp \
	src/http_client.cpp \
	src/config.cpp \
	src/oauth.cpp \
	src/dust_api.cpp \
	src/os_sandbox.cpp \
	src/local_tools.cpp \
	src/mcp_bridge.cpp \
	src/tool_loop.cpp \
	src/native_bridge.cpp \
	src/cli.cpp

BUILD_DIR := build
CORE_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/%.o,$(CORE_SRCS))

.PHONY: all test asan-test clean

all: $(BUILD_DIR)/dustcode

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: src/%.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/dustcode: $(CORE_OBJS) src/main.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) src/main.cpp -o $@ $(LDFLAGS)

$(BUILD_DIR)/dustcode_tests: $(CORE_OBJS) tests/test_main.cpp | $(BUILD_DIR)
	$(CXX) $(CXXFLAGS) $(CORE_OBJS) tests/test_main.cpp -o $@ $(LDFLAGS)

test: $(BUILD_DIR)/dustcode $(BUILD_DIR)/dustcode_tests
	./$(BUILD_DIR)/dustcode_tests

asan-test: | $(BUILD_DIR)
	$(CXX) -std=c++20 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
		-Wall -Wextra -Wpedantic -Werror -Wshadow -Wno-maybe-uninitialized -Iinclude \
		$(CORE_SRCS) tests/test_main.cpp -o $(BUILD_DIR)/dustcode_tests_asan $(LDFLAGS)
	./$(BUILD_DIR)/dustcode_tests_asan

clean:
	rm -rf $(BUILD_DIR)
