// Whether an image hands the board to the launcher at power-up
// (components/crosspad-fw/fw_image_mark.c), read from its file.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

#include <catch2/catch_test_macros.hpp>

#include "fw_image_desc.h"

namespace {

bool handsOver(const std::vector<unsigned char>& image) {
    char path[] = "/tmp/fw_image_mark_XXXXXX";   // ctest runs the cases side by side
    const int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    FILE* f = fdopen(fd, "wb");
    REQUIRE(f);
    std::fwrite(image.data(), 1, image.size(), f);
    std::fclose(f);
    const bool hands = fw_image_hands_over(path);
    std::remove(path);
    return hands;
}

std::vector<unsigned char> image(uint32_t magic, uint32_t flags) {
    std::vector<unsigned char> out(0x400, 0xA5);
    const fw_image_mark_t mark = {magic, flags};
    std::memcpy(out.data() + 0x158, &mark, sizeof mark);   // the place is a format: images carry it
    return out;
}

}  // namespace

TEST_CASE("an image says that it hands the board over", "[fw][mark]") {
    CHECK(handsOver(image(FW_MARK_MAGIC, FW_MARK_HANDOVER)));
    CHECK(handsOver(image(FW_MARK_MAGIC, FW_MARK_HANDOVER | 0x80)));
}

TEST_CASE("an image that does not say so keeps the board", "[fw][mark]") {
    CHECK_FALSE(handsOver(image(FW_MARK_MAGIC, 0x80)));
    CHECK_FALSE(handsOver(image(0xA5A5A5A5, FW_MARK_HANDOVER)));   // from before the mark
    CHECK_FALSE(handsOver(std::vector<unsigned char>(0x15A, 0xA5)));   // cut short
    CHECK_FALSE(fw_image_hands_over("no such file"));
}
