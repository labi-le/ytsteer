# C++ Guidelines

> **When to read this:** Read before writing, reviewing, or refactoring C++ code,
> and before changing the C++ lint, format, sanitizer, or CMake preset
> configuration. The pack index and command gates are in [README.md](README.md).

These rules are the default for C++20/23 code in a project that adopts this
pack. They favor deterministic, memory-safe code over clever code. Where a
project has its own pinned toolchain, flags, or limits, the project's
`AGENTS.md` and configuration files win. This document uses the shared section
order; rules that apply to every language are in
[../common.md](../common.md) and are linked instead of repeated.

---

## 1. Runtime and mental model

### Treat undefined behavior as a defect, not a chance to optimize

C++ has no memory safety by default. Out-of-bounds access, use-after-free,
uninitialized reads, signed integer overflow, invalid downcasts, strict
aliasing violations, and data races are undefined behavior. Once UB is
possible, the compiler may assume it never happens and reorder or remove code
in ways that make the failure disappear while debugging. A sanitizer or
`clang-tidy` finding is a bug report, not a style preference.

- Keep code deterministic: no hidden global state, no time-seeded randomness,
  no dependence on object addresses, allocation order, or thread scheduling.
- Prefer clear, boring code with explicit data flow. A reader should be able
  to follow ownership, lifetime, and error paths without simulating the whole
  program.
- Compile with the warning and sanitizer gates in
  [Section 6](#6-tooling-and-lints). A clean normal build is not evidence of
  memory safety.

### Express ownership in types

- Use `std::unique_ptr<T>` for exclusive heap ownership and
  `std::shared_ptr<T>` only when shared ownership is genuinely required. A
  `shared_ptr` cycle leaks; break it with `std::weak_ptr`.
- Use value semantics for regular data: `std::vector`, `std::string`,
  `std::array`, small structs, and `std::optional`. Owning containers and
  smart pointers own their elements; callers do not manually release them.
- Raw `T*` and `T&` are non-owning borrows. They are valid only for the
  current call or for the documented lifetime of the borrowed owner. Never
  own through a raw pointer. Never call bare `new`, `delete`, `malloc`,
  `free`, or `alloca`. Never store an owning raw pointer as a member.
- Wrap every non-memory resource in RAII: memory, file descriptors, sockets,
  locks, threads, GPU/HIP handles, and C library objects. Use
  `std::unique_ptr<T, Deleter>` or a small RAII wrapper with a `noexcept`
  destructor. Do not manually release resources on every error branch.
- Prefer the rule of zero. When a type owns a resource or defines a
  destructor, define or explicitly default all five special members
  consistently (destructor, copy constructor, copy assignment, move
  constructor, move assignment). Move operations on a type that owns a
  resource are `noexcept` and leave the source valid but empty.
- Value-initialize state: `T value{};`, `std::array<T, N> buffer{};`, and
  member initializers. Do not read uninitialized storage.
- Do not type-pun through unions or pointer casts. Use `std::bit_cast` for
  object-representation conversions and `std::memcpy` for raw byte copies
  between trivially copyable types.

### Lifetimes are the dominant failure mode

- An object outlives its scope only through RAII ownership. A reference,
  pointer, iterator, `std::string_view`, or `std::span` must never outlive the
  storage it refers to.
- Never return a reference, pointer, view, or iterator to a local variable, a
  temporary, or a function parameter passed by value.
- Mark functions that return a view into an argument with
  `[[clang::lifetimebound]]` where the toolchain supports it, and state the
  lifetime contract in the API name or documentation.
- Treat `std::move` as a borrow-transfer for the current expression only:
  after a move, the source is valid but unspecified. Do not use the old value
  except to assign to it or destroy it.
- Avoid lifetime-extending temporaries. A `const T&` local lifetime-extends
  only direct temporary bindings, not returned references or view members.

### Integer arithmetic

- Signed overflow is UB; unsigned overflow wraps and silently hides
  underflow. Check before subtracting, multiplying, or converting sizes and
  offsets.
- Keep signed and unsigned values separate. `-Wconversion` and
  `-Wsign-conversion` are on for a reason; make every narrowing conversion
  explicit and range-checked.
- Use `std::cmp_less`, `std::in_range`, or a small checked-cast helper rather
  than casting an unchecked value to a smaller or signed type.

---

## 2. Error handling

- Use `std::optional<T>` for absence, `std::expected<T, E>` (C++23) or a
  typed result/variant for expected failures, and exceptions for constructor
  failures and invariants that cannot be handled locally.
- Do not use exceptions for control flow on a hot path. Do not abort, call
  `std::exit`, or let an exception escape across a C ABI, GPU callback,
  destructor, or thread boundary. Convert failures to a return status before
  the boundary.
- Validate input at the boundary while the caller still has context to act.
  Reject malformed values instead of clamping, substituting a default, or
  accepting a partially valid value.
- Do not ignore fallible results. Mark pure and fallible APIs `[[nodiscard]]`,
  and check every I/O, allocation, parser, and driver call. A `void` cast is
  not an error-handling strategy.
- Check container bounds before indexing. Use `.at()` or an explicit check for
  externally supplied or derived indices; `operator[]` is allowed only where a
  nearby invariant proves the index in range. Check `empty()` before
  `front()`, `back()`, `data()` dereference, and non-empty `span` use.
- Keep `assert` for internal invariants that cannot be violated by valid
  callers. It is compiled out under `NDEBUG`, so it must never validate input
  or perform side effects. Reserve `std::terminate` and `std::abort` for
  unreachable invariants, never for bad user input.
- Preserve the cause when returning or wrapping errors. Do not log and
  continue as if the operation succeeded.
- Clean up through RAII on every error path. Do not rely on a manual cleanup
  label for C++ resources; a small RAII guard is clearer and exception-safe.

---

## 3. Types and API design

- Prefer `enum class` over unscoped enums. Switch over closed sets explicitly
  and reject unknown values at boundaries; do not let a cast turn an unknown
  integer into a valid-looking enum.
- Make invalid states hard to construct: private members, validated
  constructors that return an error or throw on violation, strong wrapper
  types, and `explicit` single-argument constructors.
- Mark every overriding function `override`, use `final` where the type is not
  designed for inheritance, and make polymorphic base destructors virtual
  (`= default`). Avoid multiple inheritance except for interface mixins.
- Keep const correctness: const methods, `const` references, and `constexpr`
  where possible. Use `const_cast` only at a documented C API boundary that
  does not mutate through the pointer. Guard `mutable` members with the same
  synchronization rules as any other shared state.
- Pass cheap values by value (`int`, pointers, small trivially copyable
  structs, `std::string_view`). Pass read-only non-trivial objects as
  `const T&`, read-only contiguous buffers as `std::span<const T>`, and string
  arguments as `std::string_view` when the callee does not retain them. Pass
  mutable buffers as `std::span<T>`.
- For sink parameters, take by value and move into the member, or take
  `T&&` when the transfer contract is explicit. Do not take `const T&` and
  then copy into a member when the caller is already giving up ownership.
- Never store a `std::string_view`, `std::span`, raw pointer, or iterator as a
  member unless the owner's lifetime is documented and guaranteed to exceed
  the member's. Prefer storing owned `std::string`, `std::vector`, or a small
  owning handle. Avoid reference data members entirely; they prevent
  assignment and make lifetime bugs easy to introduce.
- A `std::string_view` must not be constructed from a temporary string or a
  `std::string` that is later mutated, reallocated, or destroyed. A view is
  safe to pass for the duration of a call only when the backing string
  outlives that call. The same rules apply to `std::span` over a `std::vector`:
  any reallocation invalidates the span, and every element access must remain
  in bounds.
- Return values by value when ownership transfers, relying on copy elision and
  moves. Mark view-returning functions with the lifetime contract; never
  return a view into a temporary or a container that dies before the caller
  uses the view.
- Avoid `auto` when it hides signedness, a narrowing conversion, or the shape
  of a public API. `static_cast` is the normal cast; `reinterpret_cast` is
  confined to hardware or C ABI boundaries with alignment and aliasing
  proven, and C-style casts are forbidden.
- Use `std::array` for fixed-size storage and `std::vector` for dynamic
  storage. Do not use C arrays or variable-length arrays. Use
  `std::optional<T&>` alternatives such as pointers with a documented
  non-owning contract; do not invent nullable owning raw pointers.

---

## 4. Memory, allocations, and performance

- Preallocate when size is known: `reserve()` before filling, fixed
  `std::array` or one pre-sized `std::vector`, and output `std::span<T>`
  parameters instead of allocating a new vector per call. Steady-state audio,
  rendering, inference, or packet loops should perform no heap allocation per
  iteration.
- Reuse buffers across iterations. Allocate scratch space once per worker or
  pipeline stage, keep ownership at the top of the scope, and pass views
  downward. Do not hide allocations in callbacks or per-frame helpers.
- Avoid needless copies. Pass views for read-only input, move containers when
  transferring ownership, and `reserve()` before building strings or vectors.
  Measure before optimizing; profile the actual hot path instead of guessing.
- Do not keep a small sub-slice or view alive when it retains a large backing
  buffer. Copy the needed elements into their own storage when a small result
  must outlive the source.
- For asynchronous or GPU work (threads, streams, HIP/CUDA/OpenCL), host and
  device buffers must stay alive and unmodified until the operation completes.
  Use RAII owning handles for device memory and streams. Synchronize on the
  stream or event before freeing, reallocating, or reusing a buffer. Never pass
  a `std::span`, `std::string_view`, or raw pointer into asynchronous work
  unless the backing storage is guaranteed to outlive the task. Check every
  device API status and handle failure before continuing.
- Keep data layout cache-friendly and contiguous by default. Prefer
  `std::vector` and `std::array` over node-based containers on hot paths, and
  consider structure-of-arrays layouts only when a profile shows a benefit.
  Avoid `std::vector<bool>` for real storage; it is not a contiguous container
  of `bool`.
- Do not add a cache, pool, synchronization primitive, or lazy initialization
  without a measured problem. Complexity added for an unmeasured win is a
  liability.

### Deterministic randomness

- Never use `std::rand`, `rand`, `random`, `srand`, or time-seeded global
  state. Global RNG state is nondeterministic across threads and tests and is
  not a security boundary.
- For reproducible behavior, own an explicit engine instance
  (`std::mt19937_64` or a project-defined deterministic generator) and seed it
  from a recorded constant, configuration value, or injected seed. Pass the
  engine explicitly; do not share one engine between threads without
  synchronization. For parallel deterministic runs, use a per-worker engine
  seeded from the run seed and worker index.
- State the sampling algorithm when results must match across platforms or
  standard-library versions. `std::uniform_int_distribution` and
  `std::shuffle` are not guaranteed to produce identical sequences across
  libstdc++/libc++ versions. For reproducible streams, implement documented
  rejection sampling over raw engine output and handle the modulo-bias ranges
  explicitly. Never use `rng() % range`; that introduces modulo bias.
- For tokens, nonces, salts, keys, and session identifiers, use the operating
  system CSPRNG (`getrandom` or `/dev/urandom` with an RAII file descriptor)
  or an audited cryptographic library. Do not seed a PRNG with time, a PID, an
  address, or `std::random_device` assumptions; `std::random_device` is not
  guaranteed to be a CSPRNG on every platform.
- Tests must use fixed seeds, reset RNG state between runs, and assert on
  recorded vectors where the algorithm is part of the contract. Never depend
  on an unseeded time source in tests or library code.

---

## 5. Concurrency and async

- Prefer `std::jthread` (C++20) for threads that own a stop token, or own a
  `std::thread` in an RAII guard that joins. A joinable `std::thread` destroyed
  without `join()` or `detach()` calls `std::terminate`. Never detach a thread
  that references shared state or needs shutdown coordination.
- Propagate cancellation through `std::stop_token`, an atomic flag, or a
  documented cancellation mechanism. Every blocking wait, queue, or worker
  loop must observe cancellation and stop promptly. Join all workers before
  destroying state they reference.
- A data race is undefined behavior. Shared mutable state must be owned by one
  thread, protected by a mutex, or accessed through atomics with a documented
  synchronization rule. Immutable-after-publication data is safe only when the
  publication itself is synchronized. `volatile` is not synchronization.
- Never lock or unlock manually. Use `std::lock_guard`, `std::unique_lock`, or
  `std::scoped_lock`. When multiple locks are needed, use `std::scoped_lock`
  or a documented global lock order. Never hold a lock across a condition
  variable wait (use `unique_lock` and `wait`), across I/O, across a GPU
  synchronization point, or across a user callback that may reenter and lock
  again. Prefer a message queue or single owner over a recursive mutex.
- Condition variables always wait in a predicate loop that also checks the
  stop condition, and the predicate is updated while holding the same mutex.
  Handle spurious wakeups explicitly.
- Use `std::atomic<T>` with `std::memory_order_seq_cst` by default. Relaxed,
  acquire, and release orders require a documented invariant and a TSan run;
  they are not a performance knob to try speculatively. Atomics do not make
  multi-step operations atomic: use compare-exchange loops correctly or hold a
  mutex. Do not spin without yielding or a stop check.
- For `std::async` and futures, keep the future alive, call `.get()` or handle
  its error, and remember that destroying a `std::future` from
  `std::launch::async` may block. Do not capture references or views into
  asynchronous lambdas unless the task is joined before the referenced state
  dies. Prefer explicit thread ownership over detached tasks.
- For GPU and other asynchronous APIs, define buffer ownership and
  synchronization at the boundary: who allocates, who waits, and when memory
  can be reused. Do not block on a device while holding a mutex. Check every
  asynchronous return status, and use RAII for streams, events, and device
  allocations.
- Keep parallel computation deterministic where results depend on it. Fix
  partition sizes and reduction order, merge thread-local results in a defined
  order, and avoid floating-point reductions whose order changes with thread
  count unless the variation is documented and tested. TSan verifies
  synchronization, not reproducibility; test both.

---

## 6. Tooling and lints

### Compiler flags

The CMake presets set the baseline warning gate:

```sh
-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion -Wnull-dereference
```

They also define `-D_GLIBCXX_ASSERTIONS` so libstdc++ container bounds and
precondition checks are active in release builds, plus
`-Wformat=2 -Wimplicit-fallthrough -Wundef`. Do not remove a warning flag or
add `-Wno-*` globally to make a change compile; fix the code or scope a
suppression with a reviewed reason. `-Werror` is part of every preset. Do not
disable `_GLIBCXX_ASSERTIONS` in the release preset.

### CMake presets and sanitizers

`CMakePresets.json` defines three configure/build/test presets:

| Preset | Purpose | Sanitizer flags | Runtime environment |
|---|---|---|---|
| `debug-asan` | Lifetime, bounds, UB, and leak checks | `-fsanitize=address,undefined,leak,pointer-compare,pointer-subtract -fno-omit-frame-pointer -fno-sanitize-recover=all` | `ASAN_OPTIONS=detect_stack_use_after_return=1:detect_invalid_pointer_pairs=2:strict_string_checks=1`, `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`, `LSAN_OPTIONS=detect_leaks=1` |
| `debug-tsan` | Data races and deadlocks | `-fsanitize=thread -fno-omit-frame-pointer -fno-sanitize-recover=all` | `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1` |
| `release` | Optimized build with `_GLIBCXX_ASSERTIONS` | none | none |

Run the gates with explicit presets:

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
```

ASan/UBSan/LSan and TSan are mutually exclusive builds; never combine their
flags. `debug-asan` is the default test preset for every C++ change.
`debug-tsan` is required for any change that touches threads, atomics, locks,
queues, futures, or shared GPU/CPU handoffs. Run the release preset for
optimized-specific behavior and benchmarks. Sanitizer findings are blockers,
including leaks and recoverable UB; `-fno-sanitize-recover=all` makes them
abort rather than continue.

The pointer-pair options in `ASAN_OPTIONS` take effect because `debug-asan`
also compiles with `-fsanitize=pointer-compare,pointer-subtract`. Do not add
sanitizer suppressions globally; if an external library triggers a finding,
isolate the boundary and record the reason in the project's policy before
using a scoped suppression.

### clang-tidy

The repository's `.clang-tidy` enables `bugprone-*`, `cert-*`,
`clang-analyzer-*`, `concurrency-*`, `cppcoreguidelines-*`, `modernize-*`,
and `performance-*`, plus selected `misc-*` safety checks. It sets
`WarningsAsErrors: '*'`, checks project headers with `HeaderFilterRegex: '.*'`,
and reads formatting from `.clang-format`. `CMakePresets.json` exports
`compile_commands.json` in every build directory.

```sh
run-clang-tidy -p build/debug-asan -quiet
```

If `run-clang-tidy` is not available, run `clang-tidy -p build/debug-asan`
against the changed translation units. Findings are build failures, including
in headers included by project code. Review any `-fix` changes; do not run a
bulk autofix and commit unreviewed edits.

The configuration excludes a small, documented set of noisy or conflicting
checks:

- `modernize-use-trailing-return-type`: style preference that conflicts with
  the repository's left-to-right declaration formatting; it is not a safety
  rule.
- `cppcoreguidelines-avoid-magic-numbers`: subjective style. Use named
  constants in review; bounds and conversion checks still cover correctness.
- `cppcoreguidelines-pro-bounds-pointer-arithmetic`: raw pointer arithmetic
  remains necessary inside `std::span` wrappers, C/HIP APIs, and contiguous
  memory adapters. The other bounds checks, `_GLIBCXX_ASSERTIONS`, and the
  sanitizer presets remain enabled; pointer arithmetic outside a documented
  wrapper is a review finding.
- `bugprone-easily-swappable-parameters`: heuristic that flags unrelated
  same-typed parameters. Strong domain types and conversion warnings catch the
  real mistakes without constraining every API.
- `cppcoreguidelines-avoid-do-while`: style only; C interop and macro patterns
  legitimately use `do-while`.
- `modernize-avoid-c-arrays`: duplicate of
  `cppcoreguidelines-avoid-c-arrays`, which stays enabled.

Local suppressions must name the check and state the reason:
`// NOLINT(check-name): reason` or
`// NOLINTNEXTLINE(check-a, check-b): reason`. A bare `NOLINT` or a
file-level disable is not accepted. Never suppress lifetime, use-after-free,
dangling, bounds, null-dereference, or concurrency checks globally; fix the
code or isolate the boundary. Do not weaken the check families above to make
one site pass.

### cppcheck

Run cppcheck from the compile database with the warning, performance, and
portability groups enabled and a non-zero exit code on findings:

```sh
cppcheck --project=build/debug-asan/compile_commands.json \
  --enable=warning,performance,portability \
  --error-exitcode=1 --inline-suppr --suppress=missingIncludeSystem
```

`missingIncludeSystem` only silences absent third-party include paths; it is
not a safety suppression. Inline suppressions use
`// cppcheck-suppress <id>` with a rationale in the surrounding review
discussion, and must name the specific check. Never use `--suppress=*` or
disable a whole diagnostic id project-wide. Cppcheck complements the sanitizer
and clang-tidy gates; it does not replace either.

### clang-format

`.clang-format` is the single source of truth for C++ formatting (C++20,
100-column limit, 4-space indent, attach braces, left-aligned pointers, sorted
includes, LF endings, final newline). Check it without rewriting first:

```sh
clang-format --dry-run --Werror <files>
```

Formatting-only edits stay separate from behavior changes when a diff would
otherwise obscure review. Do not wrap code in `clang-format off/on` except
for a narrow generated or ABI-layout region with a reason. The format gate is
part of the C++ check for every change.

### Toolchain expectations

The C++ presets assume a current Clang (`clang`, `clang++`), CMake 3.25+ with
Ninja, `clang-tidy`/`clang-format` from `clang-tools`, and `cppcheck` on
`PATH`. The template's `shell.nix` currently pins the Go development shell;
add these C++ tools to the development shell of a C++ project so C++ gates
run through `nix-shell` like the Go targets. Do not run bare tools from a
different unpinned installation when a project shell provides them.

---

## 7. Testing and verification

- Keep tests in sibling files beside the implementation. For `foo.cpp`, use
  `foo_test.cpp` for unit tests and `foo_<tier>_test.cpp` for other tiers,
  including `foo_integration_test.cpp` and `foo_e2e_test.cpp`. Do not define
  tests in implementation files or collect them in a separate `tests/`
  directory.
- Gate integration, e2e and other non-default tiers so they do not run with
  the default unit-test command. Document the command for each tier so
  contributors and agents know which tests they can run autonomously and which
  require human-assisted setup.
- The compile gate is a warning-free build under the project presets. The
  behavior gate is the test suite under `debug-asan` with zero sanitizer
  findings, including leaks.
- Every behavior change gets a targeted test. Fixes get a regression test that
  fails on the unfixed code and passes after the fix; confirm the mutation in
  an isolated export, never in the shared worktree.
- Test observable behavior: values, bounds, error returns, cleanup, and
  round-trips. Tests for lifetime bugs must run under `debug-asan`; tests for
  races must run under `debug-tsan`. A test cannot prove memory safety without
  the sanitizer build.
- Cover boundaries explicitly: empty input, one element, maximum supported
  size, overflow-adjacent sizes, malformed lengths, invalid enum values,
  self-assignment, moved-from state only where the contract defines it, and
  every error return path.
- Test that resources are released on failure paths (file descriptors, device
  handles, allocations) and that custom RAII deleters run exactly once. Verify
  asynchronous operations wait before buffer reuse or free under ASan and
  TSan as applicable.
- Keep tests deterministic: fixed seeds, no wall-clock or network dependence
  unless explicitly an integration test, and isolated shared state. Assert on
  recorded RNG vectors when cross-platform reproducibility is part of the
  contract.
- Do not weaken, skip, or delete a test to make a change pass. If a test pins
  only an incidental implementation detail, remove it deliberately and say
  why; do not re-pin it to the new incidental value.
- For optimization changes, measure before and after on the changed path with
  a control run. Report allocation counts and timings with compiler, flags,
  and hardware. A benchmark movement on an unrelated path is not evidence.

---

## 8. Security

These build on the shared rules in [../common.md](../common.md). C++-specific
mechanics:

- Validate untrusted lengths and counts against a hard maximum before
  allocation or indexing. Compute allocation sizes with overflow checks, for
  example reject when `count > max_size / sizeof(T)` before multiplying.
  Check `offset <= size` before computing `size - offset` so unsigned
  subtraction cannot underflow.
- Reject impossible dimensions and zero-sized allocations early, and handle
  allocation failure at the boundary without continuing on a null pointer.
- Do not use `strcpy`, `strcat`, `sprintf`, `gets`, `scanf`-family functions on
  untrusted input, or `atoi`. Prefer ownership-aware C++ strings and spans, and
  never pass untrusted text as a format string. Use explicit lengths for C
  APIs and check the result length.
- Do not cast untrusted bytes directly into a struct or enum through
  `reinterpret_cast`. Validate the byte length and field ranges first; use
  `std::bit_cast` only with a trivially copyable type of exactly the expected
  size and no padding ambiguity. Validate enum integer values before casting.
- Use constant-time comparison for secrets, MACs, and tokens from an audited
  library or an explicit non-early-exit loop. Do not print secrets, raw keys,
  tokens, or sensitive buffers in logs, exceptions, error messages, or debug
  output. Error text must not expose internal paths, queries, addresses, or
  stack traces.
- Wipe secret buffers with a non-elidable routine (`explicit_bzero` or an
  audited cryptographic wipe) before releasing them; plain `std::fill` or
  `memset` can be optimized away. Keep secrets in RAII buffers whose
  destructor wipes and frees them.
- Use the OS CSPRNG for tokens, nonces, salts, and session identifiers; never
  a seeded PRNG, time, PID, or address. Enable certificate validation and
  modern TLS versions in client code; do not implement a bypass.
- Audit every new dependency for license, source, maintenance, and advisories.
  Do not add a dependency for a small helper the standard library provides.
- Reject untrusted input with an error status rather than aborting the process;
  a crash on attacker-controlled input is a denial-of-service defect.

---

## 9. Pre-review checklist

Use this before handing off and during review:

- [ ] Ownership is expressed with values, containers, and RAII; no owning raw
      pointers, no raw `new`/`delete`/`malloc`/`free`, no manual release paths.
- [ ] No returned or stored `std::string_view`/`std::span`/reference/iterator
      can dangle; views never outlive backing storage or cross async/GPU
      boundaries without ownership; no views into temporaries.
- [ ] External and derived indices are bounds-checked; size and offset
      arithmetic is overflow-checked; no unchecked narrowing or sign change.
- [ ] RNG is an explicit, seeded engine instance with no global state, no
      modulo bias, and documented sampling when reproducibility matters;
      security tokens use the OS CSPRNG.
- [ ] Hot loops preallocate and reuse buffers; allocation or copy increases are
      justified by measurement; no large backing buffer is retained by a small
      view.
- [ ] Errors are returned, checked, and propagated with the cause; no
      exceptions escape C ABI, destructor, thread, or GPU callback boundaries;
      bad input never aborts the process.
- [ ] Threads are joined and cancellable; shared state is protected or owned;
      locks use RAII and are never held across blocking/GPU waits; predicates
      handle spurious wakeups; atomic memory orders are justified.
- [ ] Asynchronous host/device buffer lifetimes and synchronization are
      explicit; device API status is checked before reuse or free.
- [ ] Build is warning-free under the preset flags and `-D_GLIBCXX_ASSERTIONS`;
      `debug-asan` tests pass with zero findings; `debug-tsan` runs for
      concurrency changes; `release` is tested when behavior or performance
      changes.
- [ ] `clang-format --dry-run --Werror`, `.clang-tidy` (with
      `WarningsAsErrors: '*'`), and the cppcheck gate are clean. Any `NOLINT` or
      `cppcheck-suppress` names a specific check and carries a reason; no
      global suppression weakens lifetime, bounds, null, or concurrency checks.
- [ ] Tests are deterministic, cover boundaries and error paths, fail without
      the fix, and assert behavior rather than implementation shape.
- [ ] Security review covers bounds/overflow, unsafe string or C APIs, integer
      and byte conversions, secret wiping, secret-free logs/errors, and CSPRNG
      use.
- [ ] Documentation and comments that the change falsified were updated in the
      same change; the review loop in `docs/guides/workflow.md` is complete.
