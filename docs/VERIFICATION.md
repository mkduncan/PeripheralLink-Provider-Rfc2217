# Verification Ledger — `PeripheralLink-Provider-Rfc2217` (`v0.1.0`)

Every build and test run cited for `PeripheralLink-Provider-Rfc2217` is recorded below from clean, committed trees. On `2026-12-08`, GitHub Actions was re-enabled on `mkduncan/PeripheralLink-Provider-Rfc2217` (`gh api repos/mkduncan/PeripheralLink-Provider-Rfc2217/actions/permissions` -> `"enabled": true`) on standard free GitHub-hosted runners only.

**Host Machine:** Windows 10 Pro x64 (`Intel Core i5-1135G7`, 4C/8T) + WSL2 Ubuntu 26.04 LTS (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`). All timings are host-specific and provisional.

---

## 1. Recorded GitHub Actions CI Runs (`2026-12-08`, Standard Free Hosted Runners)

| Run | Branch / Commit | Workflow / Jobs | Toolchain & Runners | Date | Counts (Pass / Fail / Skip) | Fidelity Established | CI Run URL |
|---|---|---|---|---|---|---|---|
| **Baseline CI (`ci.yml`)** | `ci/baseline` (`ee70b10`; code identical to published `main` `6bbd5be`, workflow-only trigger/timeout diff) | 4 jobs: Linux GCC `.so` (`25 s`), Windows x64 Modern (`44 s`), Windows x86 32-bit (`45 s`), Windows x64 Static `/MT` (`45 s`) | `ubuntu-24.04` (GCC `13.3.0`), `windows-latest` (MSVC `19.52.37029` x64 & x86) | 2026-12-08 | **4 / 0 / 0 jobs** (`rfc2217_out_of_tree_provider_tests` `1/1` on all 4 jobs) | **V1** (sim) + **V2** (self-tested loopback TCP on Windows x64/x86 & Linux x86_64) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48174952886 |
| **Legacy Target, Fuzz, macOS & `ser2net` V3 CI (`ci.yml`)** | `ci/baseline` (`4442c57`: wired `PL_LEGACY_TARGET` macros/subsystem `6.01`, added `fuzz_rfc2217_wire` differential parser fuzzer, `test_ser2net_interop.py`, and `macos-15` `.dylib`) | 6 jobs: Windows x64 Modern (`1/1`), Windows x86 Modern (`1/1`), Windows x64 Legacy Win7 Static `/MT` (`1/1` + `dumpbin /HEADERS` verified `6.01` subsystem on DLL & EXE), Linux GCC `.so` (`1/1` + `ser2net 4.6.0` V3 PTY interop `27/27`), Linux Clang ASan+UBSan (`1/1`) + `fuzz_rfc2217_wire` (`25,000` runs, 0 crashes), macOS 15 `.dylib` (`1/1`) | `windows-latest` (MSVC `19.52.37029` x64/x86), `ubuntu-24.04` (GCC `13.3`, Clang + libFuzzer, `ser2net 4.6.0`, `socat`), `macos-15` (AppleClang) | 2026-12-08 | **6 / 0 / 0 jobs** (CTest `1/1` on all 6 jobs; `ser2net 4.6.0` interop `27/27`; `fuzz_rfc2217_wire` `Done 25000 runs in 0 second(s)`) | **V1**, **V2**, and **V3** (third-party `ser2net 4.6.0` over Linux kernel PTY) + **ASan/UBSan + bounded libFuzzer** | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48177817142 |

---

## 2. Recorded Local Clean-Tree Verification Runs (`2026-12-07`, Commit `9a42d27`)

| Run | Commit | Command | Toolchain & Version | Machine / Env | Date | Duration | Counts (Pass / Fail / Skip) | Fidelity Established | Log Path (local, gitignored) |
|---|---|---|---|---|---|---|---|---|---|
| **MSVC x64 Release Build + Standalone CTest** | `9a42d27` | `cmake -S . -B build/msvc-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/msvc-x64 -j 4 && ctest --test-dir build/msvc-x64 --output-on-failure` | MSVC `19.51.36263` x64 (`/W4 /permissive- /utf-8`), CMake `4.4.4`, Ninja `1.13.2` | Windows 10 Pro x64 (`i5-1135G7`) | 2026-12-07 | CTest `3.38 s` | **1 / 0 / 0** (`rfc2217_out_of_tree_provider_tests`, 111 assertions) | **V1** (in-process sim) + **V2** (self-tested Winsock2 IPv4/IPv6 loopback TCP) | `build/msvc-x64/final_recheck.log` |
| **Clang 23 ASan + UBSan Build + Standalone CTest** | `9a42d27` | `cmake -S . -B build/clang-asan-ubsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" && cmake --build build/clang-asan-ubsan -j 4 && ctest --test-dir build/clang-asan-ubsan --output-on-failure` | Clang `23.1.6` x64 (ASan + UBSan; LSan unavailable on Windows Clang) | Windows 10 Pro x64 (`i5-1135G7`) | 2026-12-07 | CTest `3.87 s` | **1 / 0 / 0** (0 ASan/UBSan errors) | **V1 / V2** (sanitizer-instrumented out-of-tree plugin) | `build/clang-asan-ubsan/final_recheck.log` |
| **Out-of-Tree Dynamic Load (`pl-cli` & Java 8+ JNI)** | `9a42d27` (provider) + `PeripheralLink` SDK commit `c1a19d5` | `pl-cli.exe --plugin build/msvc-x64/pl_provider_rfc2217.dll --json send "sim-rfc2217:192.0.2.10:2217@115200,8N1,none" "@ID?"` and `PeripheralLinkJavaTest` with `pl_provider_rfc2217.dll` | MSVC `19.51.36263` x64 + OpenJDK `21.0.13.102` x64 (`--release 8` bytecode) | Windows 10 Pro x64 (`i5-1135G7`) | 2026-12-07 | 2.07 s (Java) | **PASS** (zero core SDK edits) | **V1** (dynamic ABI v1 integration) | `../PeripheralLink/build/msvc-x64/final_java_jni.log` |
| **Linux GCC 15.2 `.so` + Standalone POSIX SIGPIPE/RFC 2217 Suite + Conformance (`14/14`)** | `9a42d27` | `sh ../PeripheralLink/scripts/verify_linux_full.sh` (`libpl_provider_rfc2217.so`, `test_rfc2217_provider` with `SIGPIPE=SIG_DFL`, `test_tier2_extensions`, `pl-cli --plugin`) | GCC `15.2.0` (`Ubuntu 15.2.0-16ubuntu1`) | WSL2 Ubuntu 26.04 (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`) | 2026-12-07 | Included in Linux batch | **PASS** (`108/108` standalone assertions incl. POSIX `SIGPIPE=SIG_DFL` peer-reset safety + `14/14` SDK Conformance Kit + `pl-cli`) | **V1 / V2** (Linux `.so` ABI v1 + POSIX loopback TCP) | `../PeripheralLink/build/verify-wsl-linux-final.log` |
| **Full-History Hygiene & Process-Language Scan** | `4442c57` (pre-push) | `python ../PeripheralLink/scripts/hygiene_scan.py --check-process-language --denylist <external-denylist> --allowed-vid 1209 .` | Python 3 | Windows 10 Pro x64 | 2026-12-08 | < 1 s | **PASS (0 findings)** across tree, full git history, commit messages & identities | **Publication hygiene** | `HYGIENE SCAN PASSED across 1 repo(s) (0 findings)` |

---

## 3. Conformance Defect Reproduction & Revert Proofs (Scratch Worktrees)

| Commit | Change Verified | Guarding Test | Revert Failure Proof |
|---|---|---|---|
| `4f71c60` | POSIX `MSG_NOSIGNAL` / `SO_NOSIGPIPE` on socket send, C ABI exception firewall around all 17 C-interface entry points (16 `PL_RFC_ABI_TRY`/`PL_RFC_ABI_CATCH*` functions mapping `std::bad_alloc` -> `PL_ERR_RESOURCE_LIMIT` and `...` -> `PL_ERR_INTERNAL`, plus `rfc2217_get_state`'s explicit `try/catch` returning faulted state `3`), and checked `WSAStartup` failure | Tests `7e` (`peer_reset_during_write_safe_no_sigpipe` with `SIGPIPE=SIG_DFL` on Linux) and `7f` (throwing `validate_json_schema` callbacks) in `tests/test_rfc2217_provider.cpp` | Reverting `src/rfc2217_provider.cpp` terminated the test process with uncaught exception (`exit=8`, `0xc0000409`) |
| `67606c8` | Conformant RFC 854/855/2217 negotiation (no client `DO 44`; split local/remote flags; send `SB 44` only after server `DO 44`; `open()` probes up to 250 ms, failing `PL_ERR_PROTOCOL` on `DONT 44` and reporting `ConnectedUnverified` state `2` on silent peers), server `FLOWCONTROL-SUSPEND` (`108`) / `RESUME` (`109`) pacing, and empty server `SIGNATURE` (`100`) reply | Test `7g` in `tests/test_rfc2217_provider.cpp` | Reverting `src/rfc2217_provider.cpp` failed **9 assertions** (`99 passed, 9 failed`, `exit=8`) |

---

## 4. Blocked & Open Runs (Explicit)

| Target / Run | Status | Reason Blocked / Open |
|---|---|---|
| **Physical RFC 2217 Hardware Serial Server (`V5`)** | **Blocked** | Upstream software `ser2net 4.6.0` over Linux kernel PTY (`V3`) passed in CI (`48177817142`, `27/27`); physical hardware terminal/serial servers (`V5`) remain untested. |
| **Sustained Multi-Hour Parser Fuzzing Campaign (`fuzz_rfc2217_wire`)** | **Open (Smoke Verified)** | A bounded 25,000-run differential libFuzzer + ASan + UBSan smoke campaign passed in Linux CI (`48177817142`); multi-hour persistent corpus fuzzing remains open. |
| **Windows 7 Legacy Runtime Execution** | **Blocked** | PE subsystem `6.01` + `/MT` build verified in CI (`48177817142`), but no Windows 7 SP1 VM is provisioned for bare-OS runtime testing. |
