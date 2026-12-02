# Makefile — build the Zion OTA agent.
#
# Requires CMake 3.16+, a C++17 compiler, protobuf, gRPC and OpenSSL.
# The CMake build lives in $(BUILD_DIR) (default: build/).

BUILD_DIR ?= build
CMAKE     ?= cmake

.PHONY: all build test clean help

.DEFAULT_GOAL := help

all: build

build:
	$(CMAKE) -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=Release
	$(CMAKE) --build $(BUILD_DIR) --parallel

test: build
	cd $(BUILD_DIR) && ctest --output-on-failure

clean:
	rm -rf $(BUILD_DIR)

help:
	@echo "Zion-OTA-Agent — available targets:"
	@echo "  make build   Configure and build with CMake"
	@echo "  make test    Build and run the unit tests"
	@echo "  make clean   Remove $(BUILD_DIR)/"
	@echo "  make help    Show this help"
