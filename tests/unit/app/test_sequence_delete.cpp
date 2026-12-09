// The piano roll's selector push in the application: it deletes the selected note through the CommandBus (the model
// loses it, undo brings it back) and the selector goes on to the next note, else to the one before it; with the last
// note gone it leaves the roll for TRIGGER TYPE. The frames are the application's (GuiHost into a fake surface): the
// view is filled again after every edit, as on the unit.
#include "GuiRig.h"

#include "app/GuiHost.h"

#include "deck/boards/sp16/Controls.h"
#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstdio>
#include <string>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;

struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui;
    app_test::Surface surface {800, 480};
    double now = 1000.0;

    Rig() : bus(projectWithNotes()), gui(bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas")
    {
        gui.shell().state().selectedTrack = 3;
        REQUIRE(gui.shell().open("track.sequence"));
        frames(30); // the screen opens and settles
    }
    // Track 3 is a MIDI track with five notes; track 2 keeps its own (it is a sample track, so they are dropped).
    static std::unique_ptr<model::Project> projectWithNotes()
    {
        auto p = model::newProject();
        p->scenes[0].tracks[2].type = model::TrackType::Midi;
        auto& pat = p->scenes[0].patterns[0];
        pat.notes = {{2, 60, 100, 0, 120}, {2, 64, 90, 240, 60}, {2, 67, 110, 240, 240},
                     {2, 62, 100, 480, 120}, {2, 55, 80, 840, 480}};
        pat.sanitizeNotes();
        return p;
    }
    void frames(int count)
    {
        for (int i = 0; i < count; ++i)
        {
            now += 16;
            (void) gui.frame(surface, now);
        }
    }
    void event(Kind kind, hal::Control control, int value)
    {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = control;
        e.value = static_cast<std::int16_t>(value);
        gui.control(e, now);
        frames(3);
    }
    void wheel(int detents) { event(Kind::Turn, sp16::Control::Selector, detents); }
    void push()
    {
        event(Kind::Press, sp16::Control::SelectorPush, 1);
        event(Kind::Release, sp16::Control::SelectorPush, 0);
    }
    // The NOTE column's text: the selected note's name (C5 = 60), a dash when none is.
    std::string noteColumn() { return std::string(gui.shell().strip().model().columns[5].valueText); }
    // The track's notes as "pitch@start", in the roll's order.
    std::vector<std::string> notes() const
    {
        std::vector<std::string> out;
        for (const auto& n : bus.project().scenes[0].patterns[0].notes)
        {
            char text[16];
            std::snprintf(text, sizeof text, "%d@%d", n.note, n.start);
            out.emplace_back(text);
        }
        return out;
    }
};
} // namespace

TEST_CASE("sequence in the app: the selector's push deletes the note and goes on to its neighbour", "[app][notes]")
{
    Rig r;
    using Vec = std::vector<std::string>;
    r.push(); // over the screen's elements: TRIGGER TYPE is activated, no note is touched
    CHECK(r.notes() == Vec {"60@0", "64@240", "67@240", "62@480", "55@840"});
    for (int i = 0; i < 4; ++i)
        r.wheel(1); // the elements, then into the notes (the first one)
    CHECK(r.noteColumn() == "C5");
    // Deleted: the selector is on the next note.
    r.push();
    CHECK(r.notes() == Vec {"64@240", "67@240", "62@480", "55@840"});
    CHECK(r.noteColumn() == "E5");
    r.push();
    CHECK(r.notes() == Vec {"67@240", "62@480", "55@840"});
    CHECK(r.noteColumn() == "G5");
    r.push();
    CHECK(r.notes() == Vec {"62@480", "55@840"});
    CHECK(r.noteColumn() == "D5");
    // On to the last note: deleted, the selector falls back to the one before it.
    r.wheel(1);
    CHECK(r.noteColumn() == "G4");
    r.push();
    CHECK(r.notes() == Vec {"62@480"});
    CHECK(r.noteColumn() == "D5");
    // The last one goes: the selector leaves the roll (TRIGGER TYPE), a further push deletes nothing.
    r.push();
    CHECK(r.notes().empty());
    CHECK(r.noteColumn() == "\xE2\x80\x94");
    r.push();
    CHECK(r.notes().empty());
    // Every deletion is one undo step: the notes come back, the newest first (the selector stays where it went).
    REQUIRE(r.bus.undo());
    CHECK(r.notes() == Vec {"62@480"});
    r.frames(3);
    CHECK(r.noteColumn() == "\xE2\x80\x94");
    for (int i = 0; i < 4; ++i)
        REQUIRE(r.bus.undo());
    CHECK(r.notes() == Vec {"60@0", "64@240", "67@240", "62@480", "55@840"});
}
