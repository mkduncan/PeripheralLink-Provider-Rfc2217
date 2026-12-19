#!/usr/bin/env python3
"""
Third-party RFC 2217 interoperability test (V3) using upstream `ser2net` and a
real Linux kernel PTY pair (`socat`).

Usage:
    python3 tests/test_ser2net_interop.py <path/to/test_rfc2217_provider> <path/to/pl_provider_rfc2217.so>
"""

import os
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time


def find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def wait_for_path(path: str, timeout_s: float = 5.0) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if os.path.exists(path):
            return True
        time.sleep(0.05)
    return False


def wait_for_tcp(host: str, port: int, timeout_s: float = 5.0) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            with socket.create_connection((host, port), timeout=0.2):
                return True
        except OSError:
            time.sleep(0.05)
    return False


def run_pty_responder(pty_path: str, stop_ev: threading.Event) -> None:
    fd = os.open(pty_path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    buf = bytearray()
    try:
        while not stop_ev.is_set():
            r, _, _ = select.select([fd], [], [], 0.05)
            if not r:
                continue
            try:
                chunk = os.read(fd, 4096)
            except BlockingIOError:
                continue
            except OSError:
                break
            if not chunk:
                time.sleep(0.01)
                continue
            buf.extend(chunk)
            while b"\n" in buf:
                idx = buf.index(b"\n")
                line = bytes(buf[: idx + 1])
                del buf[: idx + 1]
                stripped = line.rstrip(b"\r\n")
                if stripped == b"@ID?":
                    os.write(fd, b"OK PL-REF-LP1\r\n")
                elif line.startswith(b"BIN:"):
                    os.write(fd, line)
    finally:
        os.close(fd)


def main() -> int:
    if len(sys.argv) < 3:
        print(f"Usage: {sys.argv[0]} <test_rfc2217_provider> <pl_provider_rfc2217.so> [extra args...]", file=sys.stderr)
        return 2

    test_bin = os.path.abspath(sys.argv[1])
    plugin_so = os.path.abspath(sys.argv[2])
    extra_args = sys.argv[3:]

    for tool in ("ser2net", "socat"):
        if shutil.which(tool) is None:
            print(f"ERROR: required third-party tool '{tool}' is not installed", file=sys.stderr)
            return 2

    ver = subprocess.run(["ser2net", "-v"], capture_output=True, text=True)
    print(f"ser2net version: {(ver.stdout or ver.stderr).strip()}")

    port = find_free_port()
    tmpdir = tempfile.mkdtemp(prefix="pl_ser2net_")
    pty_srv = os.path.join(tmpdir, "pty_srv")
    pty_dev = os.path.join(tmpdir, "pty_dev")
    cfg_path = os.path.join(tmpdir, "ser2net.yaml")

    socat_proc = None
    ser2net_proc = None
    stop_ev = threading.Event()
    responder_thread = None

    try:
        socat_proc = subprocess.Popen(
            [
                "socat",
                f"pty,raw,echo=0,link={pty_srv}",
                f"pty,raw,echo=0,link={pty_dev}",
            ],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        if not (wait_for_path(pty_srv) and wait_for_path(pty_dev)):
            print("ERROR: socat PTY links did not appear", file=sys.stderr)
            return 1

        responder_thread = threading.Thread(
            target=run_pty_responder, args=(pty_dev, stop_ev), daemon=True
        )
        responder_thread.start()

        yaml_cfg = (
            "connection: &pl_rfc2217_interop\n"
            f"  accepter: telnet(rfc2217),tcp,127.0.0.1,{port}\n"
            f"  connector: serialdev,{pty_srv},115200n81,local\n"
            "  enable: on\n"
            "  options:\n"
            "    kickolduser: true\n"
        )
        with open(cfg_path, "w", encoding="utf-8", newline="\n") as f:
            f.write(yaml_cfg)

        ser2net_proc = subprocess.Popen(
            ["ser2net", "-n", "-c", cfg_path],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        if not wait_for_tcp("127.0.0.1", port, timeout_s=5.0):
            ser2net_proc.poll()
            out, err = ("", "")
            try:
                out, err = ser2net_proc.communicate(timeout=1.0)
            except subprocess.TimeoutExpired:
                pass
            print(f"ERROR: ser2net did not listen on 127.0.0.1:{port}\nstdout: {out}\nstderr: {err}", file=sys.stderr)
            return 1

        # Wait briefly so ser2net releases the initial readiness probe socket cleanly
        time.sleep(0.15)

        uri = f"rfc2217:127.0.0.1:{port}@115200,8N1,none"
        print(f"Running third-party ser2net V3 interop test against {uri}")
        res = subprocess.run([test_bin, plugin_so, "--interop-uri", uri, *extra_args], text=True)
        return res.returncode
    finally:
        stop_ev.set()
        if responder_thread is not None:
            responder_thread.join(timeout=2.0)
        for proc in (ser2net_proc, socat_proc):
            if proc is not None and proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    proc.kill()
        shutil.rmtree(tmpdir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
