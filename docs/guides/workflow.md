# Review loop

> **When to read this:** before your first edit to production code, to a
> contract (exported API, config key, command-line flag, published output
> shape), or to a document agents act on. `AGENTS.md` carries the rules. This
> file carries the reasoning behind them.

## The loop

Every change of the kind above goes through:

> implement, review (performance and architecture as SEPARATE passes), fix, repeat

The two review passes are separate because they find different defects. A
performance pass asks what the change costs on the paths it touches. An
architecture pass asks whether the change fits the seams around it: callers,
ordering, shared state, and the rest of the package or system. A slice-scoped
reader can approve every line and still miss a contract that breaks across
modules.

## Agreement and scope

Write the numbered agreement before the first edit. It lists every agreed point
and what is explicitly out of scope.

Without that list, "100% of what was agreed" cannot be checked in either
direction. A reviewer can claim a point was agreed; an implementer can claim a
dropped point was never in scope. Neither claim can be disproved. The list also
prevents a review round from spending time proposing redesigns nobody asked for.

## Termination

The loop ends on two conditions, both required:

1. A full round returns zero open findings.
2. Every numbered point is implemented, or struck by an explicit agreement
   recorded in the list.

"The happy path works" is not termination. "Tests pass" is not termination. A
one-line change with an open finding is not done either. Termination conditions
do not relax with diff size.

## Refutation with evidence

A finding may be fixed or refuted. Refutation means showing with evidence that
the finding is wrong: a measurement, a quoted source line, or the behavior the
code actually has. Verify a finding against the code before implementing it.
A wrong finding that gets implemented is a regression the process invited.

When a refutation is disputed, neither side closes the finding alone. The owner
of the numbered list rules and records the ruling there. Strikes are recorded,
not left to disappear, so the agreement distinguishes "every point implemented"
from "every point resolved".

## Mutation and evidence

A green test suite is not evidence that a review happened, and it must never be
reported as a review result. Review earns its cost by trying to break the
change. Mutation is the cheapest way: invert or remove the fix, confirm the new
test fails, restore. A test that stays green under mutation was not testing the
behavior it appears to test.

Mutation must be isolated. Use a `git archive` export under `/tmp`; never mutate
the shared worktree. Concurrent work is normal, and a peer reading the shared
checkout mid-mutation sees a defect that does not exist. The export also makes
the restore check unambiguous. For files not tracked by git, compare against a
pre-mutation copy, because `git diff` cannot show a tracked difference there.
Figures measured in an export describe that export, not the repository.

## Compile before yielding

A half-applied edit is caught by compiling, not by review. Review passes read
the tree and do not execute it. A clobbered file still reads as a file, a
leftover caller still reads as code, and pasted markup can read as an
unterminated string. None of that is visible line by line.

Run the compile gate (`cmake --build --preset release` in this project) and the
touched target's tests before yielding. Discovering a build failure in review costs a
one-line fix; handing over a tree that does not build costs the next agent a
repair cycle reconstructing what the edit meant.

## Performance pass

Measure before optimizing, and measure the changed code on its own path. A
benchmark that moved does not prove a regression until the changed code is
shown to run on that benchmark's path. Changes in binary layout can move
benchmarks that never call the changed function, and `ns/op` is noisy without a
control.

Allocations are the binding constraint on hot paths. An increase in `allocs/op`
or `B/op` is a blocking finding. The change must justify it and the reviewer
must accept it. This is a finding, not an absolute prohibition: a deliberate
trade can be accepted when the reason is recorded.

## Architecture pass

Look at the whole seam, not only the lines in the diff. Parallel fixes can make
every local site correct while leaving a shared contract wrong across modules.
Where parallel work merges, someone must read the merged behavior end to end:
data flow through shared structures, ordering guarantees, error paths, and
ownership of state.

## Comments and docs

Comments and documents are first-class review targets. The recurring defect is
a claim that was true when written and is false now. Code review does not catch
it automatically because nothing compiles against prose, and a document that
survives one cleanup pass can still point at a deleted function or describe
behavior that changed.

Review checks that comments still explain the current code and that every
document the change falsified was updated in the same change. If a guide and
the code disagree, the code is correct and the guide is fixed. Treat a guide
as a surface to repair, never as authority to cite.

## Proportionality

The gate is risk, not diff size. A docs-only or config-only change takes one
pass, and that pass is the architecture pass: a document or key that points at
the wrong seam sends the next agent there, and neither has a hot path.

Do not leave which passes apply to a guess. State them in the agreement. A
small change still has to meet the termination conditions.

## Failure modes this loop exists to catch

- Tests pass while the new behavior never runs, because every test uses an old
  input shape or exercises a different branch.
- A test asserts only a secondary effect, so deleting the primary logic leaves
  the suite green.
- A benchmark moves because of layout noise, not the changed code.
- Every local call site is fixed, but a shared structure keeps the old shape.
- A comment or guide describes a function or behavior that no longer exists.
- A mutation is left behind in a shared checkout and misleads another agent.
- A tree yields without compiling, so review inherits a half-applied edit.
- A finding is accepted without checking the code, and the "fix" removes
  working behavior.
