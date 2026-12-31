#!/usr/bin/env python3
"""Join a Terila server with a real vanilla Minecraft client and report the result.

Downloads the client jar, its libraries and its assets for the requested Minecraft
version, launches the client straight into the server with --quickPlayMultiplayer,
then watches the server log for the join message. On failure it keeps the client
log and the newest crash report so the CI artifact tells us where it died.

Standard library only; designed to run on a GitHub windows-latest runner.

Usage:
    python vanilla_client_probe.py --version 26.4.1 --host 127.0.0.1 --port 25565 \
        --server-log server.log --workdir probe --timeout 420
"""

import argparse
import concurrent.futures
import json
import os
import shutil
import signal
import subprocess
import sys
import time
import urllib.request
import uuid
import zipfile
from pathlib import Path

MANIFEST_URL = "https://piston-meta.mojang.com/mc/game/version_manifest_v2.json"

OS_TOKENS = {"win32": "windows", "linux": "linux", "darwin": "osx"}
NATIVE_TOKENS = {"windows", "linux", "osx", "macos"}
OS_KEY_TOKENS = {"windows": ("windows",), "linux": ("linux",),
                 "osx": ("osx", "macos", "darwin")}


def log(msg: str) -> None:
    print(f"[probe] {msg}", flush=True)


def fetch(url: str, dest: Path, sha1: str | None = None) -> Path:
    """Download url to dest, skipping the transfer when a verified file is there."""
    if dest.exists():
        if sha1 is None or sha1_of(dest) == sha1:
            return dest
        dest.unlink()
    dest.parent.mkdir(parents=True, exist_ok=True)
    tmp = dest.with_suffix(dest.suffix + ".part")
    log(f"download {url} -> {dest}")
    with urllib.request.urlopen(url, timeout=120) as r, open(tmp, "wb") as f:
        shutil.copyfileobj(r, f, length=1 << 20)
    if sha1 is not None:
        got = sha1_of(tmp)
        if got != sha1:
            tmp.unlink(missing_ok=True)
            raise RuntimeError(f"sha1 mismatch for {url}: {got} != {sha1}")
    tmp.replace(dest)
    return dest


def sha1_of(path: Path) -> str:
    import hashlib

    h = hashlib.sha1()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def current_os() -> str:
    return OS_TOKENS.get(sys.platform, "windows")


def rules_allow(rules: list | None) -> bool:
    """Vanilla rule evaluation: with rules present the default is disallow and the
    last rule whose conditions match decides; no rules at all means allow."""
    if not rules:
        return True
    allowed = False
    os_name = current_os()
    for rule in rules:
        cond = rule.get("os") or {}
        if cond and cond.get("name") != os_name:
            continue
        allowed = rule.get("action") == "allow"
    return allowed


def load_version(version: str, cache: Path) -> dict:
    cache.mkdir(parents=True, exist_ok=True)
    meta_path = cache / "version_manifest_v2.json"
    if not meta_path.exists():
        fetch(MANIFEST_URL, meta_path)
    manifest = json.loads(meta_path.read_text())
    if version == "latest":
        version = manifest["latest"]["release"]
    entry = next((v for v in manifest["versions"] if v["id"] == version), None)
    if entry is None:
        raise SystemExit(f"unknown minecraft version: {version}")
    vjson_path = cache / f"{version}.json"
    if not vjson_path.exists():
        fetch(entry["url"], vjson_path, entry.get("sha1"))
    return json.loads(vjson_path.read_text())


def want_arch() -> str:
    import platform

    machine = (platform.machine() or "").lower()
    if machine in ("arm64", "aarch64"):
        return "arm64"
    return "x86_64"


def classifier_arch(classifier: str) -> str:
    """Native classifiers carry an optional arch suffix; a bare os name is x86_64."""
    c = classifier.lower()
    if "arm64" in c or "aarch64" in c or "aarch_64" in c:
        return "arm64"
    return "x86_64"


def prepare_client(vjson: dict, work: Path) -> dict:
    """Download client jar + libraries + natives + assets. Returns launch info."""
    version = vjson["id"]
    client_dir = work / "client"
    libs_dir = work / "libs"
    natives_dir = work / "natives"
    assets_dir = work / "assets"
    game_dir = work / "game"
    for d in (client_dir, libs_dir, natives_dir, assets_dir, game_dir):
        d.mkdir(parents=True, exist_ok=True)

    # A fresh game dir triggers the accessibility onboarding screen, which
    # waits for clicks forever and keeps quickPlay from ever connecting.
    (game_dir / "options.txt").write_text("onboardAccessibility:false\n")

    dl = vjson["downloads"]["client"]
    client_jar = fetch(dl["url"], client_dir / f"client-{version}.jar", dl["sha1"])

    classpath = [client_jar]
    natives_jars = []
    for lib in vjson.get("libraries", []):
        if not rules_allow(lib.get("rules")):
            continue
        name = lib.get("name", "")
        classifier = name.split(":")[3] if name.count(":") >= 3 else ""
        downloads = lib.get("downloads", {})
        artifact = downloads.get("artifact")
        classifiers = downloads.get("classifiers") or {}
        chosen = None
        if artifact and (classifier or "natives" in Path(artifact["url"]).name):
            if classifier_arch(classifier or Path(artifact["url"]).stem) == want_arch():
                chosen = ("natives", artifact)
        elif classifiers:
            # Classifier map, e.g. {"natives-windows": {...}, "natives-linux": {...}}.
            keys = [k for k in classifiers
                    if any(t in k for t in NATIVE_TOKENS)
                    and any(t in k for t in OS_KEY_TOKENS[current_os()])
                    and classifier_arch(k) == want_arch()]
            if keys:
                chosen = ("natives", classifiers[keys[0]])
        if chosen is None and artifact:
            chosen = ("classpath", artifact)
        if chosen is None:
            continue
        kind, art = chosen
        dest = work / "dl" / Path(art["url"]).name
        fetch(art["url"], dest, art.get("sha1"))
        if kind == "classpath":
            target = libs_dir / dest.name
            if not target.exists():
                dest.replace(target)
            classpath.append(target)
        else:
            natives_jars.append(dest)

    # Natives jars are plain zips; unpack them into one directory like the launcher does.
    for jar in natives_jars:
        with zipfile.ZipFile(jar) as z:
            z.extractall(natives_dir)

    # Assets: the index lists every object by hash; download them in parallel.
    idx = vjson["assetIndex"]
    index_path = assets_dir / "indexes" / f"{idx['id']}.json"
    fetch(idx["url"], index_path, idx.get("sha1"))
    index = json.loads(index_path.read_text())
    objects = index.get("objects", {})
    log(f"assets: {len(objects)} objects for index {idx['id']}")

    def get_object(item):
        name, meta = item
        h = meta["hash"]
        dest = assets_dir / "objects" / h[:2] / h
        if not dest.exists():
            url = f"https://resources.download.minecraft.net/{h[:2]}/{h}"
            fetch(url, dest)
        return name

    with concurrent.futures.ThreadPoolExecutor(max_workers=16) as ex:
        list(ex.map(get_object, objects.items()))

    return {
        "version": version,
        "classpath": classpath,
        "natives": natives_dir,
        "assets": assets_dir,
        "asset_index": idx["id"],
        "game_dir": game_dir,
    }


def launch_client(info: dict, host: str, port: int, work: Path,
                  java: str, xvfb: bool, xvfb_depth: int = 24) -> subprocess.Popen:
    cp = os.pathsep.join(str(p) for p in info["classpath"])
    uuid_str = str(uuid.uuid4())
    cmd = (["xvfb-run", "-a", "-s",
            f"-screen 0 1280x720x{xvfb_depth} +extension GLX +render"]
           if xvfb else []) + [
        java,
        "-Xmx4G",
        f"-Djava.library.path={info['natives']}",
        "-cp", cp,
        "net.minecraft.client.main.Main",
        "--username", "CIProbe",
        "--uuid", uuid_str,
        "--accessToken", "0",
        "--clientId", "0",
        "--xuid", "0",
        "--version", info["version"],
        "--gameDir", str(info["game_dir"]),
        "--assetsDir", str(info["assets"]),
        "--assetIndex", info["asset_index"],
        "--versionType", "release",
        "--quickPlayMultiplayer", f"{host}:{port}",
        "--width", "854",
        "--height", "480",
    ]
    log("launching vanilla client")
    out = open(work / "client-stdout.log", "wb")
    kwargs = {"start_new_session": True} if os.name == "posix" else {}
    return subprocess.Popen(cmd, stdout=out, stderr=subprocess.STDOUT, **kwargs)


def tail(path: Path, limit: int = 1 << 20) -> str:
    try:
        size = path.stat().st_size
        with open(path, "rb") as f:
            if size > limit:
                f.seek(size - limit)
            return f.read().decode("utf-8", "replace")
    except OSError:
        return ""


def collect_crash(game_dir: Path, work: Path) -> str | None:
    crashes = sorted((game_dir / "crash-reports").glob("*.txt"),
                     key=lambda p: p.stat().st_mtime, reverse=True) \
        if (game_dir / "crash-reports").exists() else []
    latest = game_dir / "logs" / "latest.log"
    if crashes:
        shutil.copy(crashes[0], work / "crash-report.txt")
    if latest.exists():
        shutil.copy(latest, work / "client-latest.log")
    return f"crash report: {crashes[0].name}" if crashes else None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--version", required=True, help="minecraft version or 'latest'")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=25565)
    ap.add_argument("--server-log", required=True, type=Path,
                    help="terila server stdout log; 'joined the game' means success")
    ap.add_argument("--workdir", required=True, type=Path)
    ap.add_argument("--timeout", type=int, default=420,
                    help="seconds to wait for the join")
    ap.add_argument("--java", default=shutil.which("java") or "java")
    ap.add_argument("--xvfb", action="store_true",
                    help="wrap the client in xvfb-run for headless Linux runners")
    ap.add_argument("--xvfb-depth", type=int, default=24,
                    help="Xvfb screen depth; 32 exposes ARGB visuals SDL3 needs for GLX")
    args = ap.parse_args()

    work = args.workdir
    work.mkdir(parents=True, exist_ok=True)
    cache = work / "cache"
    info = prepare_client(load_version(args.version, cache), work)

    proc = launch_client(info, args.host, args.port, work, args.java,
                         args.xvfb, args.xvfb_depth)
    report = {"version": info["version"], "host": args.host, "port": args.port,
              "joined": False, "reason": "", "seconds": 0.0}
    start = time.time()
    result = None
    try:
        while time.time() - start < args.timeout:
            if proc.poll() is not None:
                result = f"client exited with code {proc.returncode}"
                break
            log_tail = tail(args.server_log)
            if "joined the game" in log_tail:
                result = "joined"
                break
            lines = [l for l in log_tail.splitlines() if "disconnected" in l]
            if lines:
                result = f"server reported: {lines[-1].strip()}"
                break
            client_tail = tail(work / "client-stdout.log")
            if ("Failed to create backend Vulkan" in client_tail
                    and "Failed to create backend OpenGL" in client_tail):
                result = "client has no usable GPU backend (see client-stdout.log)"
                break
            time.sleep(2)
        else:
            result = f"timeout after {args.timeout}s"
    finally:
        if proc.poll() is None:
            if os.name == "posix":
                # SIGQUIT makes the JVM dump every thread's stack to stdout
                # before we tear it down — tells us where a stuck client is.
                try:
                    os.kill(proc.pid, signal.SIGQUIT)
                    time.sleep(3)
                except (ProcessLookupError, PermissionError, OSError):
                    pass
            try:
                if os.name == "posix":
                    os.killpg(proc.pid, signal.SIGTERM)
                else:
                    proc.terminate()
            except (ProcessLookupError, PermissionError, OSError):
                pass
            try:
                proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                try:
                    if os.name == "posix":
                        os.killpg(proc.pid, signal.SIGKILL)
                    else:
                        proc.kill()
                except (ProcessLookupError, PermissionError, OSError):
                    pass

    report["seconds"] = round(time.time() - start, 1)
    crash = collect_crash(info["game_dir"], work)
    if result == "joined":
        report["joined"] = True
        report["reason"] = "client joined the game"
        print(json.dumps(report, indent=2))
        log("PASS: vanilla client joined the server")
        return 0

    report["reason"] = result or "unknown failure"
    if crash:
        report["crash"] = crash
    print(json.dumps(report, indent=2))
    log(f"FAIL: {report['reason']}")
    if crash:
        log(f"FAIL: {crash} (saved under {work})")
    log(f"client stdout: {work / 'client-stdout.log'}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
