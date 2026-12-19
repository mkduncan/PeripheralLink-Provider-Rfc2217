# Verification Ledger — `PeripheralLink-Provider-Rfc2217` (`v0.2.0`)

Every build and test run cited for `PeripheralLink-Provider-Rfc2217` is recorded below from clean, committed trees using standard free GitHub-hosted runners and local host verification.

**Sibling Pin (`siblings.lock`):** Pins `mkduncan/PeripheralLink` at `v0.2.1` (`5957a4af50ac08099aff3228b06f38fd5e188621`; previously `v0.2.0` `4646cd14644f72f81b7f69868a7a7140b3d99b1f`, `v0.1.2` `b99aebe34f218b383e4aabeab73cbaffe0fcde60` and `v0.1.0` `55fc16856713c13b64bd31da43d8e7c88f7f9fee`) and `mkduncan/PeripheralLink-Contract` at `v0.1.1` (`8bb74238532795fb55e602a442074c77f0585664`) across all workflows (`ci.yml`, `fuzz.yml`, `release.yml`, printing and verifying `git rev-parse HEAD` before building). The plugin itself consumes only `include/pl/extension_abi.h`; CI also compiles the pinned SDK to verify `ProviderRegistry::load_plugin()`.

**Host Machine:** Windows 10 Pro x64 (`Intel Core i5-1135G7`, 4C/8T) + WSL2 Ubuntu 26.04 LTS (`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`). All timings are host-specific and provisional.

---

## 1. Recorded GitHub Actions CI, Fuzz & Release Runs

| Run | Branch / Tag / Commit | Workflow / Jobs | Toolchain & Runners | Date | Counts (Pass / Fail / Skip) | Fidelity Established | CI Run URL |
|---|---|---|---|---|---|---|---|
| **Baseline CI (`ci.yml`)** | `ci/baseline` (`ee70b10`; code identical to published `main` `6bbd5be`) | 4 jobs: Linux GCC `.so`, Windows x64 Modern, Windows x86 32-bit, Windows x64 Static `/MT` | `ubuntu-24.04` (GCC `13.3.0`), `windows-latest` (MSVC `19.52.37029` x64 & x86) | 2026-12-08 | **4 / 0 / 0 jobs** (`rfc2217_out_of_tree_provider_tests` `1/1` on all 4) | **V1** + **V2** loopback TCP | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48174952886 |
| **v0.1.0 Full Matrix (`ci.yml`)** | `main` (`v0.1.0`, `4a37a2a`) | 6 jobs: Win x64 Modern, Win x86 Modern, Win x64 Legacy PE `6.01` Static `/MT` (never run on Win7), Linux GCC `.so` + `ser2net 4.6.0` `27/27`, Linux Clang ASan+UBSan + `fuzz_rfc2217_wire` `25,000` runs, macOS 15 `.dylib` | `windows-latest`, `ubuntu-24.04`, `macos-15` | 2026-12-08 | **6 / 0 / 0 jobs** (CTest `1/1` on all 6; `ser2net 4.6.0` `27/27`; `fuzz_rfc2217_wire` `25,000` runs, 0 crashes) | **V1 / V2 / V3** (`ser2net 4.6.0` PTY) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48177817142 |
| **v0.1.1 Main CI (`ci.yml`)** | `main` (`d9c111d`) | 6 jobs: Win2025 x64/x86 Modern, Win2025 x64 Legacy PE `6.01` Static `/MT` (never run on Win7), Linux GCC `.so` + `ser2net` V3 interop, Linux Clang ASan + Fatal UBSan (`-fno-sanitize-recover=all`) + 60s `fuzz_rfc2217_wire`, macOS 15 arm64 `.dylib` | `windows-2025`, `ubuntu-24.04`, `macos-15` | 2026-12-10 | **6 / 0 / 0 jobs** (`1/1` CTest across all 6; `1,274,546` fuzz runs in `61 s`, 0 crashes/UBSan) | **V1 / V2 / V3** (`ser2net` PTY) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48480563635 |
| **v0.1.1 10m Scheduled Fuzz Workflow (`fuzz.yml`, manual dispatch)** | `main` (`d9c111d`, `workflow_dispatch`) | 1 job: Linux Clang ASan + Fatal UBSan 10-minute `fuzz_rfc2217_wire` campaign (`schedule` cron has not yet fired) | `ubuntu-24.04` (Clang 19) | 2026-12-10 | **1 / 0 / 0 jobs** (`6,198,297` runs in `601 s`, `0` crashes/ASan/UBSan findings) | **Fuzzing (10m Fatal ASan + UBSan)** | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48480566450 |
| **v0.1.1 Release-Gate Main CI (`ci.yml`)** | `main` (`c1b81ff`) | 6 jobs: Win2025 x64/x86 Modern & Win7 PE `6.01` Static `/MT`, Linux GCC `.so` + `ser2net` V3, Linux Clang ASan + Fatal UBSan + 60s `fuzz_rfc2217_wire`, macOS 15 arm64 `.dylib` | `windows-2025`, `ubuntu-24.04`, `macos-15` | 2026-12-10 | **6 / 0 / 0 jobs** | **V1 / V2 / V3** (`ser2net` PTY) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48488664266 |
| **v0.1.1 Release Packaging (`release.yml`)** | `tag v0.1.1` (`c1b81ff`) | 5 jobs: Resolve Pinned Siblings (`PeripheralLink` `v0.1.0` `55fc168`) & CI Gate, `linux-x64` (`ser2net` verified), `macos-arm64` & `windows-x64` packages, CycloneDX SBOM, `SHA256SUMS.txt` + SLSA attestation, publish pre-release | `ubuntu-24.04`, `macos-15`, `windows-2025` | 2026-12-10 | **5 / 0 / 0 jobs** (`prerelease=True`, 6 assets verified vs `SHA256SUMS.txt`, SLSA attested) | **Release (`v0.1.1`)** | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48490321846 |
| **`main` CI (`ci.yml`, `57833c4`, PR #4 Merge)** | `main` (`57833c4`) | 6 jobs: Win2025 x64/x86 Modern & Win7 PE `6.01` Static `/MT` (never run on Win7), Linux GCC `.so` + `ser2net` V3, Linux Clang ASan+Fatal UBSan + 60s `fuzz_rfc2217_wire`, macOS arm64/x64 | `windows-2025`, `ubuntu-24.04`, `macos-15` | 2026-12-11 | **6 / 0 / 0 jobs** (`1/1` CTest across all jobs, `ser2net` V3 interop, 60s ASan+fatal UBSan fuzz) | **V1 / V2 / V3** (`ser2net` PTY) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/48730694231 |
| **`main` CI (`ci.yml`, `72acb51`, PR #5 Merge)** | `main` (`72acb51`) | 6 jobs: Win2025 x64/x86 Modern & Win7 PE `6.01` Static `/MT` (never run on Win7), Linux GCC `.so` + `ser2net` V3, Linux Clang ASan+Fatal UBSan + 60s `fuzz_rfc2217_wire`, macOS 15 arm64 `.dylib` | `windows-2025`, `ubuntu-24.04`, `macos-15` | 2026-12-13 | **6 / 0 / 0 jobs** | **V1 / V2 / V3** (`ser2net` PTY) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/49089514430 |
| **Scheduled Fuzz (`fuzz.yml`, `schedule`)** | `main` (`72acb51`, `schedule`) | 1 job: Linux Clang ASan + Fatal UBSan 10-minute `fuzz_rfc2217_wire` campaign (first `schedule`-event run) | `ubuntu-24.04` | 2026-12-13 | **1 / 0 / 0 jobs** (`6,392,601` runs in `601 s`, `0` crashes/ASan/UBSan findings) | **Fuzzing (10m Fatal ASan + UBSan)** | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/49154976622 |
| **`main` CI (`ci.yml`, `0a0003b`)** | `main` (`0a0003b`) | 6 jobs: Win2025 x64/x86 Modern & Win7 PE `6.01` Static `/MT`, Linux GCC `.so` + `ser2net` V3 (SDK `v0.1.2`), Linux Clang ASan+Fatal UBSan + 60s `fuzz_rfc2217_wire`, macOS 15 arm64 `.dylib` (incl. `minos 11.0`) | `windows-2025`, `ubuntu-24.04`, `macos-15` | 2026-12-18 | **6 / 0 / 0 jobs** | **V1 / V2 / V3** (`ser2net` PTY, SDK `v0.1.2`) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50217025525 |
| **PR #7 CI (`ci.yml`, `a47719b`, Pin Siblings)** | `work/pin-siblings` (`a47719b`) | 6 jobs: pinned `PeripheralLink` `v0.1.2` (`b99aebe`) from `siblings.lock` in `ci.yml` and `fuzz.yml` + `ser2net` V3 | `windows-2025`, `ubuntu-24.04`, `macos-15` | 2026-12-18 | **6 / 0 / 0 jobs** | **V1 / V2 / V3** (`ser2net` PTY, SDK `v0.1.2`) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50264946564 |
| **`main` CI (`ci.yml`, `d30bd71`, PR #7 Merge)** | `main` (`d30bd71`) | 6 jobs: exact-commit `main` run after merging PR #7 (`work/pin-siblings`, SDK `v0.1.2` `b99aebe`) | `windows-2025`, `ubuntu-24.04`, `macos-15` | 2026-12-18 | **6 / 0 / 0 jobs** | **V1 / V2 / V3** (`ser2net` PTY, SDK `v0.1.2`) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50267435320 |
| **PR #8 Failed (`ci.yml`, `1642bae` & `e65875a`)** | `work/rfc-sdk-v020-interop` (`1642bae`, `e65875a`) | 7 jobs: 6/7 passed (Config A `test_rfc2217_provider` `27/27` against `ser2net 4.6.0`); `sdk-loader-abi-interop` exited `245` (`SIGSEGV`). `gdb` in `50374274946` pinpointed a real defect in SDK `v0.2.0` (`4646cd1`) `src/core/registry.cpp:854` (`dlerror() ? dlerror() : ""` clears the error on the first call and passes `NULL` to `std::string::operator+` -> `__strlen_evex` when `dlopen` fails on a nonexistent Linux path). `test_sdk_loader_interop.cpp` check #1 switched to empty-path rejection while pinned to `v0.2.0`, with `--check-missing-path` enabled once pinned to `SDK v0.2.1` | `ubuntu-24.04` (GCC `13.3.0`, `ser2net 4.6.0`) | 2026-12-18 | **6 / 1 / 0** (`50372204260`); **5 / 1 / 1** (`50374274946`, macOS superseded on fix push) | **Failed** (SDK `v0.2.0` double-`dlerror()` defect) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50374274946 |
| **PR #8 CI (`ci.yml`, `02e5a53`, SDK `v0.2.0` loader interop)** | `work/rfc-sdk-v020-interop` (`02e5a53` / PR #8 head) | 7 jobs: `sdk-loader-abi-interop` (`155411864586`) loaded real `pl_provider_rfc2217.so` via `SDK v0.2.0` (`4646cd1`) `ProviderRegistry::load_plugin()`: Config A (`v0.1.2` `b99aebe` headers) `27 passed, 0 failed.` (`CONFIG_A_V012_HEADERS_SDK_LOADER_OK`), Config B (`v0.2.0` headers) `27 passed, 0 failed.` (`CONFIG_B_PINNED_HEADERS_SDK_LOADER_OK`), `INTEROP_GATE_SELF_TEST_OK` | `ubuntu-24.04`, `windows-2025`, `macos-15` | 2026-12-18 | **7 / 0 / 0 jobs** | **V1 / V2 / V3** (`ser2net 4.6.0` PTY via SDK `v0.2.0` loader) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50375108247 |
| **`main` CI (`ci.yml`, `02e5a53`, PR #8 FF Merge)** | `main` (`02e5a53`) | 7 jobs: exact-commit `main` run after fast-forward merging PR #8 (1 `--failed` **infrastructure rerun** of job `155416272114` after transient `github.com:443` `Couldn't connect to server` during `actions/checkout` at `20:09Z`) | `ubuntu-24.04`, `windows-2025`, `macos-15` | 2026-12-18 | **7 / 0 / 0 jobs** (`1` infra rerun) | **V1 / V2 / V3** (`ser2net 4.6.0` PTY via SDK `v0.2.0` loader) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50376366902 |
| **Dry-Run Release (`release.yml`, `02e5a53`)** | `main` (`02e5a53`, `workflow_dispatch`) | 5 jobs: `resolve-siblings` (CI gate `50376366902`), `linux-x64`, `macos-arm64`, `windows-x64`, `publish-release` (`155512696451`, `CHECK_RELEASE_NOTES_OK`, SBOM + `SHA256SUMS.txt` + SLSA attestation; no GitHub Release created) | `ubuntu-24.04`, `macos-15`, `windows-2025` | 2026-12-18 | **5 / 0 / 0 jobs** | **Release workflow dry-run PASS** | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50401251662 |
| **PR #9 CI (`ci.yml`, `7de6e00`, `v0.2.0` prep)** | `work/rfc-release-0.2.0` (`7de6e00` / PR #9 head) | 7 jobs: `sdk-loader-abi-interop` (`155574924802`) pinned `SDK v0.2.1` (`5957a4a`), Config A (`v0.1.2` `b99aebe` headers) `27 passed, 0 failed.` + `[PASS] sdk_loader_rejects_missing_plugin` (`CONFIG_A_V012_HEADERS_SDK_LOADER_OK`), Config B (`v0.2.1` headers) `27 passed, 0 failed.` + `[PASS] sdk_loader_rejects_missing_plugin` (`CONFIG_B_PINNED_HEADERS_SDK_LOADER_OK`), `INTEROP_GATE_SELF_TEST_OK` | `ubuntu-24.04`, `windows-2025`, `macos-15` | 2026-12-19 | **7 / 0 / 0 jobs** | **V1 / V2 / V3** (`ser2net` PTY via SDK `v0.2.1` loader) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50422177312 |
| **`v0.2.0` Release-Gate `main` CI (`ci.yml`, `7de6e00`)** | `main` (`v0.2.0`, `7de6e00`, PR #9 FF merge) | 7 jobs: exact-commit `main` run after fast-forward merging PR #9 (pinned `SDK v0.2.1` `5957a4a`) | `ubuntu-24.04`, `windows-2025`, `macos-15` | 2026-12-19 | **7 / 0 / 0 jobs** | **V1 / V2 / V3** (`ser2net` PTY via SDK `v0.2.1` loader) | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50426317513 |
| **`v0.2.0` Release Packaging (`release.yml`)** | `tag v0.2.0` (`7de6e00`) | 5 jobs: Resolve Pinned Siblings (`SDK v0.2.1` `5957a4a`, `Contract v0.1.1` `8bb7423`) & CI Gate `50426317513`, `linux-x64`, `macos-arm64`, `windows-x64`, CycloneDX SBOM (`0` `(0x`), `SHA256SUMS.txt` + SLSA attestation, publish pre-release | `ubuntu-24.04`, `macos-15`, `windows-2025` | 2026-12-19 | **5 / 0 / 0 jobs** (`prerelease=True`, 6 assets verified vs `SHA256SUMS.txt` & GitHub digests) | **Release (`v0.2.0`)** | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50429155663 |
| **PR #10 CI (`ci.yml`, `4907337`, `v0.2.0` digest record)** | `work/rfc-record-v0.2.0` (`4907337` / PR #10 head) | 7 jobs: recorded `v0.2.0` release run `50429155663` & 6 verified digests | `ubuntu-24.04`, `windows-2025`, `macos-15` | 2026-12-19 | **7 / 0 / 0 jobs** | **Records only** | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50430661576 |
| **`main` CI (`ci.yml`, `4907337`, PR #10 FF Merge)** | `main` (`4907337`) | 7 jobs: exact-commit `main` run after FF-merging PR #10 | `ubuntu-24.04`, `windows-2025`, `macos-15` | 2026-12-19 | **7 / 0 / 0 jobs** | **V1 / V2 / V3** | https://github.com/mkduncan/PeripheralLink-Provider-Rfc2217/actions/runs/50430911427 |

### Verified Release Asset Digests (`v0.2.0`)

| Asset | SHA-256 (`SHA256SUMS.txt` & GitHub Release Digest) |
|---|---|
| `NOTICE.txt` | `e718756d31cb130887b570144c954b77a955226289654c54e2cc8170ad9ee75e` |
| `peripherallink-provider-rfc2217-v0.2.0-linux-x64.tar.gz` | `885bcb3a67b47730f908bafbd028f1bf990a35220647270d262b0054d7fc7370` |
| `peripherallink-provider-rfc2217-v0.2.0-macos-arm64.tar.gz` | `71bbd6ff8e9ff90a1993834062f2ce272bdf74fbfaeee5f831f5032c1df8c228` |
| `peripherallink-provider-rfc2217-v0.2.0-windows-x64.zip` | `56cf87320ecf63b42568b83a82de8567d219834b76b4d28f36523cac400a76f2` |
| `sbom-provider-rfc2217.cdx.json` | `87e8d70f9c17265bd8dbb2003d6644050c256a5cec54705867ccdb8ca2e019bf` |
| `SHA256SUMS.txt` *(GitHub asset digest)* | `8b2eeefb059f6d30c09f55cd76515399634fcd68bd70f65fa18145a99ea934b4` |

### Verified Release Asset Digests (`v0.1.1`)

| Asset | SHA-256 (`SHA256SUMS.txt` & GitHub Release Digest) |
|---|---|
| `NOTICE.txt` | `af1858084fee4c5004e8455f6d300cafe55d421b5e318c7af14b5850dd7ca777` |
| `peripherallink-provider-rfc2217-v0.1.1-linux-x64.tar.gz` | `4b73de40433e419cb167f536b94be7ac01b8583bed413d890ac5cee2c3541e54` |
| `peripherallink-provider-rfc2217-v0.1.1-macos-arm64.tar.gz` | `433358d32e398534845c25040a01cf3902fb85929148f8249109f8570ab4bcd0` |
| `peripherallink-provider-rfc2217-v0.1.1-windows-x64.zip` | `0aabd3d34123f71653372da04587f635176b22a70a9fc3587377d76f7585951b` |
| `sbom-provider-rfc2217.cdx.json` | `da0b9ec4dbc3405c888d25de7c9be6d0d17003c7aeb580324054d3e936b02835` |
| `SHA256SUMS.txt` *(GitHub asset digest)* | `61dfa34112ccf9e1cdc57cf99c66c8791527ccb16750a3c6e6362f01e404161f` |

---

## 2. Recorded Local Clean-Tree Verification Runs (`2026-12-07`, Commit `9a42d27`)

| Run | Commit | Command | Toolchain & Version | Machine / Env | Date | Duration | Counts (Pass / Fail / Skip) | Fidelity Established | Outcome Note |
|---|---|---|---|---|---|---|---|---|---|
| **MSVC x64 Release Build + Standalone CTest** | `9a42d27` | `cmake -S . -B build/msvc-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build build/msvc-x64 -j 4 && ctest --test-dir build/msvc-x64 --output-on-failure` | MSVC `19.51.36263` x64 (`/W4 /permissive- /utf-8`), CMake `4.4.4`, Ninja `1.13.2` | Windows 10 Pro x64 (`i5-1135G7`) | 2026-12-07 | CTest `3.38 s` | **1 / 0 / 0** (`rfc2217_out_of_tree_provider_tests`, 111 assertions) | **V1** + **V2** Winsock2 loopback TCP | PASS (local archived before CI migration) |
| **Clang 23 ASan + UBSan Build + Standalone CTest** | `9a42d27` | `cmake -S . -B build/clang-asan-ubsan -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer" && cmake --build build/clang-asan-ubsan -j 4 && ctest --test-dir build/clang-asan-ubsan --output-on-failure` | Clang `23.1.6` x64 (ASan + UBSan; LSan unavailable on Windows Clang) | Windows 10 Pro x64 (`i5-1135G7`) | 2026-12-07 | CTest `3.87 s` | **1 / 0 / 0** (0 ASan/UBSan errors) | **V1 / V2** sanitizer-instrumented | PASS |
| **Out-of-Tree Dynamic Load (`pl-cli` & Java 8 Bytecode JNI)** | `9a42d27` (provider) + `PeripheralLink` SDK commit `c1a19d5` | `pl-cli.exe --plugin build/msvc-x64/pl_provider_rfc2217.dll --json send "sim-rfc2217:192.0.2.10:2217@115200,8N1,none" "@ID?"` and `PeripheralLinkJavaTest` (`javac --release 8`, run on OpenJDK 21 x64) | MSVC `19.51.36263` x64 + OpenJDK `21.0.13.102` x64 (`--release 8` bytecode) | Windows 10 Pro x64 (`i5-1135G7`) | 2026-12-07 | 2.07 s (Java) | **PASS** (zero core SDK edits) | **V1** dynamic ABI v1 integration | PASS (OpenJDK 21 x64 only; Java 8 JRE not installed) |
| **Linux GCC 15.2 `.so` + Standalone POSIX SIGPIPE/RFC 2217 Suite + Conformance (`14/14`)** | `9a42d27` | `sh ../PeripheralLink/scripts/verify_linux_full.sh` | GCC `15.2.0` (`Ubuntu 15.2.0-16ubuntu1`) | WSL2 Ubuntu 26.04 x86_64 | 2026-12-07 | Included in Linux batch | **PASS** (`108/108` standalone assertions incl. POSIX `SIGPIPE=SIG_DFL` + `14/14` SDK Conformance Kit + `pl-cli`) | **V1 / V2** Linux `.so` ABI v1 + POSIX loopback TCP | PASS |
| **Full-History Hygiene & Process-Language Scan** | `4442c57` (pre-push) | `python ../PeripheralLink/scripts/hygiene_scan.py --check-process-language --denylist <external-denylist> --allowed-vid 1209 .` | Python 3 | Windows 10 Pro x64 | 2026-12-08 | < 1 s | **PASS (0 findings)** across tree, full git history, commit messages & identities | **Publication hygiene** | `HYGIENE SCAN PASSED` |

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
| **Windows 7 Legacy Runtime Execution** | **Blocked / Never Run on Win7** | Binaries are built targeting Windows 7 PE subsystem `6.01` with static `/MT` in CI (`48177817142`), and have never run on Windows 7. |
| **Java 8 Runtime Verification** | **Partial** | Bytecode compiles with `javac --release 8`, tested at runtime only on OpenJDK 21 x64 (Java 8 JRE not tested). |

---

## 5. Branch Disposition

| Branch | Head Commit | Pull Request | Disposition |
|---|---|---|---|
| `work/v0.1.1` | `3656606` | PR #1 (merged 2026-12-10) | Merged and deleted. |
| `work/v0.1.1-ledger` | `b46e538` | PR #2 (merged 2026-12-10) | Merged and deleted. |
| `work/v0.1.1-release-record` | `27fd9ed` | PR #3 (merged 2026-12-10) | Merged and deleted. |
| `work/item1-open-findings` | `ed1cfef` | PR #4 (merged 2026-12-11) | Merged and deleted. |
| `work/item1-scheduled-fuzz-text` | `358cdf2` | PR #5 (merged 2026-12-13) | Merged and deleted. |
| `work/record-fuzz-and-main-runs` | `400ab76` | PR #6 (merged 2026-12-18 into `main` at `0a0003b`) | Merged and deleted; `main` CI `50217025525` passed `6/6`. |
| `work/pin-siblings` | `a47719b` | PR #7 (merged 2026-12-18 into `main` at `d30bd71`) | Merged and deleted; PR head `50264946564` and `main` `50267435320` passed `6/6`. |
| `work/rfc-sdk-v020-interop` | `02e5a53` | PR #8 (merged 2026-12-18 into `main` at `02e5a53`) | Fast-forward merged and remote branch deleted; PR head `50375108247` (`7/7`) and `main` `50376366902` (`7/7`, 1x infra rerun) passed; dry-run `50401251662` (`5/5`). |
| `work/rfc-release-0.2.0` | `7de6e00` | PR #9 (merged 2026-12-19 into `main` at `7de6e00`) | Fast-forward merged and remote branch deleted; PR head `50422177312` (`7/7`), `main` `50426317513` (`7/7`), tagged `v0.2.0` (`50429155663`, `5/5`). |
