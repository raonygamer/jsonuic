#pragma once
#include "Internal.hpp"

namespace jsonuic::detail {
Json literalEditGuards(const Context& context, const Json& parsed, const Module& module,
                       const std::string& file, const std::string& source);
void relocateObjectMetadata(Json& metadata, const std::string& file, const std::string& before,
                            const std::string& after);
} // namespace jsonuic::detail
