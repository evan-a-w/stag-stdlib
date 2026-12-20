# Native I/O

Use `nix develop ../stag -c make loopback` at the repository root. This
builds the POSIX driver and a native executable, then checks non-blocking
loopback TCP, a monotonic timer, binary file creation and bounded reads.
The Makefile uses the Nix Clang wrapper to link the driver object. The
interpreter and browser suites exercise the portable Async core separately.

[Loop](loop.stag) runs queued actions in turns. It polls descriptors and
checks deadlines between turns. Schedule coroutines with
`Async.Scope.start scope (Native.Loop.schedule loop) job finish`, run
`Native.Loop.run loop` and close the scope when finished.

[Tcp](tcp.stag) accepts numeric IPv4 addresses. Socket reads yield a chunk
or EOF. Writes handle partial progress. Keep the socket and its tasks in
the same scope, and use one reader and one writer at a time. This API
provides raw TCP without DNS or TLS.

[File](file.stag) uses background workers because regular file I/O can
block even after poll reports readiness. At most 16 jobs run concurrently.
`read` requires a byte limit. `create_new` writes a temporary sibling and
uses a hard link to publish it without replacing an existing path. The
filesystem must support hard links. Cancellation releases the task's socket.
A write that has already reached the worker can still commit. The API
does not guarantee crash durability.

The [C adapter](driver.c) owns OS calls and per-thread scratch buffers.
No pointers into Stag memory survive an FFI call. The scheduler, resource
lifetimes and read/write coroutines are Stag code.
