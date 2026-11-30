// Check the DJS-1000 panel controls and lamp frames.
#include "platform/imx6/io/PanelCodec.h"

#include <catch_amalgamated.hpp>

using namespace platform::imx6::io;

TEST_CASE("DJS frames use little-endian controls and the DJS pad-mode row")
{
    DecoderConfig config;
    config.djs1000 = true;
    PanelDecoder decoder(config);
    std::array<std::uint8_t, kFrameBytes> frame{};
    frame[1] = 1 << 4;
    frame[0x58] = 0x34;
    frame[0x59] = 0x02;
    EventBatch batch;
    decoder.decode(frame.data(), 0, batch);
    bool mute = false, tempo = false;
    for (int i = 0; i < batch.count; ++i)
    {
        const auto& e = batch.events[static_cast<std::size_t>(i)];
        REQUIRE(e.control != hal::Control::PadModeTrack);
        mute |= e.control == hal::Control::PadModeMute && e.kind == hal::ControlEvent::Kind::Press;
        tempo |= e.control == hal::Control::TempoFader && e.value == 0x234;
    }
    REQUIRE(mute);
    REQUIRE(tempo);
}

TEST_CASE("DJS standby and mute occupy separate bits in the same byte")
{
    TxFrame frame(true);
    frame.setStartup(true);
    frame.setHardMute(true);
    frame.setStandby(true);
    frame.setStartup(false);
    frame.finish();
    REQUIRE(frame.data()[0x6c] == 3);
    REQUIRE(frame.data()[0x6d] == 4);
    REQUIRE(frame.data()[0x77] == 0);
    frame.setHardMute(false);
    REQUIRE(frame.standby());
}
