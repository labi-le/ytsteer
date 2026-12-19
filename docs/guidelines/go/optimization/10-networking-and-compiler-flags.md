# Network optimization and compiler build flags

## Part 1: Network performance patterns

A collection of 13+ articles from goperf.dev covering network interaction optimization.

### Benchmark first

Before optimizing — measure. Tools for realistic load testing:

- **vegeta** — simple HTTP benchmark with rate limiting support
- **wrk** — multithreaded HTTP load generator
- **k6** — scripted load testing (JavaScript)

Measure: throughput (RPS), latency percentiles (p50, p95, p99), number of concurrent connections.

### Internal structure of the Go network stack

Go uses goroutines + the `net` package + the runtime scheduler. Under the hood — **epoll** (Linux) or **kqueue** (macOS) for non-blocking I/O. Each goroutine blocks independently — no "one thread per connection" overhead like in classic threading models.

### Effective use of net/http

- **Connection pool**: `http.Transport` pools TCP connections by default (keep-alive)
- **Custom dialers** with timeouts:

```go
transport := &http.Transport{
    DialContext: (&net.Dialer{
        Timeout:   30 * time.Second,
        KeepAlive: 30 * time.Second,
    }).DialContext,
}
```

- **Buffer tuning**: `WriteBufferSize`, `ReadBufferSize` in `http.Transport`
- **Connection leaks**: always close `resp.Body.Close()` — otherwise the connection is not returned to the pool
- **Unread bodies (Go 1.27+)**: `Response.Body.Close()` on HTTP/1 auto-drains unread content up to a conservative limit so the connection can be reused
- **Custom `Transport.DialContext`** disables automatic HTTP/2 unless `ForceAttemptHTTP2` is true or you clone `http.DefaultTransport`

### 10,000+ concurrent connections

- **Goroutine stack** starts at ~2 KB on Linux/Unix (`stackMin=2048`) and grows as needed; Go 1.19+ may choose a larger initial stack based on historical usage
- **Worker pools**: limit the number of goroutines via buffered channels
- **Socket tuning**:

The `net` package already sets `TCP_NODELAY` by default for TCP connections. Use a socket `Control` hook only for options Go does not set (such as `SO_REUSEPORT` or buffer sizes) or for raw sockets:

```go
lc := net.ListenConfig{
    Control: func(network, address string, c syscall.RawConn) error {
        return c.Control(func(fd uintptr) {
            syscall.SetsockoptInt(int(fd), syscall.SOL_SOCKET, syscall.SO_REUSEPORT, 1)
        })
    },
}
```

| Parameter | Purpose |
|---|---|
| `TCP_NODELAY` | Disables Nagle's algorithm (Go sets it for TCP by default) |
| `SO_REUSEPORT` | Multiple processes on the same port |
| `SO_RCVBUF` / `SO_SNDBUF` | Receive/transmit buffer sizes |
| `SOMAXCONN` | Incoming connection queue |
| TCP keepalives | Dead connection detection |

### GOMAXPROCS and scheduler tuning

- **Default since Go 1.25** = min(CPU count, Linux cgroup CPU bandwidth limit), periodically updated across OSes; CPU requests are not considered
- Setting the `GOMAXPROCS` environment variable or calling `runtime.GOMAXPROCS` disables auto-detection and updates; `runtime.SetDefaultGOMAXPROCS` restores the default
- Increasing beyond the number of CPUs rarely helps — goroutines are multiplexed onto OS threads
- Rely on the default unless you have a measured need; use `nproc` only for a manual override
- `GODEBUG` for scheduler tracing: `GODEBUG=schedtrace=1000,scheddetail=1`

### Fault tolerance patterns

- **Circuit breaker**: aborting requests when the success rate drops below a threshold
- **Load shedding**: rejecting excess requests under overload
- **Backpressure**: channel buffering + timeouts
- **Read/Write deadlines**: mandatory for long-lived connections (WebSocket, TCP streams)
- **Leak prevention**: always close resources, use `context.WithTimeout`

### Transport protocol comparison

| Protocol | Advantages | When to use |
|---|---|---|
| **Raw TCP** | Minimal latency, full control | High-frequency trading, custom protocols |
| **HTTP/2** | Multiplexed streams | Many concurrent requests to a single host |
| **gRPC** | HTTP/2 under the hood, streaming | Service-to-service, bi-directional streaming |
| **QUIC** (quic-go) | Connection migration, 0-RTT | Mobile clients, unstable networks |

### DNS performance

- Go-native resolver (direct DNS queries over UDP) vs cgo resolver (system resolver calls)
- **Cache DNS**: use a custom dialer with pre-resolved IPs
- Alternative: `github.com/patrickmn/go-cache` for TTL-based result caching

### TLS optimization

- **Session resumption**: reuse TLS sessions with `ClientSessionCache` (reduces handshake latency)
- **Cipher suites**: TLS 1.3 selects cipher suites automatically; `Config.CipherSuites` only applies to TLS 1.0-1.2 and cannot prefer TLS 1.3 suites
- **Curve preferences**: Go 1.24 ignores `CurvePreferences` ordering (membership only)
- **Post-quantum hybrids**: Go 1.24 enables X25519MLKEM768 by default; Go 1.26 additionally enables SecP256r1MLKEM768/SecP384r1MLKEM1024 by default while X25519MLKEM768 remains enabled; Go 1.27 adds ML-DSA signatures and MLKEM1024
- **ALPN**: application-layer protocol negotiation during the handshake
- Never weaken certificate verification; prefer session resumption or connection reuse instead

## Part 2: Compiler optimization flags

### -gcflags

Flags for `go build`:

```bash
# Show optimizer decisions (inlining, escape analysis) for listed packages
go build -gcflags="-m" ./...

# Dependency and inlining analysis across all packages
go build -gcflags="all=-m=2" ./...

# Debug builds without optimizations/inlining
go build -gcflags="all=-N -l" ./...
```

A pattern like `./...` applies only to packages listed on the command line, not dependencies or stdlib; use `all=` to include them. The Go compiler does **not** support aggressive optimization flags like `-O2`/`-O3`. `-gcflags="-m"` remains the primary way to understand what is being optimized.

Experimental opt-outs: `GOEXPERIMENT=nogreenteagc` (still accepted in Go 1.27), `GOEXPERIMENT=nosizespecializedmalloc` (Go 1.27, expected removed in Go 1.28), and `-gcflags=all=-d=variablemakehash=n`.

### -ldflags

```bash
# Reduce binary size: strip debug information (size reduction varies; Go 1.25 has smaller DWARF5)
go build -ldflags="-s -w" ./...

# Embed version/commit in the binary (package-level string vars only)
go build -ldflags="-X main.version=$(git describe --tags) -X main.commit=$(git rev-parse HEAD)" ./...
```

`-s -w` removes the ELF symbol table and DWARF debug information, which affects DWARF-based debuggers and external tools that rely on ELF symbols. Go stack traces and Go pprof profiles still work through `.gopclntab`; keep an unstripped build when you need DWARF or external symbol tooling. `-X` works only for package-level string variables and needs the full import path outside `main`.

### GOARCH and target architecture

Building for the native architecture can enable a broader instruction set. For example, `GOARCH=amd64` enables optimizations not available with `GOARCH=386`.

```bash
# Check the target architecture and host architecture
go env GOARCH GOOS GOHOSTARCH

# Build for the target platform
GOARCH=amd64 GOOS=linux go build ./...
```

`GOARCH=amd64` defaults to `GOAMD64=v1`, the portable baseline, and does not tune for your host. Use `GOAMD64=v2/v3/v4` (or `GOARM64`, `GO386`, `GORISCV64`) to target newer CPU features; keep the default baseline for portable binaries.

## Part 3: Performance tracking across Go versions

Regular benchmarks are published on goperf.dev — 76+ benchmarks of runtime, stdlib, and the network stack on dedicated EC2 instances.

**Key improvements in recent versions:**

| Version | Improvement | Effect |
|---|---|---|
| **Go 1.24** | Swiss Tables hash map (official release notes) | Faster insert/lookup across all map sizes |
| **Go 1.25** | TLS handshake fast path (goperf.dev measurement); RSA key generation (official release notes) | ~58% cumulative TLS 1.3 speedup since Go 1.23; RSA keygen ~3x faster |
| **Go 1.26** | `io.ReadAll` ~2x faster (official); Green Tea GC default; cgo overhead ~30% lower; compiler stack allocation of slice backing stores | 10-40% GC overhead reduction |
| **Go 1.27** | Size-specialized malloc under 80 B (official); `goroutineleak` pprof profile GA; `encoding/json/v2`-backed v1 API; goperf.dev measurements: JSON decode 25-42% faster, encode 48-51% slower with extra allocation, `encoding/binary` 15-20% faster, GC 7-11% faster, `sync.Map` 8-16% faster | ~30% cheaper small allocations, ~1% overall, +~60 KB binary |

**Test platforms**: Linux amd64 (Ice Lake), Linux arm64 (Graviton3), macOS arm64 (Apple Silicon). Versions tracked: Go 1.24-1.27.

**Bottom line**: measure before upgrading. Go 1.27 JSON v1 encoding can regress; benchmark hot paths and consider using `encoding/json/v2` directly.
