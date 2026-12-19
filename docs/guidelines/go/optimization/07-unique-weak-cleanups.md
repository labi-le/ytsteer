# unique, weak.Pointer, AddCleanup: New Efficiency Tools

> Sources: Go Blog — "New unique package" (2024),
> "From unique to cleanups and weak: new low-level tools for efficiency" (2025),
> official Go 1.25-1.27 release notes

---

## Package unique (Go 1.23+) — Canonicalization / Interning

### Purpose

Deduplication (canonicalization/copy elision) of comparable values. Known as **interning**.

### API

```go
import "unique"

// Make canonicalizes a value — returns a Handle[T].
// As long as the Handle is alive, the value stays in the internal map (GC-aware).
h1 := unique.Make("hello")
h2 := unique.Make("hello")

h1 == h2          // true — pointer comparison (fast)
h1.Value()        // "hello" — get the original value
```

### Handle[T] — the key idea

- `Handle[T]` — a lightweight wrapper
- **Pointer comparison** — O(1) instead of comparing long strings
- **GC-friendly** — when all `Handle`s for a value are gone, GC collects the entry
- Works with any comparable type, not just string

### Example: netip.Addr

```go
type addrDetail struct {
    isV6   bool
    zoneV6 string
}

var z6noz = unique.Make(addrDetail{isV6: true})

func (ip Addr) WithZone(zone string) Addr {
    if zone == "" {
        ip.z = z6noz
        return ip
    }
    ip.z = unique.Make(addrDetail{isV6: true, zoneV6: zone})
    return ip
}
```

Effect: **less memory** for identical zone strings, **fast Addr comparison** (pointer comparison).

### When to use

- Parsing text formats (many duplicate strings)
- Canonicalization of enum-like values
- Normalizing IDs, zones, domains, URLs

### Transparent string interning (future)

A transparent string interning facility may arrive in the future. For now, `unique.Handle.Value()` returns a strongly referenced string: while the handle is retained, the string stays alive. Deduplication only holds while a `Handle` exists, so keep the handle when continued canonical identity matters. A simple intern helper:

```go
func intern(s string) string {
    return unique.Make(s).Value()
}
```

Calling `intern` returns an ordinary string, so later calls will not compare by identity; the dedup lasts only as long as a `Handle` for the value is alive.

Go 1.25 made `unique` internals more eager, more efficient at reclaiming entries, and parallel. Nested values containing `Handle` fields (such as the `netip.Addr` example) are now collected promptly, in a single GC cycle.

## weak.Pointer — Weak References (Go 1.24+)

### Purpose

A GC-ignored pointer: does not prevent garbage collection.

### API

```go
import "weak"

p := weak.Make(&obj)   // create a weak pointer
ptr := p.Value()       // *T if alive; nil if collected by GC
```

### Properties

- **Comparable** — `p1 == p2` works
- **Stable identity** — even after the object is collected, the weak pointer retains identity (can be used as a map key)
- **Does not prevent GC** — the object can be collected even if a weak.Pointer points to it

### Main use cases

1. **Maps for canonicalization** (like `unique`) — `map[weak.Pointer[T]]T`
2. **Lifetime linking** — `map[weak.Pointer[K]]V`, where V should not keep K alive
3. **Memory-efficient caches** — a cache that does not interfere with GC

### Caveats

- **Do not store a strong reference to the key in the map value** — the map value keeps the object alive, so it is never collected (a leak)
- Weak pointers are **non-deterministic** — GC may never run
- `Value()` may become nil as soon as the object is unreachable; use `runtime.KeepAlive` if the object must stay alive across a call
- `weak.Make(nil)` returns a zero `weak.Pointer[T]`, and `Value()` on it or on the zero value always returns nil
- If a finalizer is queued for the object, `Value()` returns nil
- For tiny pointer-free objects (around 16 bytes), `Value()` may never return nil if they stay batched with a live object

## runtime.AddCleanup (Go 1.24+)

### Purpose

Replacement for `runtime.SetFinalizer` — safer and more efficient.

### API

```go
import "runtime"

// When obj becomes unreachable, cleanup(arg) will be called
runtime.AddCleanup(obj, cleanup, arg)

// Signature:
// func AddCleanup[T, S any](ptr *T, cleanup func(S), arg S) Cleanup
```

`AddCleanup` returns a `Cleanup` value whose `Stop()` method cancels the cleanup if it has not run yet.

### Differences from Finalizer

| Aspect | SetFinalizer | AddCleanup |
|--------|--------------|------------|
| Resurrection | Possible (cleanup receives the reference itself) | **Impossible** (obj and arg are different) |
| When GC collects | **≥2 GC cycles** (due to resurrection check) | **≥1 GC cycle** (no resurrection) |
| Reference cycles | **Does not work** (cycles block collection) | **Works** (cleanup is not tied to obj) |
| Parameter | cleanup(obj) | cleanup(arg) — pass anything |

### Example: automatic closing

```go
type File struct { ... }

func NewFile() *File {
    f := &File{fd: openFD()}
    runtime.AddCleanup(f, func(fd int) {
        syscall.Close(fd)  // fd is a value, does not reference f
    }, f.fd)
    return f
}
```

### Caveats

- The object and `ptr` must not be reachable from the cleanup function or its arg, otherwise cleanup will never execute
- `AddCleanup` panics if `arg` is `ptr` or points inside `ptr`'s allocation, or if `ptr` is arena-allocated (when the arena experiment is enabled)
- Multiple cleanups for the same object run in unspecified order
- Go 1.25 runs cleanups concurrently; spawn a goroutine for long-running work
- Cleanup can run as soon as `ptr` is unreachable; use `runtime.KeepAlive` when the object must stay alive past a point
- Cleanups are not guaranteed to run at program exit, for zero-size objects, package-init objects, linker-internal objects, or tiny pointer-free objects
- Non-deterministic: GC may never run
- `GODEBUG=checkfinalizers=1` prints diagnostics about cleanup/finalizer behavior

## Summary Recommendations

1. **`unique.Make()`** for string/value deduplication on the hot path
2. **`weak.Pointer`** for building memory-efficient caches and canonicalization maps
3. **`runtime.AddCleanup`** instead of `*.SetFinalizer` for safe resource cleanup
4. **Do not hold strong references** in weak.Pointer map values — that prevents collection and leaks the object
5. Remember about **non-determinism** — all three tools depend on GC
