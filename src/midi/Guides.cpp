#include "midi/Guides.h"

#include "base/Names.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <optional>

namespace midi
{
namespace
{
class Csv
{
public:
    explicit Csv(std::string_view s) : csv_(s) {}

    bool row(std::vector<std::string>& out)
    {
        out.clear();
        if (csv_.empty())
            return false;
        while (true)
        {
            std::string field;
            if (csv_.starts_with('"'))
            {
                csv_.remove_prefix(1);
                while (true)
                {
                    const auto end = csv_.find('"');
                    if (end == std::string_view::npos)
                    {
                        malformed_ = true;
                        return false;
                    }
                    field.append(csv_.substr(0, end));
                    csv_.remove_prefix(end + 1);
                    if (! csv_.starts_with('"'))
                        break;
                    field += '"';
                    csv_.remove_prefix(1);
                }
                if (! csv_.empty() && csv_.front() != ',' && csv_.front() != '\r' && csv_.front() != '\n')
                    return false;
            }
            else
            {
                const auto end = csv_.find_first_of(",\r\n");
                field = csv_.substr(0, end);
                csv_.remove_prefix(field.size());
            }
            out.push_back(std::move(field));
            if (! csv_.starts_with(','))
                break;
            csv_.remove_prefix(1);
        }
        if (csv_.starts_with('\r'))
            csv_.remove_prefix(1);
        if (csv_.starts_with('\n'))
            csv_.remove_prefix(1);
        return true;
    }

    bool done() const noexcept { return csv_.empty() && ! malformed_; }

private:
    std::string_view csv_;
    bool malformed_ = false;
};

std::string guideLabel(std::string_view field)
{
    constexpr std::size_t kMaxLabelBytes = 256;
    std::string label;
    label.reserve(std::min(field.size(), kMaxLabelBytes));
    bool space = false;
    for (std::size_t i = 0; i < field.size();)
    {
        const auto byte = static_cast<unsigned char>(field[i]);
        if (byte <= ' ' || byte == 0x7F)
        {
            space = ! label.empty();
            ++i;
            continue;
        }
        std::size_t end = i + 1;
        while (end < field.size() && (static_cast<unsigned char>(field[end]) & 0xC0) == 0x80)
            ++end;
        const auto character = field.substr(i, end - i);
        if (label.size() + space + character.size() > kMaxLabelBytes)
            break;
        if (space)
            label.push_back(' ');
        label.append(character);
        space = false;
        i = end;
    }
    if (! base::isValidUtf8(label))
        label.clear();
    return label;
}

std::optional<int> dataByte(std::string_view s)
{
    if (s.empty())
        return std::nullopt;
    int n = 0;
    const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
    if (ec != std::errc {} || end != s.data() + s.size() || n < 0 || n > 127)
        return std::nullopt;
    return n;
}
} // namespace

base::Result<std::vector<GuideControl>> readGuide(std::string_view data)
{
    using Result = base::Result<std::vector<GuideControl>>;
    if (data.starts_with("\xef\xbb\xbf"))
        data.remove_prefix(3);
    Csv csv(data);
    std::vector<std::string> row;
    if (! csv.row(row))
        return Result::failure("The MIDI guide has no CSV header");
    const auto column = [&](std::string_view name) {
        return static_cast<std::size_t>(std::find(row.begin(), row.end(), name) - row.begin());
    };
    const auto name = column("parameter_name"), section = column("section");
    const auto ccMsb = column("cc_msb"), ccLsb = column("cc_lsb");
    const auto nrpnMsb = column("nrpn_msb"), nrpnLsb = column("nrpn_lsb");
    if (name == row.size() || (ccMsb == row.size() && nrpnMsb == row.size()))
        return Result::failure("This is not a midi.guide CSV");
    constexpr std::size_t kMaxControls = 4096;
    constexpr int kLsbOffset = 32;
    const auto fieldCount = row.size();
    std::vector<GuideControl> controls;
    while (csv.row(row))
    {
        const auto field = [&](std::size_t i) -> std::string_view {
            return i < fieldCount && i < row.size() ? row[i] : std::string_view {};
        };
        const auto label = guideLabel(field(name));
        if (label.empty())
            continue;
        const auto group = guideLabel(field(section));
        const auto add = [&](GuideControl::Type type, int number) {
            controls.push_back({type, number, group, label});
        };
        if (const auto cc = dataByte(field(ccMsb)))
        {
            const auto lsb = dataByte(field(ccLsb));
            if (field(ccLsb).empty())
                add(GuideControl::Type::Cc7, *cc);
            else if (lsb && *cc < kLsbOffset && *lsb == *cc + kLsbOffset)
                add(GuideControl::Type::Cc14, *cc);
        }
        const auto hi = dataByte(field(nrpnMsb)), lo = dataByte(field(nrpnLsb));
        if (hi && lo)
            add(GuideControl::Type::Nrpn, (*hi << 7) | *lo);
        if (controls.size() > kMaxControls)
            return Result::failure("The MIDI guide has too many controls");
    }
    if (! csv.done())
        return Result::failure("The MIDI guide contains a malformed CSV row");
    if (controls.empty())
        return Result::failure("The MIDI guide has no supported MIDI controls");
    return controls;
}

base::Result<std::vector<DrumTrigger>> readTriggers(std::string_view data)
{
    using Result = base::Result<std::vector<DrumTrigger>>;
    if (data.starts_with("\xef\xbb\xbf"))
        data.remove_prefix(3);
    Csv csv(data);
    std::vector<std::string> row;
    if (! csv.row(row))
        return Result::failure("The drum map has no CSV header");
    const auto column = [&](std::string_view name) {
        return static_cast<std::size_t>(std::find(row.begin(), row.end(), name) - row.begin());
    };
    const auto name = column("sound_name"), def = column("note_number_default_value");
    const auto min = column("note_number_min_value"), max = column("note_number_max_value");
    const auto columns = row.size();
    if (name == columns || (def == columns && min == columns))
        return Result::failure("This is not a midi.guide trigger CSV");

    std::vector<DrumTrigger> triggers;
    while (csv.row(row))
    {
        const auto field = [&](std::size_t i) -> std::string_view {
            if (i >= columns || i >= row.size())
                return {};
            const std::string_view cell = row[i];
            const auto first = cell.find_first_not_of(" \t");
            return first == std::string_view::npos ? std::string_view {}
                   : cell.substr(first, cell.find_last_not_of(" \t") - first + 1);
        };
        if (field(name).empty())
            continue;
        auto note = dataByte(field(def));
        if (field(def).empty())
        {
            const auto low = dataByte(field(min));
            if (low && (field(max).empty() || dataByte(field(max)) == low))
                note = low;
        }
        if (note && triggers.size() < 128)
            triggers.push_back({*note, std::string(field(name))});
    }
    if (! csv.done())
        return Result::failure("The drum map contains a malformed CSV row");
    if (triggers.empty())
        return Result::failure("The drum map has no fixed MIDI notes");
    return triggers;
}
} // namespace midi
