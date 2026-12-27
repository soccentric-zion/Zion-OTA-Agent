# Changelog

Notable changes to this repository, newest first.

## Unreleased

- Add the proprietary license notice, contributing guide, security policy and this changelog.

## 2026-12-27

- Standardise README and add getting started guide and system diagram

## 2026-12-24

- 5.3: status answers within 100 ms while an install keeps the disk busy
- 5.3: the slot that waits for its first boot shows the installed version, also after an agent restart
- 5.3: restart through systemd, reboot(8) fails inside the unit's sandbox; report a failed restart
- 5.3: show why swupdate failed; test against the real swupdate
- 5.3: drop the shared-kernel restore (each slot has its own kernel now); tests for STARTING/UNKNOWN verdicts and board revisions

## 2026-12-23

- 5.3: narrow the unit sandbox (no /dev or whole /home), let fw_setenv take its lock, remount /boot without mount(8)
- 5.3: confirm or roll back a new slot automatically from the health verdict (--auto-confirm, on in the unit)
- 5.3: one upload at a time, stale streams are taken over, a full disk is reported and cleaned up
- 5.3: installs survive power cuts and agent restarts, cancel works, unknown hardware or version is refused, package removed after install
- G15/5.3: crash-safe confirm and rollback, correct trial detection, slots by GPT name, /pst in the layout (proto field added)
- build: run the end-to-end tests in Docker (make test-e2e), cap jobs with JOBS
- Switch license from MIT to AGPL-3.0, with a production license option

## 2026-12-04

- build: no-sudo setup; .basecamp.yml runs make only
- ci: install docker-buildx for BuildKit builds [skip ci]
- ci: set up Basecamp pipeline for a clean runner [skip ci]

## 2026-12-03

- Add Basecamp pipeline [skip ci]

## 2026-12-02

- build: match grpc_cpp_plugin to linked grpc++; drop dead helper
- chore: add Makefile with build and clean targets

## 2026-12-01

- Initial public release of Zion-OTA-Agent
