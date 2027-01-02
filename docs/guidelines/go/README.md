# Go guidelines

## When to read

Read this when writing, reviewing or optimizing Go code in this repository. Load the
numbered files under `optimization/` when a change touches a hot path, adds or edits
benchmarks, or changes memory use.

## Scope

The files under `optimization/` are a Go runtime and performance reference. They explain
how the GC, allocator, compiler and standard library behave, and which techniques reduce
cost. They are not a complete Go style guide. Naming, error handling, package layout and
other day-to-day conventions come from the shared guidelines in [`../README.md`](../README.md),
[`../common.md`](../common.md), and the project's own rules.

Project-specific rules belong in the project's `AGENTS.md`. If the reference docs here
conflict with a project rule, the project rule wins.

## Optimization reference

| # | Topic | Load when |
|---|---|---|
| 01 | [GC optimization](optimization/01-gc-optimization.md) | Tuning `GOGC`, `GOMEMLIMIT` or GC CPU in a service or container, or evaluating Green Tea GC. |
| 02 | [Allocation reduction](optimization/02-allocation-reduction.md) | Reducing heap allocations through escape analysis, value receivers, preallocation, slicing and `sync.Pool`. |
| 03 | [Profile-guided optimization](optimization/03-pgo-profile-guided-optimization.md) | Collecting and committing `default.pgo`, or evaluating PGO's effect on inlining and allocations. |
| 04 | [Maps and slices](optimization/04-maps-and-slices.md) | Working with slice capacity, backing-array retention, `slices` helpers, or the Go 1.24 Swiss Table maps. |
| 05 | [Profiling and benchmarking](optimization/05-profiling-and-benchmarking.md) | Writing `testing.B.Loop` benchmarks, collecting CPU or heap profiles, comparing with `benchstat`, or reading execution traces. |
| 06 | [Runtime optimizations](optimization/06-runtime-optimizations.md) | Reasoning about defer cost, scheduler, timers, `runtime/metrics`, `GOMAXPROCS` or runtime version improvements. |
| 07 | [unique, weak and cleanups](optimization/07-unique-weak-cleanups.md) | Interning values with `unique.Make`, using `weak.Pointer` in caches, or replacing `SetFinalizer` with `runtime.AddCleanup`. |
| 08 | [Advanced allocation minimization](optimization/08-advanced-allocation-minimization.md) | Packing storage, reducing closure captures, shrinking long-lived slices or maps, or avoiding interface boxing. |
| 09 | [Zero-copy, alignment and preallocation](optimization/09-zero-copy-struct-alignment.md) | Slicing without copying, ordering struct fields to reduce padding, or preallocating large slices and maps. |
| 10 | [Networking and compiler flags](optimization/10-networking-and-compiler-flags.md) | Tuning `net/http` transports and connection pools, socket options, DNS or TLS, or inspecting compiler decisions with `-gcflags`. |

## Go baseline rules

- Run Go commands through `nix-shell` so the toolchain comes from `shell.nix` and matches
  CI. Running bare `go`, `golangci-lint` or `make` can pick up different versions.
- The compile gate is `nix-shell --run "go build ./..."`. A tree that does not build is not
  done.
- Use the project's Make targets for formatting, linting, tests and race checks, for example
  `make fmt`, `make lint`, `make tests` and `make race`. Do not run bare `make` when the
  default target starts the service.
- Verify concurrency changes with the race detector through `make race`.
- Comments explain why: rationale, invariants, ordering, units and non-obvious semantics.
  Do not restate the code, and update or delete a comment when the code changes.
- Measure before optimizing. Use benchmarks with `-benchmem` and pprof or heap profiles to
  locate allocation and CPU cost.
- Write benchmarks with `testing.B.Loop` on Go 1.24+ so setup and cleanup are excluded and
  the compiler cannot eliminate the measured work.
- Treat an `allocs/op` or `B/op` increase as a review finding. It must be justified and
  accepted, not waived because the diff looks small.
- Preallocate when the size is known: `make([]T, 0, n)` for slices and `make(map[K]V, n)`
  for maps.
- Do not keep a small sub-slice of a large backing array alive. Copy the needed elements
  with `slices.Clone` or `append([]T(nil), s...)`.
- Prefer the `slices` and `maps` standard library helpers over hand-written loops where they
  keep the code clearer.
- Use modern Go features documented in the reference when the project's Go version supports
  them: `testing.B.Loop`, Swiss Table maps, `slices.Delete` and friends zeroing removed
  elements, `clear`, `unique.Make`, `weak.Pointer`, `runtime.AddCleanup`, PGO with
  `default.pgo`, and container-aware `GOMAXPROCS`.
- Keep tests in sibling files beside the implementation. For `foo.go`, use `foo_test.go`
  for unit tests and `foo_<tier>_test.go` for other tiers, including
  `foo_integration_test.go` and `foo_e2e_test.go`. The final `_test.go` suffix is required
  by `go test`. Do not define tests in implementation files or collect them in a separate
  `tests/` directory.
- Gate integration, e2e and other non-default tiers so they do not run with the default
  unit-test command. Document the command for each tier so contributors and agents know
  which tests they can run autonomously and which require human-assisted setup.

## Related documents

- [Shared guidelines](../README.md)
- [Common conventions](../common.md)
- [Review workflow](../../guides/workflow.md)
