# Zion-OTA-Agent

On-device service that installs signed updates on Zion devices and returns to the previous version if an update fails.

The agent receives an update package, checks it and passes it to SWUpdate, which writes it to the inactive system slot. After the restart it watches the health of the new system and then confirms it or rolls back. It is a C++17 gRPC service on a Unix socket. [Zion-OTA-Desktop](https://github.com/soccentric-zion/Zion-OTA-Desktop) and the update daemon of [Zion-Instrumentation](https://github.com/soccentric-zion/Zion-Instrumentation) are its clients.

## Features

- Uploads that resume after a lost connection
- Signature, hardware and version checks before installation
- Live installation progress
- Automatic confirmation or rollback, based on device health
- Manual confirm, rollback and reboot
- Restricted systemd service

## Status

Version 0.0.1. Unit and end-to-end tests run on a PC with a simulated device. It has **not been tested on a board**.

## Requirements

- To build: Docker and GNU Make
- On the device: a Zion image with A/B system slots, SWUpdate and the public key for your update packages

The Zion image already includes the agent. See [Zion-OS](https://github.com/soccentric-zion/Zion-OS).

## Quick start

```bash
git clone https://github.com/soccentric-zion/Zion-OTA-Agent.git
cd Zion-OTA-Agent
make build
make test
```

To run it on a PC, build without Docker and use a simulated device. This needs CMake, a C++17 compiler, gRPC, Protobuf and OpenSSL on the PC:

```bash
make build BUILD_IN_DOCKER=0
python3 tools/make_fake_root.py /tmp/fakeroot --slot a --state confirmed
./build/zion-ota-agent --socket /tmp/zo.sock --root /tmp/fakeroot --no-commands
```

`--no-commands` stops the agent from mounting disks, changing boot settings or restarting the PC.

## Configuration

Settings are command-line options; the service sets them in [systemd/zion-ota-agent.service](systemd/zion-ota-agent.service).

| Option | Default |
|---|---|
| `--socket` | `/run/zion-ota/agent.sock` |
| `--group` | `zion-ota`; its members can use the socket |
| `--staging-dir` | `/home/zion-ota/staging` |
| `--pubkey` | `/etc/swupdate/swupdate-public.pem` |
| `--auto-confirm` | Off; decides about a new system from its health |

With `--auto-confirm`, the agent confirms the new system after 60 seconds of good health. It rolls back after 120 seconds of failures, or if there is no decision within 10 minutes. The health result comes from `/run/zion/health`.

## API

The gRPC API is defined in [proto/zion/ota/v1/ota.proto](proto/zion/ota/v1/ota.proto).

| Calls | Purpose |
|---|---|
| `GetInfo`, `GetLayout` | Device and slot information |
| `UploadPackage`, `GetUploadStatus`, `InspectPackage`, `DiscardPackage` | Manage a package |
| `StartInstall`, `WatchInstall`, `CancelInstall` | Install it |
| `Reboot`, `ConfirmSlot`, `Rollback` | Control the system slots |

## Commands

| Command | Purpose |
|---|---|
| `make build` | Build the agent |
| `make test` | Run the unit tests |
| `make test-e2e` | Run the end-to-end tests |
| `make docker-image` | Build the container |
| `make clean` | Delete build output |
| `make help` | List all targets |

`BUILD_IN_DOCKER=0` uses the tools on the host. `make lint` does nothing.

## Testing

`make test` and `make test-e2e` need no device. They use a simulated file system and SWUpdate.

## Repository layout

| Path | Contents |
|---|---|
| `src/` | Agent source |
| `proto/` | gRPC API |
| `systemd/` | Service file |
| `test/` | Unit and end-to-end tests |
| `tools/` | Simulated device for development |
| `docs/` | Guides and the system diagram |

## How it fits

![How Zion-OTA-Agent fits in](docs/diagrams/system.drawio.svg)

Zion-OTA-Desktop reaches it through an SSH tunnel, and the `ota` daemon of Zion-Instrumentation is also a client of it. meta-zion builds it into the image.

## Documentation

- [Getting started](docs/getting-started.md)
- [Overview](docs/overview.md)
- [Changelog](CHANGELOG.md)

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Report security problems as described in [SECURITY.md](SECURITY.md), not in a public issue.

## License

Dual licensed: AGPL-3.0-only ([LICENSE](LICENSE)) or a [proprietary license](LICENSE-PROPRIETARY.md). Third-party code keeps its own license.
