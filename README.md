# Stag standard library

This repository houses the Stag libraries and native I/O driver. HTTP and browser code
live in [stag-web](https://github.com/evan-a-w/stag-web).
[Vision](https://github.com/evan-a-w/vision) uses both.

| Directory | Purpose |
| --- | --- |
| [stdlib/prelude](stdlib/prelude) | Language prelude |
| [stdlib/core](stdlib/core) | Collections, strings, S-expressions and derivation |
| [async](async) | Coroutines, channels, clocks and cancellation scopes |
| [serialization](serialization) | S-expressions, JSON, UTF-8 and binary framing |
| [rpc](rpc) | Typed endpoints, routing and snapshot subscriptions |
| [math](math) | Native scalar float math, 64-bit bit intrinsics and deterministic PRNG |
| [parallel](parallel) | Cross-platform multiprocessing worker pool, binary wire codecs and deriving |
| [shm](shm) | GC-free flat shared-memory slabs and typed views across processes |
| [native](native) | POSIX readiness loop, timers, TCP and asynchronous file I/O |

The prelude and Core sources were imported unchanged from
[Stag 355ac33a](https://github.com/evan-a-w/stag/tree/355ac33affecd0463ac12f87cc7047588955680f/stdlib).
The `stag-stdlib` marker preserves editor discovery. The original compiler
still embeds its own snapshot at build time. The commands below run the
library tests against that embedded prelude and Core.

## Build and test

Clone the [compiler](https://github.com/evan-a-w/stag) at `../stag`.
Use Node for the JavaScript tests and Clang for native tests.

```sh
(cd ../stag && nix develop -c dune build bin/stag_build/main.exe)
make test
nix develop ../stag -c make native
```

Override `STAG_BUILD` to select a different compiler.
The downstream Makefiles include [libraries.mk](libraries.mk) to stage
source dependencies under an ignored `vendor/` directory until stag-build
supports libraries in sibling projects. Set `STDLIB` to the path of this
checkout in the consuming project.
