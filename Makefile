# M1/M2 core + M3-A3 TCP routing prototype.
.DEFAULT_GOAL := help

CXX ?= g++
CPPFLAGS ?= -Iinclude
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2 -g
LDFLAGS ?=
LDLIBS ?=

COMMON := src/common/protocol.cpp src/common/frame_parser.cpp src/common/transport.cpp
TESTS := test_protocol_metadata test_protocol_encode test_protocol_vectors test_frame_parser test_transport
TEST_BINS := $(addprefix build/tests/,$(TESTS))

.PHONY: help all server server-auth server-routing test test-protocol test-server test-auth test-m3 test-control-gate test-routing test-vehicle-safety test-routing-mocks test-routing-backpressure demo-mocks api-check check-toolchain clean

help:
	@printf '%s\n' 'IT4062 Topic 12 - M1/M2 core and M3 routing prototype' \
	  'make all            Build available executables and tests' \
	  'make server         Build M1 test-only listener (NO auth/routing)' \
	  'make server-auth    Build M2-C presence listener (NO routing)' \
	  'make server-routing Build M3-A3 TCP router (NO hardware)' \
	  'make test-protocol  Run codec/framing/socket primitive tests' \
	  'make test-server    Run M1 listener isolation integration test' \
	  'make test-auth      Run M2-A/B/C authentication and registry tests' \
	  'make test-routing  Run M3-A3 routing integration test' \
	  'make test-vehicle-safety Run VehicleSafety core tests' \
	  'make test-routing-mocks Run 16 ACTIVE pair TCP mock regression' \
	  'make test-routing-backpressure Run slow-client/TX backpressure TCP tests' \
	  'make demo-mocks    Print 5-step, no-hardware Server demo' \
	  'make test           Run all implemented tests' \
	  'make api-check      Compile shared header declarations only' \
	  'make clean          Remove build/ outputs'

check-toolchain:
	@$(CXX) --version
	@printf 'int main() { return 0; }\n' | $(CXX) -x c++ $(CXXFLAGS) -fsyntax-only -
	@printf '%s\n' 'C++17 toolchain OK.'

api-check:
	@$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fsyntax-only tests/api_contract_compile.cpp
	@printf '%s\n' 'Shared API declarations compile (syntax only).'

all: server server-auth server-routing $(TEST_BINS) build/tests/test_auth_crypto build/tests/test_pair_registry build/tests/test_application_guard build/tests/test_control_gate build/tests/test_vehicle_safety

server: build/bin/vctl-server

server-auth: build/bin/vctl-auth-server

server-routing: build/bin/vctl-routing-server

# Router riêng giữ nguyên M2 listener và các regression tests cũ.
build/bin/vctl-routing-server: src/server/runtime/routing_listener.cpp src/server/control/control_gate.cpp src/server/control/control_gate.hpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON)
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) src/server/runtime/routing_listener.cpp src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -lcrypto

# Build demo riêng, giữ nguyên vctl-server M1 để regression tests không bị đổi.
build/bin/vctl-auth-server: src/server/runtime/auth_listener.cpp src/server/auth/auth.cpp src/server/auth/auth.hpp src/server/auth/credentials.cpp src/server/auth/credentials.hpp src/server/pairing/pair_registry.cpp src/server/pairing/pair_registry.hpp src/server/control/application_guard.cpp src/server/control/application_guard.hpp $(COMMON)
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) src/server/runtime/auth_listener.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -lcrypto

build/bin/vctl-server: src/server/runtime/main.cpp $(COMMON) include/vctl/protocol.hpp include/vctl/frame_parser.hpp include/vctl/transport.hpp
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) src/server/runtime/main.cpp $(COMMON) -o $@ $(LDLIBS)

build/tests/%: tests/%.cpp $(COMMON) include/vctl/protocol.hpp include/vctl/frame_parser.hpp include/vctl/transport.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< $(COMMON) -o $@ $(LDLIBS)

# OpenSSL libcrypto chỉ dùng trong module auth, không thêm dependency cho M1.
build/tests/test_auth_crypto: tests/test_auth_crypto.cpp src/server/auth/auth.cpp src/server/auth/auth.hpp include/vctl/protocol.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_auth_crypto.cpp src/server/auth/auth.cpp -o $@ -lcrypto

build/tests/test_pair_registry: tests/test_pair_registry.cpp src/server/pairing/pair_registry.cpp src/server/pairing/pair_registry.hpp src/server/auth/credentials.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_pair_registry.cpp src/server/pairing/pair_registry.cpp -o $@

build/tests/test_application_guard: tests/test_application_guard.cpp src/server/control/application_guard.cpp src/server/control/application_guard.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_application_guard.cpp src/server/control/application_guard.cpp -o $@

build/tests/test_control_gate: tests/test_control_gate.cpp src/server/control/control_gate.cpp src/server/control/control_gate.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_control_gate.cpp src/server/control/control_gate.cpp -o $@

# F02: actual private scheduler, deterministic test-only partial send/EAGAIN.
build/tests/test_routing_telemetry: tests/test_routing_telemetry.cpp src/server/runtime/routing_listener.cpp src/server/control/control_gate.cpp src/server/control/control_gate.hpp src/server/auth/auth.cpp src/server/auth/auth.hpp src/server/auth/credentials.cpp src/server/auth/credentials.hpp src/server/pairing/pair_registry.cpp src/server/pairing/pair_registry.hpp src/server/control/application_guard.cpp src/server/control/application_guard.hpp $(COMMON) include/vctl/protocol.hpp include/vctl/frame_parser.hpp include/vctl/transport.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_routing_telemetry.cpp src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -Wl,--wrap=send -lcrypto

# F03: actual Controller sequence validation and STOP scheduling, scripted partial TX.
build/tests/test_routing_stop_sequence: tests/test_routing_stop_sequence.cpp src/server/runtime/routing_listener.cpp src/server/control/control_gate.cpp src/server/control/control_gate.hpp src/server/auth/auth.cpp src/server/auth/auth.hpp src/server/auth/credentials.cpp src/server/auth/credentials.hpp src/server/pairing/pair_registry.cpp src/server/pairing/pair_registry.hpp src/server/control/application_guard.cpp src/server/control/application_guard.hpp $(COMMON) include/vctl/protocol.hpp include/vctl/frame_parser.hpp include/vctl/transport.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_routing_stop_sequence.cpp src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -Wl,--wrap=send -lcrypto

# VehicleSafety độc lập TCP và hardware: có thể unit test bằng fake monotonic clock.
build/tests/test_vehicle_safety: tests/test_vehicle_safety.cpp src/vehicle/vehicle_safety.cpp src/vehicle/vehicle_safety.hpp include/vctl/protocol.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_vehicle_safety.cpp src/vehicle/vehicle_safety.cpp -o $@

test-vehicle-safety: build/tests/test_vehicle_safety
	@./build/tests/test_vehicle_safety

test-control-gate: build/tests/test_control_gate
	@./build/tests/test_control_gate

test-m3: build/tests/test_application_guard server-auth test-control-gate
	@./build/tests/test_application_guard
	@python3 tests/test_application_guard_tcp.py build/bin/vctl-auth-server

test-auth: build/tests/test_auth_crypto build/tests/test_pair_registry server-auth
	@./build/tests/test_auth_crypto
	@./build/tests/test_pair_registry
	@python3 tests/test_auth_listener.py build/bin/vctl-auth-server
	@python3 tests/test_pair_registry_tcp.py build/bin/vctl-auth-server

test-protocol: $(TEST_BINS)
	@set -e; for test in $(TEST_BINS); do ./$$test; done

test-server: server
	python3 tests/test_listener.py build/bin/vctl-server

test-routing: server-routing build/tests/test_routing_telemetry build/tests/test_routing_stop_sequence
	@./build/tests/test_routing_telemetry
	@./build/tests/test_routing_stop_sequence
	@python3 tests/test_routing_tcp.py build/bin/vctl-routing-server

test-routing-mocks: server-routing
	@python3 tests/test_routing_16pairs_tcp.py build/bin/vctl-routing-server

test-routing-backpressure: server-routing
	@python3 tests/test_routing_backpressure_tcp.py build/bin/vctl-routing-server

demo-mocks: server-routing
	@python3 tests/test_routing_16pairs_tcp.py build/bin/vctl-routing-server --demo

test: test-protocol test-server test-auth test-m3 test-routing test-routing-mocks test-vehicle-safety

clean:
	@rm -rf build/
