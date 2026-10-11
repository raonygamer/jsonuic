# JSONUI language guide

Language version **5**, compiler **0.1.0-alpha.17**. The compiler produces ordinary
Bedrock JSONUI and a separate storage contract. Minecraft reads the generated
JSON, not `.jsonui`. Register the generated file in `_ui_defs.json` and keep
generated output outside source packs loaded by the editor.

## Language version declaration

Every source file, including imported declaration-only modules, must begin with
`!language N;`. Comments and whitespace may precede it. `N` can be a literal integer from **1 through 5**, or **`latest`**;
the semicolon is required. `!language latest;` selects the compiler's highest
supported version (currently 5), including future versions after upgrades. Numeric
declarations stay pinned. Metadata records the resolved numeric version. There is
no implicit latest version. Missing, repeated, misplaced and unsupported versions are errors.
Ordinary native `.json` files loaded directly by the editor do not use this header.

```jsonui
!language 5;

!const COUNT = 2;
{"namespace": "example", "main": {"type": "panel"}}
```

Each feature requires its introduction version or newer:

| Minimum | Features |
| --- | --- |
| 1 | Structures, literal/constant integer bounds, imports, templates, static indices, packing, slot metadata and layout emission |
| 2 | Arithmetic constant declarations, `this` references, `!compiler` options and `!alias` |
| 3 | Array index expressions, runtime selection and `!expandrange` |
| 4 | `ancestor` and `sibling` references |
| 5 | Nested structures/field paths and arithmetic, parentheses or `!expr` in radix type parameters |

Simple earlier constants in `radix<MIN, MAX>` were already accepted before v5;
v5 adds full expressions such as `radix<0, COUNT * 16 - 1>`.
A version-2 file using `!expandrange` gets a source-located error stating that it
requires `!language 3;` or newer. Unused templates also respect feature versions.
Every import validates its own header and features; its declared version must
not exceed the importing file's version. `Result.languageVersion`, metadata and
CLI `--plan` report the entry file's declared version; `--version` reports the
compiler's highest supported version. The directive is removed from generated JSON.

Examples below are source fragments unless they explicitly show a file header;
place them after the declaration appropriate for their features.

## Compilation and runtime values

The language has two evaluation stages:

| Build time | Native runtime |
| --- | --- |
| Constants, type bounds, templates, repetition and physical slot allocation | Transport providers, decoded radix values and derived view expressions |
| `!sizeof`, `!offsetof`, `!indexof`, `!collectionof` | `!ref` to radix leaves and native #properties |
| Immutable integers and layout metadata | Screen/controller values and collection items |

Declaring storage does not create its data provider, populate inventory slots or
draw a renderer. Author visible controls and interaction mappings separately.
The editor's preview fixtures supply explicit provider data; they are not server
state or a substitute for the corresponding native screen controller.

## Constants and type parameters

```jsonui
!const MIN = -4;
!const INGOT = 16 * 9;
!export const CAPACITY = INGOT * 9;
!structure Liquid {
    amount: radix<MIN, CAPACITY - 1>;
    temperature: radix<(MIN + 1), !expr(INGOT * 2)>;
}
```

Constants are signed 64-bit integers. They may use earlier constants, `+`, `-`,
`*`, `/`, unary minus and parentheses; `!expr(...)` is optional. Division of
integers truncates toward zero. Forward names, runtime references, floats,
division by zero and overflow are errors. Type parameters always evaluate at
build time, even with optional optimizations disabled. Imported constants obey
the same rules. Reference metadata permits navigation from a bound to its
constant declaration.

`radix<A,B>` has **inclusive** bounds and base `B - A + 1`. Bounds must be ordered
and within `[-1073741824,1073741823]`; the base must fit the selected carrier.
Adjacent fields can share storage only when their base product fits and their
collection, scope and condition match. Slot offsets and multipliers in the
layout are authoritative; do not derive physical indices from field ordinals.

## Structures and nested structures

```jsonui
!structure Stats {
    health: radix<0, 15>;
    click: ItemSlot;
}
!structure Player {
    stats: Stats;
    state: radix<0, 3>;
}
!structure World {
    player: Player;
    age: radix<0, 7>;
} !collection("container_items");
{
    "namespace": "example",
    "main": {
        "type": "collection_panel",
        "collection_name": !collectionof(!ref(world.player.stats.click)),
        "controls": [
            !use World as world at(10);
            {"health": {"type": "label", "text": !ref(world.player.stats.health)}},
            {"item": {"type": "panel", "collection_index": !indexof(!ref(world.player.stats.click))}}
        ]
    }
}
!emitlayout(world) to "world.layout.json";
```

A nested field embeds a previously declared or imported structure by value.
Definitions are acyclic: forward, self and mutually recursive type declarations
are rejected. Nesting is bounded to 128 levels and expansion to 100,000 leaves.
The parent packs the expanded leaves in declaration order; a child does not
reserve an opaque block aligned to its standalone `!sizeof` span. Compatible
leaves on either side of a nested boundary may share a carrier. ItemSlot still
breaks sequential packing. A parent span can therefore be smaller than the sum
of standalone child spans.

References must terminate in a leaf. `!ref(world.player.stats.health)` is valid;
`!ref(world.player.stats)` does not produce an object. Nested radix leaves support
the `.present` suffix for metadata presence. That suffix is a compiler operation,
not arbitrary JSONUI object-member access. Do not use a terminal nested member
named `present` where it would conflict with the reserved suffix.

The compiler encodes nested native property names as unambiguous identifiers;
it never emits `#player.stats.health` as an object access. Source references and
layout manifests retain the dotted logical path. Structures expose a
`nested_structures` map, while `fields["player.stats.health"]` contains the final
leaf bounds, multiplier and slot offset. Instances expose final collection
indices under those same leaf keys. This extends the existing flat leaf contract;
it does not add separate nested instance controls.

Defaults and modifiers follow these rules:

| Declaration | Effect when embedded |
| --- | --- |
| Child default collection without an explicit `!collection` | Inherits enclosing structure's collection |
| Explicit child `!collection` or leaf `collection(...)` | Preserved |
| Embedding field `collection(...)` | Overrides every descendant collection |
| Embedding field `scope(...)` or `condition(...)` | Overrides every descendant scope or condition |
| Child `!carrier(30bit)` | Parent inherits the wider carrier unless explicitly overridden |

Example: `stats: Stats, collection("other_items"), condition(once);` changes all
transport leaves under `stats`. Scope supports `collection` and `global`.
Conditions support `always`, `once`, `visible`, `always_when_visible`,
`visibility_changed` and `none`. They govern provider reads; derived views still
react to their source dependencies. `once` consumes the first eligible attempt,
which need not find a provider value. A screen must actually provide the chosen
native producer. Thirty-bit transport and pack groups require collection scope.

## Item slots, offsets and metadata

`ItemSlot` reserves one physical item slot and is not packed into a color value.
`!ref(instance.item)` yields its numeric address; it does not generate an item
renderer. Runtime array selection cannot choose a physical ItemSlot address.

| Query | Result |
| --- | --- |
| `!sizeof<Record>` | Standalone packed slot span of a structure |
| `!offsetof<first>` | Starting index of an already allocated instance |
| `!indexof(!ref(first.stats.health))` | Final physical carrier/ItemSlot index |
| `!collectionof(!ref(first.stats.health))` | Final leaf collection name |

`at(...)` supports integer arithmetic and these allocation queries. Each
top-level control definition owns an allocation scope. Automatic allocation
advances across the collections used by its instances; overlaps are errors.
Ordinary runtime references can refer to a later instance, while `!offsetof`
requires earlier allocation. Index/collection queries need a leaf with a
compile-time array index and no `.present` suffix.

## Imports and exports

```jsonui
!export const COUNT = 4;
!structure PrivateStats { amount: radix<0, 15>; }
!export structure Record { stats: PrivateStats; }
```

```jsonui
!import { COUNT, Record } from "@shared/types.jsonui";
```

Only explicit exports can be imported. Exporting a parent carries its expanded
nested contract without requiring the caller to import private child types.
Imports do not implicitly re-export declarations. Duplicate names and import
cycles fail with source diagnostics.

The host resolves relative paths, `@shared/...` and workspace aliases configured
in `jsonui.config.json`. Configured scope roots prevent traversal outside their
directory. The pure compiler performs no filesystem IO; its callback can read
unsaved buffers and its dependency list lets the host invalidate cached output.

## Templates and repetition

`!template<integer N>` declares a root-level reusable **control** definition.
An `@base<N>` reference specializes only its base, not the instance name.
Template arguments are compile-time integers; identical specializations are
reused. Empty parameter/argument lists are supported. Arity mismatches, unknown
parameter types and recursive specialization fail. Structures are separate
storage types and do not acquire template parameters from this syntax.

```jsonui
!const COUNT = 3;
!structure Record { amount: radix<0, 15>; }
{
    "main": {"controls": [
        !use in range(COUNT) Record as records[];
        {"first": {"text": !ref(records[0].amount)}}
    ]}
}
```

`range(count)` is `[0,count)`; `range(start,end)` is `[start,end)`, and
`range(start,end,step)` advances by a positive step. Bounds require
`0 <= start <= end <= 1000000` and at most 10000 iterations. `!for i in
range(COUNT)` expands source entries, with `i` available in integer expressions,
offsets and `${i}` string interpolation. It is not a runtime loop. Indexed
`!use` is convenient when consumers need compile-time or runtime array selection.

## Runtime references and expressions

```jsonui
"alpha": !expr(1.0 - !ref(liquid.amount) / 6075.0)
```

Radix references decode live metadata. Expressions support arithmetic,
comparisons, booleans and strings. Use a float operand when fractional division
is intended; native integer division truncates. Floating constants are hoisted
to property bags to retain their type. Generated grouping is made safe for the
native evaluator. Raw layout-axis readers still impose their own limitations;
an expression directive does not make every authored array axis dynamic.

Native scope references are distinct from structure fields:

| Reference | Source |
| --- | --- |
| `!ref(this.property.amount)` | Current runtime `#amount` |
| `!ref(this.variable.limit)` | Current authored `$limit` |
| `!ref(ancestor.property.amount)` | Nearest authored ancestor |
| `!ref(sibling.property.amount)` | Unique authored sibling |
| `!ref(ancestor("owner").property.amount)` | Explicit named ancestor source |

Ancestor/sibling contexts support runtime properties only. Missing or ambiguous
implicit sources fail. Explicit sources help reusable definitions whose owning
control exists at runtime. There is no `this.binding` namespace.

```jsonui
!ref(records[!expandrange(this.property.selected - 1, 0, COUNT)].stats.amount)
```

`!expandrange` limits generated runtime selector branches. Use it sparingly: each
selected declared record can add selector expressions and bindings, increasing
output size and runtime binding work. Prefer a compile-time index or a small
interval. VS Code reports this as a non-blocking Hint (normally gray). The old
`!compiledrange` spelling remains an alias with a rename hint.

`!expandrange` requires language 3 or newer. Its maximum is **exclusive**; bounds must satisfy `0 <= min <= max <= 1000000`. Negative,
fractional, missing and out-of-range selections return zero. It supports nested
radix leaves, not whole structures. Physical slots remain statically allocated;
ItemSlot, !indexof and !collectionof require compile-time indices.

## Packing and transport

Standalone sequential packing combines adjacent compatible leaves. `!aggressive`
(alias `!pack_aggressive`) enables first-fit packing across ItemSlot boundaries
and allocates item slots after data. `!pack_sequential_radixes` selects sequential
packing again. Later mode modifiers replace earlier settings.

`!packgroup group at(10) [ !use A as first; !use B as second; ]` shares storage
across instances, including nested fields. Members must use collection scope
and one collection; the group owns offsets. Default group packing is
opportunistic in declaration order. Group `!aggressive` enables a deterministic
bounded free-order search, not a guarantee of an optimal layout. Shared readers
relay decoded values through the owner control for native ancestor references.

`!carrier(24bit)` is RGB24. `!carrier(30bit)` combines that color and a stack
count of 1..64: `payload = RGB24 + (count - 1) * 16777216`. Blank count text
means one item. Use a dyeable carrier with a 64-item stack cap; durability is
not required. Thirty-bit contracts carry version-2 channel metadata. A nested
type's widest carrier is inherited unless the parent explicitly selects a
carrier, which is then checked against the leaf requirements.

## Layout artifacts, aliases and editor support

`!emitlayout(data) to "data.layout.json";` requests an artifact for an instance
or unambiguous static control subtree. The host writes it; the pure library and
editor never overwrite generated output during resolution. Selecting a packed
member includes its complete group to preserve neighbouring data. Artifacts
contain constants, nested type paths, leaf allocation and a layout fingerprint.

`!alias("stable")` gives an instance or group a persistent migration identity.
Ranged instances accept `!alias((I) -> "entry_<I>")`; group aliases prefix member
aliases. Names must be valid and unique. Aliases do not rename native controls
or affect !ref lookup. Changing one can break migration.

The LSP supplies Markdown hover/completion documentation from the compiler's
shared feature catalog, plus resolved bound/slot details on declarations.
Completion follows nested fields one level at a time, including indexed
instances. Source metadata supports declaration navigation, references and
diagnostics through imports and unsaved documents. Those are source tools;
runtime server transactions remain outside the compiler.

`!compiler optimize disable/max` or `!compiler optimize fold/constexpr
enable/disable` configures optional integer optimizations before the document.
Required type bounds, constants, repetition and allocation always evaluate.
These settings do not change packing or native float/string/comparison rules.
