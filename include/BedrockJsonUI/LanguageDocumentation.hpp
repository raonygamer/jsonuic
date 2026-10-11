#pragma once
#include <map>
#include <string>
namespace bedrock::jsonui {
// Shared by hosts so hover/completion describes the same language as the compiler.
const std::map<std::string, std::string>& languageDocumentation();
} // namespace bedrock::jsonui
