// The units freesp16 runs on (app/units): which one a board is, the inputs it opens and which has a section of its own.
// (How their codecs' channels reach the engine is audio/Patches.h's, by the channels' names.)
#include "app/units/Unit.h"

#include "app/GuiHost.h"
#include "deck/boards/djs1000/Board.h"
#include "deck/boards/sp16/Board.h"
#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "model/Project.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

namespace
{
constexpr hal::BoardProfile kSp16 {"sp16",
                                   "SP-16",
                                   sp16::bit(sp16::OutputPort::Main) | sp16::bit(sp16::OutputPort::Phones) |
                                       sp16::bit(sp16::OutputPort::FilterSend),
                                   sp16::bit(sp16::InputPort::LineIn) | sp16::bit(sp16::InputPort::FilterReturn),
                                   true};
constexpr hal::BoardProfile kDjs1000 {djs1000::kBoardId, "DJS-1000",
                                      sp16::bit(sp16::OutputPort::Main) | sp16::bit(sp16::OutputPort::Phones),
                                      sp16::bit(sp16::InputPort::LineIn), false};
constexpr hal::BoardProfile kDesktop {"desktop", "Desktop", sp16::bit(sp16::OutputPort::Main), 0, false};

struct Port final : surface::ShellPort
{
    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return 0; }
    void selectTrack(int) override {}
    core::BarSelection selection;
    core::BarSelection& barSelection() override { return selection; }
    bool showing(surface::Destination) const override { return false; }
    void open(surface::Destination) override {}
    void back() override {}
};
} // namespace

TEST_CASE("units: the SP-16 (and a computer) opens LINE IN with the filter's return")
{
    const auto& unit = app::unitOf(kSp16);
    CHECK(unit.name() == "SP-16");
    CHECK(&app::unitOf(kDesktop) == &unit);
    CHECK(unit.boardInputs(kSp16));
    CHECK_FALSE(unit.boardInputs(kDesktop)); // a computer's microphone: only when asked for

    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, ""};
    Port port;
    CHECK(unit.section({gui.shell(), port}) == nullptr); // its controls are the shared surface's
}

TEST_CASE("units: the DJS-1000 opens LINE IN; its DJ section")
{
    const auto& unit = app::unitOf(kDjs1000);
    CHECK(unit.name() == "DJS-1000");
    CHECK(&unit != &app::unitOf(kSp16));
    CHECK(unit.boardInputs(kDjs1000));

    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, ""};
    Port port;
    CHECK(unit.section({gui.shell(), port}) != nullptr);
}
