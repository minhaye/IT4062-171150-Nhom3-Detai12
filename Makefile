# Initial repository bootstrap — no C++ source is present yet.
# Real build/test targets will be added and verified during M1.
.DEFAULT_GOAL := help

CXX ?= g++
CPPFLAGS ?= -Iinclude
CXXFLAGS ?= -std=c++17 -Wall -Wextra -Wpedantic -O2 -g

.PHONY: help all test check-toolchain clean

help:
	@printf '%s\n' 'IT4062 Topic12 Code — repository skeleton' \
	  '' \
	  'make check-toolchain  Verify that C++17 compiler is available' \
	  'make all              Placeholder: fails until M1 build is implemented' \
	  'make test             Placeholder: fails until tests are implemented' \
	  'make clean            Remove generated build/ directory' \
	  '' \
	  'No project code or runtime tests exist yet.'

check-toolchain:
	@$(CXX) --version
	@printf 'int main() { return 0; }\n' | $(CXX) -x c++ $(CXXFLAGS) -fsyntax-only -
	@printf '%s\n' 'C++17 toolchain OK (this is not a project build).'

all:
	@printf '%s\n' 'No implementation yet. Add build targets during M1.' >&2
	@exit 2

test:
	@printf '%s\n' 'No tests yet. Add and run real tests during M1.' >&2
	@exit 2

clean:
	@rm -rf build/
