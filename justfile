# Apple's `container` on macOS, Podman on Linux
container_cli := if os() == "linux" { "podman" } else { "container" }
# SELinux needs a label on the bind mount
mount_suffix := if os() == "linux" { ":z" } else { "" }
# Rootless Podman isolates the default network, so containers need the bridge
network_flag := if os() == "linux" { "--network podman" } else { "" }
container_rm := if os() == "linux" { "podman rm -f" } else { "container delete --force" }
container_ps := if os() == "linux" { "podman ps -a -q --filter ancestor=superscope-dev" } else { "container ls -a | awk 'NR > 1 && index($2, \"superscope-dev\") {print $1}'" }
container_running := if os() == "linux" { "podman ps --filter ancestor=superscope-dev --format '{{.Names}}'" } else { "container ls | awk 'NR > 1 && index($2, \"superscope-dev\") {print $1}'" }
container_tail := if os() == "linux" { "podman logs --tail 1" } else { "container logs -n 1" }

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
    {{container_cli}} run --rm -v "{{justfile_directory()}}:/src{{mount_suffix}}" -w /src superscope-dev sh -c "cmake -B build-linux -DSS_NET_ONLY=ON && cmake --build build-linux --target server client -j2"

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

run_client *args: client
    ./build-net/superscope/client {{args}}

run_launcher *args: launcher linux
    ./build-net/superscope/launcher {{args}}

run_launcher_lan *args: launcher
    ./build-net/superscope/launcher --lan {{args}}

run_container name id: linux
    {{container_cli}} run -d --name {{name}} {{network_flag}} -v "{{justfile_directory()}}:/src{{mount_suffix}}" superscope-dev /src/build-linux/superscope/server --id {{id}}

run_container_client: linux
    {{container_cli}} run -it --rm {{network_flag}} -v "{{justfile_directory()}}:/src{{mount_suffix}}" -w /src superscope-dev /src/build-linux/superscope/client

run target *args:
    just run_{{target}} {{args}}

# Kill targets (e.g. `just kill all`, `just kill all server`, `just kill all client`)
kill_all_server:
    -pkill -f "build.*/superscope/server"
    -rm -f /tmp/superscope-lan/sat-*.pid /tmp/superscope-lan/sat-*.log
    -ids=$({{container_ps}}); [ -n "$ids" ] && {{container_rm}} $ids

kill_all_client:
    -pkill -f "build.*/superscope/client"

kill_all_all: kill_all_server kill_all_client

kill action target="all":
    just kill_{{action}}_{{target}}

# Live inline monitor showing the latest log line from each running satellite (e.g. `just monitor` or `just monitor 0.5`)
monitor interval="1":
    #!/usr/bin/env bash
    trap 'printf "\033[?25h\n"; exit 0' INT TERM
    printf "\033[?25l"
    while true; do
        rows=()
        c_ids=$({{container_running}} 2>/dev/null | sort -V || true)
        while IFS= read -r id; do
            [ -z "$id" ] && continue
            line=$({{container_tail}} "$id" 2>/dev/null | tr -d '\r' | tail -n 1)
            [ -z "$line" ] && line="(no logs yet)"
            rows+=("$(printf "%-10s | %s" "$id" "$line")")
        done <<< "$c_ids"

        shopt -s nullglob
        lan_pids=(/tmp/superscope-lan/sat-*.pid)
        shopt -u nullglob
        if [ "${#lan_pids[@]}" -gt 0 ]; then
            sorted_pids=$(printf "%s\n" "${lan_pids[@]}" | sort -V)
            while IFS= read -r pf; do
                [ -z "$pf" ] && continue
                pid=$(cat "$pf" 2>/dev/null || true)
                if [ -n "$pid" ] && kill -0 "$pid" 2>/dev/null; then
                    name=$(basename "$pf" .pid)
                    lf="/tmp/superscope-lan/${name}.log"
                    line=$(tail -n 1 "$lf" 2>/dev/null | tr -d '\r')
                    [ -z "$line" ] && line="(no logs yet)"
                    rows+=("$(printf "%-10s | %s" "$name" "$line")")
                fi
            done <<< "$sorted_pids"
        fi

        count=${#rows[@]}
        out=$(printf "Satellites (%s running) — refreshing every %ss (Ctrl-C to exit)\n" "$count" "{{interval}}")
        out+=$'\n'"------------------------------------------------------------------------"
        if [ "$count" -eq 0 ]; then
            out+=$'\n'"  (no running satellites)"
        else
            for row in "${rows[@]}"; do
                out+=$'\n'"$row"
            done
        fi
        printf "\033[H\033[2J%s\n" "$out"
        sleep "{{interval}}"
    done

# Run tests via CTest (e.g. `just test`, `just test all`, `just test failure`)
test target="all":
    cmake -B build-net -DSS_NET_ONLY=ON
    cmake --build build-net -j
    ctest --test-dir build-net --output-on-failure {{ if target == "all" { "" } else { "-R " + target } }}
