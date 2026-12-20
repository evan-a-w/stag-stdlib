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
a browser client and a portable backend. This first API implements one
request and one reply per call. Streaming and multiplexing are not included.

Run `make test` and `nix develop ../stag -c make native` at the repository root.
