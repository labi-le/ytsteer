# Rust Guidelines

> **When to read this:** Read before writing, reviewing, or refactoring Rust code, and before changing a Rust crate's lint, toolchain, or CI configuration. The rules themselves live in [RUST_GUIDELINES.md](RUST_GUIDELINES.md).

## What this covers

[RUST_GUIDELINES.md](RUST_GUIDELINES.md) is a set of default Rust rules: ownership and borrowing, error handling, type safety, performance, async, design patterns, anti-patterns, API design, Clippy and lints, web security, testing, and development tooling. Every rule has a rationale and a code example.

The document tracks upstream stable Rust through 1.98, so version-specific notes say when an API, lint, or language feature became available. Those annotations describe upstream Rust, not what this project's toolchain allows. The project's `rust-version`, toolchain pin, and CI decide what can be used.

Project-specific toolchain, lint levels, CI gates, and crate layout live in the project's `AGENTS.md` and Rust configuration files such as `Cargo.toml`, `clippy.toml`, `rustfmt.toml`, `deny.toml`, and the CI workflows. The guideline gives the default rules; the project files are authoritative where they differ.

## Contents

1. [Ownership and Borrowing](RUST_GUIDELINES.md#1-ownership-and-borrowing)
2. [Error Handling](RUST_GUIDELINES.md#2-error-handling)
3. [Type Safety and Defensive Programming](RUST_GUIDELINES.md#3-type-safety-and-defensive-programming)
4. [Performance](RUST_GUIDELINES.md#4-performance)
5. [Async Rules](RUST_GUIDELINES.md#5-async-rules)
6. [Design Patterns to USE](RUST_GUIDELINES.md#6-design-patterns-to-use)
7. [Anti-Patterns to AVOID](RUST_GUIDELINES.md#7-anti-patterns-to-avoid)
8. [API Design](RUST_GUIDELINES.md#8-api-design)
9. [Clippy and Lints](RUST_GUIDELINES.md#9-clippy-and-lints)
10. [Web Application Security (OWASP)](RUST_GUIDELINES.md#10-web-application-security-owasp)
11. [Quick Reference Checklist](RUST_GUIDELINES.md#11-quick-reference-checklist)
12. [Development Tooling](RUST_GUIDELINES.md#12-development-tooling)
13. [Testing Quality](RUST_GUIDELINES.md#13-testing-quality)

## Related

- [Guidelines overview](../README.md)
- [Common guidelines](../common.md)
- [Workflow guide](../../guides/workflow.md)
