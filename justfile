# Apple's `container` on macOS, Podman on Linux
container_cli := if os() == "linux" { "podman" } else { "container" }
# SELinux needs a label on the bind mount
mount_suffix := if os() == "linux" { ":z" } else { "" }
# Rootless Podman isolates the default network, so containers need the bridge
network_flag := if os() == "linux" { "--network podman" } else { "" }
container_rm := if os() == "linux" { "podman rm -f" } else { "container delete --force" }
container_ps := if os() == "linux" { "podman ps -a -q --filter ancestor=superscope-dev" } else { "container ls -a | awk 'NR > 1 && index($2, \"superscope-dev\") {print $1}'" }

# Compile superscope with ray cast on
superscope:
    cmake -B build -DSS_RAYCAST=ON
    cmake --build build --target superscope test_capture_raycast -j

# Compile viewer
viewer:
    cmake -B build
    cmake --build build --target viewer -j

# Compile server / client / launcher (no viewer/xev dependencies needed)
server:
    cmake -B build-net -DSS_NET_ONLY=ON
    cmake --build build-net --target server -j

client:
    cmake -B build-net -DSS_NET_ONLY=ON
    cmake --build build-net --target client -j

launcher:
    cmake -B build-net -DSS_NET_ONLY=ON
    cmake --build build-net --target server launcher -j

# Build container image (once) and Linux server/client binaries (incremental)
image:
    {{container_cli}} build -t superscope-dev .

linux:
    {{container_cli}} run --rm -v "{{justfile_directory()}}:/src{{mount_suffix}}" -w /src superscope-dev sh -c "cmake -B build-linux -DSS_NET_ONLY=ON && cmake --build build-linux --target server client -j"

container: image linux

# Compile/build targets (e.g. `just compile superscope`, `just build container`)
compile target:
    just {{target}}

build target:
    just {{target}}

# Run targets (e.g. `just run superscope` or `just run viewer`)
run_superscope: superscope
    ./build/superscope/superscope

run_viewer: viewer
    ./build/viewer/bin/viewer

run_client: client
    ./build-net/superscope/client

run_launcher: launcher linux
    ./build-net/superscope/launcher

run_container name id: linux
    {{container_cli}} run -d --name {{name}} {{network_flag}} -v "{{justfile_directory()}}:/src{{mount_suffix}}" superscope-dev /src/build-linux/superscope/server --id {{id}}

run_container_client: linux
    {{container_cli}} run -it --rm {{network_flag}} -v "{{justfile_directory()}}:/src{{mount_suffix}}" -w /src superscope-dev /src/build-linux/superscope/client

run target *args:
    just run_{{target}} {{args}}

# Kill targets (e.g. `just kill all`, `just kill all server`, `just kill all client`)
kill_all_server:
    -pkill -f "build.*/superscope/server"
    -ids=$({{container_ps}}); [ -n "$ids" ] && {{container_rm}} $ids

kill_all_client:
    -pkill -f "build.*/superscope/client"

kill_all_all: kill_all_server kill_all_client

kill action target="all":
    just kill_{{action}}_{{target}}

# Test targets (e.g. `just test election`)
test_election:
    cmake -B build-net -DSS_NET_ONLY=ON
    cmake --build build-net --target test_election -j
    ./build-net/superscope/tests/test_election

test_sequencer:
    cmake -B build-net -DSS_NET_ONLY=ON
    cmake --build build-net --target test_sequencer -j
    ./build-net/superscope/tests/test_sequencer

test target:
    just test_{{target}}
