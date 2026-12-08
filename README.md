# PeripheralLink-Provider-Rfc2217 (`v0.1.0`)

> **Status:** Pre-1.0 preview (`v0.1.0`). **License:** [MIT License](LICENSE) (`SPDX: MIT`, Copyright (c) 2026 Michael Duncan).

Out-of-tree **RFC 2217 (Telnet Com Port Control Option, Option `0x2C`)** remote serial transport provider plugin for [`PeripheralLink`](https://github.com/mkduncan/PeripheralLink).

## What Problem This Solves

Demonstrates PeripheralLink's **Zero Core Privilege** extension architecture: a standalone shared library (`pl_provider_rfc2217.dll` / `libpl_provider_rfc2217.so`) built completely out of tree against **only** the public C ABI header `pl/extension_abi.h` (exporting strictly `pl_provider_v1_init`), dynamically loadable into `pl-cli`, `pl-studio`, and Java 8+ JNI with **zero core SDK edits**.

## Implemented Scope, Platforms & Achieved Fidelity

| Field | Value |
|---|---|
| `provider_id` | `io.github.mkduncan.peripherallink.ext.rfc2217` |
| `transport_kind` | `rfc2217` |
| `uri_schemes` | `rfc2217`, `sim-rfc2217` |
| `capabilities` | `device`, `stream` |
| Entry Symbol | `pl_provider_v1_init` (Extension ABI v1) |
| Platforms Tested | Windows `x64` (MSVC `19.51`, Clang `23` ASan+UBSan, OpenJDK `21` JNI), Linux `x86_64` (GCC `15.2` `.so`) — see [`docs/VERIFICATION.md`](docs/VERIFICATION.md) (32-bit `x86`, `macOS`, `ARM64`, and GitHub Actions CI workflows have not been run) |
| Achieved Fidelity | **`V1`** (in-process simulated RFC 2217 endpoint) and **`V2`** (real OS loopback TCP against the provider's own local test server) |

> **Honest Interoperability & Limitations Notice:**
> - **Self-tested interoperability only:** All live TCP tests run against this repository's own loopback test server. Interoperability against independent third-party RFC 2217 servers (such as `ser2net` or physical network serial servers, `V3`/`V5`) has **not** yet been tested and is not claimed.
> - **Known protocol/runtime caveats:** POSIX `SIGPIPE` protection, Telnet/RFC 2217 negotiation conformance, server flow-control commands 108/109, and C ABI exception firewalls are implemented and recorded in [`docs/VERIFICATION.md`](docs/VERIFICATION.md). Bounded name resolution, full-duplex concurrency, third-party server interop, and a wire-parser fuzz target remain open; see [`docs/extension-proof.md`](docs/extension-proof.md) and [`docs/VERIFICATION.md`](docs/VERIFICATION.md).

## URI Grammar

```text
rfc2217:<host>[:<port>][@<baud>[,<framing>[,<flow>]]]
rfc2217://[<ipv6>]:<port>[@<baud>[,<framing>[,<flow>]]]
sim-rfc2217:<host>[:<port>][@<baud>[,<framing>[,<flow>]]]
```

- `port` defaults to `2217` (`1..65535`).
- `baud` defaults to `115200` (`50..12000000`).
- `framing` defaults to `8N1` (`[5-8][NEOMS][1|2|1.5]`).
- `flow` defaults to `none` (`none`, `rtscts`, `dtrdsr`, `xonxoff`).

## RFC 2217 Wire Coverage

- Telnet option negotiation (`IAC WILL/WONT/DO/DONT`) for `BINARY` (`0x00`), `SGA` (`0x03`), and `COM-PORT-OPTION` (`0x2C`).
- RFC 2217 subnegotiations (`IAC SB 0x2C <cmd> <val> IAC SE`): `SIGNATURE`, `SET-BAUDRATE`, `SET-DATASIZE`, `SET-PARITY`, `SET-STOPSIZE`, `SET-CONTROL`, `NOTIFY-LINESTATE`/`SET-LINESTATE-MASK`, `NOTIFY-MODEMSTATE`/`SET-MODEMSTATE-MASK`, `PURGE-DATA`, plus `IAC` (`0xFF` -> `0xFF 0xFF`) escaping/unescaping for 8-bit binary transparency when Telnet `BINARY` is negotiated.

## Build, Hardware-Free Demo & Local Verification

```powershell
cmake -S . -B build/msvc-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/msvc-x64 -j 4
ctest --test-dir build/msvc-x64 --output-on-failure

# Hardware-free dynamic plugin demo with pl-cli (zero core SDK rebuild)
..\PeripheralLink\build\msvc-x64\pl-cli.exe --plugin build\msvc-x64\pl_provider_rfc2217.dll --json list
..\PeripheralLink\build\msvc-x64\pl-cli.exe --plugin build\msvc-x64\pl_provider_rfc2217.dll --json send "sim-rfc2217:192.0.2.10:2217@115200,8N1,none" "@ID?"
```

- Out-of-tree extension proof record: [`docs/extension-proof.md`](docs/extension-proof.md)
- Recorded local test runs: [`docs/VERIFICATION.md`](docs/VERIFICATION.md)

## Authorship Disclosure

Designed and maintained by Michael Duncan (`mkduncan`) with AI engineering assistance for C++ implementation, wire test fixtures, and documentation. All verification claims are backed strictly by reproducible local runs recorded in [`docs/VERIFICATION.md`](docs/VERIFICATION.md).
