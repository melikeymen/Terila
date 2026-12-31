#!/usr/bin/env bash
# Runs every Minecraft version for ONE compiler inside a single job:
#
#   platform_matrix.sh <ubuntu|windows> <c-compiler> <cxx-compiler> <workspace> <join-logs-dir>
#
# Versions build sequentially in the same build directory so ccache carries
# unchanged objects between them. Any failure aborts the script immediately
# (set -e) — the job fails fast instead of reporting partial matrices.
# On Linux each version also joins with the vanilla client against the
# just-built binary.
set -euo pipefail

OS="$1"
CC="$2"
CXX="$3"
WS="$4"
JOINLOGS="$5"
VERSIONS="26.3 26.4 26.4.1"
BUILD="$WS/build"
mkdir -p "$JOINLOGS"

run_ctest() {
  if [ "$OS" = "windows" ]; then
    ctest --test-dir "$BUILD" --build-config Debug --output-on-failure
  else
    ctest --test-dir "$BUILD" --output-on-failure
  fi
}

# Starts the just-built server in a private directory (so world/config
# state never leaks between versions), waits for the listen line, runs the
# vanilla client probe and always stops the server again.
join_test() { # <version>
  local ver="$1"
  local srv="$RUNNER_TEMP/serve-$ver"
  local probe="$RUNNER_TEMP/probe-$ver"
  local key="$ver"
  mkdir -p "$srv"
  # find_input_dir() walks up from the server's cwd, so the extracted bundle
  # has to be reachable as <cwd>/input; a symlink keeps the workspace clean.
  ln -s "$WS/input" "$srv/input"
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
  # The cd must live inside the backgrounded subshell: `cmd & echo $!` otherwise
  # records the pid in the caller's cwd and the liveness check below reads a
  # pid file that was never written where it looks.
  (cd "$srv" && exec "$BUILD/terila" > server.log 2>&1) &
  echo $! > "$srv/server.pid"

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
    mkdir -p "$JOINLOGS/$key"
    cp "$probe/client-stdout.log" "$JOINLOGS/$key/client-offscreen-stdout.log" 2>/dev/null || true
    cp "$probe/crash-report.txt" "$JOINLOGS/$key/client-offscreen-crash.txt" 2>/dev/null || true
    cp "$probe/client-latest.log" "$JOINLOGS/$key/client-offscreen-latest.log" 2>/dev/null || true
    cp "$srv/server.log" "$JOINLOGS/$key/server.log" 2>/dev/null || true
    SDL_VIDEODRIVER=x11 LIBGL_ALWAYS_SOFTWARE=1 \
      python "$WS/tools/ci/vanilla_client_probe.py" \
      --version "$ver" --host 127.0.0.1 --port 25565 \
      --server-log "$srv/server.log" \
      --workdir "$probe" --timeout 300 || status=$?
    cp "$probe/client-stdout.log" "$JOINLOGS/$key/client-xvfb-stdout.log" 2>/dev/null || true
    cp "$srv/server.log" "$JOINLOGS/$key/server.log" 2>/dev/null || true
  fi

  kill "$(cat "$srv/server.pid" 2>/dev/null)" 2>/dev/null || true
  sleep 1
  return "$status"
}

cfg_args=(-DCMAKE_BUILD_TYPE=Debug -DINTERPROCEDURAL_OPTIMIZATION=OFF
          -DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX")
if [ "$OS" = "ubuntu" ]; then
  cfg_args+=(-DCMAKE_C_COMPILER_LAUNCHER=ccache
             -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)
fi

for ver in $VERSIONS; do
  echo "================ $ver ($CC/$CXX) ================"
  cmake -B "$BUILD" "${cfg_args[@]}" -DTERILA_MC_TARGET="$ver" -S "$WS"
  if [ "$OS" = "windows" ]; then
    cmake --build "$BUILD" --config Debug --parallel 3
  else
    cmake --build "$BUILD" --parallel 3
  fi
  run_ctest
  if [ "$OS" = "ubuntu" ]; then
    join_test "$ver"
  fi
done
