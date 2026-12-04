// The send hint's toast (app/views/track/SendHint.cpp): every message fits the toast beside its caution glyph, and a
// toast's holdMs keeps it on screen that long (3 s for the hint) where a plain toast fades after 2 s. No reference
// frame changes.
#include "domain/SendHint.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/widgets/Toast.h"
#include "snapshot/Fixture.h"
#include "snapshot/Snapshot.h"

#include <catch_amalgamated.hpp>

#include <string>

namespace
{
struct Harness : snapshot::ShellFixture
{
    void frame(double ms)
    {
        now += ms;
        dl.clear();
        shell->frame(dl, now);
    }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
};
} // namespace

TEST_CASE("send hint toast: every message fits the toast with its glyph", "[snapshot][send-hint]")
{
    for (const auto reason : domain::sendhint::kReasons)
    {
        const auto text = domain::sendhint::message({15, reason}); // TRACK 16: the widest number
        INFO(text);
        CHECK(snapshot::measure(gui::TextStyleId::Body, text) + 64.0f <= gui::layout::toastMaxW);
    }
}

TEST_CASE("toast: holdMs keeps a toast on screen longer than the default 2 s", "[snapshot][gui][toast][send-hint]")
{
    Harness h;
    h.frame(16);
    gui::ToastRequest plain;
    plain.text = "Saved";
    h.shell->showToast(plain);
    h.frame(10);
    h.frame(2500);
    h.frame(10);
    CHECK_FALSE(h.drewText("Saved")); // the default: gone after 2 s and the fade

    gui::ToastRequest r;
    r.text = domain::sendhint::message({2, domain::sendhint::kSendFxNone});
    r.hasGlyph = true;
    r.glyph = gui::glyph::Kind::Caution;
    r.holdMs = 3000;
    const auto* toast = h.shell->showToast(r);
    REQUIRE(toast != nullptr);
    h.frame(10);
    CHECK(h.drewText(r.text));
    CHECK(toast->bounds().w == snapshot::measure(gui::TextStyleId::Body, r.text) + 64.0f); // the whole text
    h.frame(2500); // past the default: still shown
    CHECK(h.drewText(r.text));
    CHECK(toast->opacity(h.now + 400) == 1.0f); // not fading before 3 s
    CHECK(toast->opacity(h.now + 540) < 1.0f);  // then the fade
    h.frame(800); // 3.3 s: faded out
    h.frame(10);
    CHECK_FALSE(h.drewText(r.text));
}
