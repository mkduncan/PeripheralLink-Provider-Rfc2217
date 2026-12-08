# Changelog

All notable changes to `PeripheralLink-Provider-Rfc2217` are documented in this file.

## [0.1.0] - 2026-12-07

Initial pre-1.0 engineering preview (MIT License, copyright Michael Duncan).

### Added
- Independent out-of-tree RFC 2217 (Telnet Com Port Control Option `0x2C`) remote serial transport provider built solely against `pl/extension_abi.h` (`pl_provider_v1_init`, ABI v1, provider ID `io.github.mkduncan.peripherallink.ext.rfc2217`).
- RFC 2217 option negotiation, `IAC` (`0xFF`) escaping/unescaping, partial-write rollback safety, dual-stack `getaddrinfo` iteration, non-blocking `0 ms` polling, and Winsock `select()` legacy compatibility (zero `WSAPoll` imports).
- Standalone live-loopback TCP and in-process wire test suite (`tests/test_rfc2217_provider.cpp`) and recorded local verification ledger in `docs/VERIFICATION.md`.
- Note: RFC 2217 wire interoperability is currently self-tested against the provider's own test server (not yet tested against third-party RFC 2217 servers such as `ser2net`).
