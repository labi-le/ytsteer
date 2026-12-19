# Agent instructions

Repository overview, setup, and Make targets are in [README.md](README.md).

## Running commands

Run every project command through `nix-shell --run "..."`. The toolchain (Go,
linters, test tools) is pinned in `shell.nix`; invoking tools directly may use a
different version or fail.

The compile gate is `go build ./...`. A tree that does not compile is not
ready to hand off.

```bash
nix-shell --run "go build ./..."
nix-shell --run "make test"
nix-shell --run "go test ./path/to/pkg"
nix-shell --run "make race"
nix-shell --run "make fmt-check"
nix-shell --run "make lint"
nix-shell --run "make check"
```

While iterating, run the smallest useful check: targeted `go test` on the
packages you touched plus the relevant make target. Run the full `make check`
once before finishing.

Do not run bare `make`. The default Make target is `run`, so bare `make`
builds the program and starts it in the foreground. Use an explicit target
from the list above instead.

## Workflow

Every change to production code, to a contract (exported API, config key,
command-line flag, published output shape), or to a document agents act on
(`AGENTS.md`, the guides in `docs/`) goes through:

> implement, review (performance and architecture as SEPARATE passes), fix, repeat

- Write a numbered agreement before the first edit. State every agreed point
  and what is explicitly out of scope. A point is resolved when it is
  implemented or struck by a recorded ruling.
- The loop ends only when a full round returns zero open findings and every
  numbered point is resolved. Passing tests alone do not satisfy this.
- A finding may be refuted with evidence. Verify it against the code before
  implementing it. If a refutation is disputed, the owner of the numbered list
  decides and records the ruling.
- Green tests are not review evidence. Review tries to break the change, and
  mutation is expected: revert the fix, confirm the new test fails, restore.
- Mutation happens in a `git archive` export under `/tmp`, never in the shared
  worktree. Concurrent agents are normal, and a deliberately wrong tree in the
  shared checkout misleads them. For untracked files, compare against a
  pre-mutation copy because `git diff` has nothing to show.
- Scale the review to risk. A docs-only or config-only change takes one pass,
  the architecture one. The termination conditions never relax.
- Allocations are blocking findings for hot-path changes. An `allocs/op` or
  `B/op` increase must be justified by the change and accepted by the reviewer.
- Comments and documentation are first-class review targets. A review that
  approves code but ignores stale comments or docs its change falsified is not
  finished.
- A guide is a surface to fix, not a source to cite. Code is the ground truth.
  Update the guide your change falsified in the same change.
- Behavior changes need targeted tests. When the change affects the built
  artifact, run that artifact (binary, command, or entrypoint) and confirm the
  new behavior end to end. Tests assert behavior; never weaken, skip, or delete
  a test just to get the change green.
- When parallel agents share the worktree, defer full builds (`make build`,
  `make check`) until your change is ready. Incremental compiles and targeted
  tests are enough mid-flight and avoid racing on the build directory.

Read [docs/guides/workflow.md](docs/guides/workflow.md) before your first edit.
It explains why each rule exists and the failure modes it prevents.

## Code conventions

- Comments explain why, not what. Write one only for rationale, tradeoffs,
  non-obvious invariants, ordering, locking, concurrency rules, units, edge-case
  semantics, or external behavior. Self-explanatory code needs no comment.
- Update or delete stale comments and docs in the same change that makes them
  wrong. A stale comment is worse than none.
- Commits use `COMPONENT: imperative description`: one line, at most 70
  characters, no body, no trailers.
- Code, comments, docs, and commit messages are in English.

Project-specific policy belongs in Project invariants below. Shared guides are
language-general and describe defaults; do not put repository names, paths, or
limits there. `init-template` runs only once on a fresh template checkout, so
do not rerun it after personalizing the repository.

## Guides, read on demand

`AGENTS.md` carries only what applies to every task. Each guide states its
trigger at the top. Load a guide when its trigger fires.

| Guide | Read it when |
|---|---|
| [docs/guides/workflow.md](docs/guides/workflow.md) | before your first edit to production code, a contract, or a document agents act on |
| [docs/guidelines/README.md](docs/guidelines/README.md) | before adding or changing engineering guidelines, or choosing which language pack applies |
| [docs/guidelines/go/README.md](docs/guidelines/go/README.md) | writing, reviewing, or optimizing Go code; load `docs/guidelines/go/optimization/` for hot paths, benchmarks, GC, or allocation work |
| [docs/guidelines/rust/README.md](docs/guidelines/rust/README.md) | writing, reviewing, or optimizing Rust code |
| [docs/guidelines/cpp/README.md](docs/guidelines/cpp/README.md) | writing, reviewing, or optimizing C++ code, or changing the C++ lint, formatting, or sanitizer presets |

Use [docs/guidelines/README.md](docs/guidelines/README.md) to select the
language pack for the code you are changing and to decide whether a rule
belongs in the shared guides or a pack.

## Project invariants

This template has no project-specific invariants yet. Replace this placeholder
with a short bulleted list of rules that hold everywhere, including in code
nobody is currently touching. Each invariant should be concrete enough to
check. Typical shapes are fixed limits and constants (buffer sizes, timeouts,
retry counts), ordering and state rules (initialization order, lock ordering,
ownership), and external protocols or formats (wire layout, file paths,
command-line contracts). An invariant that does not fit a language pack belongs
in this section, not in the shared guides. Keep it project-specific: names,
paths, limits, protocols, and policy that only this project owns.
