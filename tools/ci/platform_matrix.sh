#!/usr/bin/env bash
# Runs the whole CI matrix for one platform inside a single job.
#
#   platform_matrix.sh <ubuntu|windows> <results-dir> <workspace>
#
# For every compiler and every Minecraft version it configures, builds,
# tests and (Linux only) joins with the vanilla client — sequentially, in
# the same per-compiler build directory, so ccache and unchanged objects
# carry over between versions. Each variant's outcome is written to
# <results-dir>/<version>__<compiler>__<os>.txt for the status jobs.
set -uo pipefail

OS="$1"
RESULTS="$2"
WS="$3"
VERSIONS="26.3 26.4 26.4.1"
mkdir -p "$RESULTS"

if [ "$OS" = "ubuntu" ]; then
  OSNAME="ubuntu-latest"
  # dir-name : C compiler : CXX compiler : status-check label
  PAIRS="gcc:gcc:g++:g++ clang:clang:clang++:clang++"
else
  OSNAME="windows-latest"
  PAIRS="cl:cl:cl:cl"
fi

fail=0

run_ctest() { # <build-dir>
  if [ "$OS" = "windows" ]; then
    ctest --test-dir "$1" --build-config Debug --output-on-failure
  else
    ctest --test-dir "$1" --output-on-failure
  fi
}

# Starts the just-built server in a private directory (so world/config
# state never leaks between variants), waits for the listen line, runs the
# vanilla client probe and always stops the server again.
join_test() { # <version> <terila-binary> <key>
  local ver="$1" bin="$2" key="$3"
  local srv="$RUNNER_TEMP/serve-$key"
  local probe="$RUNNER_TEMP/probe-$ver"
  mkdir -p "$srv"
  cat > "$srv/server.properties" <<'EOF'
server-port=25565
online-mode=false
network-encryption=false
view-distance=4
simulation-distance=4
level-seed=42
level-type=normal
max-players=5
gamemode=1
log-level=info
EOF
  echo "eula=true" > "$srv/eula.txt"
  (cd "$srv" && "$bin" > server.log 2>&1 & echo $! > server.pid)

  local up=0
  for _ in $(seq 1 120); do
    if grep -q "listening on" "$srv/server.log" 2>/dev/null; then up=1; break; fi
    if ! kill -0 "$(cat "$srv/server.pid" 2>/dev/null)" 2>/dev/null; then
      echo "server exited during startup" >&2
      cat "$srv/server.log" >&2
      break
    fi
    sleep 2
  done
  if [ "$up" -ne 1 ]; then
    echo "server did not start listening" >&2
    cat "$srv/server.log" >&2
    kill "$(cat "$srv/server.pid" 2>/dev/null)" 2>/dev/null || true
    return 1
  fi

  # SDL3's GLX path cannot get an sRGB-capable FBConfig from llvmpipe on
  # Xvfb, so the offscreen SDL driver with Mesa's surfaceless EGL platform
  # goes first; the xvfb path stays as a diagnostic fallback.
  local status=0
  SDL_VIDEODRIVER=offscreen EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 \
    python "$WS/tools/ci/vanilla_client_probe.py" \
    --version "$ver" --host 127.0.0.1 --port 25565 \
    --server-log "$srv/server.log" \
    --workdir "$probe" --timeout 900 || status=$?
  if [ "$status" -ne 0 ]; then
    mkdir -p "$RESULTS/$key.join"
    cp "$probe/client-stdout.log" "$RESULTS/$key.join/client-offscreen-stdout.log" 2>/dev/null || true
    cp "$probe/crash-report.txt" "$RESULTS/$key.join/client-offscreen-crash.txt" 2>/dev/null || true
    cp "$probe/client-latest.log" "$RESULTS/$key.join/client-offscreen-latest.log" 2>/dev/null || true
    cp "$srv/server.log" "$RESULTS/$key.join/server.log" 2>/dev/null || true
    SDL_VIDEODRIVER=x11 LIBGL_ALWAYS_SOFTWARE=1 \
      python "$WS/tools/ci/vanilla_client_probe.py" \
      --version "$ver" --host 127.0.0.1 --port 25565 \
      --server-log "$srv/server.log" \
      --workdir "$probe" --timeout 300 || status=$?
    cp "$probe/client-stdout.log" "$RESULTS/$key.join/client-xvfb-stdout.log" 2>/dev/null || true
  fi

  kill "$(cat "$srv/server.pid" 2>/dev/null)" 2>/dev/null || true
  sleep 1
  pkill -f "serve-$key" 2>/dev/null || true
  return "$status"
}

for spec in $PAIRS; do
  IFS=: read -r bdir cc cxx label <<< "$spec"
  builddir="$WS/build/$bdir"
  for ver in $VERSIONS; do
    key="${ver}__${label}__${OSNAME}"
    echo "================ $key ================"
    vfail=0

    cfg_args=(-DCMAKE_BUILD_TYPE=Debug -DINTERPROCEDURAL_OPTIMIZATION=OFF
              -DTERILA_MC_TARGET="$ver"
              -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="$cxx")
    if [ "$OS" = "ubuntu" ]; then
      cfg_args+=(-DCMAKE_C_COMPILER_LAUNCHER=ccache
                 -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
    fi

    if ! cmake -B "$builddir" "${cfg_args[@]}" -S "$WS"; then
      vfail=1
    else
      if [ "$OS" = "windows" ]; then
        cmake --build "$builddir" --config Debug --parallel 3 || vfail=1
      else
        cmake --build "$builddir" --parallel 3 || vfail=1
      fi
    fi

    if [ "$vfail" -eq 0 ] && ! run_ctest "$builddir"; then
      vfail=1
    fi

    if [ "$vfail" -eq 0 ] && [ "$OS" = "ubuntu" ]; then
      join_test "$ver" "$builddir/terila" "$key" || vfail=1
    fi

    if [ "$vfail" -eq 0 ]; then
      echo "success" > "$RESULTS/$key.txt"
    else
      echo "failure" > "$RESULTS/$key.txt"
      fail=1
    fi
  done
done

exit "$fail"
