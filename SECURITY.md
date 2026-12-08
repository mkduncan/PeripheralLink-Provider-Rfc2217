# Security Policy

## Supported Versions

| Version | Supported |
|---|---|
| `0.1.x` | Pre-1.0 preview (best-effort fixes) |

## Scope & Safety Invariants (`PeripheralLink-Provider-Rfc2217`)

This repository implements an out-of-tree RFC 2217 (Telnet Com Port Control Option `0x2C`) transport provider plugin consuming `pl/extension_abi.h` (ABI v1):

- **Untrusted network bytes:** All Telnet `IAC` (`0xFF`) option negotiations and RFC 2217 subnegotiation payloads received over TCP are parsed with explicit length caps and state-machine bounds.
- **Bounded blocking & cancellation:** Network connect, read, and write operations enforce explicit deadlines and cooperative cancellation (`PlCancelCheckFn`).
- **No unsolicited host mutations:** Tests run against local ephemeral loopback sockets or in-process simulated RFC 2217 endpoints only (see `docs/VERIFICATION.md`).

## Reporting a Vulnerability

Please **do not** open a public GitHub issue for security vulnerabilities. Use GitHub **Private Vulnerability Reporting** (Security tab -> *Report a vulnerability*) with a minimal reproduction packet capture or byte sequence and affected commit.
