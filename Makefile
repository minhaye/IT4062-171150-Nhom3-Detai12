# M1/M2 core + M3-A3 TCP routing prototype.
.DEFAULT_GOAL := help

CXX ?= g++
NODE ?= node
CPPFLAGS ?= -Iinclude
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2 -g
LDFLAGS ?=
LDLIBS ?=

COMMON := src/common/protocol.cpp src/common/frame_parser.cpp src/common/transport.cpp
ROUTING_RUNTIME := src/server/runtime/server_state.cpp \
	src/server/runtime/server_runtime.cpp \
	src/server/runtime/server_rx.cpp \
	src/server/runtime/server_tx.cpp \
	src/server/runtime/server_application.cpp \
	src/server/runtime/server_lifecycle.cpp
ROUTING_HEADERS := $(wildcard src/server/*/*.hpp) $(wildcard include/vctl/*.hpp)
AGENT_NETWORK := src/vehicle/agent_network.cpp
AGENT_APPLICATION := $(AGENT_NETWORK) src/vehicle/agent_application.cpp src/vehicle/vehicle_safety.cpp
AGENT_RUNTIME := $(AGENT_APPLICATION) src/vehicle/agent_runtime.cpp
SIMULATED_BACKEND := src/backends/simulated_backend.cpp
AGENT_HEADERS := $(wildcard src/vehicle/*.hpp) src/backends/vehicle_hardware_interface.hpp src/common/diagnostic_output.hpp
TESTS := test_protocol_metadata test_protocol_encode test_protocol_vectors test_frame_parser test_transport
TEST_BINS := $(addprefix build/tests/,$(TESTS))
CONTROLLER_HEADERS := $(wildcard src/controller/*.hpp)
CONTROLLER_TEST_BINS := build/tests/test_controller

.PHONY: help all server server-framing server-auth server-routing test test-protocol test-server test-server-config test-auth test-m3 test-control-gate test-routing test-server-io-faults test-vehicle-safety test-routing-mocks test-routing-backpressure demo-mocks api-check check-toolchain clean
.PHONY: vehicle-network-harness test-vehicle-network test-vehicle-network-real
.PHONY: vehicle-application-harness test-vehicle-application test-vehicle-application-real
.PHONY: vehicle vehicle-runtime-harness test-vehicle-runtime test-vehicle-runtime-real
.PHONY: test-simulated-backend test-vehicle-simulated-real
.PHONY: controller test-controller test-web-drive test-controller-web-drive test-fleet-script
.PHONY: test-physics-2d test-simulation-bridge test-web-visualizer test-vehicle-visualizer demo-visualizer
.PHONY: test-b02
.PHONY: test-backend-compatibility
.PHONY: test-hw01-async
.PHONY: test-spatial-backend test-spatial-real test-dashboard-js test-fleet-map test-physical-launcher
.PHONY: test-production-endpoints qualify-spatial-sixteen

help:
	@printf '%s\n' 'IT4062 Topic 12 - M1/M2 core and M3 routing prototype' \
	  'make all            Build available executables and tests' \
	  'make server         Build authenticated routing Server (DIC-1 CLI/config)' \
	  'make vehicle        Build production Agent with logical Simulated Backend' \
	  'make controller     Build production Controller CLI (I-05E)' \
	  'make test-controller Run Controller unit regressions' \
	  'make test-simulated-backend Run production backend and deterministic Agent integration tests' \
	  'make test-backend-compatibility Run deterministic backend contract/negative scheduling tests' \
	  'make test-hw01-async Run bounded asynchronous Agent safety regressions (test backend only)' \
	  'make test-vehicle-simulated-real Run actual production Agent + Server, mock Controller' \
	  'make test-vehicle-runtime Run deterministic runtime/telemetry and production CLI checks' \
	  'make test-vehicle-runtime-real Run real Server/runtime + TEST-ONLY Fake Backend smoke' \
	  'make server-framing Build M1 test-only listener (NO auth/routing)' \
	  'make server-auth    Build M2-C presence listener (NO routing)' \
	  'make server-routing Build M3-A3 TCP router (NO hardware)' \
	  'make test-protocol  Run codec/framing/socket primitive tests' \
	  'make test-server    Run Server CLI/config and M1 isolation tests' \
	  'make test-server-config Run DIC-1 loader and canonical process tests' \
	  'make test-auth      Run M2-A/B/C authentication and registry tests' \
	  'make test-routing  Run M3-A3 routing integration test' \
	  'make test-server-io-faults Run deterministic private Server I/O/deadline tests' \
	  'make test-b02       Run B02 boundary, actual-loop and live TCP regressions' \
	  'make test-vehicle-safety Run VehicleSafety core tests' \
	  'make vehicle-network-harness Build I-03A network/auth TEST HARNESS (not full Agent)' \
	  'make test-vehicle-network Run deterministic Agent network tests' \
	  'make test-vehicle-network-real Run canonical Server + Agent network harness smoke' \
	  'make test-vehicle-application Run deterministic Agent/Safety + TEST-ONLY fake backend tests' \
	  'make test-vehicle-application-real Run canonical Server + integrated TEST HARNESS' \
	  'make test-routing-mocks Run 16 ACTIVE pair TCP mock regression' \
	  'make test-routing-backpressure Run slow-client/TX backpressure TCP tests' \
	  'make demo-mocks    Print 5-step, no-hardware Server demo' \
	  'make test           Run all implemented tests' \
	  'make test-dashboard-js Run required CI browser logic tests (Node.js; fake DOM/fetch)' \
	  'make qualify-spatial-sixteen Run separate 16-pair production spatial/map qualification' \
	  'make api-check      Compile shared header declarations only' \
	  'make clean          Remove build/ outputs'

check-toolchain:
	@$(CXX) --version
	@printf 'int main() { return 0; }\n' | $(CXX) -x c++ $(CXXFLAGS) -fsyntax-only -
	@printf '%s\n' 'C++17 toolchain OK.'

api-check:
	@$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fsyntax-only tests/api_contract_compile.cpp
	@printf '%s\n' 'Shared API declarations compile (syntax only).'

all: server server-framing server-auth server-routing $(TEST_BINS) build/tests/test_server_config build/tests/test_auth_crypto build/tests/test_pair_registry build/tests/test_application_guard build/tests/test_control_gate build/tests/test_vehicle_safety build/tests/test_routing_io_faults
all: vehicle-network-harness build/tests/test_vehicle_network
all: vehicle-application-harness build/tests/test_vehicle_application
all: vehicle vehicle-runtime-harness build/tests/test_vehicle_runtime
all: build/tests/test_simulated_backend
all: build/tests/test_physics_2d build/tests/test_simulation_bridge build/tests/test_web_visualizer
all: build/bin/vctl-demo-visualizer
all: controller $(CONTROLLER_TEST_BINS) build/tests/test_web_drive
all: build/tests/test_b02_boundaries build/tests/test_b02_conformance
all: build/tests/test_backend_compatibility
all: build/tests/test_hw01_async
all: build/tests/test_physical_backend build/tests/test_tui
all: build/tests/test_spatial_backend

controller: build/bin/vctl-controller

build/bin/vctl-controller: src/controller/main.cpp src/common/diagnostic_output.hpp $(CONTROLLER_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) src/controller/main.cpp $(COMMON) -o $@ $(LDLIBS)

build/tests/test_controller: tests/test_controller.cpp tests/controller_sequence_fixture.hpp $(CONTROLLER_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -I. $(CXXFLAGS) $(LDFLAGS) tests/test_controller.cpp $(COMMON) -o $@ $(LDLIBS)

# Boundary-instrumented CLI is test-only, never the production Controller.
build/tests/controller_i05e_cli_fixture: tests/controller_i05e_cli_fixture.cpp tests/controller_sequence_fixture.hpp src/controller/main.cpp $(CONTROLLER_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -I. $(CXXFLAGS) $(LDFLAGS) tests/controller_i05e_cli_fixture.cpp $(COMMON) -o $@ $(LDLIBS)

test-controller: $(CONTROLLER_TEST_BINS)
	@./build/tests/test_controller

# Web Drive (HTTP loopback for browser keyboard driving): parser/auth/routing + real loopback sockets.
build/tests/test_web_drive: tests/test_web_drive.cpp $(CONTROLLER_HEADERS)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_web_drive.cpp -o $@

test-web-drive: build/tests/test_web_drive
	@./build/tests/test_web_drive

# Real vctl-controller process + Python MOCK Server (no OpenSSL): HTTP -> state machine -> wire frames.
test-controller-web-drive: controller
	@python3 tests/test_controller_web_drive.py build/bin/vctl-controller

# Launcher script vs STUB binaries (no OpenSSL needed): args, pairs.tsv, PSK/token handling, cleanup.
test-fleet-script:
	@python3 tests/test_fleet_script.py

test-physical-launcher: server vehicle controller
	@timeout 90s python3 tests/test_physical_launcher.py

build/tests/test_physics_2d: tests/test_physics_2d.cpp src/backends/physics_2d_model.cpp src/backends/physics_2d_model.hpp $(COMMON)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -I. $(CXXFLAGS) $(LDFLAGS) tests/test_physics_2d.cpp src/backends/physics_2d_model.cpp $(COMMON) -o $@ $(LDLIBS)

test-physics-2d: build/tests/test_physics_2d
	@./build/tests/test_physics_2d

# Read-only Visualizer: physics model + bridge + HTTP/SSE server (no OpenSSL needed).
VIS_SOURCES := src/backends/physics_2d_model.cpp src/backends/web_visualizer.cpp
VIS_HEADERS := src/backends/physics_2d_model.hpp src/backends/web_visualizer.hpp src/backends/web_assets.hpp src/backends/simulation_bridge.hpp

build/tests/test_simulation_bridge: tests/test_simulation_bridge.cpp src/backends/simulation_bridge.hpp src/backends/physics_2d_model.cpp src/backends/physics_2d_model.hpp src/backends/vehicle_hardware_interface.hpp $(SIMULATED_BACKEND) src/backends/simulated_backend.hpp $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_simulation_bridge.cpp src/backends/physics_2d_model.cpp $(SIMULATED_BACKEND) -o $@

test-simulation-bridge: build/tests/test_simulation_bridge
	@./build/tests/test_simulation_bridge

build/tests/test_web_visualizer: tests/test_web_visualizer.cpp $(VIS_SOURCES) $(VIS_HEADERS)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_web_visualizer.cpp $(VIS_SOURCES) -o $@ -pthread

test-web-visualizer: build/tests/test_web_visualizer
	@./build/tests/test_web_visualizer

build/tests/test_spatial_backend: tests/test_spatial_backend.cpp src/backends/spatial_backend.hpp \
		src/backends/physics_2d_model.cpp src/backends/physics_2d_model.hpp src/backends/simulation_bridge.hpp \
		$(SIMULATED_BACKEND) src/backends/simulated_backend.hpp src/backends/vehicle_hardware_interface.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_spatial_backend.cpp src/backends/physics_2d_model.cpp $(SIMULATED_BACKEND) -o $@ $(LDLIBS)

test-spatial-backend: build/tests/test_spatial_backend
	@./build/tests/test_spatial_backend

test-spatial-real: server vehicle controller
	@timeout 45s python3 tests/test_spatial_real.py build/bin/vctl-server build/bin/vctl-vehicle-agent build/bin/vctl-controller

test-fleet-map:
	@timeout 15s python3 tests/test_fleet_map.py

# Physical-vehicle TCP->BLE bridge: simulated BLE device only (no Bluetooth, no vehicle).
.PHONY: test-bridge
test-bridge:
	@timeout 120s python3 -W error::ResourceWarning -m unittest discover -s bridge/tests

# Controller terminal UI: pure key decoding, lease/power/conflict intent, event capture and rendering.
.PHONY: test-tui
build/tests/test_tui: tests/test_tui.cpp src/controller/tui_input.hpp src/controller/tui_view.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_tui.cpp -o $@

test-tui: build/tests/test_tui
	@timeout 30s ./build/tests/test_tui

# Real Controller --tui in a pty vs real Server + Agent (simulated backend): keys, lease, STOP, terminal restore.
.PHONY: test-controller-tui
test-controller-tui: server vehicle controller
	@timeout 150s python3 tests/test_controller_tui_pty.py build/bin/vctl-server build/bin/vctl-vehicle-agent build/bin/vctl-controller bridge/vctl_ble_bridge.py

# P12: real Server + Agent(--backend physical) + Controller + the real bridge in --mock mode. No BLE, no vehicle.
.PHONY: test-physical-e2e
test-physical-e2e: server vehicle controller
	@timeout 120s python3 tests/test_physical_e2e.py build/bin/vctl-server build/bin/vctl-vehicle-agent build/bin/vctl-controller bridge/vctl_ble_bridge.py

# PhysicalBackend vs a scripted fake bridge over real loopback TCP (no Bluetooth, no vehicle, no Agent).
.PHONY: test-physical-backend
build/tests/test_physical_backend: tests/test_physical_backend.cpp src/common/diagnostic_output.hpp src/backends/physical_backend.cpp src/backends/physical_backend.hpp src/backends/vehicle_hardware_interface.hpp include/vctl/transport.hpp src/common/transport.cpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_physical_backend.cpp src/backends/physical_backend.cpp src/common/transport.cpp -o $@ -pthread

test-physical-backend: build/tests/test_physical_backend
	@timeout 120s ./build/tests/test_physical_backend

# OBSERVATIONAL (not in `test`): production AgentApplication + PhysicalBackend + delayed fake bridge.
.PHONY: probe-physical-agent
build/tests/test_physical_agent: tests/test_physical_agent.cpp tests/fake_physical_bridge.hpp src/backends/physical_backend.cpp src/backends/physical_backend.hpp $(AGENT_APPLICATION) $(AGENT_HEADERS) $(COMMON)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_physical_agent.cpp src/backends/physical_backend.cpp $(AGENT_APPLICATION) $(COMMON) -o $@ -pthread -lcrypto

probe-physical-agent: build/tests/test_physical_agent
	@timeout 300s ./build/tests/test_physical_agent

test-dashboard-js:
	@timeout 30s $(NODE) tests/test_dashboard_logic.js
	@timeout 15s $(NODE) tests/test_map_logic.js

# Serialize the production scenarios within this recipe; all listeners use per-fixture ports.
test-production-endpoints: server vehicle controller
	@set -e; for scenario in logical headless keys three; do \
	  timeout 45s python3 tests/test_production_integration.py "$$scenario"; \
	done

qualify-spatial-sixteen: server vehicle controller
	@timeout 60s python3 tests/test_production_integration.py sixteen

# Real Agent process with VCTL_VISUALIZER_PORT: HTTP/SSE reachable, no Server/Controller needed.
test-vehicle-visualizer: vehicle
	@python3 tests/test_vehicle_visualizer.py build/bin/vctl-vehicle-agent

# Standalone demo (no Server/Agent/OpenSSL): physics + Visualizer + keyboard driving from the page.
demo-visualizer: build/bin/vctl-demo-visualizer

build/bin/vctl-demo-visualizer: src/backends/demo_visualizer.cpp src/controller/command.hpp $(VIS_SOURCES) $(VIS_HEADERS)
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) src/backends/demo_visualizer.cpp $(VIS_SOURCES) -o $@ -pthread

vehicle: build/bin/vctl-vehicle-agent
vehicle-runtime-harness: build/tests/vehicle-runtime-harness

build/bin/vctl-vehicle-agent: src/vehicle/main.cpp $(SIMULATED_BACKEND) src/backends/physical_backend.cpp src/backends/physical_backend.hpp src/backends/simulated_backend.hpp src/backends/spatial_backend.hpp $(AGENT_RUNTIME) $(AGENT_HEADERS) $(VIS_SOURCES) $(VIS_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) src/vehicle/main.cpp $(SIMULATED_BACKEND) src/backends/physical_backend.cpp $(VIS_SOURCES) $(AGENT_RUNTIME) $(COMMON) -o $@ -pthread -lcrypto

build/tests/test_simulated_backend: tests/test_simulated_backend.cpp tests/test_vehicle_network.cpp $(SIMULATED_BACKEND) src/backends/simulated_backend.hpp $(AGENT_RUNTIME) $(AGENT_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_simulated_backend.cpp $(SIMULATED_BACKEND) $(AGENT_RUNTIME) $(COMMON) -o $@ -Wl,--wrap=connect,--wrap=getsockopt,--wrap=poll,--wrap=send,--wrap=recv,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv -lcrypto

test-simulated-backend: build/tests/test_simulated_backend
	@./build/tests/test_simulated_backend

# B04 deterministic contract injections, no external physics dependency.
build/tests/test_backend_compatibility: tests/test_backend_compatibility.cpp tests/test_simulated_backend.cpp tests/test_vehicle_network.cpp $(SIMULATED_BACKEND) src/backends/simulated_backend.hpp $(AGENT_RUNTIME) $(AGENT_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_backend_compatibility.cpp $(SIMULATED_BACKEND) $(AGENT_RUNTIME) $(COMMON) -o $@ -Wl,--wrap=connect,--wrap=getsockopt,--wrap=poll,--wrap=send,--wrap=recv,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv -lcrypto

test-backend-compatibility: build/tests/test_backend_compatibility
	@./build/tests/test_backend_compatibility

# HW01-B uses actual production components and maintained B04 linker seams.
build/tests/test_hw01_async: tests/test_hw01_async.cpp tests/asynchronous_vehicle_backend.hpp tests/vehicle_safety_test_access.hpp tests/test_backend_compatibility.cpp tests/test_simulated_backend.cpp tests/test_vehicle_network.cpp $(SIMULATED_BACKEND) src/backends/simulated_backend.hpp $(AGENT_RUNTIME) $(AGENT_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_hw01_async.cpp $(SIMULATED_BACKEND) $(AGENT_RUNTIME) $(COMMON) -o $@ -Wl,--wrap=connect,--wrap=getsockopt,--wrap=poll,--wrap=send,--wrap=recv,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv -lcrypto

test-hw01-async: build/tests/test_hw01_async
	@./build/tests/test_hw01_async

test-vehicle-simulated-real: server vehicle
	@python3 tests/test_vehicle_simulated_real.py build/bin/vctl-server build/bin/vctl-vehicle-agent

build/tests/test_vehicle_runtime: tests/test_vehicle_runtime.cpp tests/test_vehicle_network.cpp tests/fake_vehicle_backend.hpp $(AGENT_RUNTIME) $(AGENT_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_vehicle_runtime.cpp $(AGENT_RUNTIME) $(COMMON) -o $@ -Wl,--wrap=connect,--wrap=getsockopt,--wrap=poll,--wrap=send,--wrap=recv,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv -lcrypto

build/tests/vehicle-runtime-harness: tests/vehicle_runtime_harness.cpp tests/fake_vehicle_backend.hpp $(AGENT_RUNTIME) $(AGENT_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/vehicle_runtime_harness.cpp $(AGENT_RUNTIME) $(COMMON) -o $@ -lcrypto

test-vehicle-runtime: vehicle build/tests/test_vehicle_runtime
	@./build/tests/test_vehicle_runtime
	@python3 tests/test_vehicle_cli.py build/bin/vctl-vehicle-agent

test-vehicle-runtime-real: server vehicle-runtime-harness
	@python3 tests/test_vehicle_runtime_real.py build/bin/vctl-server build/tests/vehicle-runtime-harness

vehicle-application-harness: build/tests/vehicle-application-harness

build/tests/test_vehicle_application: tests/test_vehicle_application.cpp tests/test_vehicle_network.cpp tests/fake_vehicle_backend.hpp $(AGENT_APPLICATION) $(AGENT_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_vehicle_application.cpp $(AGENT_APPLICATION) $(COMMON) -o $@ -Wl,--wrap=connect,--wrap=getsockopt,--wrap=poll,--wrap=send,--wrap=recv,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv -lcrypto

build/tests/vehicle-application-harness: tests/vehicle_application_harness.cpp tests/fake_vehicle_backend.hpp $(AGENT_APPLICATION) $(AGENT_HEADERS) $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/vehicle_application_harness.cpp $(AGENT_APPLICATION) $(COMMON) -o $@ -lcrypto

test-vehicle-application: build/tests/test_vehicle_application
	@./build/tests/test_vehicle_application

test-vehicle-application-real: server vehicle-application-harness
	@python3 tests/test_vehicle_application_real.py build/bin/vctl-server build/tests/vehicle-application-harness

# Original I-03A network-only harness stays fail-closed on application traffic.
vehicle-network-harness: build/tests/vehicle-network-harness

build/tests/vehicle-network-harness: tests/vehicle_network_harness.cpp $(AGENT_NETWORK) src/vehicle/agent_network.hpp $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/vehicle_network_harness.cpp $(AGENT_NETWORK) $(COMMON) -o $@ -lcrypto

build/tests/test_vehicle_network: tests/test_vehicle_network.cpp $(AGENT_NETWORK) src/vehicle/agent_network.hpp $(COMMON) $(wildcard include/vctl/*.hpp)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_vehicle_network.cpp $(AGENT_NETWORK) $(COMMON) -o $@ -Wl,--wrap=connect,--wrap=getsockopt,--wrap=poll,--wrap=send,--wrap=recv,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv -lcrypto

test-vehicle-network: build/tests/test_vehicle_network
	@./build/tests/test_vehicle_network

test-vehicle-network-real: server vehicle-network-harness
	@python3 tests/test_vehicle_network_real.py build/bin/vctl-server build/tests/vehicle-network-harness

server: build/bin/vctl-server

server-framing: build/bin/vctl-framing-server

server-auth: build/bin/vctl-auth-server

server-routing: build/bin/vctl-routing-server

# Router riêng giữ nguyên M2 listener và các regression tests cũ.
# Both names build the genuine routing runtime; the M1 observer has a test-only name.
build/bin/vctl-server build/bin/vctl-routing-server: src/server/runtime/routing_listener.cpp $(ROUTING_RUNTIME) $(ROUTING_HEADERS) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON)
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) src/server/runtime/routing_listener.cpp $(ROUTING_RUNTIME) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -lcrypto

# Build demo auth/presence riêng; M1 dùng vctl-framing-server cho regression tests.
build/bin/vctl-auth-server: src/server/runtime/auth_listener.cpp src/server/auth/auth.cpp src/server/auth/auth.hpp src/server/auth/credentials.cpp src/server/auth/credentials.hpp src/server/pairing/pair_registry.cpp src/server/pairing/pair_registry.hpp src/server/control/application_guard.cpp src/server/control/application_guard.hpp $(COMMON)
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) src/server/runtime/auth_listener.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -lcrypto

build/bin/vctl-framing-server: src/server/runtime/main.cpp $(COMMON) include/vctl/protocol.hpp include/vctl/frame_parser.hpp include/vctl/transport.hpp
	@mkdir -p build/bin
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) src/server/runtime/main.cpp $(COMMON) -o $@ $(LDLIBS)

build/tests/%: tests/%.cpp $(COMMON) include/vctl/protocol.hpp include/vctl/frame_parser.hpp include/vctl/transport.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(LDFLAGS) $< $(COMMON) -o $@ $(LDLIBS)

# OpenSSL libcrypto chỉ dùng trong module auth, không thêm dependency cho M1.
build/tests/test_auth_crypto: tests/test_auth_crypto.cpp src/server/auth/auth.cpp src/server/auth/auth.hpp include/vctl/protocol.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_auth_crypto.cpp src/server/auth/auth.cpp -o $@ -lcrypto

build/tests/test_server_config: tests/test_server_config.cpp src/server/auth/credentials.cpp src/server/auth/credentials.hpp src/server/auth/auth.cpp src/server/auth/auth.hpp include/vctl/protocol.hpp
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_server_config.cpp src/server/auth/credentials.cpp src/server/auth/auth.cpp -o $@ -lcrypto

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
build/tests/test_routing_telemetry: tests/test_routing_telemetry.cpp $(ROUTING_RUNTIME) $(ROUTING_HEADERS) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_routing_telemetry.cpp $(ROUTING_RUNTIME) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -Wl,--wrap=send -lcrypto

# F03: actual Controller sequence validation and STOP scheduling, scripted partial TX.
build/tests/test_routing_stop_sequence: tests/test_routing_stop_sequence.cpp $(ROUTING_RUNTIME) $(ROUTING_HEADERS) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_routing_stop_sequence.cpp $(ROUTING_RUNTIME) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -Wl,--wrap=send -lcrypto

# F04: test-only syscall/clock seams; unchanged production scheduler and poll loop.
build/tests/test_routing_io_faults: tests/test_routing_io_faults.cpp $(ROUTING_RUNTIME) $(ROUTING_HEADERS) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc $(CXXFLAGS) $(LDFLAGS) tests/test_routing_io_faults.cpp $(ROUTING_RUNTIME) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON) -o $@ -Wl,--wrap=send,--wrap=recv,--wrap=poll,--wrap=accept4,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv -lcrypto

test-server-io-faults: build/tests/test_routing_io_faults
	@./build/tests/test_routing_io_faults

# B02: retain the original reproducer and extend actual-loop/validation coverage.
B02_SOURCES := $(ROUTING_RUNTIME) src/server/control/control_gate.cpp src/server/auth/auth.cpp src/server/auth/credentials.cpp src/server/pairing/pair_registry.cpp src/server/control/application_guard.cpp $(COMMON)
build/tests/test_b02_boundaries build/tests/test_b02_conformance: build/tests/%: tests/%.cpp tests/test_b02_boundaries.cpp tests/test_routing_io_faults.cpp $(B02_SOURCES) $(ROUTING_HEADERS)
	@mkdir -p build/tests
	$(CXX) $(CPPFLAGS) -Isrc -I. $(CXXFLAGS) $(LDFLAGS) $< $(B02_SOURCES) -o $@ -Wl,--wrap=send,--wrap=recv,--wrap=poll,--wrap=accept4,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv -lcrypto

test-b02: server build/tests/test_b02_boundaries build/tests/test_b02_conformance
	@./build/tests/test_b02_boundaries
	@./build/tests/test_b02_conformance
	@python3 tests/test_b02_validation_tcp.py build/bin/vctl-server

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

test-server-config: server build/tests/test_server_config
	@./build/tests/test_server_config
	@python3 tests/test_server_cli.py build/bin/vctl-server

test-server: server-framing test-server-config
	python3 tests/test_listener.py build/bin/vctl-framing-server

test-routing: server-routing build/tests/test_routing_telemetry build/tests/test_routing_stop_sequence test-server-io-faults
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
test: test-vehicle-network test-vehicle-network-real
test: test-vehicle-application test-vehicle-application-real
test: test-vehicle-runtime test-vehicle-runtime-real
test: test-simulated-backend test-vehicle-simulated-real
test: test-controller test-web-drive test-controller-web-drive test-fleet-script
test: test-physics-2d test-simulation-bridge test-web-visualizer test-vehicle-visualizer
test: test-b02
test: test-backend-compatibility
test: test-hw01-async
test: test-spatial-backend test-spatial-real test-fleet-map test-production-endpoints
test: test-bridge test-physical-backend test-physical-e2e test-tui test-controller-tui test-physical-launcher

clean:
	@rm -rf build/

# Native firmware logic only. The separate Arduino compile is in the physical runbook.
.PHONY: check-firmware-sketches test-firmware-native
check-firmware-sketches:
	python3 firmware/sync_drive_headers.py --check

test-firmware-native: check-firmware-sketches build/tests/test_firmware_gate build/tests/test_firmware_outputs build/tests/test_firmware_outputs_alt build/tests/test_firmware_outputs_legacy build/tests/test_firmware_calibration build/tests/test_firmware_bench build/tests/test_firmware_bench_alt build/tests/test_firmware_bench_legacy build/tests/test_firmware_usb_frames build/tests/test_firmware_usb_frames_alt build/tests/usb_session_harness build/tests/usb_session_harness_alt
	@./build/tests/test_firmware_gate
	@./build/tests/test_firmware_outputs
	@./build/tests/test_firmware_outputs_alt
	@./build/tests/test_firmware_outputs_legacy
	@./build/tests/test_firmware_calibration
	@./build/tests/test_firmware_bench
	@./build/tests/test_firmware_bench_alt
	@./build/tests/test_firmware_bench_legacy
	@./build/tests/test_firmware_usb_frames
	@./build/tests/test_firmware_usb_frames_alt
	@timeout 60s python3 -W error::ResourceWarning firmware/tests/test_usb_integration.py build/tests/usb_session_harness
	@timeout 60s python3 -W error::ResourceWarning firmware/tests/test_usb_integration.py build/tests/usb_session_harness_alt

build/tests/test_firmware_usb_frames: firmware/tests/test_usb_frames.cpp firmware/ESP32_BLE_Car/usb_session.h firmware/ESP32_BLE_Car/usb_frames.h firmware/ESP32_BLE_Car/usb_pulse.h firmware/ESP32_BLE_Car/bench_run.h firmware/ESP32_BLE_Car/drive_mode.h firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/src/it4062_drive/motor_outputs.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -Ifirmware/ESP32_BLE_Car $< -o $@

build/tests/test_firmware_usb_frames_alt: firmware/tests/test_usb_frames.cpp firmware/ESP32_BLE_Car/usb_session.h firmware/ESP32_BLE_Car/usb_frames.h firmware/ESP32_BLE_Car/usb_pulse.h firmware/ESP32_BLE_Car/bench_run.h firmware/ESP32_BLE_Car/drive_mode.h firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/src/it4062_drive/motor_outputs.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -DIT4062_ALT_PINMAP=1 -Ifirmware/ESP32_BLE_Car $< -o $@

build/tests/usb_session_harness: firmware/tests/usb_session_harness.cpp firmware/ESP32_BLE_Car/usb_session.h firmware/ESP32_BLE_Car/usb_frames.h firmware/ESP32_BLE_Car/usb_pulse.h firmware/ESP32_BLE_Car/bench_run.h firmware/ESP32_BLE_Car/drive_mode.h firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/src/it4062_drive/motor_outputs.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -Ifirmware/ESP32_BLE_Car $< -o $@

build/tests/usb_session_harness_alt: firmware/tests/usb_session_harness.cpp firmware/ESP32_BLE_Car/usb_session.h firmware/ESP32_BLE_Car/usb_frames.h firmware/ESP32_BLE_Car/usb_pulse.h firmware/ESP32_BLE_Car/bench_run.h firmware/ESP32_BLE_Car/drive_mode.h firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/src/it4062_drive/motor_outputs.h
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -DIT4062_ALT_PINMAP=1 -Ifirmware/ESP32_BLE_Car $< -o $@

build/tests/test_firmware_gate: firmware/tests/test_gate.cpp firmware/ESP32_BLE_Car/control_gate.h
	@mkdir -p build/tests
	$(CXX) $(CXXFLAGS) -Ifirmware/ESP32_BLE_Car $< -o $@

build/tests/test_firmware_outputs: firmware/tests/test_motor_outputs.cpp $(wildcard firmware/libraries/It4062Drive/src/*.h) firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/session_mailbox.h firmware/ESP32_BLE_Car/drive_mode.h
	@mkdir -p build/tests
	$(CXX) $(CXXFLAGS) -Ifirmware/ESP32_BLE_Car -Ifirmware/libraries/It4062Drive/src $< -o $@

build/tests/test_firmware_outputs_alt: firmware/tests/test_motor_outputs.cpp $(wildcard firmware/libraries/It4062Drive/src/*.h) firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/session_mailbox.h firmware/ESP32_BLE_Car/drive_mode.h
	@mkdir -p build/tests
	$(CXX) $(CXXFLAGS) -DIT4062_ALT_PINMAP=1 -Ifirmware/ESP32_BLE_Car -Ifirmware/libraries/It4062Drive/src $< -o $@

build/tests/test_firmware_outputs_legacy: firmware/tests/test_motor_outputs.cpp $(wildcard firmware/libraries/It4062Drive/src/*.h) firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/session_mailbox.h firmware/ESP32_BLE_Car/drive_mode.h
	@mkdir -p build/tests
	$(CXX) $(CXXFLAGS) -DIT4062_PINMAP=0 -Ifirmware/ESP32_BLE_Car -Ifirmware/libraries/It4062Drive/src $< -o $@

build/tests/test_firmware_calibration: firmware/tests/test_motor_calibration.cpp firmware/ESP32_BLE_Car/motor_calibration.h firmware/ESP32_BLE_Car/calibration_mailbox.h firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/drive_mode.h firmware/ESP32_BLE_Car/src/it4062_drive/motor_outputs.h
	@mkdir -p build/tests
	$(CXX) $(CXXFLAGS) -Ifirmware/ESP32_BLE_Car $< -o $@

build/tests/test_firmware_bench: firmware/tests/test_bench_run.cpp firmware/ESP32_BLE_Car/bench_run.h firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/src/it4062_drive/motor_outputs.h
	@mkdir -p build/tests
	$(CXX) $(CXXFLAGS) -Ifirmware/ESP32_BLE_Car $< -o $@

build/tests/test_firmware_bench_alt: firmware/tests/test_bench_run.cpp firmware/ESP32_BLE_Car/bench_run.h firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/src/it4062_drive/motor_outputs.h
	@mkdir -p build/tests
	$(CXX) $(CXXFLAGS) -DIT4062_ALT_PINMAP=1 -Ifirmware/ESP32_BLE_Car $< -o $@

build/tests/test_firmware_bench_legacy: firmware/tests/test_bench_run.cpp firmware/ESP32_BLE_Car/bench_run.h firmware/ESP32_BLE_Car/control_gate.h firmware/ESP32_BLE_Car/src/it4062_drive/motor_outputs.h
	@mkdir -p build/tests
	$(CXX) $(CXXFLAGS) -DIT4062_PINMAP=0 -Ifirmware/ESP32_BLE_Car $< -o $@
