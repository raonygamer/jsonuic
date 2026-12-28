# JSONUI language guide

Language version **11**, compiler **0.1.0-alpha.66**. The compiler produces ordinary
Bedrock JSONUI and a separate storage contract. Minecraft reads the generated
JSON, not `.jsonui`. Register the generated file in `_ui_defs.json` and keep
generated output outside source packs loaded by the editor.

## Language version declaration

Every source file, including imported declaration-only modules, must begin with
`!language N;`. Comments and whitespace may precede it. `N` can be a literal integer from **1 through 11**, or **`latest`**;
the semicolon is required. `!language latest;` selects the compiler's highest
supported version (currently 11), including future versions after upgrades. Numeric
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
| 5 | Nested structures/field paths and arithmetic, parentheses or `!expr` in type parameters |
| 6 | Enums, Boolean, fixed structure arrays, inline transforms, token macros and aliases |
| 7 | Lexical structure self references in transforms, including nested/indexed leaves |
| 8 | String, Control, Boolean, Radix, enum and Type template parameters; sizeof of storage types |
| 9 | `Instance<S>` template parameters, template imports, `!requires`, `!ancestor_uses<S>`, `!compiler_assert`, `!transport`, `ConstantString`, `ResizableString` and `!validate`; structure-level `!collection` is replaced by `!transport(ItemSlot, ...)` |
| 10 | Binding packets: one `!use` per channel, every string in a shared heap addressed from fixed frames, `!length`, `!byte_length`, `!max_length` and `!heap_size` |
| 11 | Object iteration, loop-local constants, floating-point arithmetic, integer remainder, `!rand`, `!sin`, `!cos`, `!round`, `!min`, `!max`, JSON data imports, `[*]`, `!find`, `??` and runtime reads of static arrays |

Builtin types use PascalCase: `Radix`, `Boolean`, `Array`, `ItemSlot` `Integer`, `String`, `Control`, `Type` and `Instance`.
`Radix<B>` has a zero origin and B possible values. The old lowercase/two-bound
syntax is removed; pinning an older language version does not restore it.
Arithmetic type parameters require v5; a literal or single constant works at v1.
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
!const INGOT = 16 * 9;
!export const CAPACITY = INGOT * 9;
!structure Liquid {
    amount: Radix<CAPACITY + 1>;
    temperature: Radix<!expr(INGOT * 2)>;
}
```

Through language 10, numeric constants are signed 64-bit integers. They may use earlier constants, `+`, `-`,
`*`, `/`, unary minus and parentheses; `!expr(...)` is optional. Division of
integers truncates toward zero. Forward names, runtime references,
division by zero and overflow are errors. Type parameters always evaluate at
build time, even with optional optimizations disabled. Imported constants obey
the same rules. Reference metadata permits navigation from a bound to its
constant declaration.

`Radix<B>` stores **0 through B - 1**, with base B. B must be in
`1..2147483648`, so every decoded field value fits signed int32.
Adjacent fields can share storage only when their base product fits and their
collection, scope and condition match. Slot offsets and multipliers in the
layout are authoritative; do not derive physical indices from field ordinals.

## Enums, arrays, aliases and transforms (language 6)

```jsonui
!language latest;

#definition BYTE Radix<256>
!const CHANNELS = 3;
!enum Mode : Radix<4> {
    Off;
    Warm = 2;
    Hot;
}
!using Status = Mode;
!using R = Radix;
!structure Channel {
    mode: Status;
    enabled: Boolean;
    brightness: BYTE !transform(V -> !expr(V / 255.0));
    shifted: R<16> !transform(+2);
}
!structure Header {
    channels: Array<Channel, CHANNELS>;
    matrix: Array<Array<Boolean, 2>, 2>;
    items: Array<ItemSlot, 2>;
}
{"namespace": "types", "root": {"controls": [
    !use Header as header;
    {"label": {"text": !ref(header.channels[CHANNELS - 1].brightness)}}
]}}
```

Enum member values default to zero followed by previous value plus one. Explicit
values accept constants and earlier members, including qualified `Mode.Warm`.
Values must fit the underlying Radix, but unnamed values, numeric aliases and
empty enum bodies are allowed. Enum fields pack exactly like their underlying
Radix; emitted leaf metadata retains the enum name and member values. Export
an enum using `!export enum`, or export a parent structure that uses a private
enum. Qualified members are compile-time constants, not native object accesses.

`Array<T, N>` has N elements indexed `0..N-1`. Its size is a compile-time integer
expression in `1..10000`; expansion is limited to 100000 leaves. T may be any
storage type or another array. Arrays flatten into paths such as
`channels[2].brightness` and repack with the enclosing structure. Indices in
structure field references must be compile-time integers, including template
parameters. An invalid static index is an error. This is distinct from ranged
`!use` arrays, whose records can have runtime selectors. Emitted structures keep
an `arrays` map with each array's element count.

`Boolean` is the numeric alias for `Radix<2>` and stores zero or one. It does
not add a native boolean transport channel. All builtin type names are PascalCase.

A numeric field's `!transform` changes its **read value**, while scripting still
writes the untransformed stored number. Use the lambda form shown above or the
short forms `!transform(+N)`, `(-N)`, `(*N)` and `(/N)`. Operands may contain
constant arithmetic. The transformation is inserted directly into the consumer
binding's `source_property_name`, with no helper controls/bindings. Explicit floating
literals become typed JSON `$variables` on the consumer, so they remain floats
even when the binding reads another control's property bag. A transform cannot
reference arbitrary native controls or apply to an entire structure, array or ItemSlot.
Nested fields preserve their transformations. Slot metadata and `.present`
continue to describe storage rather than transformed values.

### Self references in transforms (language 7)

```jsonui
!structure Box {
    other: Radix<4> !transform(+1);
    value: Radix<16> !transform(X -> !expr(X * this.other));
};

!structure Inventory {
    boxes: Array<Box, 2>;
    selected: Radix<16> !transform(X -> !expr(X + this.boxes[1].value));
};
```

`this` means the structure that declared the transform. A `Box` embedded in
`Inventory.boxes[1]` reads that same box's `other`, never another array element
or the parent. Dotted paths and nested arrays accept compile-time integer
indices/constants. Fields may be declared later in the same structure.

The lambda parameter reads its own **raw** stored number; a `this` leaf reads
that leaf's **transformed** value, recursively inlined in the consumer's single
`source_property_name`. In this example, raw `other = 2` and `value = 5` produce
`5 * (2 + 1) = 15`. Same-slot dependencies use the existing reader. Dependencies
in different slots use raw relays on the existing instance control; pack groups
already expose the raw leaves. No intermediate transformation binding is emitted.

Keep `!expr(...)` around a lambda body. Whole structures/arrays, ItemSlot,
missing fields, dynamic indices, direct self-reference and indirect cycles are
errors. Use the lambda parameter to refer to the field being transformed.
Dependency depth is bounded to 128; expanded source expressions to 131072 bytes.
Explicit float operands such as `/ 2.0` retain float32 semantics; the underlying
slot reconstruction and raw Radix decoding remain signed integer arithmetic.
See [one-slot decoding](SlotBusDecoding.md) for the actual bus expression and
integer comparison precautions.

`#definition NAME tokens` defines a line-based token macro after `!language`.
Uses expand after the definition and only as whole tokens; strings and comments
remain untouched. Replacements can use earlier or later macros defined before
the use site. Recursive expansion, duplicate definitions and expansion beyond
100000 tokens are errors. Macros remain local to their module.

`!using Name = OtherName;` aliases an earlier structure, enum, integer constant
or builtin type. Language 11 also accepts earlier static constants, preserving
the original value and array element type. Generic builtin aliases keep their parameters (`R<16>`).
Aliases can be exported with `!export using`. The right-hand side is a name,
not a specialized type expression. Unknown/forward targets and reserved names
are errors. For fixed specialized values, declare a structure or use a token macro.

## Structures and nested structures

```jsonui
!structure Stats {
    health: Radix<16>;
    click: ItemSlot;
}
!structure Player {
    stats: Stats;
    state: Radix<4>;
}
!structure World {
    player: Player;
    age: Radix<8>;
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

Example: `stats: Stats, collection("other_items"), condition(once);` changes all
transport leaves under `stats`. Scope supports `collection` and `global`.
Conditions support `always`, `once`, `visible`, `always_when_visible`,
`visibility_changed` and `none`. They govern provider reads; derived views still
react to their source dependencies. `once` consumes the first eligible attempt,
which need not find a provider value. A screen must actually provide the chosen
native producer. The fixed slot bus and pack groups require collection scope.

### Inheritance and reflection (language 10)

`!inherit(Base)` prepends the base's declarations in order, including nested types, array
bounds and transforms. Use `!inherit(A, B)` to combine earlier data structures without
explicit transports. The compiler visits bases from left to right. When two paths reach
the same declaration, its first occurrence determines its position. Independently
declared fields with the same name are ambiguous, even if their types match. A child
cannot redeclare an inherited field. Each child gets its own layout.

```jsonui
!structure TextRow { Text: ResizableString; }
!structure TemperatureRow !inherit(TextRow) { Reading: Radix<1000>; }
!structure Machine { Title: TextRow; }
!structure Cooler !inherit(Machine) { Body: TemperatureRow; }
!const MACHINES = !reflect(Machine).derived;
!const COUNT = !length(MACHINES);
!const NAMES = ["idle", "active"];
!structure Settings { Flags: Array<Boolean, !length(NAMES)>; }
```

`!reflect(T)` accepts a declared structure or a template type argument. The result has
`name`, `base` (first parent or empty for a root), `bases` (all unique ancestors in
depth-first order), `own_fields`, `fields` and `derived`. Fields preserve declaration order
and have `name`, `type`, `owner`, zero-based `index`, and `length` for fixed arrays. A nested
structure remains one field. The `derived` array enumerates visible descendants, including
indirect descendants, in declaration or import order at the point of reflection. Each
descriptor includes its zero-based `index`, `name`, `base` and `fields`.

Use `!reflect(T).fields(Row)` to select only properties declared as `Row` or a descendant
of it. The same filter works on `own_fields` and on descriptors in a static loop.
`!length(!reflect(T).fields(Row))` counts those properties at compile time, excluding
unrelated flags and the selector. The original declaration index remains in `index`. The zero-based
`position` counts only matching fields. For an optional group at the end, use
`!reflect(T).fields(Row).first_index(WrenchRow)`. This returns the first matching position
in the filtered rows, or `-1` when no such row exists. Both filters
include indirect descendants.

Within a controls array, iterate over the descriptors and interpolate their scalar members
into control or template names. For example, if the packet contains a frame named
`Cooler`, and the row templates accept a string parameter, a panel can use

```jsonui
!for row in !reflect(Cooler).fields {
    "${row.name}@hud.${row.type}<'${row.name}'>": {
        "property_bag": { "#line": !ref(p.Cooler.!name(row.name).Text) }
    }
}
```

`!name(value)` resolves a static identifier in a member access or type position. Invalid
identifiers are rejected. Static arrays support zero-based indexing, including chained
access such as `MACHINES[0].fields[1].type`. `!length` folds static arrays, string constants
(Unicode code points), fixed array members such as `Settings.Flags`, and reflection arrays.
The existing `!length(!ref(...))` packet syntax is unchanged.

### One active frame layout

A language 10 packet can store a tagged variant. Declare the base with just a zero-based
enum named `Type`. Each concrete case needs a distinct matching enum member.
An intermediate base may omit its tag when it has descendants.
An unused member such as `None` can represent an inactive frame.

```jsonui
!enum MachineKind : Radix<3> { None = 0; Oven = 1; Pump = 2; }
!structure Inspect { Type: MachineKind; }
!structure Oven !inherit(Inspect) { Temperature: Radix<1000>; }
!structure Pump !inherit(Inspect) { Flow: ResizableString; }
!structure Packet { Frame: Variant<Inspect>; } !transport(Binding, "#hud_title_text_string");
```

Read `!ref(p.Frame.Type)` to select the panel. Inside it, `!ref(p.Frame.!cast(Oven).Temperature)`
resolves a field offset at compile time. The concrete cast emits no binding.
When every descendant has a tag, loop over
`!reflect(Inspect).derived`, use `MachineKind.!name(item.name)` for the selector and
`!cast(!name(item.name))` for the layout. Each descriptor's `own_fields` excludes inherited
members. Declare all cases before using `Variant`. Case fields can be numbers, strings or (in `FrameRecords`) row arrays,
including nested structures of those fields, without transforms.

With `FrameRecords`, the frame contains the tag and the selected case's digits. The
compiler resolves `!cast` against the tail of the frame. The layout exposes
`Frame.Payload` as a zero-width descriptor with a `tag_field` and a `variants` map.
Use `!cast` to read the record. A tag without a corresponding structure adds no bytes.

A shared base can expose the same fields to several cases. For example, given a
`BlockInspect` root with a `Type` enum containing Tank, Pump and Basin, and a
declared `LiquidRow` type, use these declarations before the packet.

```jsonui
!structure WrenchInspect !inherit(BlockInspect) { IsWrenchActive: Boolean; }
!structure LiquidInspect !inherit(BlockInspect) { Liquids: ResizableArray<LiquidRow, 15>; }
!structure Tank !inherit(LiquidInspect) {}
!structure Pump !inherit(WrenchInspect) {}
!structure Basin !inherit(LiquidInspect, WrenchInspect) {}
```

Basin has one tag and both fields. A shared `!cast(LiquidInspect)` selects Tank
or Basin. The shared view joins the existing case inputs. Only the selected case
has a nonempty record once the update settles. Use the enum's `elements_ordered` for a control loop since `derived`
also includes intermediate bases. A numeric member can occur at different offsets
in different cases. For other fields, put the shared base first to keep the same
offset or cast to the concrete case. Variant arrays require `FrameRecords` and
compile-time indices. Use `!max_length` for the static limit, `!length` for the
runtime count and `[i].present` for a slot's visibility.

The default and `FrameHeaps` layouts expose `Frame.Type` and a single heap string
`Frame.Payload`. Its `variants` map
gives each case's `stride` and `fields`. After the standard three-byte text lead, write one
record using the same decimal digits as an array row, followed by its strings with their
own leads. Record offsets start after the payload lead. String pointers count bytes from
the beginning of that lead. Selectors route the payload once at the packet latch. Inactive
layouts receive an empty input. Only the selected layout's values are meaningful.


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
!structure PrivateStats { amount: Radix<16>; }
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

### JSON data

In language 11, `as data` imports a whole `.json` file as a static constant. The name before
it is the constant:

```json
[
    { "id": "grass_fiber", "title": "Grass Fiber", "x": 1, "star": false },
    { "id": "flint_axe", "title": "Flint Axe", "x": 4, "star": true }
]
```

```jsonui
!language 11;
!import Quests as data from "@ages/core/quests.json";

{
    "namespace": "book",

    !template<String Title, Boolean Star>
    "title": { "type": "label", "text": Title, "enabled": Star },

    "root": {
        "type": "panel",
        "controls": [
            !for quest in Quests {
                "${quest.id}@book.title<quest.title, quest.star>": { "offset": [!expr(quest.x * 34), 0] }
            }
        ]
    }
}
```

Read it like any other constant: `Quests[1].title`, `!length(Quests)`, nested arrays and
objects, and `!for`. `${quest.title}` interpolates member paths but not indices, so name an
entry with a loop or `!const quest = Quests[1];` first. It also works in the strings of an
`!expr`.

The file can have any JSON value at its root and may contain comments. The constant is
private to the importing module. The JSON file is one of its dependencies, so changing
the data recompiles the module.

### Reading static arrays

These work on every static array, whether it comes from a JSON file or a `!const`.

| Syntax | Result |
| --- | --- |
| `Book.pages[*].quests[*]` | One array with the quests of all pages. The path after `[*]` applies to every element |
| `Quests[*].id` | The `id` of every quest |
| `!find(IDS, "flint")` | The index of the first equal element, or -1 |
| `quest.shape ?? "square"` | The value on the right when the member or element does not exist |

The right side of `??` is a static value or an expression in parentheses. Several can be
chained. After `[*]` it applies to each element.

The examples below read this `book.json`:

```json
{
    "pages": [
        { "quests": [{ "id": "flint", "x": 1, "tasks": [{ "count": 1 }] }] },
        { "quests": [{ "id": "coal", "x": 5, "after": "flint", "tasks": [{ "count": 8 }, { "count": 2 }] }] }
    ]
}
```

```jsonui
!language 11;
!import Book as data from "book.json";
!const QUESTS = Book.pages[*].quests[*];
!const IDS = QUESTS[*].id;

{
    "namespace": "book",
    "map": {
        "type": "panel",
        "controls": [
            !for quest in QUESTS {
                "${quest.id}": {
                    "type": "panel",
                    "offset": [!expr(quest.x * 34), 0],
                    "$parent": !find(IDS, quest.after ?? "")
                }
            }
        ]
    }
}
```

### Reading a static array with a runtime number

An index can also be a number known only at runtime, so one panel can show whichever entry
is selected without a control per entry:

```jsonui
!language 11;
!import Book as data from "book.json";
!const QUESTS = Book.pages[*].quests[*];
!structure State { quest: Radix<128>; }

{
    "namespace": "book",
    "details": {
        "type": "panel",
        "controls": [
            !use State as state;
            { "title": { "type": "label", "text": QUESTS[!ref(state.quest)].id } },
            { "count": { "type": "label", "text": QUESTS[!ref(state.quest)].tasks[0].count } },
            { "second": { "type": "panel", "visible": !expr(!length(QUESTS[!ref(state.quest)].tasks) > 1) } }
        ]
    }
}
```

The index is a `!ref` or a native property such as `this.property.quest`. The lookup is a
value of its own or part of an `!expr`. It costs about three bindings, whatever the size
of the array: the compiler writes the column into one string and cuts the row out of it.

- The values read must be all strings, all booleans or all integers that fit signed int32.
- An entry without the member gives `""`, `0` or `false`. Use `??` to give another value.
- The index -1 and the index one past the end give `""`, `0` or `false` too, so -1 can mean
  that nothing is selected. Other indices outside the array are not checked.
- A lookup takes one runtime index. The other indices in its path are static.
- Texts the game would not keep, such as `"3 logs"`, are errors; see
  [text in expressions](#text-in-expressions).
- Field transforms cannot contain a lookup.

## Selecting controls by enum

In language 10, `!reflect<PanelType>::elements_ordered` returns a compile-time array
of enum values in declaration order. It preserves gaps, explicit values and aliases.
Use it directly in a static loop or bind it to a constant.

```jsonui
!language 10;
!enum PanelType : Radix<8> { Pump = 5; Compressor = 2; }
!const Array<PanelType> PANELS = !reflect<PanelType>::elements_ordered;

{
    "namespace": "example",

    !select_group<PanelType> PanelControlSelect !templated_as<... A> [
        !select_as<PanelType::Pump>
        !template<... T>
        "pump<A>": { "type": "panel", "layer": T[0] },

        !select_as<PanelType::Compressor>
        !template<Integer Layer>
        "compressor<A>": { "type": "panel", "layer": Layer }
    ];

    "root": {
        "type": "panel",
        "controls": [
            !for type in PANELS {
                !insert_control(!select_from<PanelControlSelect, 3>(type))
            }
        ]
    }
}
```

Declare the group inside the document root alongside the other control definitions.
`!select_as` maps an enum value to a control. Two entries cannot claim the same
value, including aliases. Looking up a missing value is a compile-time error.
A group without parameters can omit `!templated_as`, the `<A>` suffix and
`!template`. Use `!select_from<Group>(type)` to supply no arguments.

`!templated_as<... A>` names the argument list supplied after the group name
in `!select_from<Group, ...>(type)`. The selected control forwards that list
through `<A>`. A typed template checks each argument, including `Instance<S>`
references to ancestor data. A variadic `!template<... T>` exposes static
values as an array supporting `T[i]` and `!length(T)`.

Insertion expands into an ordinary control instance. The example emits Pump
first, then Compressor, with no lookup bindings. Use an explicit `visible`
expression in each panel to compare its enum value against the runtime frame
type. Runtime references cannot choose a template at compile time.

## Templates and repetition

`!template<Integer N>` declares a root-level reusable **control** definition.
An `@base<N>` reference specializes only its base, not the instance name.
Integer arguments are compile-time literals/constants; identical specializations are
reused. Language 8 adds typed value and storage-type parameters. Empty parameter/argument lists are supported. Arity mismatches, unknown
parameter types and recursive specialization fail. Structures are separate
storage types and do not acquire template parameters from this syntax.

| Parameter | Argument | Use in the template |
| --- | --- | --- |
| `Integer N` | `3`, `COUNT` | Numeric JSON values, expressions and offsets |
| `String Text` | `'Hello'` inside the JSON control key | `"text": Text`, `${Text}`, `!expr(Text + "!")` |
| `Boolean Enabled` | `true`, `false` | Boolean JSON values and expressions |
| `Radix<16> Level` | An integer from 0 through 15 | Numeric values and expressions |
| `Mode State` | `Mode.Active` or a declared member's numeric value | Numeric enum values |
| `Control C` | `common.button`, `local_template<3>` | `"child@C"`, `"wrapper@C"`, or a control-reference JSON value |
| `Type T` | `Radix<16>`, `Array<Boolean,4>`, `ItemSlot`, enums or structures | `!sizeof<T>`; `!use T as data` for structures |

```jsonui
!language 8;
{
    "namespace": "example",
    !template<Control C, String Text, Boolean Enabled>
    "wrapper@C": {
        "text": Text,
        "visible": Enabled
    },
    "main@wrapper<common.button, 'Hello, world', true>": {}
}
```

Forward parameters by name (`"child@wrapper<C,Text,Enabled>"`). String literals
inside a control key can use single quotes or JSON-escaped double quotes. Both forms
produce the same string.
String and Boolean parameters do not implicitly become integers or control references.
Storage-type arguments are compile-time types, never emitted as JSON values.
Specializations retain argument kinds and values when deduplicating.

In language 11 a String or Boolean argument can also be a static value, such as
`"row@book.title<quest.title, quest.star>"` inside `!for quest in Quests`. Its text needs
no escaping.

### Instance parameters (language 9)

`Instance<S> F` passes a `!use` instance from an ancestor into a template. The
argument is the instance name, not its type: an instance is a property of the
ancestor that declares it.

```jsonui
// wrench_hud.jsonui
!language 9;
!import { HudFrame } from "hud_frame.jsonui";
{
    "namespace": "wrench_hud",
    !template<Instance<HudFrame> F>
    "panel": {
        "type": "label",
        "text": !ref(F.Rate),
        "controls": [
            { "detail@wrench_hud.detail<F>": {} }
        ]
    },
    !template<Instance<HudFrame> D>
    "detail": {
        "type": "label",
        "text": !ref(D.Level)
    }
}

// hud_root.jsonui
!language 9;
!import { HudFrame } from "hud_frame.jsonui";
!import { panel } from "wrench_hud.jsonui";
{
    "namespace": "hud_root",
    "root": {
        "type": "panel",
        "controls": [
            !use HudFrame as frame;
            { "wrench@wrench_hud.panel<frame>": {} }
        ]
    }
}
```

A template whose parameters are all `Instance` compiles once, under its own
name, in its own file, whether or not that file instantiates it. Importing it
lets another file instantiate it; the imported name may be written with or
without its namespace. The site becomes:

```json
{
    "wrench@wrench_hud.panel": {
        "$jx_instance_F": "frame"
    }
}
```

The template's bindings read from the control
named by that variable, and the instance control relays every raw data leaf
for them. Field transforms are still inlined in the consumer. Forwarding to a
parameter with another name assigns `$jx_instance_D` from `$jx_instance_F`;
the same name is inherited without an assignment. Templates that mix
`Instance` with other parameter kinds specialize only the other arguments, so
different instances share one specialization. They are not importable.

The compiler checks that the instance exists, that a `!use` in an ancestor's
`controls` declares it, and that its structure is the same declaration as `S`
(the same name in another file is a different structure). Pack group members
cannot be passed. `!ref(F.item)` on an `ItemSlot`, `.present`, `F[i]` and
`!indexof`/`!collectionof` depend on one allocation and are errors. A
`Control` argument cannot carry Instance arguments.

### Requirements and compiler assertions (language 9)

`!requires(condition[, "message"])` states what a root control definition
needs from every place that instantiates it. It sits directly above the
definition's key, above `!template`, or between `!template<...>` and the key.
Several may be stacked. Nested controls take none: they are instantiated where
they stand, so a parent already decides whether they exist.

```jsonui
{
    "namespace": "wrench_hud",
    !requires(!ancestor_uses<HudFrame>, "wrench_hud.panel belongs under the HUD frame root")
    !template<Instance<HudFrame> F>
    !requires(true)
    "panel": {
        "type": "label",
        "text": !ref(F.Rate)
    }
}
```

Conditions are compile-time: integers, `true`/`false`, template parameters,
constants, `+ - * /`, `= < >`, `and`, `or`, `not`, parentheses and the
predicate `!ancestor_uses<S>`. That predicate holds at a site when a control
above it declares `!use S` (directly or in a pack group) in its `controls`, or
when the enclosing template has an `Instance<S>` parameter. The site itself,
its children and its siblings do not count.

The compiler checks every `"name@ns.definition"` site it compiles, including
sites of imported templates. A requirement the enclosing definition cannot
settle passes up to that definition, and is checked again at its own sites,
when the definition is a template, is derived from the required definition
(`"derived@ns.base"` at the root), or declares the needed predicates in its
own `and`-only `!requires`. Anywhere else an unproven `!ancestor_uses` is
false and the build fails at the site. Imported templates carry the
requirements they pass up. Requirements emit nothing.

`!compiler_assert(condition[, "message"])` fails the build when its condition
is false. It may appear among declarations, as an entry of the document root
object or after the document. It is evaluated after allocation, so it accepts
`!sizeof<T>` and `!offsetof<instance>`; `!offsetof` needs an instance name
that only one definition declares.

```jsonui
!compiler_assert(!sizeof<HudFrame> < 8, "HudFrame grew past its budget");
```

```jsonui
!const COUNT = 3;
!structure Record { amount: Radix<16>; }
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

## Static math and object iteration (language 11)

```jsonui
!language 11;
!const SEED = 0;
!const TIMES = [0.03, 0.05, 0.07, 0.05];
!const COUNT = !length(TIMES);
{
    "namespace": "example",
    !for i in range(COUNT) {
        !const angle = !rand(0.0, 6.283185307179586);
        !const radius = !rand(0.5, 1.05);
        !const offset = [!round(radius * !cos(angle), 2), !round(radius * !sin(angle), 2)];
        !const next = (i + 1) % COUNT;
        "frame_${i}": {
            "anim_type": "offset", "duration": TIMES[i],
            "from": offset, "to": offset, "next": "@example.frame_${next}"
        }
    }
}
```

In an object, each iteration adds its members directly to the surrounding object.
Duplicate keys fail compilation. In an array, each iteration still adds one value.
Within a loop's object body, `!const` evaluates once per iteration and stays in scope
until the closing brace. This lets both endpoints reuse the same sampled offset.

Static arithmetic accepts finite floating-point values. An operation with a float
produces a float. Integer division still truncates toward zero and `%` takes the
integer remainder. Static array indices, type bounds, enum values and
`range` arguments for both `!for` and `!use` accept the same arithmetic and
require an integer result.

- `!rand(min, max)` samples an inclusive integer range when both bounds are integers.
  A floating-point bound selects a floating-point sample. Reversed bounds are errors.
- `!rand(min, max, digits)` rounds a floating-point sample and clamps it to the bounds.
- `!sin(angle)` and `!cos(angle)` take radians.
- `!round(value, digits)` rounds to 0–15 decimal places, with ties away from zero.
  Omitting `digits` rounds to the nearest whole number.
- `!min(a, b, ...)` and `!max(a, b, ...)` return one of their numbers unchanged, so an
  integer stays an integer.

An earlier module constant named `SEED` supplies a signed 64-bit seed. It defaults
to zero. Each draw depends on that seed, the call's order among `!rand` calls in
the expanded module, and the enclosing range indices or array positions.
Changing whitespace, paths or worker counts preserves the samples. Inserting an
earlier call shifts later samples. All functions emit ordinary JSON numbers.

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

An `!expr` made only of numbers is computed while compiling. In language 11 this includes
decimals, so `"offset": [!expr(2.5 * 34), 0]` is a plain number that a layout axis can read.

### Text in expressions

The game reads the result of every text `+`, `-` or `*` again as a new token (traced in the
Windows build, `ExprToken::createStringToken`). A result does not stay text when it:

- starts like a number: `"1/"`, `"3 logs"`, `" 7"`, `".5"`, `"infinite"`, `"nano"`. It becomes
  that number and the rest is dropped;
- starts with `*`, `+`, `-`, `/`, `<`, `=`, `>` or `#`;
- is wrapped in quotes, or is one of the words `and`, `or`, `not`, `true` and `false`.

So `!expr(!ref(p.done) + "/" + !ref(p.total))` shows the sum: `1 + "/"` is the number 1. Start
a text that may begin with a number with `§r`: `!expr("§r" + !ref(p.done) + "/" + !ref(p.total))`.

### Reference scopes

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
interval. VS Code reports this as a non-blocking Hint (normally gray).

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

Each slot is a fixed 32-bit bus: RGB24 + count6 + damage2. Use a dyeable item
with maximum stack size 64 and maximum durability 4. Zero still occupies a slot
(count 1, black RGB, damage 0). JSONUI reconstructs one signed int32 payload in
one expression; field extraction accounts for the sign bit without float
arithmetic. Runtime scripts store the equivalent unsigned word. Schema version
3 emits no transport choice metadata. `!carrier` is removed, not deprecated.

### Transports (language 9)

A structure states how it travels with a trailing `!transport`:

- `!transport(ItemSlot)` or `!transport(ItemSlot, "collection")` is the item
  slot bus above. It is the default, on the `container_items` collection.
  Language 9 rejects the structure-level `!collection("name")`; write
  `!transport(ItemSlot, "name")`. Language 1–8 files keep `!collection`. Leaf
  `collection(...)`, `scope(...)` and `condition(...)` still override per leaf.
- `!transport(Binding, "#global_binding")` carries the structure as one text
  frame in a global string binding, such as the HUD subtitle. ItemSlot fields,
  leaf modifiers, packing modifiers and pack groups are errors there. Embedded
  structures take the transport of the frame; a Binding structure cannot be
  embedded itself.

Binding frames add two text types. Both count UTF-8 bytes.

| Type | Frame storage | Width |
| --- | --- | --- |
| `Radix<N>`, enums, `Boolean` | Zero-padded decimal, inline | digits of N−1 |
| `ConstantString<N>` | `§r` + N bytes, space padded, inline | N + 3 |
| `ResizableString` | Heap entry `[len][§r + bytes]` | W + len |
| `ResizableString<Max>` | Heap entry, at most Max bytes of text | at most W + 3 + Max |

Text types are only valid in a Binding frame: a structure with text fields and
no transport can be embedded in a frame as a section, but not `!use`d on the
item bus.

```jsonui
!structure Row {
    Code: Radix<100>;
    Bar: Radix<1001> !transform(/1000.0);
    Label: ResizableString<40>;
}
!structure Wrench {
    Background: Boolean;
    Rows: Array<Row, 4>;
}
!export structure HudFrame {
    Wrench: Wrench;
    Oxygen: Oxygen;
} !transport(Binding, "#hud_subtitle_text_string");

!compiler_assert(!validate(HudFrame));
```

The frame is `jsonuictv1:<hash>:` followed by one section per top-level field
and then the heap:

- The 17-byte header holds the transport version and a five-digit hash of the
  frame layout and binding. A frame from another layout is ignored.
- A section is `[`, a presence digit, its fields at fixed offsets, and `]`. An
  absent section has presence `0`, zero digits and space-padded strings.
- Heap entries follow declaration order, arrays unrolled. Each is a W-digit
  length, then `§r` and the bytes; an absent string has length zero. W is the
  digit count of the heap budget, 32768 minus the fixed size.
- No string may contain the header text `jsonuictv1:`. Every slice removes its
  prefix with string `-`, which deletes every occurrence, and each prefix starts
  with the header.
- Frames never contain NUL. The `§r` lead keeps text that starts with a digit a
  string; see [text in expressions](#text-in-expressions).
- A row string read into `#texture` is a path, never shown as text, so it is
  sliced from after its `§r` lead.

`!use HudFrame as frame` emits an instance control named `frame` holding:

- `__jx_frame_latch`, the HUD's latch. It is visible only while the binding
  holds a new frame with this header, and its `visibility_changed` copy into
  `#preserved_text` keeps the last frame when vanilla text replaces it.
- One property per section, each a single slice of `#preserved_text`.
- When the frame has heap entries, a walker that copies the heap and decodes
  each entry with `offset(k+1) = offset(k) + W + len(k)`.

`!ref(frame.Wrench.Rows[0].Bar)` is one slice of the section property, in the
consumer. Every slice binding is written as `(('%.Bs' * #s) - ('%.As' * #s))`
and is never rewritten by the expression optimizer. Transforms read the raw
digits from a second property. `!ref(frame.Wrench.present)` reads a section's
presence digit. Consumers in other files take the frame through an
`Instance<HudFrame>` parameter. Frame fields have no collection slot, so
`!indexof`, `!collectionof` and `at(...)` are errors.

`!sizeof<HudFrame>` is the fixed size in bytes. `!validate(Frame)` is valid in
`!compiler_assert` and lists every failed check: the fixed size fits the
ceiling with room for the heap, W counts the heap budget, every Radix width
holds N−1, sections are ordered without overlap, the header carries the
version and hash, and, when every `ResizableString` has a Max, the worst-case
frame fits. layout.json carries the whole frame under the structure and the
instance: header, hash, ceiling, fixed size, W, sections, field offsets and
widths, and the heap order with each Max.

### Packets (language 10)

Language 10 replaces the language 9 frame with a **packet**. The global binding is the
**channel**; it carries one packet structure, and a second `!use` on the same channel is an
error. Each top-level field of the structure is a **frame**. All text lives in one **heap**.

```
JSONUIC/{LANGVER}/{HASH}/{A}:{HEAP_SIZE}:[[frame],[frame],...]:[HEAP]
```

For example, with an address width of 2:

```jsonui
!language 10;
!structure Wrench {
    Title: ConstantString<6>;
    Count: Radix<100>;
}
!structure Note {
    Text: ResizableString<20>;
}
!export structure HudPacket {
    Wrench: Wrench;
    Note: Note;
} !transport(Binding, "#hud_subtitle_text_string");
```

```
JSONUIC/10/68540/2:14:[[1450607],[1545902]]:[§rWrench§rHi]
```

- The 19-byte header holds the language version, a five-digit hash of the layout and the
  address width A. The HUD latch ignores packets with any other header.
- `HEAP_SIZE` is A digits; `!heap_size(p)` reads it at runtime.
- Every number is decoded as `(slice - prefix + 0)`: a slice is still a string, and only
  `+ 0` in the same expression makes it an integer. Comparisons coerce strings, but
  `#collection_length` and sizes need the integer.
- A frame is `[`, a presence digit, its fields and `]`. Frames hold only digits and
  brackets.
- Numbers are zero-padded decimal, as in language 9.
- A `ConstantString<N>` field holds the A-digit offset of its heap entry and its character
  count. The entry is `§r` plus exactly N bytes, space padded.
- A `ResizableString[<Max>]` field holds the entry's offset, end and character count. The
  entry is `§r` plus the bytes.
- Offsets and ends count from the start of the packet. The heap has no separators or
  terminator, so the encoder may order entries freely and share equal ones.
- A is fixed at compile time: the digit count of the largest possible address, the fixed
  part plus the heap capacity, or the 32768-byte ceiling when a string has no Max.
- No string may contain `JSONUIC/`. Every slice removes its prefix with string `-`, which
  deletes every occurrence, and each prefix starts with the header.
- An absent frame has presence `0` and carries default values: zeros and empty strings.

`!use HudPacket as p` emits a zero-size control named `p` that is also the latch: it is visible
only while the channel holds a new packet with this header. Its visibility changes copy the
packet into `#preserved_text` and extract the frame headers. Declare the `!use` in a named child
control. Consumers must sit under that owner, which relays the frame headers and heap data.
With placement enabled, a single consumer decodes its own field. Multiple consumers of the
same field share a decoder at their nearest statically addressable common ancestor. Separate
runtime scopes and dynamic control names keep independent decoders. With decoder optimization
enabled, a `ResizableString` read combines both addresses and the heap slice in one binding
when the record and heap share a source. Dynamic grid rows keep separate bindings because
the index belongs to the item. Only `!length` reads character counts. Byte length needs no
text slice.

| Intrinsic | Value | When |
| --- | --- | --- |
| `!length(!ref(p.F.Text))` | Character count | runtime |
| `!byte_length(!ref(p.F.Text))` | UTF-8 bytes without the `§r` lead | runtime |
| `!max_length(!ref(p.F.Text))` | N, or Max; unbounded strings have none | compile time |
| `!length(!ref(p.F.Rows))` / `!max_length(...)` | Array length | compile time |
| `!heap_size(p)` | Heap bytes in the current packet | runtime |

The emitted layout.json holds the header, address width, frame and field offsets, and every
string's `offset_at`, `end_at` and `characters_at`, so a script encoder can be generated from
it. Language 9 files keep their frames.

#### Independent frame heaps

Use `!transport(Binding, "#hud_title_text_string", FrameHeaps)` to isolate views when one
packet carries several independently updated frames. The default transport keeps the
shared heap. Switching modes changes the layout hash. Deploy the generated UI and
matching encoder layout together.

```text
JSONUIC/10/<hash>/<A>:[total directory...]:[frame0][frame1]...:[heap0][heap1]...
```

The bracketed directory starts with the total heap payload size for `!heap_size`,
excluding brackets. Each frame has four consecutive A-digit numbers at `directory_at`.
They give its absolute start and byte size (including its brackets), followed by its
heap's absolute start and byte size (excluding brackets). Entries follow declaration
order without separators. The frame positions are fixed at compile time. Use the
directory to locate variable heaps, since text can contain brackets.

The encoder shares equal entries only within a frame. Each local string address,
string end and array block offset counts UTF-8 bytes from the beginning of
`heap_prefix + heapContents`. The decoder adds `heap_prefix` locally to keep prefix
subtraction unambiguous even for numeric rows. Do not transmit this prefix. Empty
arrays have offset zero. Variant records retain their own record-relative offsets.
`heap_start` marks the first heap's contents. Each additional heap adds two separator
bytes to the packet size, even when empty.

The latch reads each fixed frame and each required heap directly from the incoming
packet. Heap slicing reads both bounds in the same expression to avoid mixing old
addresses with new data. Consumers watch these local results. Moving an unchanged
heap does not change either local input. A numeric-only frame needs no heap slice.

#### Variable frame records

With decoder optimization and placement enabled, `FrameRecords` shares a single
text slice for multiple constant indices of a fixed scalar radix array in a control
definition. This applies to variant fields too. Use separate arrays per measurement
to isolate notifications. The compiler derives the byte bounds and protects leading
zeros with a local `|` marker. A single index reads the record directly. The wire
layout is unchanged.

Use `!transport(Binding, "#hud_title_text_string", FrameRecords)` for a variable-size
frame followed immediately by its private string contents. The directory stores
the total string bytes for `!heap_size`, followed by one A-digit absolute end per
frame except the last. For three frames, the packet looks like this.

```text
JSONUIC/10/<hash>/<A>:[total end0 end1]:[frame0]strings0[frame1]strings1[frame2]strings2
```

Spaces between numbers are for readability only. Each `end_at` names the location
of an exclusive end in the directory. The first frame starts at its static `offset`.
Each later frame starts at the preceding end. The last frame extends to the end
of the packet. Text may contain brackets, so use the boundaries to find each frame.

Within each pair of frame brackets, write the fixed prefix, the selected variant
record (at most one per frame), its live array rows in declaration order, then
the live rows of frame-level arrays in declaration order. The fixed stride of a
case includes the count and offset of each array declared by that case. The prefix already holds the tag. Omit unused slots and use offset zero
for empty arrays. Each array offset and each string address or end counts UTF-8
bytes from the opening frame bracket. For example, if the bracketed digits take
40 bytes including both brackets, the first string lead starts at offset 40.

Each case selector tests the same frame it forwards. For a leading two-digit
tag such as 09, it compares the first four bytes against `[109`. A static array
slot reads its count and record address from the incoming frame. When the slot
uses text, the decoder keeps the row and the frame together and adjusts the
text offsets by the size of the row plus its leading colon. These operations
are local to the UI and add no bytes to the packet.

The layout's frame positions, widths and `fixed_size` describe the packet with
empty tails and no strings. Advance each end by all tails and strings through
that frame. The latch reads the bounds and data from one packet property.
Moving an unchanged frame leaves its local slice unchanged. This format replaces
the separate heap ranges used by FrameRecords in alpha.57. Deploy both sides together.

#### ResizableArray

`Rows: ResizableArray<Row, Max>;` holds 0 to Max rows of a structure whose fields are numbers
and strings (no `!transform` yet). The frame holds the row count and the offset of row 0, each
A digits. Outside `FrameRecords`, rows sit back to back in the heap at a fixed stride: numbers as zero-padded
digits, strings as pointers into the heap, as in frames.

Use a static loop to keep controls instantiated. The type-level `!max_length` reads
the capacity at compile time. The instance's `!length(!ref(p.Wrench.Rows))` is the runtime
count. A constant index must fit the declared capacity. Its `.present` flag is true exactly
when the current count exceeds the zero-based index.

```jsonui
!for i in range(!max_length(Wrench.Rows)) {
    "slot_${i}": {
        "type": "label",
        "enabled": !ref(p.Wrench.Rows[i].present),
        "visible": !ref(p.Wrench.Rows[i].present),
        "text": !ref(p.Wrench.Rows[i].Label)
    }
}
```

The packet owner gates the packet and record address for each referenced static slot.
An absent slot receives empty input. Use its values only while present. Heap updates follow
a binary tree ordered by slot index. An absent slot stops updates to its descendants,
which are also absent. This keeps notification depth logarithmic even when every slot
is in use. A shrinking array can still send a final clear to previously active controls.
Slots that only read `.present` need no heap binding.

For dynamic grids, a row field can instead take a runtime index. In a
grid item that is its `#collection_index`, from a `collection_details` binding on the array's
own collection:

```jsonui
!structure Row { Code: Radix<100>; Label: ResizableString<20>; }
!structure Wrench { Rows: ResizableArray<Row, 8>; }
...
!template<Instance<HudPacket> F> "row": {
    "type": "label",
    "text": !ref(F.Wrench.Rows[!ref(this.property.collection_index)].Label),
    "property_bag": { "#code": !ref(F.Wrench.Rows[!ref(this.property.collection_index)].Code) },
    "bindings": [ { "binding_type": "collection_details",
                    "binding_collection_name": !collectionof(!ref(F.Wrench.Rows)) } ]
},
!template<Instance<HudPacket> F> "rows": {
    "type": "grid",
    "size": [ 160, "default" ],
    "collection_name": !collectionof(!ref(F.Wrench.Rows)),
    "grid_item_template": "hud.row",
    "grid_rescaling_type": "horizontal",
    "property_bag": { "#maximum_grid_items": !length(!ref(F.Wrench.Rows)) }
}
```

- Use a grid, not a `stack_panel` factory. The game binds the items a grid creates, but never
  the children a factory creates (until an ancestor is hidden and shown again), so factory
  rows stay blank. Grid cells are fixed: the template has a fixed size, and the grid is one
  template wide for one column.
- The index is any runtime expression. The row reads the packet and the array offset from
  the owner and extracts one record at `offset + index * stride`. Reads with the same index
  share the record and slice numeric fields locally. Only string payloads need further
  full-packet slices.
- The row template takes the packet as an `Instance` parameter; grid items see the variables
  of the grid's scope, so each row inherits `$jx_instance_F`.
- `!length` of the array is the runtime count, `!max_length` is Max, and `!collectionof` is
  the collection name. `!length`, `!byte_length` and `!max_length` work on row strings.
- layout.json gives the array's `count_at`, `offset_at`, `max_rows`, `stride` and
  `row_fields`, each with its `relative_offset` and width.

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

`!compiler optimize disable/max` or `!compiler optimize fold/constexpr/bindings/trees/payloads/decoders/relays/placement/names
enable/disable` configures optional optimizations before the document.
Required type bounds, constants, repetition and allocation always evaluate.
These settings do not change packing or native float/string/comparison rules.

### Generated binding optimization

The `bindings` pass is enabled by default. Disable it independently with
`!compiler optimize bindings disable;` to compare emitted code and behavior.
It applies only to compiler-generated views:

- Common subexpression elimination (CSE) reuses identical reference imports
  within one control, including an existing output property when it already
  supplies the same value. Source identity, scope flags and conditions must match.
- Binding fusion embeds references into the final `source_property_name` when
  all runtime properties come from the same source context. A consumer-local
  property or a different source scope prevents fusion. Typed literal properties
  move to consumer construction variables so a named source bag cannot hide them.
- Repeated arithmetic retains one calculation producer rather than duplicating
  its work through inlining. Identical calculations shared by distinct controls
  can be hoisted to their statically proven pack-group owner. Typed literal
  variables move with them; consumer-local or unresolved dependencies cannot move.

These passes add no controls, do not rewrite authored bindings and do not change
physical slot readers, packing, layout artifacts or compatibility hashes. CSE
matches generated reads and complete view expressions; it does not reassociate
arithmetic or factor arbitrary native expression subtrees. Native delimiter
separators and integer/float distinctions remain intact.

On the Forge screen analyzed for this implementation, the pass reduced the
authored generated-document binding count from 1455 to 1252, with the same
layout artifacts. This measures emitted definitions, not live bindings or FPS.


### Native expression analysis

Generated expressions have a separate native-syntax analyzer. It constructs an
operator tree, infers types from literals and proven transport sources, and
emits the parentheses required by precedence. Right-hand arithmetic groups
retain their evaluation order; floats are never reassociated. Authored native
binding strings are not rewritten.

Integer `+ 0`, `- 0`, `* 1` and `/ 1` can disappear when the operand is proven
integer. Boolean casts, unknown/string operands and float signed-zero behavior
are preserved. Native zero division returns its left token, so possibly-zero
divisors constrain type inference. Redundant boolean `= true` comparisons can
collapse when the emitted result remains boolean. Native delimiter separators
are applied after simplification, and only where still required: `+ 0` after
numbers and booleans, `+ ''` after text.

The analysis runs before and after binding fusion under the `bindings` option.
It does not remove dependency reads or fold unknown runtime values.

### Whole-slot payload transport

`!compiler optimize payloads disable;` disables the default payload transport
pass independently. For compiler-owned pack groups it relays each reconstructed
32-bit slot through the existing group and owner, then performs the original raw
field extractions on that owner. This replaces two relays per field with two per
slot; consumer transforms stay next to their consumers. Physical channel reads,
collection indices, conditions, signed integer extraction and layout artifacts
remain unchanged. There are no additional controls. Authored consumers of the
intermediate group/reader controls prevent relocation.

For the Forge fixture, 145 field decoders move to the existing data owner and
17 slot relay pairs replace 145 field relay pairs, removing 256 runtime binding
instances. This is distinct from tree deduplication, which reduces declarations
without reducing inherited runtime instances.

### Control tree anti-unification

The `trees` pass is enabled by default and can be disabled independently with
`!compiler optimize trees disable;`. It runs after binding optimization. It
compares siblings and specializations of the same template, shares their common
structure in an ordinary JSONUI definition, and turns differing scalar leaves
into parameters. Raw layout/grid arrays (`size`, `min_size`, `max_size`,
`offset`, `grid_position`, `grid_dimensions`) and color arrays (`color` and
every `*_color` property) parameterize the whole array; the native readers do
not resolve variables inside its axes or channels, so a parameterized channel
would draw black. A property bag with both `#item_id_aux` and `#item_name` is passed whole:
the game looks up the item's number while it loads the definitions, before variables exist,
so the name has to stay literal. Repeated combinations of differences reuse one parameter.
Native `$name@$base` keys can parameterize child names and inheritance targets;
instance names, order, collection indices and grid positions remain unchanged.

For example, cells whose only differences are their indices and expressions
become thin inherited controls:

```json
{
    "namespace": "example",
    "shared_cell": {
        "type": "label",
        "$index|default": 0,
        "$expression|default": "(#value * 2)",
        "collection_index": "$index",
        "text": "#text",
        "bindings": [
            {
                "binding_type": "view",
                "source_control_name": "data",
                "source_property_name": "$expression",
                "target_property_name": "#text"
            }
        ]
    },
    "cell_0@example.shared_cell": {
        "$index": 0,
        "$expression": "(#value * 2)"
    }
}
```

Each parameter is declared as `$name|default` in the shared base and assigned
as `$name` directly in each derived instance. A source expression remains one
expression-valued parameter read by the native binding getter. Conditional
`variables` blocks are not parameter declarations; blocks without a satisfied
`requires` condition cannot supply these values in the game. No additional
expression binding or control is introduced. Plain parameters preserve their
JSON scalar type, including explicit floats.
Compiler-owned literals needed by an expression parameter are copied into its
derived construction scope. Their canonical variable names sort before the
parameters, so native initialization never depends on a later inherited local.
Single-use internal template specializations with empty instantiations are
inlined before factoring; shared, dynamic or modified references retain their
definitions.
Compiler-owned temporary names are normalized locally; authored names and
quoted literal contents remain untouched. Source mappings follow the shared
body or the corresponding instance parameter.

The pass requires matching dictionary shape, array arity, control type and base.
Its general tree matching excludes physical slot readers, modifications, existing root `variables`
blocks and varying `$alias` values whose construction scope cannot safely move.
Groups with negligible byte savings stay inline. Slot decoders, layout artifacts
and compatibility hashes remain unchanged.

A final, separate step shares compiler-generated pack-group readers only when
their bodies are identical except for `collection_index`. Each slot retains its
instance name, native collection bindings and payload reconstruction. The shared
body declares an index parameter with `|default`; instances override that index.
Containing groups remain protected from general tree matching.

For the Forge fixture, four shared bodies replace 81 repeated trees (54 item
cells, eight complete liquid trees, two fuel controls and 17 physical readers). Sixteen single-use
liquid specialization definitions are inlined. Combined with payload transport,
Before decoder sharing and the additional fusion passes, 244 binding declarations
remained, versus 356 before physical reader sharing and 612 before these changes. Inherited
instances still create their own runtime bindings; tree sharing alone does not
establish native parsing time or FPS.

### Decoder sharing, direct relays and compact symbols

`!compiler optimize names enable;` compacts proven compiler-owned pack-group
properties, including raw fields, transported payloads and decoder helpers.
It is enabled by default (`optimize max`); `!compiler optimize names disable;` retains descriptive names. Authored properties and quoted expression literals are preserved;
short names avoid existing symbols. Public layouts and field paths stay stable,
and source mappings follow renamed property-bag keys. Private generated names
are not a cross-file binding API when this option is enabled.

Tree factoring also compares native expression ASTs. Matching operators retain
one shared expression; differing integer/property leaves become parameters.
Quoted literals, differing operators and construction-time aliases are not
reinterpreted as property parameters. Typed literal dependencies stay with the
shared expression instead of being evaluated early in derived arguments.

Binding fusion may inline a cheap expression into two distinct consumers (at
most six operations). Repeated reads inside one expression and larger fanout
retain their shared producer. Matching boolean guards can remove an integer
mask; floating-point operations are not reassociated or treated as integer casts.

`!compiler optimize decoders disable;` disables common-subexpression extraction
from relocated raw decoders. It compares exact arithmetic subtrees, introduces
an adaptive budget of at most 128 ordered helpers per owner, and requires estimated byte and
operation savings. Helpers follow payload imports and precede their consumers.
This shares existing integer arithmetic without assuming carriers are valid.

`!compiler optimize relays disable;` retains the intermediate pack-group relay.
The direct form removes only generated unconditional, globally resolved view
relays. Owners read the same named readers directly. Readers remain in their
original collection panels and retain indices, paths and channel bindings.
Authored/scoped/conditional relay contracts are left intact.

The alpha.29 Forge fixture emitted 90,262 compact bytes and 257 declared bindings.
Relative to alpha.28, fusion removes 108 instantiated bindings, direct relays
remove 17 and decoder CSE adds 32: a net reduction of 93. Declaration counts
alone do not measure instantiated binding counts or native frame time.

### Consumer placement and parameter reduction

`!compiler optimize placement enable/disable;` controls decoder placement (enabled
by default). The declaration owner is an allocation boundary, not a mandatory
computation location. The pass follows field uses and decoder dependencies,
placing computations at the nearest proven common consumer ancestor. Fields
read together share a source scope. A component with one binding consumer and
one upstream scope can be substituted directly into that consumer's expression.

Physical readers and layout paths stay fixed. The analysis follows explicit
control children and single empty local inheritance instances. Reused or dynamic
definitions, opaque binding arrays, authored reads and scheduled bindings retain
conservative placement. No external factory hierarchy is assumed. Initial
property values move with their decoder; arithmetic grouping is preserved.

Tree anti-unification removes redundant integer parameters when all known
instances prove a constant offset from another parameter. Floats and raw array
axes are excluded. Generated parameter names can also be compacted by `names`;
default declarations, references, source mappings and initialization order are
preserved.

Decoder CSE now prices emitted references and binding overhead, weights repeated
division more heavily and stops when no profitable candidate remains. The
helper budget scales with the decoder count up to 128 per owner, with at most
three helper dependency levels. These are static cost heuristics, not measured
frame-time savings.

### Compilation stages and statistics

The CLI prints short `compile`, `link`, `interface`, or `cached` lines to stderr.
JSON stdout stays valid. The filter adds elapsed milliseconds for each executed
compile, interface generation and link batch, plus total build time. Use `--verbose` for
stage names and detailed multiline statistics. The Regolith filter defaults to
the same short stage labels; set `settings.verbose: true` for stages with elapsed
milliseconds and detailed statistics, including modules with no UI controls. Stages cover parsing/allocation, lowering, native expression analysis, binding
optimization, payload transport, control tree optimization and layout emission; disabled passes
are omitted.

The verbose summary reports declared bindings (and view bindings), static control
bodies, top-level definitions, template specializations, output bytes and
compilation time. Tree statistics include shared bases, factored instances and
inlined specializations and compact bytes saved. Payload statistics report
relayed slots, relocated field decoders and removed binding instances. Expression
statistics count changed generated expressions across both analysis passes.
Control bodies include shared definitions and thin aliases;
the counts do not expand inheritance, factories or runtime collections.

Regardless of verbosity, `--plan` includes `statistics` and `stages` alongside its existing document,
artifacts and dependencies. `statistics.output_bytes` counts serialized UI JSON
plus its trailing newline, honoring `--compact`; it excludes layout artifacts
and the plan envelope. `statistics.optimization.control_trees.saved_bytes`
compares complete compact documents before and after factoring.

Library hosts can call `Result::statistics()` and set `Options::onStage` to
observe progress. The compiler library itself performs no console output, so
embedding it in an LSP cannot corrupt the protocol stream.

### Compiler logging defaults

All optimization passes are enabled by default, equivalent to `!compiler optimize max;`.
Use individual `disable` directives or `!compiler optimize disable;` to opt out.

`!compiler verbose enable;` enables detailed stage and optimization logs for the entry
file; `!compiler verbose disable;` is the default. Later directives override earlier
ones. Imported files do not change the entry file's logging preference. `--verbose`
(or the filter's `verbose: true`) explicitly enables detailed logs regardless of the
source directive. Logging settings do not affect generated JSON or layouts.

### Incremental Regolith builds

The filter compiles each source into a persistent `.jxo` and links the objects
together against native declarations. Set `bedrockUi` to the bedrock-samples UI
directory to cache `bedrock.jxi`; changed, added or removed files regenerate it
with `--interface`. Project native UI JSON files produce a separate catalog.
Link inputs and catalogs are fingerprinted together so removed symbols cannot
hide behind an unchanged source's cached output.

The filter caches successful compilation plans in the project's
`.regolith/cache/jsonuic` directory. Unchanged files log `cached FILE`
and do not launch the compiler, even when Regolith recreates the temporary pack.
Generated JSON, layout manifests and declarations are restored from the plan;
registration and output collision checks still run on every build.

Cache validity uses content hashes of the source, transitive imports, import-scope
configuration (including newly created ancestor configurations), the compiler
binary and filter implementation. Output formatting changes also invalidate the
cache. Verbosity and registration settings do not require recompilation. Unrelated
files and timestamp-only changes do not invalidate a plan. Missing dependencies
recompile and report normal diagnostics; a missing or corrupt cache falls back to
compilation. Virtual archive dependencies currently bypass caching. Delete this
directory to force a full rebuild. The cache is never exported into either pack.

## Compiled objects and native interfaces

The direct `jsonuic INPUT.jsonui` command remains available. Separate compilation
uses `--compile` (`-c`) and `--link` (`-l`):

```sh
jsonuic --interface vanilla/resource_pack/ui -o vanilla.jxi
jsonuic --interface pack/ui/native.json -o native.jxi
jsonuic --compile pack/ui/common.jsonui pack/ui/forge.jsonui --out-dir build/objects
jsonuic --link build/objects/common.jxo build/objects/forge.jxo \
  --reference vanilla.jxi --reference native.jxi --out-dir build/ui
```

Both compile and link accept multiple inputs. Compilation produces one `.jxo`
per source; linking produces one `.json` per object, retaining each document's
namespace. `--out-dir` places these outputs in a directory, using input basenames.
Basename collisions are errors. With one input, `-o FILE` sets an explicit output;
otherwise the default is the input path with its extension replaced.

`--interface` reads ordinary `.json` definitions, including vanilla and other
native UI files. Multiple files or directories produce one combined `.jxi`.
Directory traversal is recursive and deterministic; registration/global-variable
files without a namespace contribute no control declarations. `.jsonui` files
must be compiled, rather than catalogued. A `.jxi` contains names, inheritance,
variables and property names; it neither embeds implementations nor provides
preview data. The editor still needs the original native definitions to render
inherited controls.

Linking resolves static control inheritance, grid templates and factory control
IDs against all supplied objects and repeatable `--reference FILE.jxi` catalogs.
Missing symbols and duplicate definitions across objects are link errors. No
catalog is required for a self-contained set of objects. Dynamic names such as
`$template` remain runtime references. A catalog asserts that a native symbol
exists; its declared base does not make the linker load native implementations.
The compatible direct compilation command does not enforce external linkage.

Objects contain compiled definitions, protocol artifacts and metadata, plus a
separate section holding parsed pieces and their source dependencies. Compilation
performs lowering and optimization; linking reconstructs the compiled output and
validates references without reading original sources or rerunning those passes.
Native float values such as `1.0`, ordering, and source locations survive the
binary round trip. Objects are versioned and checksummed; incompatible objects
must be recompiled. Obsolete or corrupt incremental caches trigger a cold compile.

Running `--compile` again checks the entry and resolved imports. Unchanged objects
are reused without rewriting their files. If a source changes, unchanged direct
control bodies can reuse parsed values and relocated source mappings. Changes to
semantic headers or imports invalidate dependent pieces. Stateful template/loop
expansion is conservatively reparsed.

Safe literal edits to native control properties (including text, texture, size,
offset, color and alpha) can update the compiled document without rerunning
optimization or decoding the parsed cache. Source locations are relocated lazily
when metadata is requested. The compiler records sharing candidates and size
thresholds; edits that could change sharing, native references, templates or
other optimizer dependencies fall back to compilation. Structural changes still
run global optimization. Library hosts can explicitly attempt this path with
`ObjectFile::tryUpdateLiterals`; `compileObject` provides the normal fallback.

All input validation, linkage and destination collision checks finish before
output publication. Each changed output replaces its previous file using a
temporary sibling. Link errors preserve existing outputs. Layout destinations
are resolved at compile time, so links do not require original import configuration
files; `--shared` at link time can redirect `@shared` layout artifacts.

`--profiler` works in all three modes. `--link --plan` emits one plan object for a
single input or an ordered array for multiple inputs, without writing outputs.
`--metadata` and `--layout` are available for a single linked object.
