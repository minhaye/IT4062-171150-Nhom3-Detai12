# M1: shared protocol/transport + test-only TCP framing listener.
.DEFAULT_GOAL := help

CXX ?= g++
CPPFLAGS ?= -Iinclude
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2 -g
LDFLAGS ?=
LDLIBS ?=

COMMON := src/common/protocol.cpp src/common/frame_parser.cpp src/common/transport.cpp
TESTS := test_protocol_metadata test_protocol_encode test_protocol_vectors test_frame_parser test_transport
TEST_BINS := $(addprefix build/tests/,$(TESTS))

.PHONY: help all server test test-protocol test-server api-check check-toolchain clean

help:
	@printf '%s\n' 'IT4062 Topic 12 - M1 transport core' \
	  'make all            Build implemented M1 executables and tests' \
	  'make server         Build M1 test-only listener (NO auth/routing)' \
	  'make test-protocol  Run codec/framing/socket primitive tests' \
	  'make test-server    Run M1 listener isolation integration test' \
	  'make test           Run all M1 tests' \
	  'make api-check      Compile shared header declarations only' \
	  'make clean          Remove build/ outputs'

check-toolchain:
	@$(CXX) --version
	@printf 'int main() { return 0; }\n' | $(CXX) -x c++ $(CXXFLAGS) -fsyntax-only -
	@printf '%s\n' 'C++17 toolchain OK.'

api-check:
	@$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fsyntax-only tests/api_contract_compile.cpp
	@printf '%s\n' 'Shared API declarations compile (syntax only).'

all: server $(TEST_BINS)

server: build/bin/vctl-server

build/bin/vctl-server: src/server/main.cpp $(COMMON) include/vctl/protocol.hpp include/vctl/frame_parser.hpp include/vctl/transport.hpp
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) src/server/main.cpp $(COMMON) -o $@ $(LDLIBS)

build/tests/%: tests/%.cpp $(COMMON) include/vctl/protocol.hpp include/vctl/frame_parser.hpp include/vctl/transport.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< $(COMMON) -o $@ $(LDLIBS)

test-protocol: $(TEST_BINS)
	@set -e; for test in $(TEST_BINS); do ./$$test; done

test-server: server
	python3 tests/test_listener.py build/bin/vctl-server

test: test-protocol test-server

clean:
	@rm -rf build/
