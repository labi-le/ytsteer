# Common engineering guidelines

> **When to read this:** before writing or reviewing code in any language, and
> before optimizing or evaluating performance.

These rules are language-agnostic. Language packs add the mechanics:

- [Go pack](go/README.md)
- [Rust pack](rust/README.md)
- [C++ pack](cpp/README.md)

The review process itself is in
[`docs/guides/workflow.md`](../guides/workflow.md).

## Correctness first

Make the behavior correct before making it fast. A fast wrong answer is a
defect. When correctness and performance conflict, record the trade and the
reason instead of hiding one behind the other.

Prefer clear, boring code with explicit data flow over clever code. A reader
should be able to follow the order of operations, ownership, and error paths
without simulating the whole program.

## Measure before optimizing

Profile before changing code for speed. State the baseline, the workload, and
what you measured. Optimize the step that dominates the profile, not the one
that looks expensive in the source.

A benchmark that moved is not proof of a regression until the changed code is
shown to run on its path. Use a control run when measurements are noisy. Do not
quote figures from a mutated export as figures about the repository.

Re-measure after the change. If the speedup does not appear in the workload,
reconsider the change rather than keeping complexity for an unmeasured win.

## Memory, allocations, and performance

- Avoid needless allocations and copies. Reuse buffers and views when the
  lifetime permits, and do not copy data only to pass it along.
- Retain only the data you need. Do not keep a large backing buffer alive
  through a small slice or a cached value that no longer needs it.
- Preallocate when the size is known. Build collections with capacity instead
  of relying on repeated growth.
- Keep the storage shape close to the use. Small values can be passed and
  stored by value; large or shared values can be referenced. Choose based on
  measurement and lifetime, not habit.
- On a hot path, an allocation increase is a blocking finding. Justify it and
  have the reviewer accept it, or remove it.
- Do not add caches, synchronization, or lazy initialization without a
  measured problem. They trade correctness risk and maintenance cost for speed.

## Error handling

- Handle errors explicitly. Return, wrap, or convert them at the boundary where
  the caller has enough context to act.
- Do not degrade silently. If a path cannot do what it claims, fail with an
  error that names the reason. A fallback that looks like success but performs
  weaker behavior is a defect.
- Do not panic or abort on input, configuration, or I/O errors in production
  paths. Reserve panics for unreachable invariants, and document the invariant
  where a language allows it.
- Preserve the cause when wrapping an error. Do not discard the original error
  and keep only a message.
- Clean up on every error path. Do not rely on a destructor or deferred cleanup
  alone when the resource crosses an asynchronous or callback boundary.

## Types and construction

- Make invalid states hard to construct. Keep fields private when they must be
  validated, and force construction through a validated constructor.
- Return an error from constructors that can reject input. Do not silently
  clamp, substitute a default, or accept a malformed value.
- Use distinct types for domain concepts that share a primitive representation
  when mixing them is a plausible bug.
- Prefer explicit states to boolean flags with unclear meaning. When a value
  has more than two modes, model the modes so the compiler or reviewer can see
  them.
- Expose the smallest API that serves callers. Do not leak internal types,
  implementation details, or mutable state through a public boundary.
- Keep validation at the system boundary and invariant checks where the state
  is created. Do not scatter defensive checks for states that cannot occur.

## Handling of states

- Handle every case explicitly. Avoid a catch-all wildcard on a closed set when
  a new case should force a compile error or a visible review decision.
- Make exhaustiveness visible. If a language cannot enforce it, test the closed
  set and keep the list in one place.
- Do not silently ignore unrecognized input, unknown enum values, or unexpected
  combinations. Reject them or record a deliberate compatibility rule.
- Name ignored fields or bindings when the name carries information. Avoid a
  bare underscore that hides which value was dropped.

## Concurrency and async

- Make cancellation part of the design. Every operation that can block, wait on
  I/O, or run under a timeout must stop when its context or future is cancelled.
- Propagate cancellation to children and release resources on cancellation and
  on error.
- Do not block an async or event-loop thread with synchronous I/O, sleeps, or
  long CPU work. Move that work off the async path or yield between chunks.
- Do not hold locks across an await point or across a call that can wait. If a
  lock must be held, copy the needed state out and release it before waiting.
- Annotate cancel safety where the language or runtime exposes it, and state
  the reason. An operation is cancel-safe only if cancelling it leaves shared
  state in a defined condition.
- Audit resource cleanup in asynchronous code. Dropping a handle is not a
  reliable commit or rollback boundary; release and clean up explicitly.
- Keep shared state ownership obvious. Do not let two layers mutate the same
  value without a documented rule for who wins.

## Tooling, lints, and tests

- Respect the pinned toolchain and run project commands through the project's
  shell or wrapper.
- Keep formatting, lint, and compile gates green. Do not silence a lint
  globally to fix one site. A local suppression needs a reason.
- Tests verify behavior, not implementation shape. Assert on observable
  results and, where practical, properties such as roundtrips, bounds, and
  rejection of invalid input.
- Do not weaken or delete a test to make a change pass. If a test pinned only
  an incidental detail, delete it and say why instead of re-pinning it.
- Add a regression test for a fixed defect when the suite would not have caught
  it. Confirm the test fails on the unfixed code.
- Isolate tests from real time, network, and shared external state unless the
  test is explicitly an integration or end-to-end test. Document which tier a
  test belongs to.
- Verify the dependency and advisory checks where the project has them. Every
  accepted advisory or suppression states why it does not apply.

## Security

- Never hardcode secrets. Load them from configuration or the environment, and
  avoid printing them in logs, errors, debug output, or command lines.
- Validate external input at the boundary: length, charset, numeric ranges,
  and allowlists. Reject malformed input instead of coercing it.
- Check bounds before indexing or arithmetic that can overflow. Use checked or
  saturating operations where the domain requires them, and document which one
  is correct.
- Do not interpolate untrusted input into queries, commands, paths, templates,
  or protocol headers without the appropriate encoding or parameterization.
- Return errors that help the caller without leaking internals such as stack
  traces, filesystem paths, queries, addresses, or credentials.
- Use cryptographically secure randomness for tokens, nonces, salts, and
  session identifiers. Enable certificate validation and modern protocol
  versions; do not provide an insecure bypass.
- Audit new dependencies: license, source registry, maintenance, and advisory
  status. Do not add a dependency for a small function the standard library
  already provides.
- Log security-relevant events without logging secrets or sensitive payloads.

## Pre-review checklist

Use this before handing off and during review:

- [ ] The compile gate passes and the touched tests pass.
- [ ] Every agreed point is implemented or struck with a recorded ruling.
- [ ] Behavior matches the documentation and comments, or those were updated.
- [ ] Error paths return errors and do not degrade silently.
- [ ] Invalid input and invalid construction are rejected at the boundary.
- [ ] Closed sets and state combinations are handled explicitly.
- [ ] The hot path has no unjustified allocation or copy increase.
- [ ] Performance claims include a measurement on the changed path.
- [ ] Async work propagates cancellation and does not block or hold locks
      across awaits.
- [ ] Tests assert behavior and fail without the fix.
- [ ] Lints and formatting are clean without broad suppressions.
- [ ] No secret, internal detail, or sensitive payload leaks through logs or
      errors.
