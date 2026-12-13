#!/usr/bin/env python3
"""Run a loopback-only, physical OpenCL GPU MiningRate smoke test."""

import json
import os
import queue
import select
import shutil
import socket
import subprocess
import tempfile
import threading
import time
from pathlib import Path


FIXTURE = "G" + "R" * 33
ROOT = Path("/src")
KERNEL = Path("/kernel/quark-screen.cl")


def build_worker(output: Path) -> Path:
    objects = []
    for name in ("blake", "bmw", "groestl", "jh", "keccak", "skein"):
        obj = output / f"{name}.o"
        subprocess.run([os.environ.get("CC", "cc"), "-O2", "-c",
                        str(ROOT / "src" / "crypto" / f"{name}.c"), "-o", str(obj)], check=True)
        objects.append(str(obj))
    sha = output / "sha256.o"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-I", str(ROOT / "src"),
                    "-c", str(ROOT / "src" / "crypto" / "sha256.cpp"), "-o", str(sha)], check=True)
    objects.append(str(sha))
    qt_flags = subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "Qt6Core", "Qt6Network"], text=True
    ).split()
    worker = output / "agrarian-pool-worker"
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-pthread",
                    "-I", str(ROOT / "src"), str(ROOT / "src" / "qt" / "agrarian_pool_worker.cpp"),
                    *objects, *qt_flags, "-o", str(worker)], check=True)
    return worker


def send(conn: socket.socket, message: dict) -> None:
    conn.sendall(json.dumps(message, separators=(",", ":")).encode("ascii") + b"\n")


def main() -> None:
    if not (ROOT / "src" / "miningrate.h").is_file() or not KERNEL.is_file():
        raise SystemExit("Mount the reviewed Agrarian source at /src and pinned kernel at /kernel/quark-screen.cl")
    with tempfile.TemporaryDirectory(prefix="agrarian-miningrate-gpu-") as temp:
        worker = build_worker(Path(temp))
        listener = socket.socket()
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        port = listener.getsockname()[1]
        process = subprocess.Popen([str(worker), "--regtest-opencl", str(port), FIXTURE, str(KERNEL)],
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
        output_events: queue.Queue[tuple[float, str]] = queue.Queue()

        def collect_output() -> None:
            assert process.stdout is not None
            for line in process.stdout:
                output_events.put((time.monotonic(), line.rstrip()))

        reader = threading.Thread(target=collect_output, daemon=True)
        reader.start()
        shares: list[float] = []
        rates: list[tuple[float, int]] = []
        started = time.monotonic()
        try:
            listener.settimeout(15)
            conn, _ = listener.accept()
            with conn:
                conn.setblocking(False)
                buffer = bytearray()
                authorized = False
                sent_job = False
                deadline = time.monotonic() + 65
                while time.monotonic() < deadline:
                    if process.poll() is not None:
                        raise RuntimeError("GPU worker exited during loopback test")
                    readable, _, _ = select.select([conn], [], [], 0.05)
                    if readable:
                        data = conn.recv(65536)
                        if not data:
                            raise RuntimeError("GPU worker disconnected")
                        buffer.extend(data)
                        while b"\n" in buffer:
                            raw, _, rest = buffer.partition(b"\n")
                            buffer = bytearray(rest)
                            msg = json.loads(raw)
                            method = msg.get("method")
                            if method == "mining.subscribe":
                                send(conn, {"id": msg["id"], "result": [[], "ab12cd34", 4], "error": None})
                            elif method == "mining.authorize":
                                if msg.get("params") != [FIXTURE + ".agrarian-qt-gpu", "x"]:
                                    raise AssertionError("Unexpected GPU worker authorization identity")
                                send(conn, {"id": msg["id"], "result": True, "error": None})
                                authorized = True
                            elif method == "mining.submit":
                                shares.append(time.monotonic())
                                send(conn, {"id": msg["id"], "result": True, "error": None})
                    while True:
                        try:
                            stamp, line = output_events.get_nowait()
                        except queue.Empty:
                            break
                        if line.startswith("HASHRATE "):
                            rates.append((stamp, int(line.split()[1])))
                        elif "GPU Quark self-test passed" in line:
                            print(line, flush=True)
                        elif "OpenCL" in line or "ERROR" in line:
                            print(line, flush=True)
                    if authorized and not sent_job:
                        send(conn, {"id": None, "method": "mining.set_difficulty", "params": [1e-12]})
                        send(conn, {"id": None, "method": "mining.notify", "params": [
                            "gpu-qa", "0" * 64, "01", "02", [], "00000001", "1d00ffff", "65432100", True
                        ]})
                        sent_job = True
                end = time.monotonic()
            if len(shares) < 1000:
                raise AssertionError(f"Too few GPU batches completed: {len(shares)}")
            # Trim startup and shutdown edges. Each OpenCL Scan launches and
            # meters exactly 256 hash attempts; the loopback server independently
            # counts completed scans from the share submissions.
            window_start, window_end = started + 10, end - 10
            span = window_end - window_start
            expected = sum(window_start <= t <= window_end for t in shares) * 256 / span
            observed_values = [rate for stamp, rate in rates if window_start + 2 <= stamp <= window_end - 2]
            if not observed_values:
                raise AssertionError("No steady-state HASHRATE samples were reported")
            observed = sum(observed_values) / len(observed_values)
            tolerance = max(expected * 0.20, 256.0)
            if abs(observed - expected) > tolerance:
                raise AssertionError(f"GPU estimator mismatch: reported={observed:.1f} H/s, counted={expected:.1f} H/s")
            print(f"GPU MiningRate loopback PASS: batches={len(shares)}, "
                  f"independent={expected:.1f} H/s, reported={observed:.1f} H/s, "
                  f"tolerance=±{tolerance:.1f} H/s, steady_samples={len(observed_values)}")
        finally:
            listener.close()
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
            reader.join(timeout=2)


if __name__ == "__main__":
    main()
