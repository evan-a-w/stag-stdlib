# Parallel

Cross-platform multiprocessing worker pool and binary wire serialisation for Stag 2.

- `Parallel.Wire` — fast little-endian binary `Writer`/`Reader` operating on reusable buffers with stack-allocated `Reader.t @ local` cursors, modular implicit `Wire.S` instances for primitive and standard container types, `Serialization.Codec` interoperability, and compile-time deriving (`Parallel.Wire.derive`, `Parallel.Wire.derive_as`, `Parallel.Wire.derive_decl`).
- `Parallel.Pool` — typed worker-pool execution (`task`, `fn` macro, `main`, `with_pool`, `with_inline_pool`, `set_target_workers`, `worker_count`, `submit`, `await`, `wait_any`, `map`, `map_ok`) with dense integer task IDs, startup table-fingerprint verification, per-pool reusable buffer freelists, dynamic idle-worker retirement/respawning, and fault-tolerant worker recovery.

## Backends

- **Native (`(native posix)`)** — self-contained C11 POSIX worker processes communicating over dedicated `AF_UNIX` `socketpair` fds 3/4 (`MSG_NOSIGNAL`/`SO_NOSIGPIPE`, `FD_CLOEXEC`, `[@@noalloc]` buffer and IPC primitives, zero steady-state heap/GC allocations on ordinary POSIX receive).
- **Node (`(js node)`)** — self-contained Node.js `worker_threads` coordinator managing child worker processes over fds 3/4.
- **Browser (`(js browser)`) & Interpreter (`(interpreter)`)** — pure Stag sequential in-process fallback with full wire round-trip and zero OS/Node dependencies.
