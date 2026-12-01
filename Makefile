# Main Makefile

# Which game to build: us (the default) or jp (Japan 1.0). Passed on to the
# sm64-port build, which puts it in build/<VERSION>_web(_headless). The ROM it
# needs is baserom.<VERSION>.z64, and the distributed artifacts are XOR'd
# against it: `make sm64-build VERSION=jp` makes the JP ones next to the US.
VERSION ?= us
ifeq ($(filter $(VERSION),us jp),)
  # `make bump VERSION=1.2.3` reuses the name for the release version.
  ifeq ($(filter bump,$(MAKECMDGOALS)),)
    $(error VERSION must be us or jp, not $(VERSION))
  endif
endif
ROM_FILE = baserom.$(VERSION).z64

SM64PC = sm64-port

WASM = WASM
WASM_JS = WASM_JS
WASM_ZIP_XOR = WASM_ZIP_XOR

JS_PKG = javascript/src/scripts/sm64/pkg
PYTHON_PKG = python/src/sm64_binds/pkg
RUST_PKG = rust/pkg
# The US module keeps its original name; other versions carry theirs.
ifeq ($(VERSION),us)
  RUST_PRECOMPILED = $(RUST_PKG)/sm64_headless.x86_64-linux.wasmu
else
  RUST_PRECOMPILED = $(RUST_PKG)/sm64_headless.$(VERSION).x86_64-linux.wasmu
endif

# The game's build outputs, and the names they are distributed under.
WEB_BUILD = $(SM64PC)/build/$(VERSION)_web
HEADLESS_BUILD = $(SM64PC)/build/$(VERSION)_web_headless
GAME = sm64.$(VERSION)
HEADLESS = sm64_headless.$(VERSION)

RESET  = \033[0m
RED    = \033[31m
GREEN  = \033[32m
YELLOW = \033[33m
BLUE   = \033[34m

# Check if Emsdk is installed
EMSDK_PATH := $(shell which emcc)

# Number of parallel jobs for the sm64-port build
JOBS ?= $(shell nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1)

all: sm64-build

# Build the WASM from the SM64 source if emscripten is available,
# otherwise recreate it from the distributed XOR files
sm64-build: copy-rom
	@echo "$(GREEN)\nBUILDING WEB VERSION$(RESET)"
	@mkdir -p $(WASM)
	@if [ -z "$(EMSDK_PATH)" ]; then \
		echo "$(YELLOW)Emscripten SDK (emsdk) is not installed, recreating WASM from XOR files$(RESET)"; \
		python3 maketools/xor.py $(WASM_ZIP_XOR)/$(GAME).wasm.zip.xor $(WASM)/$(GAME).wasm.zip $(ROM_FILE); \
		python3 maketools/xor.py $(WASM_ZIP_XOR)/$(HEADLESS).wasm.zip.xor $(WASM)/$(HEADLESS).wasm.zip $(ROM_FILE); \
		python3 maketools/unzip.py $(WASM)/$(GAME).wasm.zip $(WASM)/$(GAME).wasm; \
		python3 maketools/unzip.py $(WASM)/$(HEADLESS).wasm.zip $(WASM)/$(HEADLESS).wasm; \
	else \
		echo "$(BLUE)\nNORMAL$(RESET)"; \
		$(MAKE) -C $(SM64PC) -j$(JOBS) TARGET_WEB=1 VERSION=$(VERSION); \
		echo "$(BLUE)\nHEADLESS$(RESET)"; \
		$(MAKE) -C $(SM64PC) -j$(JOBS) TARGET_WEB=1 VERSION=$(VERSION) HEADLESS_VERSION=1; \
		cp $(WEB_BUILD)/$(GAME).js $(WASM_JS)/$(GAME).js; \
		cp $(WEB_BUILD)/$(GAME).wasm $(WASM)/$(GAME).wasm; \
		cp $(HEADLESS_BUILD)/$(GAME).wasm $(WASM)/$(HEADLESS).wasm; \
		python3 maketools/zip.py $(WASM)/$(GAME).wasm $(WASM)/$(GAME).wasm.zip; \
		python3 maketools/zip.py $(WASM)/$(HEADLESS).wasm $(WASM)/$(HEADLESS).wasm.zip; \
		python3 maketools/xor.py $(WASM)/$(GAME).wasm.zip $(WASM_ZIP_XOR)/$(GAME).wasm.zip.xor $(ROM_FILE); \
		python3 maketools/xor.py $(WASM)/$(HEADLESS).wasm.zip $(WASM_ZIP_XOR)/$(HEADLESS).wasm.zip.xor $(ROM_FILE); \
		python3 maketools/zstd_payload.py $(WASM)/$(HEADLESS).wasm $(ROM_FILE) $(VERSION) $(RUST_PKG)/$(HEADLESS).wasm.zst; \
		if [ -x "$${LLVM_SYS_180_PREFIX:-/usr/lib/llvm-18}/bin/llvm-config" ]; then \
			python3 maketools/precompile.py $(WASM)/$(HEADLESS).wasm $(HEADLESS_BUILD)/sm64.map $(RUST_PRECOMPILED); \
		else \
			echo "$(YELLOW)LLVM 18 not found: $(RUST_PRECOMPILED) is left from an older build, if any (the crate falls back to Cranelift when it is missing or no longer matches)$(RESET)"; \
		fi; \
	fi

# Distribute the artifacts to the language packages. The Rust crate has its
# own, smaller payload (made above, $(RUST_PKG)/$(HEADLESS).wasm.zst): zstd
# with the ROM as the dictionary, so both versions fit in a crates.io crate.
	cp $(WASM_ZIP_XOR)/$(HEADLESS).wasm.zip.xor $(PYTHON_PKG)/$(HEADLESS).wasm.zip.xor
	cp $(WASM_JS)/$(GAME).js $(JS_PKG)/$(GAME).js

# 	just call it a png because webpack freaks out if it sees .xor
	cp $(WASM_ZIP_XOR)/$(GAME).wasm.zip.xor $(JS_PKG)/$(GAME).wasm.zip.xor.png
	cp $(WASM_ZIP_XOR)/$(HEADLESS).wasm.zip.xor $(JS_PKG)/$(HEADLESS).wasm.zip.xor.png

# Portable save states: the tables (from the two builds' linker maps, WASMs and
# the DWARF of the sources) and the translator WASM for the browser. Run both
# after `make sm64-build` changes the game; see docs/portable-state.md.
# `make portable VERSION=jp` makes the JP tables (the translator holds both).
portable:
	@echo "$(BLUE)\nPORTABLE SAVE STATE TABLES$(RESET)"
	@JOBS=$(JOBS) SM64_VERSION=$(VERSION) $(PYTHON) maketools/gen_portable_tables.py
	@echo "$(BLUE)\nPORTABLE SAVE STATE TRANSLATOR (WASM)$(RESET)"
	@$(PYTHON) maketools/portable_wasm.py

# Copy the ROM into the SM64PC directory
copy-rom:
	@echo "Copying $(ROM_FILE) to $(SM64PC)..."
	@if [ ! -f $(ROM_FILE) ]; then \
		echo "$(RED)A Mario 64 ROM is required with the name $(ROM_FILE)$(RESET)"; \
		exit 1; \
	fi
	@cp $(ROM_FILE) $(SM64PC)/$(ROM_FILE)

# ------------------------------------------------------------------
# Tests
#
# Each target is independent; `make test` runs whichever are available.
# Anything needing the ROM or a toolchain skips rather than fails.
# ------------------------------------------------------------------
PYTHON ?= python3
CARGO  ?= cargo
NPM    ?= npm

test: test-maketools test-python test-rust test-javascript

test-maketools:
	@echo "$(BLUE)\nMAKETOOLS$(RESET)"
	@$(PYTHON) -m pytest maketools -q || \
		(echo "$(YELLOW)pytest unavailable, skipping maketools tests$(RESET)")

test-python:
	@echo "$(BLUE)\nPYTHON$(RESET)"
	@cd python && $(PYTHON) -m pytest -q || \
		(echo "$(YELLOW)pytest/wasmtime unavailable, skipping python tests$(RESET)")

test-rust:
	@echo "$(BLUE)\nRUST$(RESET)"
	@cd rust && $(CARGO) test

test-javascript:
	@echo "$(BLUE)\nJAVASCRIPT$(RESET)"
	@cd javascript && $(NPM) test

lint:
	@echo "$(BLUE)\nRUST CLIPPY$(RESET)"
	@cd rust && $(CARGO) clippy --all-targets -- -D warnings
	@echo "$(BLUE)\nRUST FMT$(RESET)"
	@cd rust && $(CARGO) fmt --check
	@echo "$(BLUE)\nJAVASCRIPT$(RESET)"
	@cd javascript && $(NPM) run lint
	@cd js_example && $(NPM) run lint

# ------------------------------------------------------------------
# Benchmarks
#
# See rust/benchmark/README.md (the shared harness is rust/benchmark/harness.rs,
# mirrored by python/benchs/harness.py). Both need a ROM at the repo root.
# The figures are from an x86-64 container; treat them as relative.
# ------------------------------------------------------------------
bench:
	@echo "$(BLUE)\nHOT PATHS$(RESET)"
	@cd rust && $(CARGO) bench --bench hot_paths -- ../$(ROM_FILE)
	@echo "$(BLUE)\nDIAGNOSTICS$(RESET)"
	@cd rust && $(CARGO) bench --bench diagnostics -- ../$(ROM_FILE)

bench-python:
	@echo "$(BLUE)\nPYTHON$(RESET)"
	@cd python && PYTHONPATH=src $(PYTHON) bench.py ../$(ROM_FILE)

# ------------------------------------------------------------------
# Release helpers
#
# The three registries are bumped together with scripts/bump_versions.py;
# pushing the v* tag then runs .github/workflows/release.yml.
# ------------------------------------------------------------------
versions:
	@$(PYTHON) scripts/show_versions.py

check-artifacts:
	@$(PYTHON) scripts/check_artifacts.py

# Bump every package: make bump VERSION=1.0.25
bump:
	@echo "$(VERSION)" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+' || { echo "usage: make bump VERSION=1.0.25"; exit 1; }
	@$(PYTHON) scripts/bump_versions.py $(VERSION)

clean:
	@echo "Cleaning up..."
	$(MAKE) -C $(SM64PC) clean
	rm -rf $(WASM)

.PHONY: all sm64-build portable copy-rom clean test test-maketools test-python test-rust test-javascript lint bench bench-python versions check-artifacts bump