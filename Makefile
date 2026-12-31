# Makefile — build the Zion OTA agent.
#
# Requires CMake 3.16+, a C++17 compiler, protobuf, gRPC and OpenSSL.
# The CMake build lives in $(BUILD_DIR) (default: build/).

BUILD_DIR ?= build

# Default build path is Docker (docker/Dockerfile), so a stock host needs only
# make + Docker. BUILD_IN_DOCKER=0 uses the host toolchain.
BUILD_IN_DOCKER ?= 1
DOCKER_IMAGE ?= zion-ota-agent-build
DOCKER_TTY   := $(shell [ -t 0 ] && echo -t)
ifeq ($(BUILD_IN_DOCKER),1)
RUN       := docker run --rm -i $(DOCKER_TTY) -u $(shell id -u):$(shell id -g) -e HOME=/tmp \
             -v $(CURDIR):$(CURDIR) -w $(CURDIR) $(DOCKER_IMAGE)
IMAGE_DEP := docker-image
else
RUN       :=
IMAGE_DEP :=
endif
CMAKE     ?= cmake
JOBS      ?= $(shell nproc)

.PHONY: all build test test-e2e clean help

.DEFAULT_GOAL := help

all: build

build: $(IMAGE_DEP)
	$(RUN) $(CMAKE) -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=Release
	$(RUN) $(CMAKE) --build $(BUILD_DIR) --parallel $(JOBS)

test: build
	$(RUN) ctest --test-dir $(BUILD_DIR) --output-on-failure

test-e2e: build
	$(RUN) env ZION_OTA_AGENT=$(abspath $(BUILD_DIR))/zion-ota-agent python3 -m pytest -p no:cacheprovider test/e2e

clean:
	rm -rf $(BUILD_DIR)

help:
	@echo "Zion-OTA-Agent — available targets:"
	@echo "  make build   Configure and build with CMake"
	@echo "  make test    Build and run the unit tests"
	@echo "  make test-e2e  Build and run the end-to-end tests (real binary, fake device)"
	@echo "  make clean   Remove $(BUILD_DIR)/"
	@echo "  make help    Show this help"

docker-image: docker-install ## Build the build container (once; rebuilt when docker/Dockerfile or deps change)
	@docker image inspect $(DOCKER_IMAGE) >/dev/null 2>&1 || \
		docker build -t $(DOCKER_IMAGE) -f docker/Dockerfile .

# Host prerequisites. Never uses sudo: Docker must already be installed and
# the current user must be in the docker group. Everything else (buildx,
# emulation, toolchains) is fetched through Docker into $$HOME.
.PHONY: setup docker-install
setup: docker-install ## Prepare host: Docker access, buildx, emulation (no sudo)
	@docker buildx version >/dev/null 2>&1 || { \
		echo "Installing docker buildx plugin into $$HOME/.docker/cli-plugins..."; \
		mkdir -p "$$HOME/.docker/cli-plugins" && \
		c=$$(docker create docker/buildx-bin /buildx) && \
		docker cp "$$c:/buildx" "$$HOME/.docker/cli-plugins/docker-buildx" && \
		docker rm "$$c" >/dev/null; }
	@echo "Host is ready."

docker-install: ## Verify Docker is installed and usable without sudo
	@command -v docker >/dev/null 2>&1 || { echo "ERROR: Docker is not installed. Ask an admin to install it and add $$(id -un) to the docker group."; exit 1; }
	@docker info >/dev/null 2>&1 || { echo "ERROR: cannot reach the Docker daemon as $$(id -un). Add this user to the docker group."; exit 1; }

# Standard fleet targets: every repository exposes setup/build/test/lint.

.PHONY: lint
lint:
	@echo "Zion-OTA-Agent: not applicable: this repository has no lint step."

# Standard fleet target: run the same stages as .basecamp.yml locally.
.PHONY: ci
ci: ## Run the Basecamp pipeline stages locally (setup, build, test, lint)
	@./bootstrap.sh
