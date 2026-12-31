// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include "instrument_files.hpp"

#include <filesystem>
#include <fstream>
#include <random>

namespace fs = std::filesystem;

namespace {

int copies = 0;

bool copy_file(const std::string& from, const std::string& to)
{
    ++copies;
    std::error_code ec;
    return fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
}

/// A card with the instrument "Keys" on it.
struct Card {
    fs::path root = fs::temp_directory_path() / ("instrument_files_" + std::to_string(std::random_device{}()));
    fs::path samples = root / "crosspad/pitchplay/Keys/SAMPLES";
    Card()
    {
        fs::create_directories(samples);
        crosspad::setKitPathFsPrefix(root.string());
        copies = 0;
    }
    ~Card()
    {
        crosspad::setKitPathFsPrefix("");
        std::error_code ec;
        fs::remove_all(root, ec);
    }
    void put(const std::string& logical, const std::string& text) const
    {
        const fs::path p = root.string() + logical;
        fs::create_directories(p.parent_path());
        std::ofstream(p) << text;
        crosspad::forgetKitListings();
    }
    std::string text(const std::string& name) const
    {
        std::ifstream in(samples / name);
        return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
};

crosspad::KitInfo keys(const std::vector<std::string>& zones)
{
    crosspad::KitInfo k;
    k.path = "/crosspad/pitchplay/Keys/instrument.json";
    for (const auto& z : zones) {
        crosspad::InstrumentZoneSpec s;
        s.sample = z;
        k.instrument.zones.push_back(s);
    }
    return k;
}

constexpr const char* kTake = "/crosspad/recordings/rec_001.wav";

} // namespace

TEST_CASE("instrument: a zone's sample goes into its folder", "[instrument]")
{
    Card card;
    card.put(kTake, "a take");
    auto k = keys({kTake});
    REQUIRE(instrument_files::keep_samples(k, card.root.string(), copy_file).empty());
    CHECK(k.instrument.zones[0].sample == "SAMPLES/rec_001.wav");
    CHECK(card.text("rec_001.wav") == "a take");
}

TEST_CASE("instrument: a new take of the same name does not go over the one another zone plays", "[instrument]")
{
    Card card;
    card.put("/crosspad/pitchplay/Keys/SAMPLES/rec_001.wav", "the first take");
    card.put(kTake, "a new take");
    auto k = keys({kTake, "SAMPLES/rec_001.wav"});
    REQUIRE(instrument_files::keep_samples(k, card.root.string(), copy_file).empty());
    CHECK(card.text("rec_001.wav") == "the first take");
    CHECK(k.instrument.zones[0].sample == "SAMPLES/2_rec_001.wav");
    CHECK(card.text("2_rec_001.wav") == "a new take");
    CHECK(k.instrument.zones[1].sample == "SAMPLES/rec_001.wav");
}

TEST_CASE("instrument: saved again, it uses the copies it has", "[instrument]")
{
    Card card;
    card.put(kTake, "a take");
    for (int i = 0; i < 3; ++i) {
        auto k = keys({kTake});
        REQUIRE(instrument_files::keep_samples(k, card.root.string(), copy_file).empty());
        CHECK(k.instrument.zones[0].sample == "SAMPLES/rec_001.wav");
    }
    CHECK(copies == 1);
}

TEST_CASE("instrument: a sample that is not there is named", "[instrument]")
{
    Card card;
    auto k = keys({kTake});
    CHECK(instrument_files::keep_samples(k, card.root.string(), copy_file) == "rec_001.wav");
}
