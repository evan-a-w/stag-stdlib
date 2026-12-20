# Serialization

`Serialization.Codec.t['a]` pairs an encoder into a Stag byte string
with a decoder returning a typed result. Decoders should report malformed
input with `Error`. The RPC library uses separate request and reply codecs.

Use `type%apply.Core.Sexp.derive_decl` on a record or variant, then
`Codec.sexp ()` at the desired type. This reuses Stag's compile-time
derivation. Treat field and constructor names as part of the wire format.

`Serialization.Utf8.codec` accepts only well-formed UTF-8. Its abstract
value preserves the exact input bytes without normalisation. Decode errors
give a zero-based byte offset.

## JSON

`Json.parse` returns a tree or a byte offset and diagnostic. Numbers keep
their decimal lexemes, including exponents. The parser rejects duplicate
object keys, invalid UTF-8, unpaired surrogates and nesting beyond 128.
`Json.to_string` rejects invalid values constructed by hand.

```ocaml
type row = {name : string; active : bool; counts : list[int]}
let codec : Serialization.Codec.t[row] =
  .~(Serialization.Json_record.derive (type row))
```

The record generator resolves fields at compile time. It supports concrete
records with strings, signed integers, booleans, lists and additional
`Json_record.Field` instances. Missing fields fail and unknown fields are
ignored. See [the derivation test](test/derive.stag).

## Binary streams

`Binary.int64` uses eight bytes in network order. `Binary.frame codec value`
prefixes an encoded payload with its unsigned 32-bit big-endian size. Use
`Binary.reader limit codec`, feed chunks with `Binary.feed` and check
`Binary.finish` at EOF. A framing or decoding error ends the reader.
`Codec.convert` adapts a wire codec to a new type.

Run `make test` and `nix develop ../stag -c make native` at the repository root.
