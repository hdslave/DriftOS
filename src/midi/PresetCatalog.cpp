#include "midi/PresetCatalog.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <numeric>
#include <utility>

namespace midi
{
namespace
{
std::string_view take(std::string_view& data, char separator)
{
    const auto end = data.find(separator);
    const auto field = data.substr(0, end);
    data.remove_prefix(end == data.npos ? field.size() : end + 1);
    return field;
}

bool readNumber(std::string_view field, int& value, int limit)
{
    const auto [end, error] = std::from_chars(field.data(), field.data() + field.size(), value);
    return error == std::errc {} && end == field.data() + field.size() && value >= 0 && value <= limit;
}

// Fold ASCII search terms and the accented letters used in the bundled device names.
void searchName(std::string_view text, std::string& out)
{
    constexpr std::array folds {std::pair {std::string_view("äÄ"), 'a'}, std::pair {std::string_view("ēĒ"), 'e'},
                                std::pair {std::string_view("ōŌ"), 'o'}, std::pair {std::string_view("øØ"), 'o'}};
    out.clear();
    out.reserve(text.size());
    while (! text.empty())
    {
        const char c = text.front();
        if (c >= 'A' && c <= 'Z')
            out.push_back(static_cast<char>(c + ('a' - 'A')));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            out.push_back(c);
        else if (static_cast<unsigned char>(c) >= 0x80 && text.size() >= 2)
        {
            const auto letter = text.substr(0, 2);
            for (const auto& [variants, folded] : folds)
                if (variants.starts_with(letter) || variants.ends_with(letter))
                {
                    out.push_back(folded);
                    text.remove_prefix(1);
                    break;
                }
        }
        text.remove_prefix(1);
    }
}

constexpr int kWordBits = 64;
constexpr std::string_view kSeparators = " \t\r\n/";
} // namespace

PresetCatalog::PresetCatalog(std::string data) : data_(std::move(data))
{
    constexpr std::string_view kSearchMarker = "\n@SEARCH\n";
    const auto source = std::string_view(data_);
    const auto index = source.find(kSearchMarker);
    auto rows = source.substr(0, index);
    if (take(rows, '\n') == "MIDI Guide presets 1")
        while (rows.starts_with('@'))
        {
            rows.remove_prefix(1);
            const auto key = take(rows, '\n');
            const auto slash = key.find('/');
            const auto next = rows.find("\n@");
            const auto controls = rows.substr(0, next);
            if (slash != key.npos && slash != 0 && slash + 1 < key.size() && ! controls.empty())
                devices_.push_back({key, key.substr(0, slash), key.substr(slash + 1), controls});
            rows.remove_prefix(next == rows.npos ? rows.size() : next + 1);
        }
    devicesByKey_.resize(devices_.size());
    std::iota(devicesByKey_.begin(), devicesByKey_.end(), std::size_t {0});
    std::sort(devicesByKey_.begin(), devicesByKey_.end(), [this](auto a, auto b) { return devices_[a].key < devices_[b].key; });
    if (index != source.npos)
        suppliedIndex_ = source.substr(index + kSearchMarker.size());
}

void PresetCatalog::prepareSearch()
{
    if (! searchNames_.empty())
        return;
    if (suppliedIndex_.empty() || ! readSearchIndex(suppliedIndex_))
        buildSearchIndex();
    candidates_.resize((searchNames_.size() + kWordBits - 1) / kWordBits);
    postings_.resize(candidates_.size());
    term_.reserve(256);
    searchModels_.reserve(searchNames_.size());
    searchModels_.push_back("toraizas1");
    searchModels_.push_back("genericmidi");
    for (const auto& device : devices_)
        searchName(device.name, searchModels_.emplace_back());
}

bool PresetCatalog::readSearchIndex(std::string_view rows)
{
    const auto count = devices_.size() + kFirstDeviceItem;
    searchNames_.reserve(count);
    std::size_t total = 0;
    for (std::size_t i = 0; i < count; ++i)
    {
        const auto text = take(rows, '\n');
        if (text.empty() || text.find_first_not_of("0123456789abcdefghijklmnopqrstuvwxyz") != text.npos)
            return false;
        searchNames_.emplace_back(text);
        total += text.size();
    }
    if (take(rows, '\n') != "@SUFFIXES")
        return false;
    suffixes_.reserve(total);
    for (std::size_t i = 0; i < total; ++i)
    {
        auto line = take(rows, '\n');
        int item = 0, offset = 0;
        if (! readNumber(take(line, '\t'), item, static_cast<int>(count) - 1))
            return false;
        const auto name = std::string_view(searchNames_[static_cast<std::size_t>(item)]);
        if (! readNumber(line, offset, static_cast<int>(name.size()) - 1))
            return false;
        const auto suffix = name.substr(static_cast<std::size_t>(offset));
        if (! suffixes_.empty() && (suffix < suffixes_.back().text ||
            (suffix == suffixes_.back().text && item <= suffixes_.back().item)))
            return false;
        suffixes_.push_back({suffix, item});
    }
    return rows.empty();
}

void PresetCatalog::buildSearchIndex()
{
    // Older or standalone catalogs can be indexed once when opened.
    suffixes_.clear();
    searchNames_ = {"pioneerdjtoraizas1", "genericmidi"};
    searchNames_.reserve(devices_.size() + kFirstDeviceItem);
    foldedNames_.resize(devices_.size());
    for (std::size_t i = 0; i < devices_.size(); ++i)
    {
        searchName(devices_[i].key, foldedNames_[i]);
        searchNames_.push_back(foldedNames_[i]);
    }
    for (std::size_t i = 0; i < searchNames_.size(); ++i)
    {
        const auto name = std::string_view(searchNames_[i]);
        for (std::size_t offset = 0; offset < name.size(); ++offset)
            suffixes_.push_back({name.substr(offset), static_cast<int>(i)});
    }
    std::sort(suffixes_.begin(), suffixes_.end(), [](const auto& a, const auto& b) { return a.text < b.text; });
}

const PresetCatalog::Device* PresetCatalog::find(std::string_view key) const
{
    const auto i = std::lower_bound(devicesByKey_.begin(), devicesByKey_.end(), key,
                                    [this](std::size_t j, auto value) { return devices_[j].key < value; });
    return i != devicesByKey_.end() && devices_[*i].key == key ? &devices_[*i] : nullptr;
}

void PresetCatalog::search(std::string_view query, std::vector<int>& matches)
{
    prepareSearch();
    matches.clear();
    const auto fullQuery = query;
    std::fill(candidates_.begin(), candidates_.end(), ~std::uint64_t {0});
    while (! query.empty())
    {
        const auto end = query.find_first_of(kSeparators);
        searchName(query.substr(0, end), term_);
        const auto term = std::string_view(term_);
        query.remove_prefix(end == query.npos ? query.size() : end + 1);
        if (term.empty())
            continue;
        const auto found = std::lower_bound(suffixes_.begin(), suffixes_.end(), term,
                                            [](const auto& suffix, std::string_view prefix) { return suffix.text < prefix; });
        if (found == suffixes_.end() || ! found->text.starts_with(term))
            return;
        std::fill(postings_.begin(), postings_.end(), 0);
        for (auto it = found; it != suffixes_.end() && it->text.starts_with(term); ++it)
            postings_[static_cast<std::size_t>(it->item / kWordBits)] |= std::uint64_t {1} << (it->item % kWordBits);
        bool any = false;
        for (std::size_t i = 0; i < candidates_.size(); ++i)
        {
            candidates_[i] &= postings_[i];
            any |= candidates_[i] != 0;
        }
        if (! any)
            return;
    }
    searchName(fullQuery, term_);
    if (! fullQuery.empty() && term_.empty())
        return;
    matches.reserve(searchNames_.size());
    for (std::size_t i = 0; i < candidates_.size(); ++i)
        for (auto bits = candidates_[i]; bits != 0; bits &= bits - 1)
        {
            const auto item = i * kWordBits + static_cast<std::size_t>(std::countr_zero(bits));
            if (item < searchNames_.size())
                matches.push_back(static_cast<int>(item));
        }
    if (matches.size() < 2 || term_.empty())
        return;

    // Promote only the recommendation. The other rows stay in catalog order.
    const auto rank = [&](int item) -> std::pair<int, std::size_t> {
        const auto index = static_cast<std::size_t>(item);
        const auto name = searchNames_[index];
        const auto& model = searchModels_[index];
        if (item == kAs1Item) // also known by "AS-1" alone; first among equal matches
        {
            constexpr std::string_view kShort = "as1";
            const auto starts = [&](std::string_view text) { return text.starts_with(term_); };
            return {name == term_ || model == term_ || kShort == term_          ? 0
                    : starts(name) || starts(model) || starts(kShort)           ? 1
                    : name.find(term_) != name.npos                             ? 2
                                                                                : 3,
                    0};
        }
        if (name == term_ || model == term_)
            return {0, model.size()};
        if (name.starts_with(term_) || model.starts_with(term_))
            return {1, model.size()};
        if (name.find(term_) != name.npos)
            return {2, model.size()};
        return {3, model.size()};
    };
    auto best = matches.begin();
    auto bestRank = rank(*best);
    for (auto it = best + 1; it != matches.end(); ++it)
    {
        const auto candidateRank = rank(*it);
        if (candidateRank < bestRank)
        {
            best = it;
            bestRank = candidateRank;
        }
    }
    std::rotate(matches.begin(), best, best + 1);
}

std::vector<PresetControl> PresetCatalog::controls(const Device& device)
{
    constexpr std::array kAddressMax {127, 31, 16383};
    constexpr std::array kValueMax {127, 16383, 16383};
    std::vector<PresetControl> controls;
    auto rows = device.rows;
    while (! rows.empty())
    {
        auto row = take(rows, '\n');
        int type = 0;
        PresetControl control;
        if (! readNumber(take(row, '\t'), type, static_cast<int>(kAddressMax.size()) - 1) ||
            ! readNumber(take(row, '\t'), control.number, kAddressMax[static_cast<std::size_t>(type)]) ||
            ! readNumber(take(row, '\t'), control.value, kValueMax[static_cast<std::size_t>(type)]))
            continue;
        control.type = static_cast<GuideControl::Type>(type);
        control.section = take(row, '\t');
        control.name = row;
        if (! control.name.empty())
            controls.push_back(control);
    }
    return controls;
}
} // namespace midi
