# Engineering guidelines

> **When to read this:** before adding or changing engineering guidelines, and
> before writing or reviewing code when you need to choose which language pack
> applies.

## Two layers

The guidelines use two layers:

- `common.md` holds rules that apply in any language. Correctness, measurement,
  allocation discipline, error handling, state handling, concurrency, testing,
  and security defaults belong here.
- Language packs in `go/`, `rust/`, and `cpp/` hold language-specific
  mechanics: APIs, idioms, lint configuration, and failure modes tied to that
  language's type system or runtime.

A rule belongs in `common.md` if it can be stated without naming a language
API. A rule belongs in a language pack if following it requires knowing how
that language expresses ownership, errors, types, or concurrency. Do not
duplicate a common rule into a language pack. Link to it and add the
language-specific mechanics.

## Shared section skeleton

Every language pack uses the same section order. A section may be short or
point to common rules, but keep the order so readers can find the same topic in
any pack:

1. Runtime and mental model
2. Error handling
3. Types and API design
4. Memory, allocations, and performance
5. Concurrency and async
6. Tooling and lints
7. Testing and verification
8. Security
9. Pre-review checklist

Each document states its trigger at the top under a `When to read:` heading.

## Language packs

| Pack | Read it when |
|---|---|
| [Go](go/README.md) | writing, reviewing, or optimizing Go code |
| [Rust](rust/README.md) | writing, reviewing, or optimizing Rust code |
| [C++](cpp/README.md) | writing, reviewing, or optimizing C++ code |

## Adding a language pack

To add a language pack:

1. Create `<language>/README.md` with a `When to read:` trigger at the top.
2. Follow the shared section skeleton. Skip a section only when it truly does
   not apply, and say why.
3. Reference `../common.md` for rules that are not language-specific instead of
   repeating them.
4. Describe the project's pinned toolchain and gate commands without
   generalizing them to other projects.
5. Add the pack to the table above.

## Project-specific policy

Keep project-specific policy in `AGENTS.md`. This includes service or tool
names, file layout, owned ports, fixed limits, protocol invariants, and any
rule that holds across every language in the repository. When a project rule is
also a general engineering rule, state the project rule in `AGENTS.md` and keep
the general form here.

## Related documents

- [docs/guides/workflow.md](../guides/workflow.md): the review loop and
  agreement rules that apply to guideline changes too.
- [docs/guidelines/common.md](common.md): the language-agnostic rules.
