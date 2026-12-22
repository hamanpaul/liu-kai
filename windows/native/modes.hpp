#ifndef BOSHIAMY_MODES_HPP
#define BOSHIAMY_MODES_HPP
namespace boshiamy {
enum class Mode { Traditional, Simplified, TradToSimplified, Japanese, Fast };
enum class ReverseMode { Recommended, Shortest, All, Associated };
struct AssociatedPhrases {}; // Reserved: related phrases ship without data.
}
#endif
