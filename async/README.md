# Async

A small, single-threaded Stag coroutine scheduler. No JS or C dependencies.

- Supply a scheduling function that enqueues an action for a future turn.
  It must never call that action inline. Use `Async.Manual.schedule q` for
  deterministic execution or a host microtask queue in a browser.
- An operation takes a completion callback and returns a cancellation
  function. It can complete synchronously. Only the first result counts.
- In a coroutine, use `yield_from (Async.Task.await operation) ()`. The
  scheduler resumes the suspended frame on a fresh turn.
- `Task.start schedule job finish` enqueues the first step and returns an
  idempotent cancellation function. Cancelling stops future resumes and
  invokes the current operation's cancellation hook if still waiting.
- `Scope.start scope schedule job finish` ties the lifetime to a scope.
  Closing the scope releases pending operations and runs cleanup callbacks
  in reverse order. Register resource cleanup with `Scope.on_close`.
  Cancellation does not unwind a suspended coroutine. Represent expected
  failures with results. Unhandled exceptions propagate to the driver.

See [driver tests](test/driver.stag). Run `stag-build test`,
`stag-build test -js` and `stag-build test -compiled async_test` from the repository root.
The native test requires Clang. This is a scheduling core. Native socket
polling, timers and file drivers remain separate work.
