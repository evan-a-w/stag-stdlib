# RPC

`Rpc.Unary.endpoint['request, 'response]` contains a path and two typed
codecs. Share it between client and server. `Unary.call` returns a coroutine.
`Unary.serve` turns a handler returning a coroutine into a transport.

A transport receives a path, request bytes and a completion callback.
It returns an action cancelling the outstanding request. An in-memory
transport can be passed straight from `serve` to `call`. This exercises
encoding, routing, decoding and scheduling on both sides. The caller can
distinguish transport failures, unknown paths, bad requests, malformed
replies and domain rejections.

See [the tests](test/roundtrip.stag) and the sibling Vision project for
a browser client and a portable backend. Use `Router.bind` and `Router.create` to
serve multiple endpoints. Duplicate paths are rejected. Give incompatible
changes a new path version, for example `/api/v2/items`.

`Stream.create` gives each subscriber an initial snapshot. Calling
`Stream.publish` encodes the current value once and notifies active listeners.
The cancellation action detaches the subscriber. The
[web transport](https://github.com/evan-a-w/stag-web) multiplexes calls
and subscriptions, and requests a fresh snapshot after reconnect.

Run `make test` and `nix develop ../stag -c make native` at the repository root.
