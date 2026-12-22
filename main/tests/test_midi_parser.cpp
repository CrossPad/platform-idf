// Host tests for the board's changes to the MIDI library's parser
// (components/arduino_midi_library, "CrossPad:" in MIDI.hpp).
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <string>
#include <vector>

using byte = uint8_t;
#include "MIDI.h"

namespace {

struct Wire {
    static const bool thruActivated = false;
    std::deque<byte> bytes;
    void begin() {}
    void end() {}
    bool beginTransmission(midi::MidiType) { return true; }
    void write(byte) {}
    void endTransmission() {}
    unsigned available() { return (unsigned)bytes.size(); }
    byte read() { const byte b = bytes.front(); bytes.pop_front(); return b; }
};
struct Clock { static unsigned long now() { return 0; } };
struct Small : midi::DefaultSettings { static const unsigned SysExMaxSize = 16; };

using Bytes = std::vector<byte>;
std::vector<Bytes> s_heard;

struct Port {
    Wire wire;
    midi::MidiInterface<Wire, Small, Clock> midi{wire};
    Port()
    {
        midi.begin(MIDI_CHANNEL_OMNI);
        midi.turnThruOff();
        midi.setHandleSystemExclusive([](byte *a, unsigned n) { s_heard.emplace_back(a, a + n); });
        midi.setHandleNoteOn([](byte ch, byte note, byte vel) { s_heard.push_back({ch, note, vel}); });
    }
    std::vector<Bytes> hear(const Bytes &in)
    {
        s_heard.clear();
        wire.bytes.insert(wire.bytes.end(), in.begin(), in.end());
        while (wire.available()) midi.read();
        return s_heard;
    }
};

const Bytes kWhole{0xF0, 0x7D, 0x1F, 0xF7};

} // namespace

TEST_CASE("a SysEx after one that lost its F7 is heard, and every one after it")
{
    Port p;
    CHECK(p.hear({0xF0, 0x7D, 0x01}).empty());
    for (int i = 0; i < 4; ++i) CHECK(p.hear(kWhole) == std::vector<Bytes>{kWhole});
}

TEST_CASE("a SysEx that lost its F0 costs only itself")
{
    Port p;
    CHECK(p.hear({0x7D, 0x01, 0xF7}).empty());
    CHECK(p.hear(kWhole) == std::vector<Bytes>{kWhole});
}

TEST_CASE("a SysEx with another inside: the inner one is heard")
{
    Port p;
    CHECK(p.hear({0xF0, 0x7D, 0x01, 0xF0, 0x7D, 0x1F, 0xF7, 0x01, 0xF7}) == std::vector<Bytes>{kWhole});
    CHECK(p.hear(kWhole) == std::vector<Bytes>{kWhole});
}

TEST_CASE("a clock inside a SysEx leaves it whole, a note ends it")
{
    Port p;
    CHECK(p.hear({0xF0, 0x7D, 0xF8, 0x1F, 0xF7}) == std::vector<Bytes>{kWhole});
    CHECK(p.hear({0xF0, 0x7D, 0x90, 60, 100}) == std::vector<Bytes>{{1, 60, 100}});
    CHECK(p.hear(kWhole) == std::vector<Bytes>{kWhole});
}

TEST_CASE("a SysEx longer than the buffer comes in pieces")
{
    Port p;
    Bytes in{0xF0};
    for (byte i = 0; i < 20; ++i) in.push_back(i);
    in.push_back(0xF7);
    const auto out = p.hear(in);
    REQUIRE(out.size() == 2);
    CHECK(out[0].size() == 16);
    CHECK(out[0].back() == 0xF0);
    CHECK(out[1].front() == 0xF7);
    CHECK(out[1].back() == 0xF7);
    CHECK(p.hear(kWhole) == std::vector<Bytes>{kWhole});
}
