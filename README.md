# Zion-OTA-Agent

## Overview

Zion-OTA-Agent is the on-device OTA service of Zion: a C++17 gRPC server on a local Unix socket that drives the A/B `swupdate` flow. It runs on the Zynq UltraScale+ device (KR260/KV260).

## How it fits

![How Zion-OTA-Agent fits in](docs/diagrams/system.drawio.svg)

Zion-OTA-Desktop reaches it through an SSH tunnel, and the ota daemon of Zion-Instrumentation is also a client of it. meta-zion builds it into the image.

## Getting started

See [Getting started](docs/getting-started.md).

Background and reference: [docs/overview.md](docs/overview.md).

## License

Dual licensed: AGPL-3.0-only (see [LICENSE](LICENSE)), or a production license for closed-source products (contact info@soccentric.com). Third-party code keeps its own license.
