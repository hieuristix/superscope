# Virtual Superscope
A distributed system project simulating satellite collaboration for taking
super-resolution images.

Author:
```
Minh Hieu Nguyen
Akshay Krishnan Anilkumar Manjusha
Vaishnave Kunnuvakkam Vinjimoor
Enrique Job Calderon Olalde
```

## Overview

## Setup

Clone the repo with its submodules:
```bash
git clone --recursive https://github.com/hieuristic/superscope.git
git submodule update --init --recursive   # if already cloned
```

Build and run commands go through `just`.

## Building

| Command | Result |
| --- | --- |
| `just viewer` | native viewer, `build/viewer/bin/viewer` |
| `just superscope` | native capture demo, `build/superscope/superscope` |
| `just server` | host server, `build-net/superscope/server` |
| `just client` | host client, `build-net/superscope/client` |
| `just launcher` | host launcher, `build-net/superscope/launcher` |
| `just test [name]` | net-only build + CTest; `just test failure` runs one suite |
| `just image` | runtime container image with `server` and `client` baked in |

`server`, `client`, and `launcher` use `-DSS_NET_ONLY=ON` and need no viewer
dependencies. clangd reads `build-net/` for `superscope/` sources and `build/`
for viewer sources.

## Running

`just run ...` only starts an already-built binary: build with `just <target>`
first, and run `just image` before any container command.

Build and run a host target (native by default):
```
just run viewer
just run server
just run client
just run superscope
just run launcher
```

Run containers explicitly:
```
just run container sat-1 1     # satellite container named sat-1 with id 1
just run client_container      # client REPL in a container
just run launcher_container    # launcher REPL that spawns satellite containers
```
The image is self-contained: it holds the `server` and `client` binaries plus
the sky texture they load, so containers never mount the repository.

`just kill all` stops host servers and removes satellite containers;
`just kill all client` stops host clients. `just monitor [seconds]` prints the
latest log line from every running satellite.

### macOS (Apple container)

```
brew install container
container system start
```

### Fedora Linux (Podman)

The justfile picks Podman on Linux automatically. The recipes add the
`--network podman` bridge that rootless Podman needs; without it containers
cannot discover each other. `podman logs sat-1` shows the elected role, and
the client REPL answers `leader`, `swarm`, `queue`, and `capture`.

#### LAN between machines

Bridge-mode container addresses (`10.88.0.0/16` in Podman, `192.168.64.0/24`
in Apple's `container`) are private to each host. To run a multi-satellite
swarm across two machines (for example Fedora Linux and macOS) on the same
LAN, use the native LAN launcher with each machine's LAN IP (`--ip`, or the
`SS_BIND_IP` environment variable):

```bash
# Machine 1 (e.g. Fedora Linux)
just run launcher --ip 192.168.1.10
> up 5

# Machine 2 (e.g. macOS)
just run launcher --ip 192.168.1.20
> up 5
```

Node ids are random and per-node TCP/UDP ports are assigned by the OS
(ephemeral; 32768–60999 on Linux, 49152–65535 on macOS), so machines need no
id coordination. Only discovery (UDP 9000) and capture multicast (UDP 12000)
use fixed ports; a firewall rule allowing 1025–65535 on the LAN interface
covers everything.

`just run launcher` runs native `server` processes from `build-net` and writes
their logs to `/tmp/superscope-lan/`. From either machine you can monitor the
swarm and query it:

```bash
just monitor # container and native satellites
just run client --ip <this-machine-lan-ip>
> leader
> swarm
> capture
```

Satellites can run side-by-side on one host IP with no coordination: every
listener binds its own OS-assigned port, and discovery packets carry the
ports. Passing `--ip <lan-ip>` (or setting `SS_BIND_IP=<lan-ip>`) binds
advertised endpoints and IPv4 multicast to that interface. Native satellites
are cleaned up on `down`, `quit`, `Ctrl-C`, or `just kill all server`.

On Linux, a Podman satellite can also join on the host network:

```bash
podman run -d --name sat-1 --network host superscope server --id 1 --ip <host-lan-ip>
```
Apple's `container` is NAT-only with no host-network mode, so macOS nodes in a
cross-machine swarm run natively via `just run launcher`.

Discovery and sequencing use UDP multicast (`239.0.0.1` on ports `9000` and
`12000`), so both machines must be on the same LAN. Fedora's default `firewalld`
zone allows `1025-65535`; on a restrictive zone open the fixed ports plus the
ephemeral range (`32768-60999` on Linux, `49152-65535` on macOS):

```bash
sudo firewall-cmd --permanent \
  --add-port=9000/udp --add-port=12000/udp \
  --add-port=32768-60999/tcp --add-port=32768-60999/udp
sudo firewall-cmd --reload
```

## Architecture

```
                      ┌──────────────────────────────────────────┐
                      │           client_main (Client)           │
                      │  Discovery (UDP) ──► TCP (framing/socket)│
                      └────────────────────┬─────────────────────┘
                                           │ 1. WhoIsLeader (UDP)
                                           │ 2. JobRequest / Panorama (TCP)
                                           ▼
┌────────────────────────────────────────────────────────────────────────────┐
│                        server_main  ──►  ServerNode                        │
│                                                                            │
│   ┌──────────────┐    ┌──────────────┐    ┌───────────────┐                │
│   │  Discovery   │───►│  ITopology   │◄───│FailureDetector│                │
│   │ (UDP bcast)  │    │(RingTopology)│    │ (UDP 500ms HB)│                │
│   └──────────────┘    └──────┬───────┘    └───────┬───────┘                │
│                              │ next_hop()         │ on_fail()              │
│                              ▼                    ▼                        │
│                       ┌────────────────────────────┐                       │
│                       │     Election (LCR/TCP)     │                       │
│                       └──────┬──────────────┬──────┘                       │
│                   winner=me  │              │  winner=other                │
│                              ▼              ▼                              │
│               ┌──────────────────┐    ┌──────────────────────────┐         │
│               │    LeaderCtx     │    │        WorkerCtx         │         │
│               │  Sequencer       │    │  HoldBackQueue (mcast)   │         │
│               │   └─► UDP mcast ─┼───►│   └─► Sensor.capture()   │         │
│               │  Client TCP srv  │    │        └─► AggPipeline   │         │
│               │   └─► Stitcher   │◄───┼── TCP tile (upstream_hop)│         │
│               └──────────────────┘    └──────────────────────────┘         │
└────────────────────────────────────────────────────────────────────────────┘
         ▲                                                      ▲
         └────────── all networking built on: ──────────────────┘
                 socket.h  •  framing.h  •  messages.h  •  types.h
```

## Leader election

Satellites form a logical ring sorted by numeric node ID. Each node forwards its
own ID at election start; the largest ID that completes the ring is announced
as leader and that announcement is forwarded once around the ring. Elections
run over the existing TCP peer connections, and the singleton swarm elects
itself without sending a network message.

The implementation expects stable, unique, ordered numeric IDs (the current
`NodeId` type is 32-bit). For real UUIDs, define a consistent ordering before
using LCR. Run the election protocol simulation test with `just test election`.

## Heartbeats and failure detection

Each server sends a UDP heartbeat directly to every other active member every
500 ms. A peer is declared failed after 1.5 seconds without a heartbeat; the
failure callback removes it from the ring and starts a new election. The
failure detector test (`test_failure`) checks live heartbeat exchange and
failure notification between two local UDP endpoints.
