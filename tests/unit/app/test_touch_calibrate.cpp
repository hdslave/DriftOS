#include "app/TouchCalibrate.h"
#include "gui/screens/touchcal/TouchCalibrationView.h"

#include <catch_amalgamated.hpp>

#include <cmath>

using app::touchcal::Point;

namespace
{
Point apply(const hal::TouchCalibration& m, Point p)
{
    return {m.a * p.x + m.b * p.y + m.c, m.d * p.x + m.e * p.y + m.f};
}
constexpr std::array<Point, 3> kTargets {{{64, 112}, {736, 112}, {400, 368}}};
} // namespace

TEST_CASE("Touch calibration: an independent raw centre tap must agree with the new full-panel fit", "[app][touch]")
{
    namespace cal = gui::screens::touchcal;
    std::array<Point, 3> targets {};
    for (std::size_t i = 0; i < targets.size(); ++i)
        targets[i] = {static_cast<float>(cal::kTargets[i].x), static_cast<float>(cal::kTargets[i].y)};
    const hal::TouchCalibration factory {-0.83f, 0, 820, 0, 0.52f, -16};
    const std::array<Point, 3> raw {{{940, 100}, {72, 100}, {506, 884}}};
    const auto fit = app::touchcal::fromRaw(factory, raw, targets);
    REQUIRE(fit);
    constexpr Point centre {cal::kCheck.x, cal::kCheck.y};
    CHECK(app::touchcal::matches(*fit, {506, 492}, centre));
    CHECK_FALSE(app::touchcal::matches(*fit, {556, 492}, centre));
    CHECK_FALSE(app::touchcal::matches(*fit, {506, 542}, centre));
}

TEST_CASE("Touch calibration: the correction sends every touched point to its target", "[app][touch]")
{
    // A panel that drifted: touches land 12 px right, 8 px low and 5 % too wide around the centre.
    const auto drift = [](Point p) { return Point {400 + (p.x - 400) * 1.05f + 12, p.y + 8}; };
    std::array<Point, 3> touched {};
    for (int i = 0; i < 3; ++i)
        touched[static_cast<std::size_t>(i)] = drift(kTargets[static_cast<std::size_t>(i)]);

    const hal::TouchCalibration current {}; // identity: raw = logical
    const auto next = app::touchcal::recalibrate(current, touched, kTargets);
    REQUIRE(next);
    for (int i = 0; i < 3; ++i)
    {
        const auto q = apply(*next, touched[static_cast<std::size_t>(i)]);
        CHECK(std::abs(q.x - kTargets[static_cast<std::size_t>(i)].x) < 0.01f);
        CHECK(std::abs(q.y - kTargets[static_cast<std::size_t>(i)].y) < 0.01f);
    }
    // Any other point is corrected too (the drift is affine).
    const auto q = apply(*next, drift({200, 300}));
    CHECK(std::abs(q.x - 200) < 0.01f);
    CHECK(std::abs(q.y - 300) < 0.01f);
}

TEST_CASE("Touch calibration: composed with the current map, raw points reach the targets", "[app][touch]")
{
    // The factory map (TouchDecoder): x = (940 − raw)·720/868 + 40, y = (raw − 87)·405/779 + 29.
    hal::TouchCalibration factory;
    factory.a = -720.0f / 868.0f, factory.b = 0, factory.c = 940.0f * 720.0f / 868.0f + 40;
    factory.d = 0, factory.e = 405.0f / 779.0f, factory.f = 29 - 87.0f * 405.0f / 779.0f;
    // The panel the unit really has: a slightly different raw span.
    hal::TouchCalibration truth = factory;
    truth.a *= 0.97f, truth.c += 20, truth.e *= 1.03f, truth.f -= 6;
    hal::TouchCalibration inverse; // raw of a logical point on the true panel
    inverse.a = 1 / truth.a, inverse.c = -truth.c / truth.a, inverse.e = 1 / truth.e, inverse.f = -truth.f / truth.e;
    std::array<Point, 3> touched {};
    for (int i = 0; i < 3; ++i)
        touched[static_cast<std::size_t>(i)] = apply(factory, apply(inverse, kTargets[static_cast<std::size_t>(i)]));
    const auto next = app::touchcal::recalibrate(factory, touched, kTargets);
    REQUIRE(next);
    for (const auto t : kTargets)
    {
        const auto q = apply(*next, apply(inverse, t));
        CHECK(std::abs(q.x - t.x) < 0.05f);
        CHECK(std::abs(q.y - t.y) < 0.05f);
    }
}

TEST_CASE("Touch calibration: degenerate or implausible touches are refused", "[app][touch]")
{
    const hal::TouchCalibration current {};
    CHECK_FALSE(app::touchcal::recalibrate(current, {{{100, 100}, {200, 200}, {300, 300}}}, kTargets)); // a line
    CHECK_FALSE(app::touchcal::recalibrate(current, {{{400, 240}, {401, 240}, {400, 241}}}, kTargets)); // one spot
    // All three touched in one corner: a 4× scale.
    CHECK_FALSE(app::touchcal::recalibrate(current, {{{10, 10}, {178, 10}, {94, 74}}}, kTargets));
    CHECK(app::touchcal::recalibrate(current, kTargets, kTargets)); // exact touches: the same map
}

TEST_CASE("Touch calibration: raw taps recover the map without the old screen projection", "[app][touch]")
{
    const hal::TouchCalibration factory {-0.84f, 0, 825, 0, 0.52f, -16};
    const std::array<Point, 3> raw {{{900, 220}, {100, 220}, {500, 740}}};
    const auto next = app::touchcal::fromRaw(factory, raw, kTargets);
    REQUIRE(next);
    for (std::size_t i = 0; i < raw.size(); ++i)
    {
        CHECK(apply(*next, raw[i]).x == Catch::Approx(kTargets[i].x).margin(0.002));
        CHECK(apply(*next, raw[i]).y == Catch::Approx(kTargets[i].y).margin(0.002));
    }

    auto swapped = raw;
    std::swap(swapped[0], swapped[1]);
    CHECK_FALSE(app::touchcal::fromRaw(factory, swapped, kTargets));
}
