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

- `Scope.child` ties a child to its parent and detaches it when closed.
  `Scope.both` runs two jobs concurrently and joins in declaration order.
  An exception cancels the sibling before propagating to the caller.
- `Channel.create n` buffers up to n values and queues additional writers.
  Zero capacity is a rendezvous. Closing rejects blocked writers and lets
  readers drain the buffer before returning EOF.
- `Clock.timeout` races one operation against a timer. The winner cancels
  the loser. Use `Clock.Virtual.advance` and `Manual.drain` to test both
  outcomes without wall-clock sleeps. `Time` distinguishes durations,
  monotonic instants and Unix timestamps in milliseconds.

See the [scheduler](test/driver.stag) and [concurrency](test/concurrency.stag)
tests. Run `make test` and `nix develop ../stag -c make native` from the
repository root. [Native](../native) provides the POSIX driver.
