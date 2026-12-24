#pragma once
#include "Internal.hpp"

namespace jsonuic {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SourceSpan, file, begin, end)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Diagnostic, message, source)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Symbol, name, kind, detail, source)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Reference, source, definition)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(SourceMapping, pointer, source, instance, member)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Artifact, path, content, source)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Result, verbose, languageVersion, document, layout, diagnostics, hints,
                                   symbols, references, mappings, dependencies, artifacts,
                                   optimizationStatistics)
} // namespace jsonuic
namespace jsonuic::detail {
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(EnumMember, value, source, ordinal)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Enumeration, name, min, max, source, exported, members)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Field, name, kind, collection, scope, condition, min, max, radix,
                                   multiplier, slot, source, explicitCollection, enumInfo, transform,
                                   transformReferences, offset, width, heap, section, rows, variants)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Structure, name, collection, fields, source, exported, aggressive,
                                   explicitCollection, nestedTypes, arrays, arraySources, slots, transport,
                                   binding, explicitTransport, frame, members, bases, packet)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(LayoutSelection, control, source)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(LayoutEmission, selections, destination, source)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Constant, value, source, exported, elementEnum)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Optimization, fold, constexprExpressions, bindings, trees, payloads,
                                   decoders, relays, placement, names)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(BuiltinAlias, target, source, exported)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Module::InstanceArray, type, source, members)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(TemplateSignature::Parameter, name, structure, structureSource)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(TemplateSignature, name, nameSpace, parameters, source, requirements)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Module, languageVersion, optimization, verbose, privateProperties,
                                   privateVariables, constants, structures, enumerations, builtinAliases,
                                   instanceArrays, templateSpecializations, templates, instanceArguments, requirements, instanceParameters, assertions, document, declarations,
                                   directives, emissions)
} // namespace jsonuic::detail
