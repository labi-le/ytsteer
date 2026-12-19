# C++ guidelines

> **When to read this:** Read before writing, reviewing, or refactoring C++
> code, and before changing the C++ lint, format, sanitizer, or CMake preset
> configuration. The rules live in
> [CPP_GUIDELINES.md](CPP_GUIDELINES.md).

## What this covers

[CPP_GUIDELINES.md](CPP_GUIDELINES.md) is the pack's default safety and
performance reference: ownership and RAII, lifetime rules for references,
pointers, `std::string_view` and `std::span`, deterministic randomness and
preallocated buffers, error handling, types and API design, concurrency and
asynchronous/GPU work, tooling and sanitizer gates, testing, security, and a
pre-review checklist. Every section has a rationale and a C++20/23 example or
explicit rule.

The pack targets deterministic, memory-safe C++20/23 code. It does not replace
the shared rules in [../common.md](../common.md); those apply to every language
and C++-specific mechanics are added here.

## Toolchain and gates

The C++ configuration lives at the repository root:

- `.clang-tidy`: strict `bugprone-*`, `cert-*`, `clang-analyzer-*`,
  `concurrency-*`, `cppcoreguidelines-*`, `modernize-*`, and `performance-*`
  checks with `WarningsAsErrors: '*'` and a small documented exclusion list.
- `.clang-format`: C++20 formatting, 100-column limit, 4-space indent, attach
  braces, left-aligned pointers, sorted includes, LF endings, final newline.
- `CMakePresets.json`: `debug-asan` (ASan + UBSan + LSan), `debug-tsan`
  (TSan), and `release` configure/build/test presets. All presets compile with
  `-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion
  -Wnull-dereference` and `-D_GLIBCXX_ASSERTIONS`, with
  `CMAKE_EXPORT_COMPILE_COMMANDS=ON`.

Run C++ commands with the presets and Clang tools:

```sh
cmake --preset debug-asan
cmake --build --preset debug-asan
ctest --preset debug-asan --output-on-failure

cmake --preset debug-tsan
cmake --build --preset debug-tsan
ctest --preset debug-tsan --output-on-failure

cmake --preset release
cmake --build --preset release
ctest --preset release --output-on-failure

run-clang-tidy -p build/debug-asan -quiet
clang-format --dry-run --Werror <files>
cppcheck --project=build/debug-asan/compile_commands.json \
  --enable=warning,performance,portability \
  --error-exitcode=1 --inline-suppr --suppress=missingIncludeSystem
```

The presets assume Clang/Clang++, CMake 3.25+, Ninja (`clang`, `clang-tools`,
`cmake`, `ninja`), and `cppcheck` on `PATH`. The template's `shell.nix`
currently pins the Go development shell; add these packages to the development
shell of a C++ project so the C++ gates run through `nix-shell` like the other
project commands.

Every C++ change must pass the warning-clean compile and `debug-asan` tests;
changes touching threads, atomics, locks, queues, futures, or shared GPU/CPU
handoff also run `debug-tsan`. Formatting, clang-tidy, and cppcheck are
blocking gates. Local suppressions must name the check and carry a reason;
lifetime, use-after-free, dangling, bounds, null-dereference, and concurrency
checks may not be disabled globally.

## Contents

1. [Runtime and mental model](CPP_GUIDELINES.md#1-runtime-and-mental-model)
2. [Error handling](CPP_GUIDELINES.md#2-error-handling)
3. [Types and API design](CPP_GUIDELINES.md#3-types-and-api-design)
4. [Memory, allocations, and performance](CPP_GUIDELINES.md#4-memory-allocations-and-performance)
5. [Concurrency and async](CPP_GUIDELINES.md#5-concurrency-and-async)
6. [Tooling and lints](CPP_GUIDELINES.md#6-tooling-and-lints)
7. [Testing and verification](CPP_GUIDELINES.md#7-testing-and-verification)
8. [Security](CPP_GUIDELINES.md#8-security)
9. [Pre-review checklist](CPP_GUIDELINES.md#9-pre-review-checklist)

## Related

- [Guidelines overview](../README.md)
- [Common guidelines](../common.md)
- [Workflow guide](../../guides/workflow.md)
