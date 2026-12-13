# Changelog

All notable changes to `PeripheralLink-Provider-Rfc2217` are documented in this file.

## [Unreleased]

### Changed
- Updated `.github/workflows/fuzz.yml`, `README.md`, and `docs/VERIFICATION.md` to describe `fuzz.yml` as scheduled (`workflow_dispatch` on `48480566450` until a `schedule` event fires), and added the `main` (`57833c4`) CI run `48730694231` to `docs/VERIFICATION.md`.

## [0.1.1] - 2026-12-10

Pre-1.0 hardening, fatal UBSan, sustained CI fuzzing, and workflow-built pre-release packaging.

### Changed
- Bumped project and provider version metadata to `0.1.1`.
- Enabled fatal UndefinedBehaviorSanitizer (`-fno-sanitize-recover=all` and `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`) across CMake sanitizer/fuzz builds and CI.
- Extended push CI fuzzing (`fuzz_rfc2217_wire`) to 60 seconds per target and added a weekly scheduled 10-minute campaign (`.github/workflows/fuzz.yml`).
- Switched Windows CI runner to `windows-2025` and clarified Windows 7 target wording (built targeting PE subsystem `6.01` with static `/MT`, never run on Windows 7) and Java 8 bytecode (`--release 8`, run on OpenJDK 21 x64 only).
- Added pinned `siblings.lock` (`mkduncan/PeripheralLink` `v0.1.0` `55fc16856713c13b64bd31da43d8e7c88f7f9fee` for frozen `include/pl/extension_abi.h`), build-derived CycloneDX 1.5 SBOM generation (`scripts/generate_sbom.py`), and automated `.github/workflows/release.yml` attaching `linux-x64`, `windows-x64`, and `macos-arm64` shared-library archives, `SHA256SUMS.txt`, `NOTICE.txt`, and SLSA build-provenance attestations.

## [0.1.0] - 2026-12-07

Initial pre-1.0 engineering preview (MIT License, copyright Michael Duncan).

### Added
- Independent out-of-tree RFC 2217 (Telnet Com Port Control Option `0x2C`) remote serial transport provider built solely against `pl/extension_abi.h` (`pl_provider_v1_init`, ABI v1, provider ID `io.github.mkduncan.peripherallink.ext.rfc2217`).
- RFC 2217 option negotiation, `IAC` (`0xFF`) escaping/unescaping, partial-write rollback safety, dual-stack `getaddrinfo` iteration, non-blocking `0 ms` polling, and Winsock `select()` legacy compatibility (zero `WSAPoll` imports).
- Standalone live-loopback TCP and in-process wire test suite (`tests/test_rfc2217_provider.cpp`) and recorded local verification ledger in `docs/VERIFICATION.md`.
- Note: RFC 2217 wire interoperability is currently self-tested against the provider's own test server (not yet tested against third-party RFC 2217 servers such as `ser2net`).
