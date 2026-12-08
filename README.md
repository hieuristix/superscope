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
First, clone this repo with all its submodule:
```bash
git clone --recursive https://github.com/hieuristic/superscope.git
```
If you already clone but not recursively, you can run:
```bash
git submodule update --init --recursive
```

We use justfile script to simply the compilation. To compile any target, run
```
just compile <target>
```
where `<target>` can be replaced with `viewer`, `superscope`, `server`,
`client`, or `launcher`.

To run an already-built target (for example `viewer` or `client`), run:
```
just run <target>
```

## Running

### macOS (Apple container)
```
brew install container
container system start
just build container

# running a satellite server
just run container <name> <id>

# or using the launcher
just run launcher
>13  # this will now launch 13 satellite containers
```

### Fedora Linux (Podman)
The justfile selects Podman automatically on Linux, so the same recipes work:
```
just build container

just run container sat-1 1
just run container sat-2 2

# or start several at once
just run launcher
>2

just run container_client

# stop the swarm
just kill all server
```
The recipes add the `:z` SELinux label and the `--network podman` bridge that
Podman needs. Without the bridge, rootless Podman's default `pasta` network
isolates the containers and they cannot discover each other.
`podman logs sat-1` shows the elected role, and the client REPL can query
`leader`, `swarm`, `queue`, and `capture`.

#### LAN communication between machines
Bridge-mode container addresses (`10.88.0.0/16` in Podman, `192.168.64.0/24` in
Apple's `container`) are private to each host. To run a multi-satellite swarm
across two machines (for example Fedora Linux and macOS) on the same LAN, use
the native LAN launcher mode with non-overlapping `--offset` values and each
machine's LAN IP (`--ip`, or the `SS_BIND_IP` environment variable):

```bash
# Machine 1 (e.g. Fedora Linux)
just run launcher_lan --offset 0 --ip 192.168.1.10
> up 5

# Machine 2 (e.g. macOS)
just run launcher_lan --offset 100 --ip 192.168.1.20
> up 5
```

From either machine, you can monitor live satellite logs and query the swarm:
```bash
# Live log view (shows both container and LAN native satellites)
just monitor

# Client REPL bound to this machine's LAN interface
just run client --ip <this-machine-lan-ip>
> leader
> swarm
> capture
```

How it works:
- Each satellite derives its own ports from `base + (id % 1000)` (`8000–8999`
  client TCP, `10000–10999` election TCP, `11000–11999` heartbeat UDP,
  `13000–13999` tile TCP), while sharing UDP multicast ports `9000` (discovery)
  and `12000` (sequencer) via `SO_REUSEPORT`. Multiple satellites can therefore
  run side-by-side on the same host IP as long as their `id % 1000` values do
  not collide.
- Passing `--ip <lan-ip>` (or setting `SS_BIND_IP=<lan-ip>`) binds both the
  advertised endpoints and IPv4 multicast to the chosen interface.
- Native LAN satellites write logs to `/tmp/superscope-lan/sat-<id>.log` and
  are cleaned up on `down`, `quit`, `Ctrl-C`, or `just kill all server`.
- On Linux, you can also run Podman satellites on the host network directly:
  ```bash
  podman run -d --name sat-1 --network host -v "$PWD:/src:z" superscope-dev \
    /src/build-linux/superscope/server --id 1 --ip <host-lan-ip>
  ```
  Apple's `container` network is NAT-only with no host-network mode, so macOS
  nodes participating in a cross-machine LAN swarm run natively via
  `launcher_lan`.

Network and firewall notes:
- Discovery and capture sequencing use UDP multicast (`239.0.0.1` on ports
  `9000` and `12000`), so both machines must be on the same LAN.
- Fedora Workstation's default `firewalld` zone already allows ports
  `1025-65535`. On a restrictive zone, open the port ranges used by the swarm:
  ```bash
  sudo firewall-cmd --permanent \
    --add-port=8000-8999/tcp --add-port=9000/udp --add-port=10000-10999/tcp \
    --add-port=11000-11999/udp --add-port=12000/udp --add-port=13000-13999/tcp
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
using LCR. To run the election protocol simulation test, build and run
`test_election` from the generated build directory.

## Heartbeats and failure detection

Each server sends a UDP heartbeat directly to every other active member every
500 ms. A peer is declared failed after 1.5 seconds without a heartbeat; the
failure callback removes it from the ring and starts a new election. The
failure detector test (`test_failure`) checks live heartbeat exchange and
failure notification between two local UDP endpoints.
