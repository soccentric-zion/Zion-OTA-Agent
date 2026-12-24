# Build container with the package set CI used, so `make build` on a stock
# host needs only make + Docker, no sudo.
FROM ubuntu:24.04
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      build-essential cmake ninja-build pkg-config python3 python3-yaml git ca-certificates \
      protobuf-compiler protobuf-compiler-grpc libprotobuf-dev libgrpc++-dev \
      libyaml-cpp-dev libgtest-dev libgmock-dev libssl-dev \
      openssl python3-pytest python3-grpcio python3-grpc-tools python3-setuptools \
 && rm -rf /var/lib/apt/lists/*

# The swupdate release the image ships, for the end-to-end tests.
COPY docker/swupdate_defconfig /tmp/swupdate_defconfig
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      libconfig-dev libjson-c-dev libubootenv-dev zlib1g-dev \
 && rm -rf /var/lib/apt/lists/* \
 && git init -q /tmp/swupdate && cd /tmp/swupdate \
 && git fetch -q --depth 1 https://github.com/sbabic/swupdate.git 3f7915fb64b4be9d7280e3167219a08348c128f2 \
 && git checkout -q FETCH_HEAD \
 && cp /tmp/swupdate_defconfig configs/zion_defconfig && make zion_defconfig && make -j4 \
 && install -m 0755 swupdate /usr/local/bin/swupdate \
 && install -m 0755 tools/swupdate-client /usr/local/bin/swupdate-client \
 && cp -a libswupdate.so* /usr/local/lib/ && ldconfig \
 && rm -rf /tmp/swupdate /tmp/swupdate_defconfig
