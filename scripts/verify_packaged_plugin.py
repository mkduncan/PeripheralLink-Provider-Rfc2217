#!/usr/bin/env python3
"""
Verify an unpacked PeripheralLink-Provider-Rfc2217 release archive by loading
its packaged plugin library through `pl-cli --plugin` (never from the build tree).

Checks:
  1. Safely unpacks the .zip or .tar.gz archive into a clean temporary directory.
  2. Verifies required files: LICENSE, CHANGELOG.md, siblings.lock,
     docs/extension-proof.md, and the platform plugin library.
  3. Runs `pl-cli --plugin <unpacked-lib> --json list` and asserts `rfc2217` appears.
  4. Runs `pl-cli --plugin <unpacked-lib> --json send sim-rfc2217:... @ID?`
     and asserts `PL-REF-LP1` in the reply.
  5. Starts an independent loopback TCP RFC 2217 responder, runs
     `pl-cli --plugin <unpacked-lib> --json send rfc2217:127.0.0.1:<port>@... @ID?`,
     asserts `PL-PKG-RFC2217-LIVE-OK` in the reply AND verifies the responder
     actually observed `@ID?` on the wire.
  6. Optionally (`--with-ser2net` on Linux), runs the same live check through
     upstream `ser2net` + `socat` PTY and asserts `PL-PKG-SER2NET-OK`.

`pl-cli` is either a built executable (`--pl-cli`) or the one inside a published
SDK archive (`--sdk-archive`), whose digest must match the release's
SHA256SUMS.txt (`--sdk-sums`).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import select
import shutil
import socket
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import zipfile
from pathlib import Path

IAC = 0xFF
DONT = 0xFE
DO = 0xFD
WONT = 0xFC
WILL = 0xFB
SB = 0xFA
SE = 0xF0
OPT_BINARY = 0x00
OPT_SGA = 0x03
OPT_COM_PORT = 0x2C

PLUGIN_REL_MAP = {
    "windows-x64": "bin/pl_provider_rfc2217.dll",
    "linux-x64": "lib/pl_provider_rfc2217.so",
    "macos-arm64": "lib/pl_provider_rfc2217.dylib",
}

REQUIRED_DOCS = (
    "LICENSE",
    "CHANGELOG.md",
    "siblings.lock",
    "docs/extension-proof.md",
)


def _safe_extract(archive_path: Path, dest: Path) -> None:
    dest_resolved = dest.resolve()
    name = archive_path.name.lower()
    if name.endswith(".zip"):
        with zipfile.ZipFile(archive_path, "r") as zf:
            for info in zf.infolist():
                norm = info.filename.replace("\\", "/")
                if norm.startswith("/") or ".." in Path(norm).parts:
                    raise ValueError(f"Unsafe zip member path: {info.filename!r}")
                target = (dest_resolved / norm).resolve()
                if dest_resolved not in target.parents and target != dest_resolved:
                    raise ValueError(f"Zip member escapes extraction dir: {info.filename!r}")
            zf.extractall(dest_resolved)
    elif name.endswith(".tar.gz") or name.endswith(".tgz"):
        with tarfile.open(archive_path, "r:gz") as tf:
            for member in tf.getmembers():
                norm = member.name.replace("\\", "/")
                if norm.startswith("/") or ".." in Path(norm).parts:
                    raise ValueError(f"Unsafe tar member path: {member.name!r}")
                target = (dest_resolved / norm).resolve()
                if dest_resolved not in target.parents and target != dest_resolved:
                    raise ValueError(f"Tar member escapes extraction dir: {member.name!r}")
            tf.extractall(dest_resolved)
    else:
        raise ValueError(f"Unsupported archive format: {archive_path}")


def _unpack_sdk_cli(sdk_archive: Path, sums_path: Path, dest: Path) -> str:
    digest = hashlib.sha256(sdk_archive.read_bytes()).hexdigest()
    listed = {
        name.lstrip("*"): sha.lower()
        for sha, name in (line.split(maxsplit=1) for line in sums_path.read_text(encoding="utf-8").splitlines() if line.strip())
    }
    if listed.get(sdk_archive.name) != digest:
        raise AssertionError(
            f"{sdk_archive.name}: SHA-256 {digest} != {listed.get(sdk_archive.name)} in {sums_path.name}"
        )
    _safe_extract(sdk_archive, dest)
    for rel in ("bin/pl-cli.exe", "bin/pl-cli"):
        if (dest / rel).is_file():
            print(f"PUBLISHED_SDK_ARCHIVE_OK archive={sdk_archive.name} sha256={digest}")
            return str(dest / rel)
    raise AssertionError(f"No bin/pl-cli in {sdk_archive.name}")


class _Rfc2217LoopbackServer:
    def __init__(self, reply_text: str) -> None:
        self.reply_text = reply_text
        self.observed: list[str] = []
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.bind(("127.0.0.1", 0))
        self._sock.listen(4)
        self._sock.settimeout(0.2)
        self.port = int(self._sock.getsockname()[1])
        self._thread = threading.Thread(target=self._serve, daemon=True)

    def start(self) -> None:
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        try:
            self._sock.close()
        except OSError:
            pass
        self._thread.join(timeout=3.0)

    def snapshot_observed(self) -> list[str]:
        with self._lock:
            return list(self.observed)

    def _handle_client(self, conn: socket.socket) -> None:
        conn.settimeout(0.2)
        # Advertise COM-PORT-OPTION, BINARY, and SGA
        try:
            conn.sendall(bytes([
                IAC, WILL, OPT_COM_PORT,
                IAC, DO, OPT_COM_PORT,
                IAC, WILL, OPT_BINARY,
                IAC, WILL, OPT_SGA,
            ]))
        except OSError:
            return

        state = "DATA"
        iac_cmd = 0
        sub_buf = bytearray()
        line_buf = bytearray()
        while not self._stop.is_set():
            try:
                chunk = conn.recv(4096)
            except socket.timeout:
                continue
            except OSError:
                break
            if not chunk:
                break
            replies = bytearray()
            for b in chunk:
                if state == "DATA":
                    if b == IAC:
                        state = "IAC"
                    else:
                        line_buf.append(b)
                        if b == 0x0A:
                            line = bytes(line_buf).rstrip(b"\r\n").decode("utf-8", errors="replace")
                            line_buf.clear()
                            with self._lock:
                                self.observed.append(line)
                            replies.extend((self.reply_text + "\r\n").encode("utf-8"))
                elif state == "IAC":
                    if b == IAC:
                        line_buf.append(IAC)
                        state = "DATA"
                    elif b in (DO, DONT, WILL, WONT):
                        iac_cmd = b
                        state = "OPT"
                    elif b == SB:
                        sub_buf.clear()
                        state = "SB"
                    else:
                        state = "DATA"
                elif state == "OPT":
                    if iac_cmd == DO:
                        if b in (OPT_COM_PORT, OPT_BINARY, OPT_SGA):
                            replies.extend([IAC, WILL, b])
                        else:
                            replies.extend([IAC, WONT, b])
                    elif iac_cmd == WILL:
                        if b in (OPT_COM_PORT, OPT_BINARY, OPT_SGA):
                            replies.extend([IAC, DO, b])
                        else:
                            replies.extend([IAC, DONT, b])
                    state = "DATA"
                elif state == "SB":
                    if b == IAC:
                        state = "SB_IAC"
                    else:
                        sub_buf.append(b)
                elif state == "SB_IAC":
                    if b == IAC:
                        sub_buf.append(IAC)
                        state = "SB"
                    elif b == SE:
                        if len(sub_buf) >= 2 and sub_buf[0] == OPT_COM_PORT:
                            cmd = sub_buf[1]
                            payload = bytes(sub_buf[2:])
                            if 1 <= cmd <= 12:
                                replies.extend([IAC, SB, OPT_COM_PORT, cmd + 100])
                                for pb in payload:
                                    replies.append(pb)
                                    if pb == IAC:
                                        replies.append(IAC)
                                replies.extend([IAC, SE])
                        sub_buf.clear()
                        state = "DATA"
                    else:
                        state = "SB"
            if replies:
                try:
                    conn.sendall(replies)
                except OSError:
                    break

    def _serve(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self._sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            try:
                self._handle_client(conn)
            finally:
                try:
                    conn.close()
                except OSError:
                    pass


def _run_cli(pl_cli: str, plugin_path: Path, args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [pl_cli, "--plugin", str(plugin_path), "--json"] + args,
        text=True,
        capture_output=True,
        timeout=20,
    )


def _find_free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


def _wait_for_path(path: str, timeout_s: float = 5.0) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        if os.path.exists(path):
            return True
        time.sleep(0.05)
    return False


def _wait_for_tcp(host: str, port: int, timeout_s: float = 5.0) -> bool:
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        try:
            with socket.create_connection((host, port), timeout=0.2):
                return True
        except OSError:
            time.sleep(0.05)
    return False


def _check_ser2net(pl_cli: str, plugin_path: Path) -> None:
    for tool in ("ser2net", "socat"):
        if shutil.which(tool) is None:
            raise RuntimeError(f"Required tool missing for --with-ser2net: {tool}")
    port = _find_free_port()
    observed: list[str] = []
    obs_lock = threading.Lock()
    stop_ev = threading.Event()
    with tempfile.TemporaryDirectory(prefix="pl_pkg_ser2net_") as td:
        pty_srv = os.path.join(td, "pty_srv")
        pty_dev = os.path.join(td, "pty_dev")
        cfg_path = os.path.join(td, "ser2net.yaml")
        socat_proc = subprocess.Popen(
            ["socat", f"pty,raw,echo=0,link={pty_srv}", f"pty,raw,echo=0,link={pty_dev}"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        )
        ser2net_proc = None
        fd = -1
        thr = None
        try:
            if not (_wait_for_path(pty_srv) and _wait_for_path(pty_dev)):
                raise RuntimeError("socat PTY links did not appear")
            fd = os.open(pty_dev, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)

            def serve_pty() -> None:
                buf = bytearray()
                while not stop_ev.is_set():
                    r, _, _ = select.select([fd], [], [], 0.05)
                    if not r:
                        continue
                    try:
                        chunk = os.read(fd, 1024)
                    except (BlockingIOError, OSError):
                        continue
                    if not chunk:
                        time.sleep(0.01)
                        continue
                    buf.extend(chunk)
                    while b"\n" in buf:
                        idx = buf.index(b"\n")
                        line = bytes(buf[:idx]).rstrip(b"\r").decode("utf-8", errors="replace")
                        del buf[: idx + 1]
                        with obs_lock:
                            observed.append(line)
                        os.write(fd, b"PL-PKG-SER2NET-OK\r\n")

            thr = threading.Thread(target=serve_pty, daemon=True)
            thr.start()
            yaml_cfg = (
                "connection: &pl_pkg_rfc2217\n"
                f"  accepter: telnet(rfc2217),tcp,127.0.0.1,{port}\n"
                f"  connector: serialdev,{pty_srv},115200n81,local\n"
                "  enable: on\n"
                "  options:\n"
                "    kickolduser: true\n"
            )
            Path(cfg_path).write_text(yaml_cfg, encoding="utf-8", newline="\n")
            ser2net_proc = subprocess.Popen(
                ["ser2net", "-n", "-c", cfg_path],
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
            )
            if not _wait_for_tcp("127.0.0.1", port, timeout_s=5.0):
                raise RuntimeError(f"ser2net did not listen on 127.0.0.1:{port}")
            time.sleep(0.15)
            r = _run_cli(pl_cli, plugin_path, ["send", f"rfc2217:127.0.0.1:{port}@115200,8N1,none", "@ID?"])
            if r.returncode != 0:
                raise AssertionError(f"ser2net live send failed rc={r.returncode}: {r.stdout} {r.stderr}")
            data = json.loads(r.stdout)
            if not data.get("ok") or "PL-PKG-SER2NET-OK" not in json.dumps(data):
                raise AssertionError(f"Unexpected ser2net reply JSON: {data}")
            with obs_lock:
                if "@ID?" not in observed:
                    raise AssertionError(f"ser2net PTY responder did not observe @ID?: {observed}")
        finally:
            stop_ev.set()
            if thr is not None:
                thr.join(timeout=2.0)
            if fd >= 0:
                os.close(fd)
            for p in (ser2net_proc, socat_proc):
                if p is not None and p.poll() is None:
                    p.terminate()
                    try:
                        p.wait(timeout=3.0)
                    except subprocess.TimeoutExpired:
                        p.kill()


def verify_archive(archive_path: Path, platform: str, pl_cli: str, with_ser2net: bool = False) -> None:
    if platform not in PLUGIN_REL_MAP:
        raise ValueError(f"Unsupported platform: {platform}")
    if not archive_path.is_file():
        raise FileNotFoundError(f"Archive not found: {archive_path}")
    plugin_rel = PLUGIN_REL_MAP[platform]

    with tempfile.TemporaryDirectory(prefix=f"pl_pkg_plugin_{platform}_") as td:
        extract_dir = Path(td)
        _safe_extract(archive_path, extract_dir)

        for req in REQUIRED_DOCS:
            p = extract_dir / req
            if not p.is_file() or p.stat().st_size == 0:
                raise AssertionError(f"Missing or empty required file in archive: {req}")

        plugin_path = extract_dir / plugin_rel
        if not plugin_path.is_file() or plugin_path.stat().st_size == 0:
            raise AssertionError(f"Missing or empty packaged plugin library: {plugin_rel}")

        # 1. list must load plugin and report rfc2217
        r_list = _run_cli(pl_cli, plugin_path, ["list"])
        if r_list.returncode != 0:
            raise AssertionError(f"pl-cli --plugin list failed rc={r_list.returncode}: {r_list.stdout} {r_list.stderr}")
        j_list = json.loads(r_list.stdout)
        if not j_list.get("ok") or "rfc2217" not in json.dumps(j_list).lower():
            raise AssertionError(f"pl-cli --plugin list did not report rfc2217: {j_list}")

        # 2. sim-rfc2217 send @ID?
        r_sim = _run_cli(pl_cli, plugin_path, ["send", "sim-rfc2217:192.0.2.10:2217@115200,8N1,none", "@ID?"])
        if r_sim.returncode != 0:
            raise AssertionError(f"pl-cli --plugin sim-rfc2217 send failed rc={r_sim.returncode}: {r_sim.stdout} {r_sim.stderr}")
        j_sim = json.loads(r_sim.stdout)
        if not j_sim.get("ok") or "PL-REF-LP1" not in json.dumps(j_sim):
            raise AssertionError(f"Unexpected sim-rfc2217 reply JSON: {j_sim}")

        # 3. Live loopback RFC 2217 TCP responder check
        srv = _Rfc2217LoopbackServer("PL-PKG-RFC2217-LIVE-OK")
        srv.start()
        try:
            r_live = _run_cli(pl_cli, plugin_path, ["send", f"rfc2217:127.0.0.1:{srv.port}@115200,8N1,none", "@ID?"])
            if r_live.returncode != 0:
                raise AssertionError(f"pl-cli --plugin live rfc2217 send failed rc={r_live.returncode}: {r_live.stdout} {r_live.stderr}")
            j_live = json.loads(r_live.stdout)
            if not j_live.get("ok") or "PL-PKG-RFC2217-LIVE-OK" not in json.dumps(j_live):
                raise AssertionError(f"Unexpected live rfc2217 reply JSON: {j_live}")
            obs = srv.snapshot_observed()
            if "@ID?" not in obs:
                raise AssertionError(f"Loopback RFC 2217 responder did not observe @ID?: {obs}")
        finally:
            srv.stop()

        # 4. Optional ser2net PTY live interop check (Linux)
        if with_ser2net:
            _check_ser2net(pl_cli, plugin_path)

    ser2net_flag = "true" if with_ser2net else "skipped"
    print(
        f"PACKAGED_PLUGIN_VERIFY_OK platform={platform} plugin={plugin_rel} "
        f"list_ok=true sim_send_ok=true live_tcp_ok=true ser2net_ok={ser2net_flag}"
    )


def _write_synthetic_archive(stage: Path, out_path: Path, platform: str) -> None:
    if platform == "windows-x64":
        with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            for item in stage.rglob("*"):
                if item.is_file():
                    zf.write(item, item.relative_to(stage).as_posix())
    else:
        with tarfile.open(out_path, "w:gz") as tf:
            for item in stage.rglob("*"):
                if item.is_file():
                    tf.add(item, arcname=item.relative_to(stage).as_posix())


def run_self_test(platform: str, built_plugin: Path, pl_cli: str) -> None:
    if platform not in PLUGIN_REL_MAP:
        raise ValueError(f"Unsupported platform: {platform}")
    if not built_plugin.is_file():
        raise FileNotFoundError(f"Built plugin library not found: {built_plugin}")
    plugin_rel = PLUGIN_REL_MAP[platform]
    ext = ".zip" if platform == "windows-x64" else ".tar.gz"

    with tempfile.TemporaryDirectory(prefix="pl_pkg_plugin_selftest_") as td:
        root = Path(td)

        def make_stage(name: str, mode: str) -> Path:
            st = root / name
            for rel in REQUIRED_DOCS:
                fp = st / rel
                fp.parent.mkdir(parents=True, exist_ok=True)
                fp.write_text(f"fixture {rel}\n", encoding="utf-8", newline="\n")
            if mode == "clean":
                dest = st / plugin_rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(built_plugin, dest)
            elif mode == "corrupt":
                dest = st / plugin_rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(b"CORRUPT_NOT_A_PLUGIN")
            arch = root / f"{name}{ext}"
            _write_synthetic_archive(st, arch, platform)
            return arch

        clean_arch = make_stage("clean", "clean")
        verify_archive(clean_arch, platform, pl_cli, with_ser2net=False)

        missing_arch = make_stage("missing", "missing")
        try:
            verify_archive(missing_arch, platform, pl_cli, with_ser2net=False)
        except Exception:
            pass
        else:
            raise AssertionError("Expected missing-plugin archive to fail verification")

        corrupt_arch = make_stage("corrupt", "corrupt")
        try:
            verify_archive(corrupt_arch, platform, pl_cli, with_ser2net=False)
        except Exception:
            pass
        else:
            raise AssertionError("Expected corrupt-plugin archive to fail verification")

        def make_sdk(name: str, cli_dir: str) -> Path:
            st = root / name
            (st / cli_dir).mkdir(parents=True)
            shutil.copy2(pl_cli, st / cli_dir / Path(pl_cli).name)
            arch = root / f"{name}{ext}"
            _write_synthetic_archive(st, arch, platform)
            return arch

        def sdk_verdict(name: str, arch: Path, listed_sha: str) -> str:
            sums = root / f"{name}.sums"
            sums.write_text(f"{listed_sha}  {arch.name}\n", encoding="utf-8", newline="\n")
            try:
                cli = _unpack_sdk_cli(arch, sums, root / f"{name}_unpacked")
            except AssertionError as e:
                return str(e)
            verify_archive(clean_arch, platform, cli, with_ser2net=False)
            return "pass"

        sdk = make_sdk("sdk", "bin")
        no_cli = make_sdk("sdk_no_cli", "tools")
        sdk_sha = hashlib.sha256(sdk.read_bytes()).hexdigest()
        no_cli_sha = hashlib.sha256(no_cli.read_bytes()).hexdigest()
        verdict = sdk_verdict("sdk_good", sdk, sdk_sha)
        if verdict != "pass":
            raise AssertionError(f"Expected the SDK archive to be accepted: {verdict}")
        verdict = sdk_verdict("sdk_bad_sum", sdk, "0" * 64)
        if "SHA-256" not in verdict:
            raise AssertionError(f"Expected a wrong SDK digest to be refused: {verdict}")
        verdict = sdk_verdict("sdk_no_cli", no_cli, no_cli_sha)
        if "No bin/pl-cli" not in verdict:
            raise AssertionError(f"Expected an SDK archive without pl-cli to be refused: {verdict}")

    print(
        f"PACKAGED_PLUGIN_SELF_TEST_OK platform={platform} "
        "clean=pass missing_plugin=fail corrupt_plugin=fail "
        "sdk_archive=pass sdk_wrong_digest=fail sdk_without_cli=fail"
    )


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--archive", help="Path to .zip or .tar.gz release archive")
    ap.add_argument("--platform", required=True, choices=sorted(PLUGIN_REL_MAP.keys()))
    cli = ap.add_mutually_exclusive_group(required=True)
    cli.add_argument("--pl-cli", help="Path to pl-cli executable")
    cli.add_argument("--sdk-archive", help="Path to a published SDK archive whose bin/pl-cli is used")
    ap.add_argument("--sdk-sums", help="Path to the SDK release's SHA256SUMS.txt (required for --sdk-archive)")
    ap.add_argument("--with-ser2net", action="store_true", help="Also verify via ser2net + socat PTY (Linux)")
    ap.add_argument("--self-test", action="store_true", help="Run clean/missing/corrupt archive self-test")
    ap.add_argument("--plugin", help="Path to built plugin library (required for --self-test)")
    args = ap.parse_args()

    if args.sdk_archive and not args.sdk_sums:
        ap.error("--sdk-archive requires --sdk-sums")
    if args.self_test:
        if not args.plugin or not args.pl_cli:
            ap.error("--self-test requires --plugin and --pl-cli")
        run_self_test(args.platform, Path(args.plugin), args.pl_cli)
    else:
        if not args.archive:
            ap.error("--archive is required unless --self-test is set")
        with tempfile.TemporaryDirectory(prefix="pl_pkg_sdk_") as td:
            pl_cli = args.pl_cli or _unpack_sdk_cli(Path(args.sdk_archive), Path(args.sdk_sums), Path(td))
            verify_archive(Path(args.archive), args.platform, pl_cli, with_ser2net=args.with_ser2net)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
