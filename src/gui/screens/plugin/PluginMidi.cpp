#include "gui/screens/plugin/PluginMidi.h"

#include "deck/boards/sp16/Controls.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/ListRow.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/Scrollbar.h"

#include "core/Limits.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <memory>
#include <string>

namespace gui::screens
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

// The PRESETS browser's frame (gui/widgets/PresetBrowser.h): the list on the left, the input card and the actions on
// the right, the last action on the list's bottom edge.
constexpr float kListX = 24, kListY = 72, kListW = 752, kListH = 536;
constexpr float kSideX = 800, kSideW = 360, kCardH = 128, kButtonH = 56, kButtonGap = 12;
constexpr int kVisible = static_cast<int>(kListH / L::rowH);
enum class Action : std::uint8_t
{
    Input,
    Channel,
    Learn,
    Forget,
    ForgetAll,
    Maps,
    Count
};
constexpr int kActions = static_cast<int>(Action::Count);
constexpr float kButtonsY = kListH - kActions * kButtonH - (kActions - 1) * kButtonGap;
static_assert(kButtonsY > kCardH);
constexpr std::array<std::string_view, kActions> kLabels {
    "INPUT\xE2\x80\xA6", "CHANNEL\xE2\x80\xA6", "LEARN", "FORGET", "FORGET ALL", "MAPS\xE2\x80\xA6"};
constexpr std::array<std::string_view, core::kMidiChannels + 1> kChannels {
    "ALL", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15", "16"};

class PluginMidiPanel final : public PopupWidget
{
public:
    PluginMidiPanel() : PopupWidget(PopupSpec::Kind::Grid) {}

    RectF bounds() const noexcept override { return place(L::gridPopup); }

    void cancel() override
    {
        send("plugin.midiLearn", -1); // learning ends with the panel
        closed = true;
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (e.control == sp16::Control::Selector && e.kind == Kind::Turn)
        {
            button_ >= 0 ? (void)(button_ = std::clamp(button_ + e.value, 0, kActions - 1)) : move(e.value);
            return true;
        }
        if (e.control == sp16::Control::SelectorPush && e.kind == Kind::Press)
        {
            act(button_ >= 0 ? static_cast<Action>(button_) : Action::Learn);
            return true;
        }
        if (e.control == sp16::Control::Back && e.kind == Kind::Press)
        {
            button_ >= 0 ? (void)(button_ = -1) : cancel();
            return true;
        }
        if (! touch::isTouch(e) || e.value != touch::kDown)
            return false;
        const float x = touch::x(e), y = touch::y(e);
        const auto b = bounds();
        if (! contains(b, x, y) || (y < b.y + L::gridTitleH && x >= b.x + b.w - 28 - L::rowH / 2))
        {
            cancel();
            return true;
        }
        for (int a = 0; a < kActions; ++a)
            if (contains(buttonRect(a), x, y))
            {
                button_ = -1;
                act(static_cast<Action>(a));
                return true;
            }
        if (const int row = top() + static_cast<int>((y - b.y - kListY) / L::rowH);
            x >= b.x + kListX && x < b.x + kListX + kListW && y >= b.y + kListY && row < rows())
        {
            button_ = -1;
            if (row == selected_) // a second tap on a parameter learns it
                act(Action::Learn);
            select(row);
        }
        return true;
    }

    bool textKey(TextKey k) override
    {
        switch (k)
        {
        case TextKey::Up:
        case TextKey::Down:
        {
            const int step = k == TextKey::Up ? -1 : 1;
            button_ >= 0 ? (void)(button_ = std::clamp(button_ + step, 0, kActions - 1)) : move(step);
            return true;
        }
        case TextKey::PageUp:
            move(-kVisible);
            return true;
        case TextKey::PageDown:
            move(kVisible);
            return true;
        case TextKey::Right:
        case TextKey::Tab:
            button_ = button_ < 0 ? 0 : (k == TextKey::Tab ? (button_ + 1) % kActions : button_);
            return true;
        case TextKey::Left:
            button_ = -1;
            return true;
        case TextKey::Return:
            act(button_ >= 0 ? static_cast<Action>(button_) : Action::Learn);
            return true;
        case TextKey::Escape:
            cancel();
            return true;
        default:
            return false;
        }
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const auto b = bounds();
        const auto* v = view();
        draw::panel(dl, p, b);

        const RectF list {b.x + kListX, b.y + kListY, kListW, kListH};
        dl.fill(list, p.surface1, tk::radiusM);
        const int n = rows();
        if (n == 0)
            dl.text(list.x + list.w / 2, list.y + list.h / 2, Align::Centre, TextStyleId::Body, p.text3,
                    v == nullptr || ! v->hasPlugin ? "No plug-in on this track"
                    : ! v->live                    ? "The plug-in is not running"
                                                   : "This plug-in has no parameters");
        char cc[24];
        for (int r = top(); r < std::min(n, top() + kVisible); ++r)
        {
            const auto& prm = v->params[static_cast<std::size_t>(r)];
            ListRowModel m;
            m.label = prm.name;
            m.zebra = r;
            m.focused = r == selected_;
            std::snprintf(cc, sizeof cc, "CC %d", prm.cc);
            m.value = r == v->learning ? std::string_view("LEARN\xE2\x80\xA6")
                      : prm.cc >= 0    ? std::string_view(cc)
                                       : std::string_view("\xE2\x80\x94"); // —
            m.valueX = kListW - 160;
            ListRow::draw(dl, ctx, {list.x, list.y + static_cast<float>(r - top()) * L::rowH, kListW, L::rowH}, m);
        }
        if (n > kVisible)
        {
            ScrollbarModel sb;
            sb.total = static_cast<float>(n) * L::rowH;
            sb.visible = kListH;
            sb.first = static_cast<float>(top()) * L::rowH;
            Scrollbar::draw(dl, ctx, {list.right() - 8, list.y + 4, 4, list.h - 8}, sb);
        }
        dl.stroke(list, p.border, tk::borderHairline, tk::radiusM);
        title_ = "MIDI IN";
        if (v != nullptr && ! v->plugin.empty())
            title_.append(" \xC2\xB7 ").append(v->plugin);
        draw::titleBand(dl, p, b, L::gridTitleH, title_, false, true, false);

        // The input: the port and the channel, NOT CONNECTED in warn while the port is away.
        const RectF card {b.x + kSideX, b.y + kListY, kSideW, kCardH};
        dl.fill(card, p.surface2, tk::radiusM);
        dl.text(card.x + 20, card.y + 28, Align::Left, TextStyleId::Label, p.text2, "INPUT");
        const bool none = v == nullptr || v->port.empty();
        dl.text(card.x + 20, card.y + 64, Align::Left, TextStyleId::Title, none ? p.text3 : p.text1,
                none ? std::string_view("None") : v->port);
        if (! none)
        {
            line_ = v->channel == 0 ? std::string("ALL CHANNELS") : "CH " + std::to_string(v->channel);
            if (! v->connected)
                line_ += " \xC2\xB7 NOT CONNECTED";
            dl.text(card.x + 20, card.y + 100, Align::Left, TextStyleId::Caption, v->connected ? p.text2 : p.warn,
                    line_);
        }
        for (int a = 0; a < kActions; ++a)
        {
            ButtonModel bm;
            bm.label = static_cast<Action>(a) == Action::Learn && learning(v) ? std::string_view("STOP LEARN")
                                                                               : kLabels[static_cast<std::size_t>(a)];
            bm.style = static_cast<Action>(a) == Action::Learn ? ButtonStyle::Primary : ButtonStyle::Plain;
            bm.disabled = ! enabled(v, static_cast<Action>(a));
            bm.focused = button_ == a;
            Button::draw(dl, ctx, buttonRect(a), bm);
        }
        const auto learned = v != nullptr ? std::count_if(v->params.begin(), v->params.end(),
                                                          [](const auto& prm) { return prm.cc >= 0; })
                                          : 0;
        dl.text(b.x + 24, b.y + 636, Align::Left, TextStyleId::Caption, p.text3,
                "Turn to browse \xC2\xB7 push learns, then move a control \xC2\xB7 BACK closes");
        std::snprintf(cc, sizeof cc, "%d LEARNED", static_cast<int>(learned));
        dl.text(b.x + b.w - 24, b.y + 636, Align::Right, TextStyleId::Caption, p.text3, cc);
    }

private:
    const PluginMidiView* view() const
    {
        return host != nullptr ? host->viewAs<PluginMidiView>("plugin.midi") : nullptr;
    }
    int rows() const
    {
        const auto* v = view();
        return v != nullptr ? static_cast<int>(v->params.size()) : 0;
    }
    int top() const { return std::min(first_, std::max(0, rows() - kVisible)); } // the first row shown
    static bool learning(const PluginMidiView* v) { return v != nullptr && v->learning >= 0; }
    bool enabled(const PluginMidiView* v, Action a) const
    {
        const bool sel = v != nullptr && selected_ >= 0 && selected_ < static_cast<int>(v->params.size());
        switch (a)
        {
        case Action::Input:
        case Action::Channel:
            return v != nullptr && v->hasPlugin;
        case Action::Learn:
            return learning(v) || (sel && ! v->port.empty());
        case Action::Forget:
            return sel && v->params[static_cast<std::size_t>(selected_)].cc >= 0;
        case Action::ForgetAll:
            return v != nullptr &&
                   std::any_of(v->params.begin(), v->params.end(), [](const auto& prm) { return prm.cc >= 0; });
        case Action::Maps:
            return v != nullptr && v->hasPlugin && v->maps != nullptr;
        case Action::Count:
            break;
        }
        return false;
    }
    RectF buttonRect(int a) const noexcept
    {
        const auto b = bounds();
        return {b.x + kSideX, b.y + kListY + kButtonsY + (kButtonH + kButtonGap) * static_cast<float>(a), kSideW,
                kButtonH};
    }
    void send(std::string_view id, int a) const
    {
        if (host != nullptr)
            host->command({id, a, 0, 0});
    }
    void select(int row)
    {
        selected_ = std::clamp(row, 0, std::max(0, rows() - 1));
        first_ = std::clamp(top(), std::max(0, selected_ - kVisible + 1), selected_);
    }
    void move(int by) { select(selected_ + by); }

    void act(Action a)
    {
        const auto* v = view();
        if (! enabled(v, a) || host == nullptr)
            return;
        switch (a)
        {
        case Action::Input:
        {
            // The names live with the request (the list popup outlives this frame's view).
            auto names = std::make_shared<std::vector<std::string>>(1, "NONE");
            names->insert(names->end(), v->ports.begin(), v->ports.end());
            ListRequest req;
            req.title = "MIDI INPUT";
            for (std::size_t i = 0; i < names->size(); ++i)
            {
                req.items.push_back({.label = (*names)[i], .value = static_cast<int>(i) - 1});
                if ((i == 0 && v->port.empty()) || (i > 0 && (*names)[i] == v->port))
                    req.current = static_cast<int>(i);
            }
            req.onChoose = [h = host, names](int, const ListItem& it)
            { h->command({"plugin.midiPort", it.value, 0, 0}); };
            host->showList(std::move(req));
            break;
        }
        case Action::Channel:
        {
            ListRequest req;
            req.title = "MIDI CHANNEL";
            for (int c = 0; c <= core::kMidiChannels; ++c)
                req.items.push_back({.label = kChannels[static_cast<std::size_t>(c)], .value = c});
            req.current = v->channel;
            req.onChoose = [h = host](int, const ListItem& it) { h->command({"plugin.midiChannel", it.value, 0, 0}); };
            host->showList(std::move(req));
            break;
        }
        case Action::Learn: // again on the parameter that waits: stop
            send("plugin.midiLearn", learning(v) && v->learning == selected_ ? -1 : selected_);
            break;
        case Action::Forget:
            send("plugin.midiForget", selected_);
            break;
        case Action::ForgetAll:
            send("plugin.midiForget", -1);
            break;
        case Action::Maps:
            openPresetBrowser(*host, v->maps);
            break;
        case Action::Count:
            break;
        }
    }

    int selected_ = 0, first_ = 0;
    int button_ = -1; // focused action (−1: the list has the focus)
    mutable std::string title_, line_;
};

std::unique_ptr<PopupWidget> makePluginMidi(const PopupSpec&, ScreenHost&)
{
    return std::make_unique<PluginMidiPanel>();
}
} // namespace

void registerPluginMidi(PopupRegistry& r)
{
    r.add({.kind = PopupSpec::Kind::Grid, .id = "plugin.midi", .title = "MIDI IN", .create = &makePluginMidi});
}
} // namespace gui::screens
