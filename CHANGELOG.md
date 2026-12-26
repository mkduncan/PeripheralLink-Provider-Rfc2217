# Changelog

All notable changes to `PeripheralLink-Provider-Rfc2217` are documented in this file.

## [Unreleased]

## [0.2.5] - 2026-12-26

### Added
- **The packaged plugin is also checked with the published SDK (`scripts/verify_packaged_plugin.py`, `.github/workflows/release.yml`):** on all five release runners the unpacked plugin archive is now loaded by the `pl-cli` from the SDK's published archive, in addition to one built from the pinned commit. The SDK archive must match the digest in that release's `SHA256SUMS.txt`, and the SDK's tag must point to the commit in `siblings.lock`. `--sdk-archive` and `--sdk-sums` run the same check on a downloaded archive.

### Changed
- **Version bump:** `0.2.4` to `0.2.5`. The provider's behaviour is unchanged.
- **Built and tested against SDK `v0.10.0`:** the pin in `siblings.lock` moves from `v0.7.0` (`a16139da4bff5c8cba1e1851a2e186cf0bcb2640`) to `v0.10.0` (`02ae6d484090899bc2f620bd778fcbe1e42a6174`). The plugin interface `pl/extension_abi.h` is the same in both.

## [0.2.4] - 2026-12-23

### Changed behaviour
- **Static C/C++ runtime linking and oldest-supported-runner builds/verification in release archives (`.github/workflows/release.yml`, `CMakeLists.txt`):** `linux-x64` release archives are now built on `ubuntu-22.04` (glibc 2.35 base) with `-DPL_STATIC_RUNTIME=ON` (`-shared-libgcc -static-libstdc++`, preserving cross-`dlopen` exception unwinding via shared `libgcc_s.so.1`, checked with `ldd` to exclude `libstdc++.so` and `readelf --version-info` to exclude `GLIBCXX_`), `windows-x64` release archives are built on `windows-2022` with `-DPL_STATIC_RUNTIME=ON` (`/MT`, checked with `dumpbin /DEPENDENTS` to exclude `MSVCP140`/`VCRUNTIME140`/`CONCRT140`), and `macos-arm64` release archives target `-DCMAKE_OSX_DEPLOYMENT_TARGET=13.3`. `verify-package` now unpacks and verifies plugin archives across all five runners (`windows-2025`, `windows-2022`, `ubuntu-24.04`, `ubuntu-22.04`, `macos-15`). No plugin API, URI scheme, or wire behaviour changes.

### Changed
- **Version bump & SDK `v0.7.0` pin:** Bumped version from `0.2.3` to `0.2.4` (`CMakeLists.txt`, `src/rfc2217_provider.cpp`, `README.md`, `docs/extension-proof.md`, `docs/VERIFICATION.md`), advanced `siblings.lock` SDK pin from `v0.5.1` (`5b63ba7b6ab887cc3f2ea3f094509d29f11cafdc`) to `v0.7.0` (`a16139da4bff5c8cba1e1851a2e186cf0bcb2640`), replaced hardcoded `v0.2.2` archive-size baselines in `.github/workflows/release.yml` with dynamic `gh api` lookups against `v0.2.3` plus `### Changed behaviour` extraction from `CHANGELOG.md`, and synced pagination-hardened `scripts/check_release_notes.py` (`--paginate --slurp` + `parse_paginated_json_list`).

## [0.2.3] - 2026-12-20

### Added
- **Packaged plugin archive verification gate (`scripts/verify_packaged_plugin.py`, `.github/workflows/release.yml`, `.github/workflows/ci.yml`):** Unpacks all three release archives (`linux-x64`, `windows-x64`, `macos-arm64`) and loads the packaged shared library through the pinned SDK's `pl-cli --plugin` (`list`, `sim-rfc2217` `send @ID?`, loopback Python RFC 2217 TCP responder `send @ID?` checking responder observation, plus `--with-ser2net` on Linux) before `publish-release`. Adds `--self-test` in `sdk-loader-abi-interop` and a dispatch-only `plant_package_fault` input (blocked on tags) to prove a missing plugin library blocks publishing.

### Changed
- **Version bump & SDK `v0.5.1` pin:** Bumped version from `0.2.2` to `0.2.3` (`CMakeLists.txt`, `src/rfc2217_provider.cpp`, `README.md`, `docs/extension-proof.md`, `docs/VERIFICATION.md`), advanced `siblings.lock` SDK pin from `v0.4.0` (`357eb2352c28a55269213eb04dd10f87dff0f78d`) to `v0.5.1` (`5b63ba7b6ab887cc3f2ea3f094509d29f11cafdc`), and updated dynamic archive-size delta baselines in `release.yml` to `v0.2.2`.

## [0.2.2] - 2026-12-20

### Changed
- **Version bump:** Bumped version from `0.2.1` to `0.2.2` (`CMakeLists.txt`, `src/rfc2217_provider.cpp`, `README.md`, `docs/extension-proof.md`).
- **SDK `v0.4.0` pin:** Re-pinned `siblings.lock` SDK dependency from `v0.3.1` (`b8a750cb6cc2298bb57fe467de8d027ae8c59afc`) to `v0.4.0` (`357eb2352c28a55269213eb04dd10f87dff0f78d`).
- **Release notes checker & changelog date:** Synced upgraded `scripts/check_release_notes.py` (verifying cited runs' commit SHAs including bare run IDs and comparing `CHANGELOG.md` dates against GitHub release UTC publication dates), wired `--primary-repo`, `--changelog`, and `--release-repo` into `.github/workflows/release.yml`, and corrected `[0.1.0]` date from `2026-12-07` to `2026-12-09` UTC.
- **Release notes comparison:** Updated `### Comparison vs v0.2.1` section in `.github/workflows/release.yml`.

## [0.2.1] - 2026-12-19

### Changed
- **Version bump:** Bumped version from `0.2.0` to `0.2.1` (`CMakeLists.txt`, `src/rfc2217_provider.cpp`, `README.md`, `docs/extension-proof.md`).
- **SDK `v0.3.1` pin:** Re-pinned `siblings.lock` SDK dependency to `v0.3.1` (`b8a750cb6cc2298bb57fe467de8d027ae8c59afc`; after verifying `v0.3.0` `4a435960cfb8a40ef6759d85dba7b46c1c020143` in PR #11 / `50462180867`) and verified Config A (`v0.1.2` headers) and Config B (`SDK v0.3.1` headers) `27/27` `ser2net` interop plus missing-path rejection under the `v0.3.1` loader.
- **Changelog date correction:** Corrected `[0.2.0]` section date to its UTC publication date (`2026-12-19T02:16:37Z`).
- **Release notes comparison:** Added `### Comparison vs v0.2.0` section in `.github/workflows/release.yml`.

## [0.2.0] - 2026-12-19

### Changed
- **Version bump & SDK `v0.2.1` pin:** Bumped version from `0.1.1` to `0.2.0` (`CMakeLists.txt`, `src/rfc2217_provider.cpp`, `README.md`, `docs/extension-proof.md`). Moved `siblings.lock` SDK pin to `v0.2.1` (`5957a4af50ac08099aff3228b06f38fd5e188621`), which fixes the Linux double-`dlerror()` `NULL` dereference in `src/core/registry.cpp:854` caught in `50374274946`.
- **Missing-path loader check enabled:** Forwarded extra CLI arguments in `tests/test_ser2net_interop.py` and passed `--check-missing-path` to `test_sdk_loader_interop` in both Config A (`v0.1.2` headers) and Config B (pinned `v0.2.1` headers) inside `.github/workflows/ci.yml`.
- Moved `siblings.lock` SDK pin from `v0.1.2` (`b99aebe`) to `v0.2.0` (`4646cd1`) and pinned `PeripheralLink-Contract` `v0.1.1` (`8bb7423`) for SDK-loader CI testing.
- Added `tests/test_sdk_loader_interop.cpp` and the `sdk-loader-abi-interop` CI job loading the real `pl_provider_rfc2217.so` through the pinned SDK's `ProviderRegistry::load_plugin()` loader and verifying `27/27` `ser2net` interop in both configurations (built against `v0.1.2` ABI v1 headers via v2-to-v1 fallback, and built against the pinned SDK headers), plus `pl-cli --plugin` registration and a non-27/27 gate self-test.
- Hardened `.github/workflows/release.yml` (latest non-PR CI gate, dated `CHANGELOG.md` check, `ldd` load-address stripping, `scripts/check_release_notes.py --online` on dry-run and tag).
- Recorded PR #6 (`0a0003b`, `50217025525`), PR #7 (`a47719b` `50264946564`, `d30bd71` `50267435320`), and branch dispositions (`work/record-fuzz-and-main-runs`, `work/pin-siblings`) in `docs/VERIFICATION.md`, and cleared the stale `schedule`-cron note (first scheduled fuzz run `49154976622` succeeded on 2026-12-13).

## [0.1.1] - 2026-12-10

Pre-1.0 hardening, fatal UBSan, sustained CI fuzzing, and workflow-built pre-release packaging.

### Changed
- Bumped project and provider version metadata to `0.1.1`.
- Enabled fatal UndefinedBehaviorSanitizer (`-fno-sanitize-recover=all` and `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`) across CMake sanitizer/fuzz builds and CI.
- Extended push CI fuzzing (`fuzz_rfc2217_wire`) to 60 seconds per target and added a weekly scheduled 10-minute campaign (`.github/workflows/fuzz.yml`).
- Switched Windows CI runner to `windows-2025` and clarified Windows 7 target wording (built targeting PE subsystem `6.01` with static `/MT`, never run on Windows 7) and Java 8 bytecode (`--release 8`, run on OpenJDK 21 x64 only).
- Added pinned `siblings.lock` (`mkduncan/PeripheralLink` `v0.1.0` `55fc16856713c13b64bd31da43d8e7c88f7f9fee` for frozen `include/pl/extension_abi.h`), build-derived CycloneDX 1.5 SBOM generation (`scripts/generate_sbom.py`), and automated `.github/workflows/release.yml` attaching `linux-x64`, `windows-x64`, and `macos-arm64` shared-library archives, `SHA256SUMS.txt`, `NOTICE.txt`, and SLSA build-provenance attestations.

## [0.1.0] - 2026-12-09

Initial pre-1.0 engineering preview (MIT License, copyright Michael Duncan).

### Added
- Independent out-of-tree RFC 2217 (Telnet Com Port Control Option `0x2C`) remote serial transport provider built solely against `pl/extension_abi.h` (`pl_provider_v1_init`, ABI v1, provider ID `io.github.mkduncan.peripherallink.ext.rfc2217`).
- RFC 2217 option negotiation, `IAC` (`0xFF`) escaping/unescaping, partial-write rollback safety, dual-stack `getaddrinfo` iteration, non-blocking `0 ms` polling, and Winsock `select()` legacy compatibility (zero `WSAPoll` imports).
- Standalone live-loopback TCP and in-process wire test suite (`tests/test_rfc2217_provider.cpp`) and recorded local verification ledger in `docs/VERIFICATION.md`.
- Note: RFC 2217 wire interoperability is currently self-tested against the provider's own test server (not yet tested against third-party RFC 2217 servers such as `ser2net`).
