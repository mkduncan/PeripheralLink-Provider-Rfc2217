# Out-of-Tree Provider Extension Proof (`PeripheralLink-Provider-Rfc2217`)

**Provider:** `PeripheralLink-Provider-Rfc2217` (`io.github.mkduncan.peripherallink.ext.rfc2217`, v0.1.1)  
**License:** MIT License (`LICENSE`, Copyright (c) 2026 Michael Duncan)  
**Transport Kind:** `rfc2217` (RFC 2217 Telnet Com Port Control Option `0x2C`)  
**URI Schemes:** `rfc2217`, `sim-rfc2217`  
**Declared Capabilities:** `device`, `stream`  
**Core SDK Edits Required:** **Zero (`0` files modified in `PeripheralLink`, `PeripheralLink-Contract`, or `PeripheralLink-Virtualization`)**

---

## 1. Zero-Core-Privilege Architecture Proof

This provider builds completely out of tree in its own independent CMake project (`PeripheralLink-Provider-Rfc2217`):

- **Public Header Surface Consumed:** Strictly `#include "pl/extension_abi.h"` ONLY (1 public header; zero private SDK headers, zero link dependency on `peripherallink` or `peripherallink_contract`).
- **Exported C Symbol Surface:** Exactly 1 exported C entry point: `pl_provider_v1_init`.
- **Runtime Dependencies:** OS sockets (`WS2_32.dll` on Windows; POSIX sockets on Linux) and standard C/C++ runtimes only — zero third-party libraries and zero SDK library linkage.
- **Automatic Host Integration:** Dynamically loading `pl_provider_rfc2217.dll` / `libpl_provider_rfc2217.so` via `ProviderRegistry::load_plugin(...)` registers the provider, exposes its Draft 2020-12 configuration schema in `pl-cli list`, surfaces its simulated endpoint in `pl-cli discover`, routes `sim-rfc2217:` / `rfc2217:` URIs in `pl-cli send`, and runs through the SDK's Provider Conformance Kit without recompiling or modifying `PeripheralLink`.

---

## 2. Source Inventory (Repository Tree)

| File | Role |
|---|---|
| `CMakeLists.txt` | Independent CMake build (C11/C++23, `SHARED` plugin + standalone test target + optional Clang libFuzzer target + `PL_LEGACY_TARGET` profiles: `OFF`, `win7`, `winvista`, `winxp`, `linux-legacy`, `macos-legacy` applying `-mmacosx-version-min=11.0` verified via `otool -l` in CI) |
| `src/rfc2217_provider.cpp` | RFC 2217 wire engine, bounded JSON config parser/schema, URI parser, Winsock2 `select()` / POSIX `poll()` TCP transport, in-process V1 RFC 2217 + PLDL simulated server, Extension ABI v1 vtables |
| `tests/test_rfc2217_provider.cpp` | Standalone dynamic-load ABI, wire framing, binary transparency, cancellation, and real loopback TCP test suite |
| `README.md` | Provider overview, URI grammar, implemented vs. known limitations, build and test instructions |
| `LICENSE` | MIT License (Copyright (c) 2026 Michael Duncan) |
| `docs/VERIFICATION.md` | Recorded local verification runs on clean committed trees |

---

## 3. Public Extension ABI Surface Used (`pl/extension_abi.h` v1)

| ABI Component | Usage in `pl_provider_rfc2217` |
|---|---|
| `PL_EXTENSION_ABI_VERSION` (`1`) | Checked against `host_api->abi_version` (rejects mismatches with `PL_ERR_VERSION_MISMATCH`) and populated in `PlProviderDescriptorV1::abi_version` |
| `PL_PLUGIN_ENTRY_SYMBOL` (`pl_provider_v1_init`) | Single exported C symbol (`__declspec(dllexport)` on Windows, `visibility("default")` on Unix) |
| `PlHostApiV1` | Uses `emit_diagnostic` (init, open, shutdown) and `validate_json_schema` (Draft 2020-12 schema delegation) |
| `PlProviderDescriptorV1` | Populates `struct_size`, `abi_version`, `provider_id`, `transport_kind`, `display_name`, `version`, `uri_schemes`, `capabilities`, `config_schema_json`, `supported_fidelity_mask`, `provider_ctx`, `parse_uri`, `validate_config`, `create_instance`, `destroy_instance`, `discover`, `shutdown` |
| `PlDeviceVTableV1` | Implements `open`, `close` (idempotent), `reset` (RFC 2217 BREAK pulse + `PURGE-DATA`), `get_info_json`, `get_state` |
| `PlStreamVTableV1` | Implements `write` (`IAC` `0xFF` doubling with exact application byte count), `read` (cooperative `PlCancelCheckFn` + Telnet/RFC 2217 unescaping), `drain`, `flush` (`PURGE-DATA`), `available` |

---

## 4. Verification Scope & Interoperability Honesty

- All CI and local test runs, exact commit SHAs, toolchains, pass/fail counts, and fidelity levels are recorded in [`docs/VERIFICATION.md`](VERIFICATION.md).
- **Interoperability scope:** In addition to in-process simulation (`V1`) and loopback test-server verification (`V2`), Linux CI verifies third-party RFC 2217 interoperability against upstream **`ser2net 4.6.0`** backed by a real Linux kernel PTY (`V3`, `tests/test_ser2net_interop.py`, covering `COM-PORT-OPTION` negotiation, ASCII PLDL round-trips, and literal `0xFF` Telnet `IAC` binary transparency). Physical hardware serial servers (`V5`) remain untested.

---

## 5. API Ergonomics Observations

- **Core SDK Changes Needed:** Zero (`0`).
- **Observations:**
  1. Because out-of-tree plugins do not link `PeripheralLink`'s internal C++ JSON parser, the plugin includes a small bounded JSON object parser for reading configuration values while delegating Draft 2020-12 schema validation to `PlHostApiV1::validate_json_schema`.
  2. The `inout_len` two-call buffer-sizing convention (`*inout_len = s.size()` on `PL_OK` with NUL terminator written, `*inout_len = s.size() + 1` on `PL_ERR_BUFFER_TOO_SMALL`) is consistent across `parse_uri`, `get_info_json`, and `discover`.
  3. Cooperative cancellation via `PlCancelCheckFn` integrates cleanly into both non-blocking Winsock `select()` / POSIX `poll()` socket loops and the in-process simulated read path.
