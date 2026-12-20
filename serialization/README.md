# Serialization

`Serialization.Codec.t['a]` pairs a total encoder into a Stag byte string
with a decoder returning a typed result. Decoders should report malformed
input with `Error`. The RPC library uses separate request and reply codecs.

Use `type%apply.Core.Sexp.derive_decl` on a record or variant, then
`Codec.sexp ()` at the desired type. This reuses Stag's compile-time
derivation. Treat field and constructor names as part of the wire format.

`Serialization.Utf8.codec` accepts only well-formed UTF-8. Its abstract
value preserves the exact input bytes without normalisation. Decode errors
give a zero-based byte offset. JSON support is outside this initial release.

See [codec tests](test/codecs.stag). Run `stag-build test`,
`stag-build test -js` and `stag-build test -compiled serialization_test`.
