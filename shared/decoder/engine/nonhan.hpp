#pragma once

#include "types.hpp"

namespace liukai::engine {

// Kana and Bopomofo only. The common literal pass adds approved symbols.
Derivations generate_nonhan(const Scope& scope);

} // namespace liukai::engine
