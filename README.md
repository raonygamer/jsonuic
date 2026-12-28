# jsonuic

C++20 library and command-line compiler for `.jsonui`: JSONUI with build-time
structures, mixed-radix storage allocation, imports and live member references.
Emits ordinary Bedrock JSON, a layout manifest, and editor metadata.

See the [language guide](docs/LanguageGuide.md) for evaluation stages, integer
type parameters, nested structures, imports, references, packing and emitted
contracts. Hosts can use `jsonuic/LanguageDocumentation.hpp` for the same
feature documentation supplied by the editor's hover and completion UI.

Every `.jsonui` file and imported module must start with `!language N;`, where
`N` is **1..11** or **`latest`** (the highest version supported by the compiler). Newer features produce a source-located error in older versions;
imports cannot declare a newer version than their importer. See the
[version feature table](docs/LanguageGuide.md#language-version-declaration).
Code snippets below are fragments to place after that header unless shown otherwise.

## Build

CI builds `main` and release tags with sccache for C/C++ and Rust. Main builds
populate the GitHub Actions cache for later tags; caches scoped to different
tags cannot be shared. Windows uses Ninja Multi-Config with MSVC. Cache statistics
are reported in build logs; only tags publish prereleases. The first build is cold.

Requires CMake 3.24+, C++20, Rust/Cargo (stable) for archive-enabled host builds, and nlohmann/json 3.10+ (CMake package, or an existing
`nlohmann_json::nlohmann_json` target when embedded).

```sh
git submodule update --init --recursive
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
build/jsonuic examples/addon/RP/ui/reservoir.jsonui \
  --shared examples/addon/shared \
  -o build/reservoir.json \
  --layout build/reservoir.layout.json \
  --metadata build/reservoir.metadata.json
```

Register the emitted JSON in the resource pack's `_ui_defs.json`. `.jsonui` is
source code; Minecraft does not read it. Keep generated output outside the
editor's source pack to avoid loading both definitions.

## Separate compilation

```sh
jsonuic --interface vanilla/resource_pack/ui -o vanilla.jxi
jsonuic --compile common.jsonui forge.jsonui --out-dir build/objects
jsonuic --link build/objects/common.jxo build/objects/forge.jxo \
  --reference vanilla.jxi --out-dir build/ui
```

`.jxo` objects retain parsed pieces for incremental compilation and compiled
output for fast linking. `.jxi` catalogs declare symbols from vanilla or other
ordinary `.json` UI definitions; project `.jsonui` dependencies are linked as
objects. See [object and interface semantics](docs/LanguageGuide.md#compiled-objects-and-native-interfaces).

## Syntax

```jsonui
!language 5;

!export structure ReservoirLiquid {
    type: Radix<16>;
    amount: Radix<6076>, scope(collection), condition(always);
    offset: Radix<65>;
    click: ItemSlot;
} !collection("container_items");
```

Radix takes a base and stores values from zero through base minus one. The fields above use bases 16, 6076, 65 and fit in one
32-bit slot payload. `click` reserves the next slot. It does not create
a visible item renderer; presentation remains authored JSONUI.

Adjacent compatible radix fields pack by default. `ItemSlot` breaks the group;
`!aggressive` (also spelled `!pack_aggressive`) uses deterministic first-fit packing across those boundaries
and places item slots afterward. Collection, scope and condition must match to
share storage. Incompatible fields start a new slot. A member can override the
default with `collection("name")`. Radix sources require `scope(collection)` because the fixed bus reads one
physical item. Conditions use Bedrock's binding-condition names. Global property
references remain available through ordinary JSONUI bindings.

```jsonui
!import { ReservoirLiquid } from "@shared/reservoir.jsonui";
{
    "namespace": "example",
    "main": {
        "type": "panel",
        "controls": [
            !use ReservoirLiquid as liquid at(15);
            { "label": { "type": "label", "text": !expr("Amount: " + !ref(liquid.amount)) } }
        ]
    }
}
```

`!use ReservoirLiquid;` defaults the instance name to `ReservoirLiquid`.
`as name` names an instance, `at(index)` sets its first slot. Otherwise allocation
starts at zero and advances per collection. Each top-level control definition
has its own instance and allocation scope. Overlaps are errors. Instances can
be referenced before their textual declaration within that definition.

`at(...)` accepts integer arithmetic and compile-time layout queries:

```jsonui
!use ReservoirLiquid as first at(15);
!use ReservoirLiquid as second at(!offsetof<first> + !sizeof<ReservoirLiquid>);
```

`!sizeof<T>` is the structure's physical slot span after packing;
`!offsetof<control>` is an already allocated instance's starting slot.
Forward offset queries are errors (ordinary runtime `!ref` can refer forward).
These queries work inside `at(...)`, including loop indices and parentheses.

`!ref(instance.member)` becomes a live view binding, not a compile-time value.
Use `!indexof(!ref(instance.member))` for the field's final physical slot index
and `!collectionof(!ref(instance.member))` for its collection name. These are
compile-time literals for both radix and ItemSlot fields, including indexed
templates and pack groups. They do not generate bindings or decode a radix value.
`!indexof` also works inside `!expr` arithmetic. Both require a field reference
without `.present`.
For `ItemSlot`, it exposes the allocated index. `!expr(...)` combines references
and Bedrock runtime arithmetic. Write a float denominator for fractional
division: `!expr(1.0 - !ref(liquid.amount) / 6075.0)`. Floating constants are
hoisted into property bags because native expression tokens can lose their
float type. Generated unpacking uses bounded comparison/subtraction chains,
not float-sensitive integer division. Derived views use dependency updates;
field conditions govern their source reads.

Arrays also accept bounded compile-time repetition:

```jsonui
"controls": [
    !for i in range(3) !use ReservoirLiquid as "liquid_${i}";
]
```

`range(end)` and `range(start, end, step)` have an exclusive end and positive
step. Loop variables can be numeric JSON values, indices, or `${i}` interpolation
inside strings. Quoted interpolated reference names work too:
`!ref("liquid_${i}".amount)`. Comments and trailing separators are accepted.
No arbitrary script execution or textual directive replacement occurs.

## Pure library and host responsibilities

Link `jsonuic::Compiler` and include `jsonuic/Compiler.hpp`.
`Compiler::compileText(sourceId, text)` returns a `Result`; it performs no file
access, writes, network calls or environment lookups. Supply
`Options::resolveImport(importer, specifier)` to return another `{id, text}`.
Stable IDs enable cycle detection and source navigation. Hosts can serve
unsaved buffers or virtual sources. An import only brings in exported structure
declarations; it does not allocate instances or include another UI document.

The CLI implements relative paths and `@shared/` through `--shared`. The editor
adapter finds the nearest ancestor's `shared/` directory. The addon directory
is never a dependency of the compiler library. Scripts may read the emitted
plain JSON layout through their build system; configuring a TypeScript alias
and bundling shared assets is the script host's responsibility.

`Result` contains compiled JSON, structure/instance layouts, dependencies,
declaration symbols, reference targets, exact UTF-8 source spans and JSON-pointer
mappings. `metadata()` serializes the editor sidecar. Hosts translate byte spans
to their protocol's position encoding (e.g. LSP UTF-16). Errors retain partial
declarations for completion while typing. Failed compilation must not replace
the last valid preview or generated artifact.

The layout manifest's `structures` contain relative layouts; `instances` contain
concrete indices and collections, keyed by `definition/instance`. Encoding is
`sum((value - min) * multiplier)` per packed slot. Validate member ranges before
writing. The standard slot bus carries 32 bits; layout metadata describes allocation, not arbitrary
inventory data. Metadata slots must contain an item for their readers to be valid.
`layout_hash` is a deterministic FNV-1a compatibility fingerprint of that layout;
it is not a security hash.

Use `!emitlayout` before or after the JSON document to export selected instances:

```jsonui
!emitlayout(liquid, tank/nested) to "@shared/instanceddata.json";
```

Selectors refer to actual generated structure instances. A full control path
such as `main/tank/nested` is exact; shorter suffixes must uniquely identify an
instance. Unknown or ambiguous selectors are source-located errors. Output
contains only the selected concrete instances and their structure definitions,
including collection names, absolute indices, radix multipliers and a layout
fingerprint. The manifest's instance keys are full control paths.

The library returns `Result::artifacts` (`path`, `content`, `source`), without
performing IO. The CLI resolves destinations relative to the declaring source,
or through `--shared`, and writes them only after successful compilation and
destination validation. Outputs cannot overwrite an input/import or collide
with each other. The editor and LS display/navigate these artifacts without
writing them. Emission declarations in imported files are not executed as
side effects of importing structure declarations.

## Extending the implementation

- `Lexer.cpp`: regex tokenization and source spans; no directive expansion.
- `Parser.cpp`: grammar, imports, bounded expansion and source locations.
- `Layout.cpp`: storage grouping and multipliers; independent of rendering.
- `Lowering.cpp`: Bedrock bindings and expression emission.
- `Emission.cpp`: instance selection, layout artifacts and fingerprints.
- `Compiler.cpp`: public orchestration and metadata serialization.
- `Main.cpp`: CLI IO and import resolution, outside the pure library.

This initial implementation does not define `!generate`, arbitrary shared-file
execution, automatic TypeScript accessors, or JSONUI inheritance expansion.
The editor previews compiled source and provides metadata/navigation; visual
property editing of generated controls is blocked to preserve source directives.
Generated binding behavior has editor integration tests; actual game validation
of new generated controls remains necessary.

## Regolith / rgl filter

`jsonuic/index.cjs` is a dependency-free Node.js host for the compiler. Build the
CLI first (`cmake -S . -B build && cmake --build build`), then add a local filter
definition to your addon's `config.json`:

```json
"jsonuic": {
    "runWith": "nodejs",
    "script": "../../jsonuic/jsonuic/index.cjs"
}
```

Adjust the script path relative to the addon root. Put `{ "filter": "jsonuic" }`
in the profile **after UI generators and before the script bundler**. Run your
usual `rgl run stable --compat` or `rgl watch stable --compat`.

Optional profile settings:

```json
{
    "filter": "jsonuic",
    "settings": {
        "compiler": "../../jsonuic/build/jsonuic",
        "shared": "shared",
        "bedrockUi": "deps/bedrock-samples/resource_pack/ui",
        "register": true
    }
}
```

`compiler`, `shared` and the optional `bedrockUi` directory are relative to the addon root (absolute paths also work).
The default binary is `build/jsonuic` next to the filter's repository;
`JSONUIC` can override it. Windows uses `.exe` by default. `filter.json`
is also supplied for filter packaging; distribute/build the native executable
separately and configure its path.

The filter:

- Generates `.regolith/cache/jsonuic/bedrock.jxi` with `--interface` when any
  file name or contents change under `bedrockUi`. Timestamp-only changes reuse
  the catalog. Ordinary project `RP/ui/*.json` definitions form `project.jxi`.
- Compiles sources to persistent `.jxo` files with `--compile`, then batch-links
  them with `--link` and the native catalogs. Small literal changes can reuse
  optimizer results; unchanged builds restore cached plans without compiler
  calls. Removed exports and changed interfaces are checked before publication.
- Compiles all `RP/**/*.jsonui` in the temporary build workspace to adjacent
  `.json` files, preserving numeric types, then removes only the build copies of
  `.jsonui`. Declaration-only files produce no game JSON.
- Adds generated UI documents to `RP/ui/_ui_defs.json` without duplicates,
  converts `.jsonui` references, and removes declaration-only entries. Existing
  JSON comments/trailing commas are accepted. Set `register: false` to manage
  registration yourself. Nonempty UI documents must have a namespace.
- Copies `<addon>/shared` to `data/jsonuic/shared` in the build workspace and
  adds `!emitlayout ... to "@shared/file.json"` artifacts there. Source shared
  files remain untouched. This build-data directory is reserved for the filter.
- Resolves other layout destinations relative to the declaring file, allowing
  outputs only within build `RP`, `BP`, or `data`. All compilation and destination
  checks finish before writing outputs. Duplicate outputs, existing-file
  collisions, source overwrites, and escaping paths fail the build. Filesystem
  failures during the write phase can leave partial **temporary** build output.

Configure the following script bundler to resolve `@shared` against the staged
folder. With esbuild (Deno):

```ts
alias: { "@shared": join(Deno.cwd(), "data", "jsonuic", "shared") }
```

Scripts can then import `@shared/instanceddata.json` and static shared modules.
Generated files exist during the build; source-only type checking needs its own
layout declarations or a build-aware resolver. Put reusable declaration modules
in `shared`, not in a resource pack. Each build starts from fresh pack inputs.

The host uses CLI `--plan`: it prints a JSON bundle containing serialized
`document`, `dependencies`, and `artifacts` (`path`, `source`, serialized `content`)
without writing any files. Serialized payloads intentionally remain strings so
JavaScript does not turn `1.0` into `1`. This filesystem adapter does not add I/O
to the reusable C++ compiler library.

### Cross-instance packing groups

A group belongs directly inside a control's `controls` array:

```jsonui
"controls": [
    !packgroup shared_data at(0) !pack_aggressive [
        !use Header as header,
        !for i in range(37) !use Cell as "cell_${i}"
    ]
]
```

Without a packing modifier, `!packgroup` uses opportunistic first-fit packing:
radix fields are visited in declaration order across members and placed in the
first compatible carrier with space. Item slots are allocated after the data.
Fields are not reordered to seek a tighter arrangement.

Add `!aggressive` (or its compatible spelling `!pack_aggressive`) to search
deterministic alternative field orders with a bounded work budget. It packs compatible radix fields across instances, then allocates each
`ItemSlot` separately. A logarithmic lower bound can terminate the search early;
otherwise the output is the best arrangement found, not a general optimality
claim. Fields with different update conditions never share a payload. Members
must use collection scope and one common collection. Member `at(...)` offsets
are invalid because the group owns allocation.

Logical instance names remain usable through `!ref(cell_0.progress)` in other
control definitions in the same document. The generated group owns the readers,
relays decoded fields to its owning control, and consumer view bindings read that
owner with `resolve_ancestor_scope: true`. Instantiate the owner under its declared
name and place consumers beneath it. Do not set its group/reader controls to
`ignored` or disable binding updates. Zero-size readers need not be hidden.

`!sizeof<Type>` continues to describe the standalone structure layout, **not** a
group member's storage footprint. Group members share the group's `start_index`;
use each emitted field's `index`/`multiplier` for scripting. The manifest adds
`pack_groups`, a member `pack_group` and declaration `ordinal`. Selecting any
member with `!emitlayout` exports the entire group so all shared-slot owners are
known. `.present` is not supported on group fields: metadata presence is shared;
compare decoded values against their defaults when that is the intended state.

Writers must batch field updates or read/modify the complete payload to preserve
other instances sharing it. A layout hash changes when packing changes; stored
payloads must be re-encoded using the old and new manifests rather than copied
by old numeric slot positions.

### Fixed 32-bit slot bus

Every data slot uses RGB24, stack count 1..64 and durability damage 0..3.
There is no transport selection directive. `!carrier` is removed and is a
syntax error; remove it from old structure/group declarations.

```text
unsigned word = RGB24 + (count - 1) * 16777216 + damage * 1073741824
```

The item must be dyeable, stackable to 64 and have maximum durability 4. Damage
3 remains below the breaking limit. Zero is an occupied black item of count 1
and damage 0. An empty count string means count 1; item identity distinguishes
an empty slot. The JSONUI payload is signed int32, so all bits set reads -1.
A single source expression reconstructs the payload from the native inputs;
field extraction reads it directly and compensates for signed division without
floating arithmetic or a runtime 4294967296 literal.

Field bounds may span the full signed int32 interval. Mixed-radix products up
to 4294967296 share a slot. The runtime writer keeps unsigned words in exact
JavaScript numbers and splits them into the three item channels.

Layout schema version 3 contains allocation, bounds and multipliers. Neither
`!emitlayout` nor the full manifest emits `payload`, `carrier` or `channel`.
Old layout hashes change; container migration preserves genuine ItemSlots and
recreates technical bus items from application state.

### Released rgl filter

Install with `rgl add github.com/raonygamer/jsonuic/jsonuic@v0.1.0-alpha.67`.
Run this filter before script bundling. Node.js 18+ and an authenticated GitHub CLI (`gh auth login`) are required.
The private repository must be accessible to that account. On Windows/Linux
x64 the filter downloads the compiler from its pinned GitHub prerelease, verifies
SHA-256, and caches it under `~/.cache/jsonuic`. Later builds work
offline. `settings.compiler` (or `JSONUIC`) overrides the download.
The release also contains `jsonuic-filter.tar.gz` for manual installation.
Update the filter version to move to another release; builds never silently switch
compiler versions. Clone this repository with `--recurse-submodules` to build it.

Generated JSON is compact by default in the filter. Set `settings.compact` to
`false` for indented output. The CLI offers `--compact`. Serialization stays in
C++ to preserve floating-point literals such as `1.0`; strings are unchanged.

## Packed resource files

`jsonuic::PackFiles` is a separate host IO library backed by the pinned
`vendor/brarchive-rs` submodule. The compiler core remains pure: `compileText`
still receives source text and a host import resolver. Core-only builds can set
`JSONUIC_BUILD_CLI=OFF` and `JSONUIC_BUILD_PACK_IO=OFF` to omit Rust.

The CLI accepts normal logical paths such as `pack/ui/main.jsonui`, even when
the entry lives in `pack/__brarchive/ui.brarchive`. Relative imports use the
same reader. `PackFiles::list(pack, "ui")` merges loose and archived entries,
including nested directory archives. Loose files take precedence; more specific
directory archives take precedence over a parent archive. Archive entries are
read-only; no extraction into the resource pack occurs. Duplicate entry names
use the first entry. These precedence rules are tool policy, not a claim of
verified native-game precedence.

Archive contents are cached across reads with timestamp/size invalidation and
a bounded cache (128 MiB payload budget; one larger active archive can exceed
that budget). Input and decoded data are limited to 512 MiB per archive. Bad
tables, offsets, versions and unsafe entry names produce errors. Payloads remain
raw bytes: reading an archive does **not** decode compiled MCB content.

Rust is statically linked, so distributed executables need no Cargo or Rust
runtime installation. For cross-compilation, set `BEDROCK_ARCHIVE_RUST_TARGET`
and install that target and its native linker. Windows/MSVC and Linux release
builds use the same C ABI; Rust never frees memory allocated by C++ or unwinds
through C++ frames. See `archive/THIRD_PARTY.md` for dependency notices.

### Typed control templates and indexed instances

Declare a template immediately before a root control. Arguments specialize only
its inherited base after `@`; the instance itself is an ordinary control name.

```jsonui
!structure Liquid { type: Radix<6>; amount: Radix<16001>; }
!const LAYERS = 6;
{
    "namespace": "example",
    !template<Integer LayerIndex>
    "layer": {
        "type": "image",
        "visible": !expr(!ref(liquids[LayerIndex].amount) > 0)
    },
    "main": {
        "type": "panel",
        "controls": [
            !packgroup data !pack_aggressive [
                !use in range(LAYERS) Liquid as liquids[];
            ];
            !for i in range(LAYERS) {
                "layer_<i>@layer<i>": {}
            }
        ]
    }
}
```

`!template<>` is supported and instantiated with `"instance@base<>"`.
Language 8 adds typed `String`, `Boolean`, `Radix<N>`, enum, `Control` and
`Type` parameters; language 9 adds `Instance<S>` (below). Templates are
specialized in their declaring document; only templates whose parameters are
all `Instance` can be imported by other files. Identical arguments reuse one generated definition;
recursive specialization is rejected. A loop index cannot shadow a template
parameter. Template source metadata identifies authored declarations and uses,
including parameters in unused template bodies.

`!use in range(start, end, step) Type as records[] at(offset)` generates names
`records_<index>`; explicit allocations advance by the structure size for each
emitted instance. The end is exclusive. Empty ranges emit nothing. Indexed
references use `!ref(records[Index].field)`. Use a pack group when a separately
declared reusable control must access those instances through an ancestor.
Existing `!use`, `!for`, `${...}`, and quoted `!ref` syntax remain supported.

## Language version 2 (alpha.9)

`--version` reports the compiler and language versions. Metadata and `--plan`
include the explicitly declared `language_version`; transport/layout schema versions are unchanged.

Local references use `!ref(this.property.name)` for `#name` (a property bag or
binding value) and `!ref(this.variable.name)` for `$name`. They use the current
control's native scope, including inherited values. No `this.binding` namespace
exists. Quoted names may include their matching prefix, such as
`!ref(this.property."#amount")`. Local references have no collection metadata.
A direct variable reference emits `$name`; local properties in expressions do
not need relay controls or intermediate bindings.

```jsonui
!const MB_PER_NUGGET = 16;
!const MB_PER_INGOT = !expr(MB_PER_NUGGET * 9);
!const MB_PER_BLOCK = MB_PER_INGOT * 9;
!compiler optimize max
{
    "item": {
        "property_bag": {
            "#capacity_blocks": !expr(!ref(header.capacity) / MB_PER_BLOCK)
        },
        "visible": !expr(0 < !ref(this.property.capacity_blocks))
    }
}
```

Constants accept integer arithmetic, parentheses and references to earlier
constants, with or without `!expr(...)`. Division truncates toward zero. Unknown
names, runtime references, floats, division by zero and signed 64-bit overflow
are errors. Imported constants keep their source navigation.

Compiler directives belong before the document, optionally ending with `;`:

```jsonui
!compiler verbose disable
!compiler verbose enable
!compiler optimize disable
!compiler optimize max
!compiler optimize fold enable
!compiler optimize constexpr enable
!compiler optimize constexpr disable
```

All optimization passes are enabled by default (`max`). `disable` disables all optional passes.
Verbose logging is disabled by default; `!compiler verbose enable;` enables detailed logs
for the entry module. `--verbose` overrides the source logging preference.
`fold` folds integer arithmetic subtrees inside runtime expressions without
reassociation. `constexpr` evaluates wholly constant integer `!expr` values into
JSON numbers. Later options override earlier ones. Options apply to the current
module; imports do not override the importing module. These passes preserve
native float, string, boolean and comparison semantics. Mandatory declaration,
loop and allocation evaluation always runs. Packing policy remains controlled
by `!packgroup` / `!aggressive` and is not affected by these options.

### Stable layout aliases (alpha.11)

`!alias` adds an optional stable identity to the layout manifest without renaming
native controls or changing `!ref` resolution. Existing declarations without an
alias keep their real paths and produce the same manifest as before.

```jsonui
!packgroup data !alias("forge_data") !aggressive [
    !use Header as header !alias("header"),
    !use in range(3) Item as items[] !alias((I) -> "item_<I>"),
    !use Liquid as reservoir
]
```

The manifest keeps its ordinary `instances` paths and adds:

```json
"aliases": {
    "forge_data": "root/data",
    "forge_data/header": "root/data/header",
    "forge_data/item_0": "root/data/items_0",
    "forge_data/item_1": "root/data/items_1",
    "forge_data/item_2": "root/data/items_2",
    "forge_data/reservoir": "root/data/reservoir"
}
```

A group alias is the relative prefix for all its members. Members without their
own alias use their declared instance name beneath that prefix. Without a group
alias, an explicit member alias is a standalone identity. Standalone `!use` also
accepts `!alias("name")`; ranged `!use` requires `!alias((I) -> "name_<I>")` and
uses the actual range index, including nonzero starts and steps. `${I}` interpolation
also works. Names must be nonempty identifiers after interpolation. Duplicate
final aliases are errors across the document. Aliases are metadata only and must
remain stable across compatible versions.

`!emitlayout` exports aliases for the selected instances and complete packed
groups, excluding unrelated aliases. A migrator can match `alias.field` across
layout changes while native bindings and scripting paths keep their existing
control names. Introduce aliases before moving previously unaliased controls;
a saved historical path alone cannot identify a control after a simultaneous
rename or move.

### Native expression lowering (alpha.10)

Generated expressions attach closing parentheses to their final operand, because
UIEval can skip a group after committing that operand on whitespace. String
contents retain their whitespace. Adjacent nested closing groups still receive
a neutral separator typed by the operand it binds to: `+ 0` after numbers and
booleans, `+ ''` after text, since text `+ 0` appends a "0".

With constexpr disabled, constant-only expressions remain native definition-time
expressions. Integer geometry entries still evaluate into JSON numbers as a mandatory
lowering step: native grid arrays cannot evaluate expressions. Sizes and grid
positions do not receive runtime property references, and no source-less view
binding is emitted. Typed JSON variables
preserve string and float literals during definition evaluation.

### Runtime array selection (language v3, alpha.12)

Numeric array fields can be selected using a runtime index:

```jsonui
"property_bag": {
    "#selected_liquid": !ref(header.reservoir_selected_liquid_index),
    "#liquid_type": !ref(liquids[
        !expandrange(this.property.selected_liquid - 1, 0, LAYER_COUNT)
    ].liquid_type)
}
```

`!expandrange(value, minimum, maximum)` is valid inside a `!ref` array
index. Bounds are compile-time integers, with an exclusive maximum. It emits
numeric selection bindings only for declared records in that interval. A
negative, fractional, missing or out-of-range runtime index returns `0`; it
does not clamp to another record. An empty range/array also returns `0`.

The wrapper is optional: `!ref(liquids[this.property.selected_liquid - 1].type)`
selects from the entire declared array. Inside the index, `this.property.name`
and `this.variable.name` are shorthand for their nested `!ref(...)` forms;
structure values still use nested references, e.g. `!ref(header.index) - 1`.
Constant arithmetic indices remain static references. Explicit compiled ranges
also enforce their bounds for constant indices.

The selection never changes physical slots or layout identity. `ItemSlot`,
`!indexof` and `!collectionof` still require compile-time indices. Packed
metadata `.present` remains unsupported. Selection emits a linear number of
bindings in the number of matching records, so prefer a small explicit range
for large arrays. Optional optimization settings do not disable this lowering.

## Language version 4 (alpha.13)

`!ref(ancestor.property.amount)` reads the nearest authored ancestor that
declares `#amount`; `!ref(sibling.property.amount)` reads the unique authored
sibling declaring it. The compiler emits a named native view binding with the
matching scope flag. Missing or ambiguous inferred sources are diagnostics.

For a reusable definition whose source is outside the authored tree, specify
`!ref(ancestor("source_name").property.amount)` or
`!ref(sibling("source_name").property.amount)`. A source name can be a native
variable such as `"$source_control_name"`. These contexts only expose runtime
properties; `$variables` use `this.variable` and native construction inheritance.

Go to definition on `this`, `ancestor` or `sibling` selects the resolved control.
Property/variable names select their declaration, including property bags,
binding targets and same-module inheritance. External runtime declarations
remain unresolved statically. A structure member reference selects its `!use`
instantiation; runtime array members select the ranged `!use` declaration.

## Workspace imports (alpha.14)

Hosts discover `jsonui.config.json` in the importer directory or its ancestors:

```json
{"imports": {"@ages/core": "Ages-Core/packs/RP/ui"}}
```

`!import { LIQUID_TYPE_LAVA } from "@ages/core/liquids.jsonui";` reads the
authoritative Core file directly. Paths are relative to the configuration file.
The longest matching scope wins; directory traversal outside its root is rejected.
`@shared` retains its existing addon-local contract. Configuration files are
reported as dependencies for host reloads. Imports only bring exported declarations
into the consumer; the imported UI controls remain in their owning pack.

`!expandrange` performs bounded runtime array selection. It expands into selector
expressions and bindings, increasing output size and evaluation work as the
interval grows. VS Code shows quiet Hint diagnostics; they do not fail builds.

### Language 6 storage conveniences

Builtin types now use PascalCase: `Radix<B>` (0..B-1), `Boolean` (Radix<2>),
`Array<T,N>`, `ItemSlot` and template `Integer`. The old lowercase/two-bound
radix syntax is removed. Language 6 adds `!enum Name : Radix<B> {...}`, fixed
structure arrays with constant lengths, `!using Name = OtherName;`, and
line-based `#definition NAME tokens` macros. Numeric leaf fields accept
`!transform(V -> !expr(...))` or `!transform(+N)`, `(-N)`, `(*N)`, `(/N)`.
Transforms go directly into the consumer's source_property_name; storage and
packing remain raw. See the [language guide](docs/LanguageGuide.md) for the
complete grammar, bounds, import behavior and examples.

### Language 7 structure self references

`!transform(X -> !expr(X * this.other))` can read a sibling numeric field,
including nested and constant-index array leaves. References retain lexical
structure scope when embedded; referenced transforms inline recursively in one
consumer `source_property_name`. Cycles and invalid leaves are rejected.
Explicit floats use typed consumer variables, while raw slot decoding stays
int32. See the [language guide](docs/LanguageGuide.md#self-references-in-transforms-language-7)
and [one-slot decoding example](docs/SlotBusDecoding.md).

Generated views also use scope-aware reference CSE, expression fusion and shared
calculation hoisting. These passes preserve layout and slot decoding, and retain
one producer for repeated arithmetic. Use `!compiler optimize bindings disable;`
for an unoptimized baseline. See [binding optimization](docs/LanguageGuide.md#generated-binding-optimization).


Repeated control trees and template specializations share ordinary JSONUI
inheritance bases, with native variables for differing indices, names and whole
source expressions. Use `!compiler optimize trees disable;` for comparisons.
The CLI prints short `compile`, `link`, `interface`, and `cached` lines.
The filter adds stage timings and a total duration.
Use CLI `--verbose` or filter `settings.verbose: true` for stages and detailed statistics.
See [tree anti-unification and statistics](docs/LanguageGuide.md#control-tree-anti-unification).

## Language 9: instances, requirements and text frames

**Instance parameters.** `Instance<S> F` passes a `!use` instance from an
ancestor into a template; the argument is the instance name. Templates whose
parameters are all `Instance` compile once, under their own name, and other
files instantiate them after `!import { panel } from "file.jsonui";`.

```jsonui
// wrench_hud.jsonui
!language 9;
!import { HudFrame } from "hud_frame.jsonui";
{
    "namespace": "wrench_hud",
    !requires(!ancestor_uses<HudFrame>, "the wrench panel belongs under the HUD frame root")
    !template<Instance<HudFrame> F>
    "panel": {
        "type": "label",
        "text": !ref(F.Wrench.Title)
    }
}
```

```jsonui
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

The site compiles to:

```json
{
    "wrench@wrench_hud.panel": {
        "$jx_instance_F": "frame"
    }
}
```

The compiler checks that the instance exists, that an ancestor declares it and
that its structure is the parameter's declaration.

**Requirements.** `!requires(condition[, "message"])` sits above a root
definition, above `!template`, or between `!template<...>` and its key. Every
compiled site must satisfy it. Conditions are compile-time integers and
booleans with `!ancestor_uses<S>`. A requirement a definition cannot settle
passes up to templates, derived definitions and definitions that declare it;
elsewhere it fails the build at the site. Nested controls take no `!requires`.

**Assertions.** `!compiler_assert(condition[, "message"])` runs after
allocation and fails the build, so Regolith stops before export. It accepts
`!sizeof`, `!offsetof` and `!validate(Frame)`.

**Transports.** A structure ends with `!transport(ItemSlot, "collection")`
(the item-slot bus, and the default) or `!transport(Binding, "#global_binding")`.
Language 9 rejects the structure-level `!collection("name")`; language 1–8
files keep it.

```jsonui
// hud_frame.jsonui
!language 9;
!structure Row {
    Code: Radix<100>;
    Label: ResizableString<40>;
}
!structure Wrench {
    Rows: Array<Row, 4>;
    Title: ConstantString<12>;
}
!export structure HudFrame {
    Wrench: Wrench;
    Seq: Radix<10000>;
} !transport(Binding, "#hud_subtitle_text_string");

!compiler_assert(!validate(HudFrame));
```

A Binding structure travels as one text frame: a `jsonuictv1:<hash>:` header,
one fixed-width `[presence fields]` section per top-level field, then a heap of
length-prefixed strings. `ConstantString<N>` and `ResizableString[<Max>]` are
only valid there. `!use` emits the HUD's preserved-text latch, one slice
property per section and a heap walker. Each `!ref` is one slice in its
consumer. The emitted layout.json holds every offset, width and limit for the
script-side encoder. See [transports](docs/LanguageGuide.md#transports-language-9).

## Language 10: packets

A Binding transport sends one **packet** per channel:
`JSONUIC/10/<hash>/<A>:<heap size>:[[frame],[frame],...]:[heap]`. Frames hold only digits
and brackets. Every string lives in one shared heap, addressed by fixed-width offsets, so the
UI reads any text with one slice at runtime addresses. `!length`, `!byte_length`,
`!max_length` and `!heap_size` read string and packet sizes. See
[packets](docs/LanguageGuide.md#packets-language-10).

## Language 11

Use [static math and object iteration](docs/LanguageGuide.md#static-math-and-object-iteration-language-11)
to generate named definitions with repeatable random samples, trigonometry and loop-local constants.

## CLI profiler

Run `jsonuic INPUT.jsonui --profiler` to print wall-clock milliseconds and
percentages for every executed compiler stage, each optimization pass, input
reading, serialization, output writing, and the total invocation. Import loading
and parsing are included in **Parse and allocate**. Disabled optimization passes
are omitted. Failed compilations report the stages completed or attempted.

The profile goes to stderr; stdout remains JSON. `--plan --profiler` profiles
without writing emitted artifacts. Plan JSON retains its machine-readable
`stages` timings for compilation; CLI setup and output timings are printed on
stderr. Profiling does not enable verbose diagnostics or change optimization.

For a compile without the filter cache, invoke the executable directly in a new
process. This avoids compiler/filter cache reuse; it does not flush the operating
system's filesystem cache.

Detailed optimization scopes are aggregated by stage and nested path. Each
reports inclusive `total_ms`, exclusive `self_ms`, `calls`, and the slowest call
(`max_ms`). Child time is already included in its parent; do not add both.
With `--plan --profiler`, these records are available in the `profile` JSON array.
Without `--profiler`, detail instrumentation does not read clocks or allocate
profiling records. Profiling overhead is included in the measured wall time.

The breakdown includes expression type inference and simplification, binding
deduplication/fusion/hoisting, payload consumer validation and source remapping,
decoder candidate collection/scoring/replacement, placement constraint solving,
decoder fusion and source remapping, tree unification/benefit checks/factoring,
and name allocation/document rewriting. Parsing also separates lexing,
definition expansion, imports, and document/template processing.

### Compiler worker threads

Set `"jobs": 0` in `jsonui.config.json` to use automatic worker selection.
`jobs` accepts integers from 0 to 256; 1 disables workers. The nearest config to
the entry source applies in both CLI and editor, even without scoped imports.
An explicit `--threads N` overrides the config (including `--threads 0`).

`--threads N` controls parallel expression parsing and initial serialization in large
optimization batches. `0` (the default) uses up to four hardware threads; `1` keeps
compilation on the calling thread. Small batches stay serial to avoid thread startup
cost (automatic mode requires at least 256 KiB of expression text; an explicit
thread count lowers that threshold to 32 KiB). Pass ordering, helper selection, output ordering, and all host callbacks remain
on the calling thread. The library exposes the same setting as `Options::workerCount`.

Source-location remapping uses indexed lookups, and expression serialization is
cached until a subtree changes. These optimizations also apply with `--threads 1`.
