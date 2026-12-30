// S3 diagnostic only. No dictionary input and no changes to candidate selection.
#include "../inputs.hpp"
#include "../scope.hpp"
#include "../structure.hpp"
#include <iostream>

using namespace liukai::engine;

int main() {
    RuleData data;
    load_inventory(data, "engine/data", true);
    load_ids(data, "inputs/ids.txt", 'T');
    std::set<structure::Node> fragments;
    for (const auto& [shape, id] : data.fragments)
        if (auto tree = structure::parse(shape)) fragments.insert(*tree);

    for (const auto& [section, form] : load_scope("engine/data/scope.tsv")) {
        if (section != Section::traditional) continue;
        std::set<char32_t> seen, gaps;
        // Count named terminal parts across the complete scope. Missing data
        // for the whole form or a stroke-count placeholder is not a part.
        auto visit = [&](auto&& self, const structure::Node& node) -> void {
            if (!node.leaf()) {
                if (!fragments.count(node))
                    for (const auto& child : node.children) self(self, child);
                return;
            }
            const auto c = node.symbol;
            if (data.roots.count(c) || data.components.count(c) ||
                (c >= U'①' && c <= U'⑳') || !seen.insert(c).second) return;
            auto it = data.ids.find(c);
            if (it == data.ids.end()) {
                if (c != form) gaps.insert(c);
                return;
            }
            for (const auto& expr : it->second)
                if (auto next = structure::parse(expr)) self(self, *next);
        };
        visit(visit, {form, {}});
        if (gaps.empty()) continue;
        std::cout << encode_utf8(form) << '\t';
        for (auto c : gaps) std::cout << encode_utf8(c);
        std::cout << '\n';
    }
    return std::cout ? 0 : 1;
}
