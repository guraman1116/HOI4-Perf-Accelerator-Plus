# Security Policy & Public Verification

`HOI4-Perf-Accelerator` is a 100% open-source, offline native C++ performance optimization and bugfix plugin for *Hearts of Iron IV* (`hoi4.exe`). Because native DLL mods run in-process, every release is designed for **full public auditability** so users never have to rely on blind trust.

## Verifiable Guarantees

1. **Zero Network, Zero Telemetry, Zero DRM Modification**
   - Every CI run executes `tools/audit_pe_imports.py --check-no-network` to enforce zero static imports of networking (`ws2_32`, `wininet`, `winhttp`, `urlmon`, `dnsapi`), shell-execution (`shell32`), or credential (`crypt32`, `secur32`) DLLs.
   - `version.dll` is a minimal (~12 KB) zero-CRT pure-Win32 proxy loader (`--check-loader-minimal --check-no-tls`) importing only `KERNEL32.dll` (zero `VirtualProtect`, zero `IsDebuggerPresent`, zero TLS directory) and activating strictly when loaded by `hoi4.exe`.
   - The full imported DLL/symbol table and SHA-256 of every built binary are published automatically in each GitHub Actions run summary.

2. **Cloud-Built Releases & Cryptographic Provenance (SLSA)**
   - Official release archives are built directly from public source on Microsoft-hosted GitHub Actions (`windows-latest`) runners—never packaged on a private workstation—and attested via Sigstore / GitHub Build Provenance.
   - Anyone can cryptographically verify a downloaded release archive with the GitHub CLI:
     ```bash
     gh attestation verify HOI4-Perf-Accelerator-win64.zip --owner nsYW
     ```

3. **Automated Static Analysis & Community Oversight**
   - GitHub **CodeQL** scans the C++ codebase on every push, pull request, and weekly schedule.
   - Pull requests, commit diffs, SDK submodule commits, and CI logs are completely public.

## Reporting a Security Concern

If you discover a security issue, unexpected binary behavior, or supply-chain concern, please open a [GitHub Security Advisory](https://github.com/nsYW/HOI4-Perf-Accelerator/security/advisories/new) or file a public [GitHub Issue](https://github.com/nsYW/HOI4-Perf-Accelerator/issues).
