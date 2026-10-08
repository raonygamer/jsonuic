# Archive reader dependencies

The bridge links brarchive 0.4.1 from https://github.com/bedrock-crustaceans/brarchive
at the Git revision pinned in vendor/brarchive-rs (Apache-2.0).
Its runtime dependencies are byteorder 1.5.0 (MIT) and thiserror 2.0.21 (MIT).
Their license texts are included in licenses/. Cargo.lock pins the complete build
dependency graph, including procedural macros. Upstream brarchive is unmodified;
the C ABI, input validation and C++ pack-file adapter are supplied by this project.
