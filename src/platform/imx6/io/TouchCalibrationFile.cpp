// The saved touch calibration (see TouchCalibrationFile.h).
#include "platform/imx6/io/TouchCalibrationFile.h"

#include "platform/imx6/io/TouchDecoder.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace platform::imx6::io
{
namespace
{
constexpr std::string_view kHeader = "freesp16-touch-calibration 1\n";
}

std::string formatTouchCalibration(const hal::TouchCalibration& c)
{
    char line[192];
    std::snprintf(line, sizeof line, "%.9g %.9g %.9g %.9g %.9g %.9g\n", static_cast<double>(c.a),
                  static_cast<double>(c.b), static_cast<double>(c.c), static_cast<double>(c.d),
                  static_cast<double>(c.e), static_cast<double>(c.f));
    return std::string(kHeader) + line;
}

std::optional<hal::TouchCalibration> parseTouchCalibration(std::string_view text)
{
    if (! text.starts_with(kHeader))
        return std::nullopt;
    const std::string body(text.substr(kHeader.size()));
    const char* p = body.c_str();
    float v[6];
    for (float& x : v)
    {
        char* end = nullptr;
        x = std::strtof(p, &end);
        if (end == p || ! std::isfinite(x))
            return std::nullopt;
        p = end;
    }
    const hal::TouchCalibration c {v[0], v[1], v[2], v[3], v[4], v[5]};
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        ++p;
    return p == body.data() + body.size() && validTouchCalibration(c) ? std::optional(c) : std::nullopt;
}

bool validTouchCalibration(const hal::TouchCalibration& c) noexcept
{
    // The mounted controller's raw X decreases to the right and raw Y increases down the screen.
    // Reject a flipped, nearly flat or wildly scaled map even when it happens to put the centre inside the screen.
    const auto nominal = factoryTouchCalibration();
    const float sx = std::hypot(c.a, c.d), sy = std::hypot(c.b, c.e);
    if (! (c.a < 0 && c.e > 0 && sx > -nominal.a * 0.5f && sx < -nominal.a * 2.0f &&
           sy > nominal.e * 0.5f && sy < nominal.e * 2.0f && c.a * c.e - c.b * c.d < nominal.a * nominal.e * 0.25f))
        return false;
    const TouchContact rect;
    const double rx = (rect.minX + rect.maxX) / 2.0, ry = (rect.minY + rect.maxY) / 2.0;
    const double x = static_cast<double>(c.a) * rx + static_cast<double>(c.b) * ry + static_cast<double>(c.c);
    const double y = static_cast<double>(c.d) * rx + static_cast<double>(c.e) * ry + static_cast<double>(c.f);
    return x >= 0.0 && x < 800.0 && y >= 0.0 && y < 480.0; // lint-ok: the unit's screen, not a count
}
} // namespace platform::imx6::io
