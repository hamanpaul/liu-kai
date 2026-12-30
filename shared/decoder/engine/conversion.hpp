#pragma once

#include "types.hpp"
#include <filesystem>

namespace liukai::engine {

// One-way conversion of S4 rows plus the native S5 codes in TW_SIMPLIFIED.
// Keep all distinct derivations even when they lead to the same candidate.
Derivations generate_tw_simplified(const Derivations& traditional,
                                   const Derivations& simplified,
                                   const Scope& scope,
                                   const std::filesystem::path& unihan_variants);

} // namespace liukai::engine
