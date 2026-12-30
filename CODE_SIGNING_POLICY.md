# Code Signing & Privacy Policy

## Code Signing Attribution

Free code signing is provided by [SignPath.io](https://signpath.io), using a certificate issued by the [SignPath Foundation](https://signpath.org) (open-source signing program). Official release archives are additionally attested with GitHub Sigstore / SLSA Build Provenance.

## Signing & Release Policy

- **Automated CI Builds Only**: Only binaries compiled directly from public source code in this repository on GitHub-hosted Actions runners (`windows-latest`) are eligible for signing and release publication. Local workstation builds are never signed or published as official releases.
- **Public Verification Gates**: Every build must pass all 4-SDK `ctest` suites, offline determinism/unit tests, Win7/offline PE static import auditing (`tools/audit_pe_imports.py`), and SIMD alignment auditing (`tools/audit_simd_alignment.py`) before packaging.
- **Team Roles**:
  - **Maintainer / Approver**: `nsYW` (repository owner; two-factor authentication enabled on GitHub).
  - **Contributors / Reviewers**: Open to public community review via GitHub Pull Requests, Issues, and transparent Actions build logs.

## Privacy Policy

`HOI4-Perf-Accelerator` runs **100% offline**:
- It collects **zero** user data, analytics, crash telemetry, or identifiers.
- It makes **zero** network connections (enforced in CI via static import auditing).
- Diagnostic logs (`plugins/hoi4_perf_accel.log` and optional benchmark summaries) are written strictly to the local game directory and never transmitted anywhere.
