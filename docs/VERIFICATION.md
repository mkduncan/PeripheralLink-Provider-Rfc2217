# Verification Ledger — `PeripheralLink-Provider-Rfc2217` (`v0.1.0`)

Every build and test run cited for `PeripheralLink-Provider-Rfc2217` is recorded below from clean, committed trees. Local runs replace cloud CI workflows.

**Host Machine:** Windows 10 Pro x64 (`Intel Core i5-1135G7`, 4C/8T) + WSL2 Ubuntu 26.04 LTS (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`).

---

## 1. Recorded Clean-Tree Verification Runs (`2026-12-07`)

| Run | Tree State | Command | Toolchain & Version | Machine / Env | Date | Duration | Counts (Pass / Fail / Skip) | Fidelity Established | Log Path (local, gitignored) |
|---|---|---|---|---|---|---|---|---|---|
| **MSVC x64 Release Build + Standalone CTest** | Clean committed tree (`prepare-publication` pre-rebuild) | `cmake -S . -B build/msvc-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/msvc-x64 -j 4 && ctest --test-dir build/msvc-x64 --output-on-failure -j 2` | MSVC `19.51.36263` x64 (`/W4 /permissive- /utf-8`), CMake `4.4.4`, Ninja `1.13.2` | Windows 10 Pro x64 (`i5-1135G7`) | 2026-12-07 | CTest `1.56 s` | **1 / 0 / 0** (`rfc2217_out_of_tree_provider_tests`) | **V1** (in-process sim) + **V2** (self-tested Winsock2 loopback TCP) | `../PeripheralLink/build/verify-msvc-x64.log` |
| **Out-of-Tree Dynamic Load (`pl-cli` & Java 8+ JNI)** | Same clean tree | `pl-cli.exe --plugin build/msvc-x64/pl_provider_rfc2217.dll --json send "sim-rfc2217:192.0.2.10:2217@115200,8N1,none" "@ID?"` and `PeripheralLinkJavaTest` with `pl_provider_rfc2217.dll` | MSVC `19.51.36263` x64 + OpenJDK `21.0.13.1` x64 | Windows 10 Pro x64 (`i5-1135G7`) | 2026-12-07 | < 2 s | **PASS** (zero core SDK edits) | **V1** (dynamic ABI v1 integration) | `../PeripheralLink/build/verify-tools-x64.log` |
| **Linux GCC 15.2 `.so` Build + `dlopen` Conformance (`14/14`)** | Same clean tree | `sh ../PeripheralLink/scripts/verify_linux_full.sh` (`g++ -std=c++23 -O2 -fPIC -shared` -> `test_tier2_extensions` + `pl-cli --plugin libpl_provider_rfc2217.so`) | GCC `15.2.0` (`Ubuntu 15.2.0-16ubuntu1`) | WSL2 Ubuntu 26.04 (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`) | 2026-12-07 | Included in Linux batch | **PASS** (`14/14` SDK Provider Conformance Kit checks + `pl-cli` send) | **V1** (Linux `.so` ABI v1 integration) | `../PeripheralLink/build/verify-wsl-linux.log` |
| **Hygiene & Process-Language Scan** | Same clean tree | `python ../PeripheralLink/scripts/hygiene_scan.py --no-history --check-process-language --denylist <external-denylist> --allowed-vid 1209 .` | Python 3 | Windows 10 Pro x64 | 2026-12-07 | < 1 s | **PASS (0 findings)** | **Publication hygiene** | Console verified |

---

## 2. Blocked & Unverified Runs (Explicit)

| Target / Run | Status | Reason Blocked / Open |
|---|---|---|
| **Third-Party RFC 2217 Server Interoperability (`ser2net` / external terminal server, `V3`/`V5`)** | **Blocked / Unverified** | All live TCP tests run against this repository's own local loopback test server; no independent RFC 2217 server or physical serial server has been tested yet. |
| **macOS `.dylib` Build & Test** | **Blocked** | No macOS host available. |
| **RFC 2217 Wire Parser Fuzz Target** | **Open / Not Implemented** | No libFuzzer target currently exists for `WireParser::feed`. |
