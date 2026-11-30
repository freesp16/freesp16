// Check DJS-1000 tempo offsets, reset and external sync.
#include "app/DeckTempo.h"

#include <catch_amalgamated.hpp>

TEST_CASE("DJS tempo fader follows the base tempo and yields to external sync")
{
    app::DeckTempo tempo;
    double posted = 0;
    tempo.post = [&](double bpm)
    {
        posted = bpm;
        return true;
    };
    tempo.move(1023);
    tempo.frame(100, 1, false, false);
    REQUIRE(posted == 106);
    tempo.nextRange();
    REQUIRE(posted == 110);
    tempo.frame(110, 50, true, false);
    tempo.move(0);
    REQUIRE(posted == 110);
    tempo.frame(110, 90, false, false);
    REQUIRE(posted == 90);
    tempo.toggleReset();
    REQUIRE(posted == 100);
}
