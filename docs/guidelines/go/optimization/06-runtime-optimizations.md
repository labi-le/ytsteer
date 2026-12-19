# Runtime Optimizations: Registers, Scheduler, Timers, Defer

> Sources: Go Blog — "Go runtime: 4 years later" (2022),
> "Go 1.17 is released" (2021), "Go 1.14 is released" (2020),
> official Go 1.25-1.27 release notes

---

## Register-based Calling Convention (Go 1.17+)

**The biggest performance change in recent years.**

Before Go 1.17: Go used a stack-based calling convention (all arguments through the stack).
Since Go 1.17: **register-based** on amd64, expanded over later releases:

| Go version | Architectures |
|---|---|
| Go 1.17 | amd64 |
| Go 1.18 | arm64, ppc64, ppc64le |
| Go 1.19 | riscv64 |
| Go 1.26 | s390x |

### Impact

- Go 1.17 release notes: about **5% average** improvement across benchmarks, with **up to +15%** as an upper bound
- Binaries about **2% smaller**
- Fewer memory accesses
- Better compatibility with hardware prefetchers

### For the developer

Transparent — simply update Go.

## Scheduler: less spinning (Go 1.17)

Go runtime scheduler:
- **Before:** A P (processor) actively spun looking for work — up to 30% CPU wasted
- **Now:** Smart search algorithm, up to **30% less CPU** on spinning

## Timers (Go 1.14, Go 1.23)

Timers (time.After, time.Ticker, time.NewTimer) were rewritten in Go 1.14 for machines with many CPU cores.
Impact: significantly less contention on the timer heap.

Go 1.23 made timer channels synchronous (unbuffered) by default, so expired values are handled without buffering in the runtime. Go 1.27 permanently removed the `asynctimerchan` GODEBUG opt-out.

## Defer (Go 1.14)

Most `defer` calls use open-coded defer records that cost about a normal function call. Some cases (deferred calls in loops, or more than a handful of defers in one function) still take the slower defer path.

```go
// Before Go 1.14: defer was expensive (chain on stack + malloc)
// After Go 1.14: most defers are open-coded, ~cost of a function call
defer mu.Unlock()
```

## Goroutine Preemption (Go 1.14)

Before Go 1.14: a goroutine could hold onto a P for a long time in a tight loop → GC delays.
After Go 1.14: **async preemption** — the runtime can interrupt any goroutine at a safe point.

**Impact:** stop-the-world latency reduced by **up to 90%**.

## Memory return to OS (Go 1.13+)

The runtime scavenges unused heap memory and returns it to the OS.

- **Go 1.13:** prompt scavenging
- **Go 1.16:** Linux default switched to `MADV_DONTNEED` (not the older lazy `MADV_FREE`)
- **Go 1.18:** tuned scavenging
- **Result:** up to **20% reduction in idle memory consumption**
- **Important:** `MADV_DONTNEED` returns pages immediately, while `MADV_FREE` is lazy; the choice affects scavenging CPU and RSS, so this is not a free operation with no performance effect.

## sync.Pool (Go 1.13+)

`sync.Pool` was significantly improved in Go 1.13:

- Less latency impact on GC
- Pool **reuses memory much more efficiently** between GC cycles
- Go 1.13 added a **victim cache**, so objects can survive one GC cycle
- Contents remain best-effort: the runtime may drop them at any GC, so `New` must be able to create fresh objects

```go
var pool = sync.Pool{
    New: func() any { return make([]byte, 4096) },
}

func handle() {
    buf := pool.Get().([]byte)
    defer pool.Put(buf)
    // use it
}
```

## Allocator slow path: better scaling (Go 1.14-1.15)

**Problem:** in highly concurrent programs, the allocator was a bottleneck.

**Solution:** reworked the allocator slow path:
- Throughput: **+10%**
- Tail latency: **up to -30%**

## GC CPU self-limitation during idle (Go 1.19)

When the application is idle (not actively allocating):
- GC previously could start and consume CPU unnecessarily
- Go 1.19: the runtime schedules far fewer GC workers on idle OS threads
- This reduces background GC CPU on idle machines, though it does not eliminate all GC spikes

Separate mechanisms worth knowing:
- **`GOMEMLIMIT`** (Go 1.19): soft limit for all Go-runtime-managed memory (heap, stacks, globals, runtime metadata), excluding memory managed outside the Go runtime
- **50% GC CPU limiter**: when the live heap approaches the soft memory limit, the runtime caps total GC CPU utilization at 50% excluding idle time, choosing more memory use over blocking application progress

## runtime/metrics (Go 1.16+)

Alternative to `ReadMemStats`:

```go
import "runtime/metrics"

// ReadMemStats — expensive (STW-like), up to milliseconds
// runtime/metrics — microseconds (2 orders of magnitude faster)
```

Usage:
```go
samples := make([]metrics.Sample, 1)
samples[0].Name = "/gc/heap/allocs:bytes"
metrics.Read(samples)
val := samples[0].Value.Uint64()
```

## Useful Environment Variables

| Env | Purpose |
|-----|---------|
| `GOGC` | GC aggressiveness (default: 100) |
| `GOMEMLIMIT` | Soft memory limit (Go 1.19+) |
| `GOMAXPROCS` | Number of P (processors). Go 1.25+ auto-detects for containers |
| `GODEBUG=gctrace=1` | Prints GC debug information to stderr |

## Container-aware GOMAXPROCS (Go 1.25+)

Before Go 1.25: in containers GOMAXPROCS = host CPU count → over-provisioning.
After Go 1.25: on Linux, GOMAXPROCS defaults to the minimum of the CPU count and the cgroup **CPU bandwidth limit** (CPU requests are not considered). The runtime also periodically updates GOMAXPROCS on all OSes as the CPU count or quota changes.

Setting `GOMAXPROCS` explicitly (environment variable or `runtime.GOMAXPROCS`) disables both auto-detection and periodic updates. GODEBUG opt-outs: `containermaxprocs=0,updatemaxprocs=0`. Go 1.25 adds `runtime.SetDefaultGOMAXPROCS` to restore the default behavior.

## Recent runtime changes (Go 1.25-1.27)

- **Go 1.25:** container-aware GOMAXPROCS; experimental Green Tea GC; stack allocation of slice backing stores
- **Go 1.26:** Green Tea GC enabled by default (10-40% GC overhead reduction, with vector scanning on newer amd64); cgo call overhead about 30% lower; stack allocation of slice backing stores expanded (opt-out `-gcflags=all=-d=variablemakehash=n`); new scheduler metrics in `runtime/metrics` (`/sched/goroutines*`, `/sched/threads:threads`, `/sched/goroutines-created:goroutines`)
- **Go 1.27:** size-specialized memory allocation for objects under 80 bytes, about 30% cheaper (roughly 1% overall on allocation-heavy workloads, about 60 KB larger binaries; opt-out `GOEXPERIMENT=nosizespecializedmalloc`, expected to be removed in Go 1.28); `goroutineleak` pprof profile reaches GA
