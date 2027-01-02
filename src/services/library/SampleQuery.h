#pragma once

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace services::library
{
// Keep an ordinary string a literal substring. With field filters, each word is a required term.
// No file probing until the cheap filename and location tests pass.
class SampleQuery
{
public:
    explicit SampleQuery(std::string_view query)
    {
        if (query.find(':') == query.npos)
        {
            words_.push_back(lower(query));
            return;
        }
        while (!query.empty())
        {
            const auto space = query.find(' ');
            const auto term = lower(query.substr(0, space));
            const auto colon = term.find(':');
            const auto field = term.substr(0, colon);
            const auto value = term.substr(colon + 1);
            if (colon == term.npos || value.empty())
            {
                if (!term.empty())
                    words_.push_back(term);
            }
            else if (field == "bpm")
            {
                const auto sep = value.find('-');
                lo_ = number(value.substr(0, sep));
                hi_ = sep == value.npos ? lo_ : number(value.substr(sep + 1));
                valid_ = valid_ && lo_ >= 20 && hi_ <= 400 && hi_ >= lo_;
            }
            else if (field == "key")
                key_ = value;
            else if (field == "kind")
                kind_ = value;
            else if (field == "pack")
                pack_ = value;
            else if (field == "location")
                location_ = value;
            else
                words_.push_back(term);
            if (space == query.npos)
                break;
            query.remove_prefix(space + 1);
        }
    }

    bool valid() const { return valid_; }
    bool location(std::string_view alias) const
    {
        return location_.empty() || lower(alias).find(location_) != alias.npos;
    }

    struct Folder
    {
        bool include, group;
    };

    // Match the directory once, independent of the number of samples it holds. A volume name
    // such as "Drum USB" is a location, not a drum tag for everything on that drive.
    Folder folder(std::string_view aliasPath) const
    {
        const auto slash = aliasPath.find('/');
        if (!valid_ || !location(aliasPath.substr(0, slash)))
            return {false, false};
        if (pack_.empty() && kind_.empty())
            return {true, true};
        const auto path = slash == aliasPath.npos ? std::string {} : lower(aliasPath.substr(slash + 1));
        return {pack_.empty() || path.find(pack_) != path.npos, kind_.empty() || group(path)};
    }

    bool matchesFile(Folder parent, std::string_view file) const
    {
        if (!parent.include)
            return false;
        if (words_.empty() && key_.empty() && parent.group)
            return true;
        const auto name = lower(file);
        for (const auto& word : words_)
            if (name.find(word) == name.npos)
                return false;
        return (key_.empty() || token(name, key_)) && (parent.group || group(name));
    }

    bool tempo(std::string_view name, double sidecar) const
    {
        if (!lo_)
            return true;
        const auto inRange = [&](int n) { return n >= lo_ && n <= hi_; };
        if (std::isfinite(sidecar) && sidecar >= 20 && sidecar <= 400)
            return inRange(static_cast<int>(std::lround(sidecar)));
        const auto text = name;
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            if (!std::isdigit(static_cast<unsigned char>(text[i])) || (i && alnum(text[i - 1])))
                continue;
            std::size_t j = i;
            while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j])))
                ++j;
            if ((j == text.size() || !alnum(text[j]) || lower(text.substr(j, 3)) == "bpm") &&
                inRange(number(std::string_view(text).substr(i, j - i))))
                return true;
            i = j - 1;
        }
        return false;
    }

private:
    bool group(std::string_view text) const
    {
        const auto has = [&](std::string_view word) { return text.find(word) != text.npos; };
        if (kind_ == "drums")
            return has("drum") || has("kick") || has("snare") || has("hat") || has("clap") ||
                   has("perc") || has("cymbal") || has("rimshot") || token(text, "bd") || token(text, "sd");
        if (kind_ == "loop")
            return has("loop") || has("bpm") || has("breakbeat");
        if (kind_ == "vocal")
            return has("vocal") || has("vox") || has("acapella");
        return has(kind_);
    }

    static int number(std::string_view s)
    {
        int n = 0;
        const auto* end = s.data() + s.size();
        const auto r = std::from_chars(s.data(), end, n);
        return r.ec == std::errc{} && r.ptr == end ? n : 0;
    }
    static std::string lower(std::string_view s)
    {
        std::string out(s);
        for (auto& c : out)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return out;
    }
    static bool alnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '#'; }
    static bool token(std::string_view s, std::string_view word)
    {
        for (auto pos = s.find(word); pos != s.npos; pos = s.find(word, pos + 1))
        {
            const auto end = pos + word.size();
            if ((!pos || !alnum(s[pos - 1])) && (end == s.size() || !alnum(s[end])))
                return true;
        }
        return false;
    }
    std::vector<std::string> words_;
    std::string location_, pack_, kind_, key_;
    int lo_ = 0, hi_ = 0;
    bool valid_ = true;
};
} // namespace services::library
