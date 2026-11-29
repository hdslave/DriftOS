// Stored key index: OFF, then the A/B pair for each Camelot number.
#pragma once

#include <array>
#include <string_view>

namespace params::masterKey
{
constexpr std::array<std::string_view, 25> kLabels{
    "OFF", "1A · Abm", "1B · B",  "2A · Ebm", "2B · F#", "3A · Bbm", "3B · Db",
    "4A · Fm", "4B · Ab", "5A · Cm", "5B · Eb", "6A · Gm", "6B · Bb",
    "7A · Dm", "7B · F", "8A · Am", "8B · C", "9A · Em", "9B · G",
    "10A · Bm", "10B · D", "11A · F#m", "11B · A", "12A · Dbm", "12B · E"};
constexpr int kLast = static_cast<int>(kLabels.size()) - 1;
constexpr bool minor(int index) noexcept { return index % 2 == 1; }
constexpr int pitchClass(int index) noexcept
{
    const int number = (index + 1) / 2;
    const int notes = 7 * (number - 8) + (minor(index) ? 9 : 0);
    return (notes % 12 + 12) % 12;
}
} // namespace params::masterKey
