# 08. Advanced Allocation Minimization

Complex structures and hot paths are the main sources of unnecessary allocations.
This document covers non-trivial optimization techniques.

## 1. Storage Packing

Structures with multiple pointers (`*B`, `*C`, `*D`) produce N+1 allocations.
**Storage packing** reduces this to a single one:

```go
type A struct { b *B; c *C; d *D }
// 5 allocations (A, B, C, D, D.C) → 1 allocation
s := &struct {
    A; _b B; _c C; _d D; _d_c C
}{}
a := &s.A
a.b = &s._b; a.c = &s._c; a.d = &s._d; a.d.c = &s._d_c
```

**Pros**: Better locality, fewer allocations, cache-friendly.
**Cons**: Loss of runtime flexibility, shared field lifetimes, byte size does not decrease.
**Use only when there's measurable benefit**.

## 2. Closure Capture Optimization

A closure capturing N variables often produces N+1 allocations when it escapes. This is an implementation observation, not a language guarantee, so measure your case.
Grouping captured variables into a struct can reduce that to 2 allocations (closure + struct) regardless of field count:

```go
// Often 3 allocations → 2 allocations when the closure escapes
go func() { doSomething(a, b) }()

// 2 allocations (closure + x)
x := struct{a *bar; b int}{a, b}
go func() { doSomething(x.a, x.b) }()
```

## 3. Pointer Slices — `[]*T`

`[]*T` naively yields N+1 allocations. A utility gives 2 allocations:

```go
func NewPtrSlice[T any](n int) []*T {
    s := make([]*T, n)
    p := make([]T, n)
    for i := range s { s[i] = &p[i] }
    return s
}
```

**Important**: all elements share the lifetime of a single backing array.

## 4. Shrinking Slices and Maps

**Slices**: re-slicing keeps the entire backing array. `slices.Clone(big[:100])` creates a minimal copy; the old array is reclaimed by GC.
**Maps**: Go does not shrink maps automatically. Use `maps.Clone` for long-lived oscillating maps — after initialization or on a schedule.

## 5. Pre-Allocated APIs

Design functions so the caller can reuse buffers:
- Functions returning a slice: accept a slice argument for append
- Functions returning `*T`: accept a `*T` to fill in instead of allocating

## 6. Using Smaller Types

| Instead of | Better | Savings |
|------------|--------|---------|
| `int` | `int8`/`int16` | at most 7 bytes per field on 64-bit (3 on 32-bit) |
| `string` (1 char) | `byte`/`rune` | string header (16 bytes) |
| `string` (≤16 bytes/UUID) | `[16]byte` | still 16 bytes inline; avoids a separate string header and backing allocation, and avoids pointer scanning in stored values; conversion copies. Go 1.27 adds a stdlib `uuid` package for UUIDs |

## 7. Interface Boxing

Assigning a concrete value to an interface boxes it. Whether that allocation lands on the heap depends on escape analysis: a non-escaping box can stay on the stack. The interface representation changed in Go 1.4, but heap allocation is not unconditional.

**Techniques to avoid boxing**:
- Pass pointers into interfaces for large structs (avoids copying)
- Use generics instead of `interface{}` where the type is known
- Avoid interfaces on hot paths
- Search via pprof for `runtime.convT*` allocation frames (`convT2E`, `convT2I`, `convT64`, `convTstring`, `convTslice`), not only `convT2E`

**Benchmark**: boxing a `[4096]byte` is ~19 % slower than boxing a pointer (slice of 1000 elements). Illustrative point-in-time result.

## 8. Object Pool — `sync.Pool`

Pooling `bytes.Buffer` is a telling example (illustrative numbers, not universal; measure your workload):

| Approach | B/op | allocs/op | ns/op |
|----------|------|-----------|-------|
| Without pool | 4 096 | 1 | 864 |
| With `sync.Pool` | 0 | 0 | 42 |

**Use sync.Pool for**: short-lived reusable objects with measurable allocation pressure.
**Avoid sync.Pool for**: long-lived objects, low reuse frequency, when predictability matters more than speed.

Caveats: the Go 1.13+ victim cache can keep large buffers alive one GC cycle longer; call `Reset()` and cap retained capacity. Go 1.26/1.27 allocator changes shift absolute benchmark numbers.

## Version-sensitive notes

- **Go 1.25/1.26:** the compiler stack-allocates slice backing stores in more cases (expanded in 1.26; opt-out `-gcflags=all=-d=variablemakehash=n`).
- **Go 1.27:** size-specialized malloc makes allocations under 80 bytes up to about 30% cheaper; allocation count is unchanged.
- Benchmark tables in this document are point-in-time and should be re-measured on your Go version.
