# Pre-M1 shared API contract. Implementation and runtime tests begin during M1.
.DEFAULT_GOAL := help

CXX ?= g++
CPPFLAGS ?= -Iinclude
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2 -g

.PHONY: help all test api-check check-toolchain clean

help:
	@printf '%s\n' 'IT4062 Topic12 Code — shared API declarations (pre-M1)' \
	  '' \
	  'make check-toolchain  Verify that C++17 compiler is available' \
	  'make api-check        Syntax/type-check public API (NOT runtime test)' \
	  'make all              Placeholder: fails until M1 build is implemented' \
	  'make test             Placeholder: fails until tests are implemented' \
	  'make clean            Remove generated build/ directory' \
	  '' \
	  'Shared API headers exist; implementations and runtime tests do not.'

check-toolchain:
	@$(CXX) --version
	@printf 'int main() { return 0; }\n' | $(CXX) -x c++ $(CXXFLAGS) -fsyntax-only -
	@printf '%s\n' 'C++17 toolchain OK (this is not a project build).'

api-check:
	@$(CXX) $(CPPFLAGS) $(CXXFLAGS) -fsyntax-only tests/api_contract_compile.cpp
	@printf '%s\n' 'Shared API declarations compile (no link or runtime behavior tested).'

all:
	@printf '%s\n' 'No implementation yet. Add build targets during M1.' >&2
	@exit 2

test:
	@printf '%s\n' 'No tests yet. Add and run real tests during M1.' >&2
	@exit 2

clean:
	@rm -rf build/
