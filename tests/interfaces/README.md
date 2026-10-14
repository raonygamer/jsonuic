# Frozen compiler comparison fixtures

These 36 interfaces were compiled once with the optimized compiler snapshot
immediately before the object-model work (reported version alpha.38).
`*.expected.json` preserves native output, layout and complete metadata.
Only the compiler version and temporary absolute paths are normalized.

The snapshot is independent of the object implementation. Do not regenerate
these baselines using the new compiler merely to make a regression pass.
`ObjectCliTests.py` compares one-shot, clean object-link, unchanged and edited
paths. `ObjectTests.cpp` adds 100 edits with exact source-map/native-value checks.

The fixtures cover native control hierarchies, float types, escaped keys and
Unicode, bindings, scrolling, grids, native inheritance, template specialization,
loops, structures, packed arrays, imports and emitted protocol layouts.
