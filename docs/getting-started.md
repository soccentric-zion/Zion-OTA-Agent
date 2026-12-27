# Getting started with Zion-OTA-Agent

## Prerequisites

- Docker usable without sudo, and Make (`make setup` checks this and adds the buildx and compose plugins).

## Build

```bash
make build
```

## Run

On a device it runs as a systemd service (`systemd/`), listening on `/run/zion-ota/agent.sock`.

## Test

```bash
make test       # CTest
make test-e2e   # end-to-end tests
```

## Troubleshooting

- Not yet tested on a board.
- A failed install ends with a sentence and a code from `src/errors.h`.
