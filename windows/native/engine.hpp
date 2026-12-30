#ifndef BOSHIAMY_ENGINE_HPP
#define BOSHIAMY_ENGINE_HPP
#include "analysis_records.hpp"
#include "code_table.hpp"
#include "composition_display.hpp"
#include "extension_filter.hpp"
#include "phonetic_candidates.hpp"
#include "recommended_codes.hpp"
#include "zhuyin_keyboard.hpp"
#include <array>
#include <new>
#include <tuple>

namespace boshiamy {
enum class HintKind { Shortest, Recommended, All };
enum class Key { Space, Backspace, Escape, PageUp, PageDown, Enter, Up, Down };
enum class QueryStage { None, HomophoneSeed, Homophones, PhoneticInput };
struct Candidate {
    std::string text;
    std::string reverse_code;
};

inline std::string candidate_display_text(const Candidate& candidate) {
    const auto& code = candidate.reverse_code;
    return code.empty() ? candidate.text : candidate.text + " " + composition_display(code);
}

struct Outcome {
    std::string commit;
    std::string composition;
    std::vector<Candidate> candidates; // The current page.
    // Every candidate, for stable panel sizing across pages. Null when empty.
    std::shared_ptr<const std::vector<Candidate>> layout_candidates;
    std::vector<std::size_t> candidate_page_indices;
    std::size_t candidate_selection = 0; // Absolute index in layout_candidates.
    Mode mode = Mode::Traditional;
    std::size_t page = 0;
    QueryStage query = QueryStage::None;
    bool query_preview = false;
    bool related_stage = false; // Reserved; related phrases ship without data.
    std::string hint;
    HintKind hint_kind = HintKind::Shortest;
    std::optional<analysis::ObservationKey> no_match;
};

// Copying an Engine copies only the typing state; the tables are shared.
template<class Table>
class InputEngine {
    using Code = decltype(std::declval<const Table&>().best_code(std::string_view{}));
public:
    using Sections = std::array<LazyTable<Table>, section_count>;

    InputEngine() = default;
    explicit InputEngine(const Sections& sections) { tables_->sections = sections; }

    void add(std::string_view code, const std::vector<std::string>& texts, Mode mode = Mode::Traditional) {
        auto& table = edit().sections[section_of(mode)];
        Table changed = table.get();
        for (const auto& text : texts) changed.push(code, text);
        table = LazyTable<Table>(std::move(changed));
    }
    void set_readings(Readings readings) {
        edit().readings = std::move(readings);
        set_mode(mode_);
    }
    void set_phonetic_candidates(PhoneticCandidateIndex index) { edit().phonetic = std::move(index); }
    void set_observed_primary_homophones(ObservedPrimaryHomophoneIndex index) { edit().observed = std::move(index); }
    void set_recommendations(RecommendedCodes data) {
        edit().recommended = std::move(data);
        dismiss_hint();
        annotate_homophones();
    }
    void set_speed_hint_only(bool enabled) { speed_hint_only_ = enabled; }
    void set_reverse_mode(ReverseMode mode) {
        reverse_mode_ = mode;
        annotate_homophones();
    }
    void set_mode(Mode mode) {
        mode_ = mode;
        dismiss_hint();
        reset_input();
    }
    void set_show_extensions(bool show) {
        if (show_extensions_ == show) return;
        show_extensions_ = show;
        outcome_.commit.clear();
        const auto visible = current_rows();
        if (phonetic_homophones_ && !visible) clear_query(QueryStage::PhoneticInput);
        page_ = (std::min)(page_, visible ? (visible->size() - 1) / 10 : 0);
        refresh();
    }
    bool show_extensions() const { return show_extensions_; }
    void dismiss_hint() {
        outcome_.hint.clear();
        outcome_.commit.clear();
    }

    const Outcome& snapshot() const { return outcome_; }
    bool is_phonetic_input() const noexcept { return query_ == QueryStage::PhoneticInput || phonetic_homophones_; }
    // The key that opened the current phonetic homophone list: a tone digit
    // for tone-triggered confirmation, or Space for explicit confirmation.
    char phonetic_confirmation_key() const noexcept { return phonetic_confirmation_key_; }
    void clear_phonetic_confirmation_key() noexcept { phonetic_confirmation_key_ = 0; }

    bool set_candidate_page_indices(const std::vector<std::size_t>& starts) {
        if (starts.empty() || starts.front() != 0 || starts.back() >= row_count() ||
            std::adjacent_find(starts.begin(), starts.end(), std::greater_equal<>()) != starts.end()) return false;
        page_starts_ = starts;
        page_ = selection_ = 0;
        outcome_.commit.clear();
        refresh();
        return true;
    }
    bool set_candidate_selection_global(std::size_t index) {
        if (index >= row_count()) return false;
        const auto& starts = outcome_.candidate_page_indices;
        page_ = static_cast<std::size_t>(std::upper_bound(starts.begin(), starts.end(), index) - starts.begin() - 1);
        selection_ = index;
        outcome_.commit.clear();
        refresh();
        return true;
    }
    bool finalize_candidate_selection_global(std::size_t index, Outcome& selected) {
        if (!preview_.empty() || index != selection_ || index >= row_count()) return false;
        dismiss_hint();
        const auto local = index - outcome_.candidate_page_indices[page_];
        if (query_ == QueryStage::HomophoneSeed) preview_selection(outcome_.candidates[local].text);
        else select(local);
        selected = outcome_;
        return true;
    }
    Outcome commit_query_preview() {
        dismiss_hint();
        if (!preview_.empty()) {
            const auto selected = preview_;
            reset_input();
            outcome_.commit = selected;
            query_hint(selected);
        }
        return outcome_;
    }

    Outcome key(Key key, bool = false, bool capture_no_match = false) {
        dismiss_hint();
        if (!preview_.empty()) {
            if (key != Key::Backspace) {
                if (key == Key::Enter) outcome_.commit = raw_input_;
                if (key == Key::Enter || key == Key::Space || key == Key::Escape) reset_input();
                return outcome_;
            }
            preview_.clear();
            preview_codes_.clear();
        }
        NoMatch no_match;
        switch (key) {
        case Key::Enter:
            if (query_ == QueryStage::Homophones && row_count()) {
                select(selection_ - outcome_.candidate_page_indices[page_]);
            } else if (!is_phonetic_input() && !raw_input_.empty()) {
                // Enter commits the original keys as English text.
                outcome_.commit = raw_input_;
                reset_input();
            }
            break;
        case Key::Space:
            if (query_ == QueryStage::PhoneticInput) {
                no_match = open_phonetic(true, ' ', capture_no_match);
            } else if (query_ == QueryStage::Homophones) {
                phonetic_confirmation_key_ = 0;
                turn_page(true);
            } else if (query_ != QueryStage::None || !run_command()) {
                no_match = select(0, true, capture_no_match);
            }
            break;
        case Key::Backspace:
            if (phonetic_homophones_) {
                clear_query(QueryStage::PhoneticInput);
            } else {
                if (query_ == QueryStage::Homophones) query_ = QueryStage::HomophoneSeed;
                homophones_.reset();
                if (!composition_.empty()) composition_.pop_back();
                if (!raw_input_.empty()) raw_input_.pop_back();
            }
            if (raw_input_.empty() && composition_.empty()) clear_query();
            page_ = 0;
            refresh();
            break;
        case Key::Escape: reset_input(); break;
        case Key::PageUp:
        case Key::PageDown: turn_page(key == Key::PageDown); break;
        case Key::Up:
        case Key::Down:
            if (const auto rows = row_count(); rows && query_ == QueryStage::Homophones)
                set_candidate_selection_global((selection_ + (key == Key::Down ? 1 : rows - 1)) % rows);
            break;
        }
        return with_no_match(std::move(no_match));
    }

    Outcome key(char input, bool shift = false, bool shift_lower_symbols = false, bool capture_no_match = false) {
        if (shift && shift_lower_symbols) {
            constexpr std::string_view plain = ",.'[]", shifted = "<>\"{}";
            if (const auto at = plain.find(input); at != plain.npos) input = shifted[at];
        } else if (shift && (input == ',' || input == '.')) {
            return key(input == ',' ? Key::PageUp : Key::PageDown);
        }
        dismiss_hint();
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(input)));
        const bool digit = c >= '0' && c <= '9';
        if (!preview_.empty()) {
            if (is_root(c)) {
                auto selected = preview_;
                reset_input();
                key(input, shift && !shift_lower_symbols);
                outcome_.commit = std::move(selected);
            } else if (digit) {
                reset_input();
            }
            return outcome_;
        }
        if (query_ == QueryStage::PhoneticInput) {
            if (!zhuyin::is_symbol(c) && !zhuyin::is_tone(c)) return outcome_;
            composition_ = zhuyin::append_canonical(std::move(composition_), c);
            page_ = 0;
            NoMatch no_match;
            if (zhuyin::has_tone(composition_)) no_match = open_phonetic(false, input, capture_no_match);
            else refresh();
            return with_no_match(std::move(no_match));
        }
        if (query_ == QueryStage::Homophones) {
            if (digit) select(static_cast<std::size_t>(c - '0'));
            return outcome_;
        }
        if (query_ == QueryStage::None && composition_ == "'" && !tables_->readings.empty()) {
            if (c == ';') {
                reset_input(QueryStage::PhoneticInput);
                return outcome_;
            }
            if (is_root(c) && !is_shifted_symbol(c) && c != '\'') {
                query_ = QueryStage::HomophoneSeed;
                composition_.clear();
            }
        }
        // Normal composition can also be committed literally with Enter, so
        // only query codes are limited to dictionary length.
        const bool room = query_ == QueryStage::None || composition_.size() < 5;
        const bool auxiliary = digit || one_of(c, ";/-");
        const auto index = static_cast<std::size_t>(c - '0');
        if (digit && index < outcome_.candidates.size()) {
            select(index);
        } else if (digit && page_ > 0) {
            // A digit past the last page's rows cancels; on the first page it
            // extends the code instead.
            reset_input();
        } else if (is_root(c) || (auxiliary && !composition_.empty() && room)) {
            if (room) {
                composition_.push_back(c);
                raw_input_.push_back(input);
            }
            page_ = 0;
            refresh();
        }
        return outcome_;
    }

private:
    using Rows = std::shared_ptr<const std::vector<Candidate>>;
    using NoMatch = std::optional<analysis::ObservationKey>;
    struct Tables {
        Sections sections;
        Readings readings;
        PhoneticCandidateIndex phonetic;
        ObservedPrimaryHomophoneIndex observed;
        RecommendedCodes recommended;
    };
    std::shared_ptr<Tables> tables_ = std::make_shared<Tables>();
    std::string composition_;
    std::string raw_input_;
    Mode mode_ = Mode::Traditional;
    QueryStage query_ = QueryStage::None;
    ReverseMode reverse_mode_ = ReverseMode::Recommended;
    bool show_extensions_ = true;
    bool speed_hint_only_ = false;
    bool phonetic_homophones_ = false; // The homophone list came from Zhuyin input, not a seed.
    char phonetic_confirmation_key_ = 0;
    std::size_t page_ = 0;
    std::size_t selection_ = 0;
    std::vector<std::size_t> page_starts_; // Host-supplied paging; empty means ten per page.
    Rows homophones_;
    std::string preview_;                    // Selected text waiting for the next key,
    std::vector<std::string> preview_codes_; // shown with the codes that type it.
    std::string listed_composition_; // Input state that produced the rows in outcome_.
    bool listed_extensions_ = true;
    Outcome outcome_;

    static bool one_of(char c, std::string_view set) { return set.find(c) != set.npos; }
    static bool is_shifted_symbol(char c) { return one_of(c, "<>\"{}"); }
    static bool is_root(char c) { return (c >= 'a' && c <= 'z') || one_of(c, ",.'[]<>\"{}"); }

    Tables& edit() {
        if (tables_.use_count() > 1) tables_ = std::make_shared<Tables>(*tables_);
        return *tables_;
    }
    const Table& table() const { return tables_->sections[section_of(mode_)].get(); }
    std::size_t row_count() const { return outcome_.layout_candidates ? outcome_.layout_candidates->size() : 0; }
    bool shown(std::string_view text) const {
        return show_extensions_ || !extension_filter::contains_extension_han(text);
    }

    void clear_query(QueryStage next = QueryStage::None) {
        query_ = next;
        homophones_.reset();
        preview_.clear();
        preview_codes_.clear();
        raw_input_.clear();
        phonetic_homophones_ = false;
        phonetic_confirmation_key_ = 0;
    }
    void reset_input(QueryStage next = QueryStage::None) {
        composition_.clear();
        clear_query(next);
        page_ = 0;
        refresh();
    }
    void turn_page(bool forward) {
        if (const auto pages = outcome_.candidate_page_indices.size())
            page_ = (page_ + (forward ? 1 : pages - 1)) % pages;
        refresh();
    }
    bool run_command() {
        static constexpr std::pair<std::string_view, Mode> commands[] = {
            {",,t", Mode::Traditional}, {",,c", Mode::Simplified}, {",,ct", Mode::TradToSimplified},
            {",,j", Mode::Japanese}, {",,sp", Mode::Fast}};
        for (const auto& command : commands) {
            if (composition_ != command.first) continue;
            mode_ = command.second;
            reset_input();
            return true;
        }
        return false;
    }

    static std::string joined(const std::vector<Code>& codes) {
        std::string result;
        for (const auto& code : codes) result.append(result.empty() ? "" : " / ").append(code);
        return result;
    }
    // The recommended code, only if it really types the text.
    std::string recommended(const std::string& text, const std::vector<Code>& codes) const {
        auto code = tables_->recommended.get(text, mode_);
        return std::find(codes.begin(), codes.end(), code) == codes.end() ? std::string{} : code;
    }
    // The codes the user asked to be shown for a text; empty when there is none.
    std::string reverse_code(const std::string& text, const std::vector<Code>& codes) const {
        switch (reverse_mode_) {
        case ReverseMode::Recommended: return recommended(text, codes);
        case ReverseMode::All: return joined(codes);
        case ReverseMode::Shortest: return codes.empty() ? std::string{} : std::string(codes.front());
        default: return {};
        }
    }
    void query_hint(const std::string& text) {
        outcome_.hint = reverse_code(text, table().codes_of(text));
        if (reverse_mode_ == ReverseMode::Associated) return;
        outcome_.hint_kind = reverse_mode_ == ReverseMode::All ? HintKind::All
            : reverse_mode_ == ReverseMode::Recommended ? HintKind::Recommended : HintKind::Shortest;
    }
    void preview_selection(std::string text) {
        preview_ = std::move(text);
        query_hint(preview_);
        preview_codes_.clear();
        if (reverse_mode_ == ReverseMode::Recommended) {
            if (!outcome_.hint.empty()) preview_codes_.push_back(outcome_.hint);
        } else if (reverse_mode_ != ReverseMode::Associated) {
            // Shortest keeps every minimum-length tie.
            const bool all = reverse_mode_ == ReverseMode::All;
            for (const auto& code : table().codes_of(preview_))
                if (all || preview_codes_.empty() || code.size() == preview_codes_[0].size())
                    preview_codes_.emplace_back(code);
            std::sort(preview_codes_.begin(), preview_codes_.end());
        }
        refresh();
    }

    void annotate_homophones() {
        if (query_ != QueryStage::Homophones) return;
        std::vector<std::string> texts;
        if (homophones_)
            for (const auto& row : *homophones_) texts.push_back(row.text);
        list_homophones(std::move(texts));
        refresh();
    }
    // Keeps the texts this table can type, each with its reverse code.
    void list_homophones(std::vector<std::string> texts) {
        auto rows = std::make_shared<std::vector<Candidate>>();
        rows->reserve(texts.size());
        for (auto& text : texts) {
            const auto codes = table().codes_of(text);
            if (codes.empty()) continue;
            auto code = reverse_code(text, codes);
            if (code.empty()) code = codes.front();
            rows->push_back({std::move(text), std::move(code)});
        }
        homophones_ = std::move(rows);
    }
    // Same-reading characters by school grade, then by shortest code.
    std::vector<std::string> ranked_homophones(std::string_view reading, std::string_view excluded = {}) const {
        std::vector<std::tuple<int, std::size_t, Code, std::string_view>> ranks;
        tables_->readings.each_with_primary(reading, [&](std::string_view text, int grade) {
            const auto code = table().best_code(text);
            if (text != excluded && !code.empty()) ranks.emplace_back(grade, code.size(), code, text);
        });
        std::sort(ranks.begin(), ranks.end());
        std::vector<std::string> result;
        result.reserve(ranks.size());
        for (const auto& rank : ranks) result.emplace_back(std::get<3>(rank));
        return result;
    }
    void open_homophones(const std::string& seed) {
        HomophoneTexts texts;
        if (mode_ == Mode::Traditional) {
            texts = tables_->observed.lookup(seed);
            if (!texts) texts = tables_->phonetic.primary_homophones(seed);
        }
        list_homophones(texts ? std::move(*texts) : ranked_homophones(tables_->readings.primary_of(seed), seed));
        query_ = QueryStage::Homophones;
        page_ = 0;
        refresh();
    }
    NoMatch open_phonetic(bool explicit_confirmation, char confirming_key, bool capture_no_match) {
        const auto reading = zhuyin::reading(composition_);
        const bool confirmed = reading && (explicit_confirmation || reading->rfind("˙", 0) != 0);
        list_homophones(confirmed ? ranked_homophones(*reading) : std::vector<std::string>{});
        query_ = QueryStage::Homophones;
        phonetic_homophones_ = current_rows() != nullptr;
        if (phonetic_homophones_) phonetic_confirmation_key_ = confirming_key;
        else clear_query(QueryStage::PhoneticInput);
        page_ = 0;
        refresh();
        if (!capture_no_match || !confirmed || phonetic_homophones_) return std::nullopt;
        return observe_no_match(analysis::ObservationReason::ZHUYIN_NO_MATCH, composition_);
    }

    NoMatch select(std::size_t index, bool cancel_unmatched = false, bool capture_no_match = false) {
        if (index < outcome_.candidates.size()) {
            const auto text = outcome_.candidates[index].text;
            if (query_ == QueryStage::HomophoneSeed) {
                open_homophones(text);
                return std::nullopt;
            }
            if (query_ == QueryStage::None && mode_ == Mode::Fast) {
                const std::string shortest(table().best_code(text));
                if (!shortest.empty() && composition_.size() > shortest.size()) {
                    if (!speed_hint_only_) {
                        preview_ = text;
                        preview_codes_ = {shortest};
                        page_ = 0;
                        refresh();
                        return std::nullopt;
                    }
                    outcome_.hint = shortest;
                    outcome_.hint_kind = HintKind::Shortest;
                    reset_input();
                    return std::nullopt;
                }
            }
            reset_input();
            outcome_.commit = text;
        } else if (cancel_unmatched && !row_count()) {
            NoMatch no_match;
            if (capture_no_match && !composition_.empty() && !(query_ == QueryStage::None && composition_ == "'"))
                no_match = observe_no_match(analysis::ObservationReason::NO_MATCH_AT_CONFIRMATION, raw_input_);
            reset_input();
            return no_match;
        }
        return std::nullopt;
    }

    // What the current input state lists; null when there is nothing.
    Rows current_rows() const {
        std::vector<Candidate> rows;
        if (!preview_.empty()) {
            for (const auto& code : preview_codes_) rows.push_back({composition_display(code), {}});
        } else if (query_ == QueryStage::Homophones) {
            if (!homophones_ || homophones_->empty()) return nullptr;
            // The whole list is shared rather than copied when nothing is hidden.
            const auto listed = [&](const Candidate& row) { return shown(row.text); };
            if (std::all_of(homophones_->begin(), homophones_->end(), listed)) return homophones_;
            std::copy_if(homophones_->begin(), homophones_->end(), std::back_inserter(rows), listed);
        } else if (query_ != QueryStage::PhoneticInput && !composition_.empty()) {
            const auto& codes = table();
            for (const auto row : codes.typed(composition_, [&](std::string_view text) { return shown(text); }))
                rows.push_back({std::string(codes.text(row)), {}});
        }
        return rows.empty() ? nullptr : std::make_shared<const std::vector<Candidate>>(std::move(rows));
    }
    void refresh() {
        const auto rows = current_rows();
        const auto& listed = outcome_.layout_candidates;
        const auto same_text = [](const Candidate& a, const Candidate& b) { return a.text == b.text; };
        const bool unchanged = listed_composition_ == composition_ && listed_extensions_ == show_extensions_ &&
            outcome_.query == query_ && outcome_.mode == mode_ && (rows == listed ||
                (rows && listed && std::equal(rows->begin(), rows->end(), listed->begin(), listed->end(), same_text)));
        if (!unchanged) {
            if (!page_starts_.empty()) page_ = 0;
            page_starts_.clear();
            selection_ = 0;
            listed_composition_ = composition_;
            listed_extensions_ = show_extensions_;
        }
        const std::size_t count = rows ? rows->size() : 0;
        auto& starts = outcome_.candidate_page_indices;
        starts = page_starts_;
        if (starts.empty())
            for (std::size_t at = 0; at < count; at += 10) starts.push_back(at);
        if (page_ >= starts.size()) page_ = 0;
        const std::size_t start = count ? starts[page_] : 0;
        const std::size_t end = page_ + 1 < starts.size() ? starts[page_ + 1] : count;
        if (selection_ < start || selection_ >= end) selection_ = start;
        outcome_.candidates.clear();
        if (rows) outcome_.candidates.assign(rows->begin() + static_cast<std::ptrdiff_t>(start),
            rows->begin() + static_cast<std::ptrdiff_t>(end));
        outcome_.composition = !preview_.empty() ? preview_
            : is_phonetic_input() ? "注" + zhuyin::display(composition_)
            : query_ == QueryStage::None ? composition_ : "'" + composition_;
        outcome_.candidate_selection = selection_;
        outcome_.layout_candidates = rows;
        outcome_.page = page_;
        outcome_.mode = mode_;
        outcome_.query = query_;
        outcome_.query_preview = !preview_.empty();
    }

    NoMatch observe_no_match(analysis::ObservationReason reason, const std::string& code) const noexcept {
        static constexpr analysis::Language languages[] = {analysis::Language::TRADITIONAL,
            analysis::Language::SIMPLIFIED, analysis::Language::TW_SIMPLIFIED, analysis::Language::JAPANESE};
        try {
            analysis::ObservationKey result;
            result.kind = analysis::ObservationKind::NO_MATCH;
            result.reason = reason;
            result.code_kind = reason == analysis::ObservationReason::ZHUYIN_NO_MATCH ? analysis::CodeKind::ZHUYIN
                : query_ == QueryStage::HomophoneSeed ? analysis::CodeKind::HOMOPHONE : analysis::CodeKind::LIU;
            result.language = languages[section_of(mode_)];
            if (const auto problem = analysis::analysis_text_problem(code)) result.unavailable_reason = problem;
            else result.code_snapshot = code;
            return result;
        } catch (const std::bad_alloc&) {
            return std::nullopt;
        }
    }
    Outcome with_no_match(NoMatch no_match) const {
        Outcome result = outcome_;
        result.no_match = std::move(no_match);
        return result;
    }
};
using Engine = InputEngine<CodeTable>;
} // namespace boshiamy
#endif
