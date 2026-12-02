# Security Policy

## Supported Versions

| Version | Supported |
| ------- | --------- |
| `v1.0.x` | Yes |

## Built-In Security Practices

- **Optional Admin PIN (`X-Pin`):** Protects all configuration, scan, disconnect, reboot, reset, and OTA endpoints with constant-time comparison (`equalsConstantTime`).
- **Brute-Force Rate Limiting:** 5 consecutive wrong PIN attempts trigger a 30-second lockout (`HTTP 429`).
- **Minimal Locked Status Payload:** When PIN lock is enabled, `/api/status` withholds passwords, client MACs, WAN IP, and upstream SSID until unlocked.
- **Hardened HTTP Headers:** Serves `X-Content-Type-Options: nosniff`, `X-Frame-Options: SAMEORIGIN`, and `Referrer-Policy: no-referrer`.
- **SHA256 Verified Installers:** `install.ps1` and `install.sh` validate downloaded release firmware against `SHA256SUMS.txt` before flashing.
- **Zero External Tracking:** No remote CDNs, analytics, or external scripts are loaded by the Web UI.

## Reporting a Vulnerability

Please **do not** open a public GitHub issue for security vulnerabilities.

Instead, report security issues privately by emailing **`ekceorajnish@gmail.com`** (or via GitHub Private Vulnerability Reporting if enabled) with:
- Firmware version and board model
- Steps to reproduce or proof of concept
- Potential impact and any suggested fix

You will receive an acknowledgment as soon as possible, and a fix will be prioritized before public disclosure.
