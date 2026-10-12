# Decoding one 32-bit slot

This is the compiler's fixed transport contract, not a Minecraft builtin bus.
The [authored example](../examples/slot-decoding.jsonui) packs these fields into
one `container_items` slot:

```jsonui
!structure Packet {
    Enabled: Boolean;
    Kind: Radix<16>;
    Value: Radix<128>;
};
```

Their emitted multipliers are 1, 2 and 32. For Enabled = 1, Kind = 5 and
Value = 42, the unsigned payload is `1 + 5 * 2 + 42 * 32 = 1355` (`0x0000054B`).
The item stores RGB `0x00054B`, stack count 1 and durability damage 0.
The native color binding supplies signed ARGB `-16775861`; stack count 1
supplies empty count text. The durability bindings are total 4.0/current 4.0.

## One reconstruction source property

The slot reader first binds the five native producers to #jx_color, #jx_item,
#jx_count_text, #jx_total and #jx_current. Its #jx_int_min property is the JSON
integer -2147483648. A **single** source_property_name reconstructs the payload:

```text
((1 - (#jx_item = -1) * 1) * ((('' + #jx_color) * 1 + 16777216) * (#jx_color < 0) + (1 - (#jx_color < 0) * 1) * 16777215 + ((#jx_count_text - '') * 1 + (#jx_count_text = '') * 1 - 1) * 16777216 + (#jx_total - #jx_current > 0) * 1073741824 - (#jx_total - #jx_current > 1) * 1073741824 + (#jx_total - #jx_current > 2) * 1073741824 + (#jx_total - #jx_current > 1) * #jx_int_min) + 0)
```

Stack count encodes bits 24–29 as count minus one. Comparisons of the small
durability difference recover bits 30–31. Their results multiply integer
weights; durability floats never enter the payload sum. RGB is reparsed through
integer text. An empty slot (#jx_item = -1) yields zero; empty count text on a
real item means one. The expression fits in one view binding and has no helper
payload arithmetic controls.

The payload is signed int32. For example RGB `0x123456`, count 4, damage 3 encode
unsigned `0xC3123456` (3272750166), observed by JSONUI as -1022217130. No float
or unrepresentable positive 2^32 literal is needed to reconstruct it.

## Field extraction

For the positive example, conceptually:

- Enabled = remainder(1355, 2) = 1.
- Kind = remainder(integerDivide(1355, 2), 16) = 5.
- Value = remainder(integerDivide(1355, 32), 128) = 42.

Native JSONUI has no remainder operator. The compiler expands division,
subtraction and sign correction for signed words; consumers then pull their raw
field or its inline !transform. Stored packing and script writes remain raw.

The lowest Boolean digit has a specialized extraction expression:

```text
(1 - (#jx_payload - (#jx_payload / 2) * 2 = 0) * 1 + 0)
```

Subtraction and division stay int32. Compare the resulting -1/0/1 remainder
with zero, rather than comparing adjacent large integer operands: native numeric
comparisons convert to float32 and lose that distinction near int32 limits.
This specialized expression is 55 characters, replacing the generic 93-character
Boolean digit expression. General Radix decoding retains exact signed-word
corrections; explicit transform floats use typed consumer $variables instead of
inline decimal tokens or properties on the wrong source bag.

Compiler/editor tests cover all count/damage combinations, signed boundaries
and random words against a uint64 oracle, plus retained nested/grouped transform
updates with explicit float outputs. They establish compatibility with the
editor's native expression model; new expressions still merit an in-game check.
