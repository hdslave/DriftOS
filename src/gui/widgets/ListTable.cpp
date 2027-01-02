#include "gui/widgets/ListTable.h"

#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Scrollbar.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kX = 224, kW = 1040;

float textW(const UiContext& ctx, TextStyleId s, std::string_view t)
{
    return ctx.measure ? ctx.measure(s, t) : 8.6f * static_cast<float>(t.size());
}

// 1.5 lpx line icons on a 20 lpx grid (browse.py folder_icon / file_icon).
void folderIcon(DrawList& dl, float x, float y, bool open, std::uint32_t c)
{
    if (open)
    {
        glyph::line(dl, x, y + 4, x + 7, y + 4, 1.5f, c);
        glyph::line(dl, x + 7, y + 4, x + 9, y + 6, 1.5f, c);
        glyph::line(dl, x + 9, y + 6, x + 18, y + 6, 1.5f, c);
        glyph::line(dl, x, y + 4, x, y + 17, 1.5f, c);
        glyph::line(dl, x, y + 17, x + 16, y + 17, 1.5f, c);
        glyph::line(dl, x + 16, y + 17, x + 19, y + 8, 1.5f, c);
        glyph::line(dl, x + 19, y + 8, x + 3, y + 8, 1.5f, c);
        glyph::line(dl, x + 3, y + 8, x, y + 17, 1.5f, c);
        return;
    }
    glyph::line(dl, x, y + 4, x + 7, y + 4, 1.5f, c);
    glyph::line(dl, x + 7, y + 4, x + 9, y + 6, 1.5f, c);
    glyph::line(dl, x + 9, y + 6, x + 19, y + 6, 1.5f, c);
    glyph::line(dl, x + 19, y + 6, x + 19, y + 17, 1.5f, c);
    glyph::line(dl, x + 19, y + 17, x, y + 17, 1.5f, c);
    glyph::line(dl, x, y + 17, x, y + 4, 1.5f, c);
}

void fileIcon(DrawList& dl, float x, float y, std::uint32_t c)
{
    glyph::line(dl, x + 2, y, x + 12, y, 1.5f, c);
    glyph::line(dl, x + 12, y, x + 17, y + 5, 1.5f, c);
    glyph::line(dl, x + 17, y + 5, x + 17, y + 20, 1.5f, c);
    glyph::line(dl, x + 17, y + 20, x + 2, y + 20, 1.5f, c);
    glyph::line(dl, x + 2, y + 20, x + 2, y, 1.5f, c);
    glyph::line(dl, x + 5, y + 12, x + 7, y + 8, 1.5f, c);
    glyph::line(dl, x + 7, y + 8, x + 9, y + 14, 1.5f, c);
    glyph::line(dl, x + 9, y + 14, x + 11, y + 9, 1.5f, c);
    glyph::line(dl, x + 11, y + 9, x + 13, y + 12, 1.5f, c);
}
} // namespace

int ListTable::scrollFor(int focused, int first, int count) noexcept
{
    const int maxFirst = std::max(0, count - kVisible);
    if (focused < 0)
        return std::clamp(first, 0, maxFirst);
    if (focused < first + 1)
        first = focused - 1;
    if (focused > first + kVisible - 2)
        first = focused - kVisible + 2;
    return std::clamp(first, 0, maxFirst);
}

void ListTable::drawRow(DrawList& dl, const UiContext& ctx, float ry, int zebra, const TreeRowModel& r, bool focused,
                        bool previewing)
{
    const auto& p = ctx.palette;
    dl.fill({kX, ry, kW, kRowH}, zebra % 2 == 0 ? p.surface2 : p.surface1);
    if (focused)
    {
        draw::selectedRow(dl, p, {kX, ry, kW, kRowH});
        dl.fill({kX, ry, 3, kRowH}, p.accent);
    }
    if (r.kind == TreeRowModel::Kind::Message)
    {
        dl.text(kX + kW / 2, CapMid{ry + 22}, Align::Centre, TextStyleId::Body, r.disabled ? p.text3 : p.text2, r.name);
        return;
    }
    const float ix = kX + 24 + 24 * static_cast<float>(r.level);
    if (r.level > 0)
    {
        draw::vline(dl, ix - 14, ry - (zebra == 0 ? 0 : 8), ry + 22, p.borderStrong);
        draw::hline(dl, ix - 14, ix - 4, ry + 22, p.borderStrong);
    }
    const auto style = p.driftos ? (focused ? TextStyleId::Title : TextStyleId::ValueS)
                                 : (focused ? TextStyleId::BodyStrong : TextStyleId::Body);
    char fit[512];
    if (r.kind == TreeRowModel::Kind::File)
    {
        constexpr std::string_view previewLabel = "\xE2\x96\xB6 PREVIEW";
        const float badgeRight = kX + kW - (r.assigned ? 100.0f : r.usb ? 64.0f : 16.0f);
        const float badgeWidth = r.badge.empty() ? 0 : textW(ctx, TextStyleId::Caption, r.badge) + 16;
        // Leave room for the file badge after either the folder's filename or a search hit's path.
        const float badgeLeft = badgeRight - (r.badge.empty() ? 0 : badgeWidth + 12);
        const float textRight = r.value.empty() ? badgeLeft : kX + 520 - 12;
        const float previewWidth = focused && previewing ? textW(ctx, TextStyleId::Caption, previewLabel) + 16 : 0;
        const auto name = TrackTile::middleTruncate(r.name, textRight - (ix + 28) - previewWidth, style,
                                                    ctx.measure, fit, sizeof fit);
        fileIcon(dl, ix, ry + 12, r.assigned ? p.accent : p.text2);
        if (ix + 28 < textRight)
            dl.text(ix + 28, CapMid{ry + 22}, Align::Left, style,
                    r.assigned ? p.accent : (r.disabled ? p.text3 : p.text1), name, 0, {ix + 28, textRight});
        if (r.assigned)
            glyph::draw(dl, glyph::Kind::Check, kX + kW - 80 - 8, ry + 14, tk::sizeIconS, p.accent);
        if (previewWidth > 0 && ix + 28 + previewWidth <= textRight)
            dl.text(ix + 28 + textW(ctx, style, name) + 16, CapMid{ry + 22}, Align::Left, TextStyleId::Caption, p.play,
                    previewLabel, 0, {ix + 28, textRight});
        if (! r.value.empty())
        {
            constexpr float kValueX = kX + 520;
            const auto value = TrackTile::middleTruncate(r.value, badgeLeft - kValueX, TextStyleId::Body,
                                                        ctx.measure, fit, sizeof fit);
            dl.text(kValueX, CapMid{ry + 22}, Align::Left, TextStyleId::Body, p.text2, value);
        }
        if (! r.badge.empty())
        {
            dl.fill({badgeRight - badgeWidth, ry + 11, badgeWidth, 22}, p.surface3, tk::radiusXs);
            dl.text(badgeRight - badgeWidth / 2, CapMid{ry + 22}, Align::Centre, TextStyleId::Caption, p.accent, r.badge);
        }
        if (r.usb)
            dl.text(kX + kW - 28, CapMid{ry + 22}, Align::Right, TextStyleId::Caption, p.text3, "USB");
        return;
    }
    const bool open = r.kind == TreeRowModel::Kind::OpenFolder;
    dl.text(ix - 2, ry + 22, Align::Right, TextStyleId::Body, p.text3, open ? "\xE2\x96\xBE" : "\xE2\x96\xB8");
    folderIcon(dl, ix + 2, ry + 11, open, p.text2);
    const float badgeWidth = r.badge.empty() ? 0 : textW(ctx, TextStyleId::Caption, r.badge) + 16;
    const float countWidth = r.value.empty() ? 0 : textW(ctx, TextStyleId::Caption, r.value) + 20;
    const float room = kX + kW - 16 - (ix + 32) - (r.badge.empty() ? 0 : badgeWidth + 12) - countWidth;
    const auto name = TrackTile::middleTruncate(r.name, room, style, ctx.measure, fit, sizeof fit);
    dl.text(ix + 32, CapMid{ry + 22}, Align::Left, style, r.disabled ? p.text3 : p.text1, name);
    if (! r.value.empty())
        dl.text(kX + kW - 20, CapMid{ry + 22}, Align::Right, TextStyleId::Caption, p.text3, r.value);
    if (! r.badge.empty())
    {
        const float bx = ix + 32 + textW(ctx, style, name) + 12;
        dl.fill({bx, ry + 11, badgeWidth, 22}, p.surface3, tk::radiusXs);
        dl.text(bx + badgeWidth / 2, CapMid{ry + 22}, Align::Centre, TextStyleId::Caption, p.text2, r.badge);
    }
}

void ListTable::draw(DrawList& dl, const UiContext& ctx, const ListTableModel& m)
{
    const auto& p = ctx.palette;
    draw::plotPanel(dl, p, kPanel, tk::radiusM);
    dl.fill({kX, 152, kW, 48}, p.surface2, tk::radiusM);
    dl.fill({kX, 188, kW, 12}, p.surface2);
    const auto titleStyle = p.driftos ? TextStyleId::Value : TextStyleId::Title;
    const float freeSpaceRight = m.sortable ? kSort.x - (m.loading >= 0 ? 116 : 20) : kX + kW - 80;
    char fit[512];
    const auto title = TrackTile::middleTruncate(m.title,
        freeSpaceRight - kX - 48 - textW(ctx, TextStyleId::Caption, m.freeSpace), titleStyle, ctx.measure, fit, sizeof fit);
    dl.text(kX + 24, CapMid{176}, Align::Left, titleStyle, p.text1, title);
    if (m.sortable)
    {
        FixedText<32> sort;
        sort.format("SORT   %.*s", static_cast<int>(m.sort.size()), m.sort.data());
        Button::draw(dl, ctx, kSort, {.label = sort.view(), .style = ButtonStyle::Primary});
    }
    else
        dl.text(kX + kW - 24, CapMid{176}, Align::Right, TextStyleId::Caption, p.text2, m.sort);
    dl.text(freeSpaceRight, CapMid{176}, Align::Right, TextStyleId::Caption, p.text3, m.freeSpace);
    const int count = static_cast<int>(m.rows.size());
    for (int i = 0; i < kVisible; ++i)
    {
        const float ry = kRowY0 + kRowH * static_cast<float>(i);
        const int k = m.first + i;
        if (k >= count)
        {
            if (! p.driftos)
                dl.fill({kX, ry, kW, kRowH}, i % 2 == 0 ? p.surface2 : p.surface1);
            continue;
        }
        auto row = m.rows[static_cast<std::size_t>(k)];
        if (m.folderCount && (row.kind == TreeRowModel::Kind::OpenFolder || row.kind == TreeRowModel::Kind::ClosedFolder))
            row.value = m.folderCount(k);
        drawRow(dl, ctx, ry, i, row, k == m.focused, m.previewing);
        if (k == m.loadingRow && m.loading >= 0) // inline load progress, never blocking (UID-686)
        {
            const float x0 = kX + 24 + 24 * static_cast<float>(m.rows[static_cast<std::size_t>(k)].level) + 28;
            dl.fill({x0, ry + 36, 400, 4}, p.surface3, 2);
            dl.fill({x0, ry + 36, std::max(4.0f, 400 * std::min(1.0f, m.loading)), 4}, p.accent, 2);
        }
    }
    if (count > kVisible)
        Scrollbar::draw(dl, ctx, {kX + kW - 8, 204, 4, 396},
                        {static_cast<float>(count), static_cast<float>(kVisible), static_cast<float>(m.first)});
}
} // namespace gui
