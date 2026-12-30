#pragma once

#include "types.hpp"
#include <filesystem>

namespace liukai::engine {

// Read scope.tsv. Reject malformed rows and duplicate (section, text) pairs.
Scope load_scope(const std::filesystem::path& scope_file);

} // namespace liukai::engine
