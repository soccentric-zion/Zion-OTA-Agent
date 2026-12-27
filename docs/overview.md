# Zion-OTA-Agent

On-device OTA service for the Zion platform (Zynq UltraScale+ MPSoC, KR260/KV260).
A C++17 gRPC server that listens on a local Unix socket (`/run/zion-ota/agent.sock`) and drives
the A/B `swupdate` flow: report slot layout, receive a signed `.swu`, install it into the inactive
slot with live progress, reboot on request, and confirm or roll back the new slot.

Access is through an SSH tunnel only (the agent never listens on the network). The desktop client
is [Zion-OTA-Desktop](https://github.com/soccentric-zion/Zion-OTA-Desktop).

- API contract: [`proto/zion/ota/v1/ota.proto`](../proto/zion/ota/v1/ota.proto) (owned by this repo)
- Full design, milestones and test plan: `Plan.md` in the Zion repo

## Status
Implemented and tested against fakes (not yet on a board): GetInfo, GetLayout, resumable
UploadPackage / GetUploadStatus, InspectPackage (RSA-SHA256 + hardware compatibility + downgrade),
StartInstall / WatchInstall / CancelInstall (drives `swupdate-client`, reads swupdate's progress
socket), Reboot, ConfirmSlot (with health gate), Rollback, DiscardPackage.

## Automatic confirmation
With `--auto-confirm` (set in the systemd unit) the agent decides about a new slot by itself from
`/run/zion/health`:

| Verdict | Action |
|---|---|
| `PASS` for 60 s without interruption | confirm |
| `FAIL` for 120 s without interruption | roll back and reboot |
| not confirmed 10 minutes after boot | roll back and reboot (a current `PASS` may complete its 60 s) |

A verdict that has not been rewritten for 45 s counts as no verdict. Any other first word (`STARTING`,
`UNKNOWN`) is no verdict either. `ConfirmSlot` and `Rollback` still work and end the automatic decision.

## Status during an install
`GetLayout` and `GetInfo` wait at most 50 ms for a fresh read of the disk, then answer with the last known state
while the read goes on in the background; the phase is always current. A read that takes over 1 s is logged once.
The slot that waits for its first boot shows the version of the installed package, from `/boot/ota_journal`.

## Restarting
The agent asks systemd to start `reboot.target`; `/sbin/reboot` does not work inside the unit's sandbox. The
restart follows the answer to the client by 2 s. If it fails, `GetLayout` says so in `target_blocked_reason`,
the next `Reboot` call fails with 1019, and the agent tries again every minute.

## Failure reasons
A failed install always ends with a sentence and a code from `src/errors.h`. The reason is the first error on
swupdate's notification stream; for a script it is the script's own `ERROR:` line (1016 pre-install,
1017 post-install, 1018 swupdate does not answer).

## Power cuts and restarts
`/boot/ota_journal` is written before `swupdate` starts. At start the agent uses it to settle an interrupted install: it finishes one that
`swupdate` completed, and otherwise makes the old slot the only bootable one again.

## Build and test (host)
```bash
cmake -S . -B build && cmake --build build -j
./build/zion-ota-tests              # unit tests (gtest)
python3 -m pytest test/e2e          # end-to-end: real binary + fake device root + fake swupdate;
                                     # test_real_swupdate.py uses the real one if installed
```
`make test` and `make test-e2e` run the same in Docker (`JOBS=4` limits the build). The image contains the
swupdate release that the device ships.

Requires CMake 3.16+, a C++17 compiler, protobuf, gRPC, OpenSSL and (for e2e) `grpcio-tools`, `pytest`.

## Run against a fake device
```bash
tools/make_fake_root.py /tmp/fakeroot --slot a --state confirmed
./build/zion-ota-agent --socket /tmp/zo.sock --root /tmp/fakeroot --no-commands
```
`--root` makes every read and write go under that directory; `--no-commands` stops it running
`mount`, `fw_setenv` or `reboot`.

Yocto: recipe lives in `meta-zion` (`recipes-bsp/zion-ota-agent`).

## License

Dual licensed.

- **AGPL-3.0-only:** free for personal use, education, research and prototyping. You can also ship it if you publish your source as the [AGPL](../LICENSE) requires.
- **Production license:** for products that keep their source closed, contact info@soccentric.com.

Third-party code in this repository keeps its own license.
