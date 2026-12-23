/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>

#include "compose.h"

namespace oppo_nv {
namespace {

void Put32(std::string* out, size_t at, uint32_t value) {
    for (int i = 0; i < 4; i++) (*out)[at + i] = static_cast<char>(value >> (8 * i));
}

uint32_t Get32(const std::string& in, size_t at) {
    uint32_t value = 0;
    for (int i = 0; i < 4; i++) value |= static_cast<uint8_t>(in[at + i]) << (8 * i);
    return value;
}

// An NV backup with W_G_L_19630 (id 2) in sector 1 and W_G_L_19743 (id 13) in
// sector 2
std::string Partition() {
    std::string image(2048, '\0');
    Put32(&image, 24, 2);
    Put32(&image, 28, 1);
    Put32(&image, 32, 2);
    Put32(&image, 36, 5);
    Put32(&image, 44, 2);
    Put32(&image, 48, 13);
    Put32(&image, 52, 600);
    image.replace(512, 5, "19630");
    image.replace(1024, 600, std::string(600, 'S'));
    return image;
}

void ExpectBoards(const Identity& identity, const char* stat, const char* dyn) {
    auto boards = SelectBoards(identity);
    ASSERT_TRUE(boards.has_value()) << identity.project << "/" << identity.op;
    EXPECT_EQ(boards->stat, stat) << identity.project << "/" << identity.op;
    EXPECT_EQ(boards->dyn, dyn) << identity.project << "/" << identity.op;
}

TEST(SelectBoards, Project19743) {
    ExpectBoards({19743, 31, 1, ""}, "W_G_L_19743", "W_G_L_19630");
    ExpectBoards({19743, 31, 1, "IN"}, "W_G_L_19743_IN", "W_G_L_19630");
    ExpectBoards({19743, 36, 1, ""}, "W_G_L_19743", "W_G_L_19743");
    ExpectBoards({19743, 31, 101, ""}, "W_G_L_19743_PA2", "W_G_L_19743_PA2");
    ExpectBoards({19743, 31, 101, "IN"}, "W_G_L_19743_PA2_IN", "W_G_L_19743_PA2");
    ExpectBoards({19743, 32, 1, ""}, "W_G_L_19745", "W_G_L_19631");
    ExpectBoards({19743, 32, 1, "EUEX"}, "W_G_L_19745_EUEX", "W_G_L_19631");
    ExpectBoards({19743, 34, 1, ""}, "W_G_L_19745", "W_G_L_19634");
}

TEST(SelectBoards, Project19631And19632) {
    ExpectBoards({19631, 1, 0, ""}, "W_G_L_19630", "W_G_L_19630");
    ExpectBoards({19631, 1, 0, "IN"}, "W_G_L_19630_IN", "W_G_L_19630");
    ExpectBoards({19631, 2, 0, "EUEX"}, "W_G_L_19631_EUEX", "W_G_L_19631");
    ExpectBoards({19631, 31, 0, "IN"}, "W_G_L_19636_IN", "W_G_L_19630");
    ExpectBoards({19631, 9, 0, ""}, "W_G_L_19642", "W_G_L_19631");
    ExpectBoards({19631, 11, 0, ""}, "W_G_L_19642", "W_G_L_19634");
    ExpectBoards({19631, 34, 0, ""}, "W_G_L_19640", "W_G_L_19640");
    ExpectBoards({19632, 3, 0, ""}, "W_G_L_19632", "W_G_L_19632");
}

TEST(SelectBoards, UnknownHardwareGetsNothing) {
    EXPECT_FALSE(SelectBoards({19632, 5, 0, ""}).has_value());
    EXPECT_FALSE(SelectBoards({19743, 99, 1, ""}).has_value());
    EXPECT_FALSE(SelectBoards({12345, 31, 1, ""}).has_value());
}

TEST(RegionFromId, MarksOnlyTheRegionsWithTheirOwnData) {
    EXPECT_EQ(RegionFromId("00011011"), "IN");
    EXPECT_EQ(RegionFromId("01000100"), "EUEX");
    EXPECT_EQ(RegionFromId("10001101"), "EUEX");
    EXPECT_EQ(RegionFromId("00110011"), "");
    EXPECT_EQ(RegionFromId(""), "");
}

TEST(FindEntry, ReturnsTheBoardsData) {
    auto data = FindEntry(Partition(), "W_G_L_19743");
    ASSERT_TRUE(data.has_value());
    EXPECT_EQ(*data, std::string(600, 'S'));
}

TEST(FindEntry, RefusesWhatIsNotThere) {
    EXPECT_FALSE(FindEntry(Partition(), "W_G_L_19631").has_value());
    EXPECT_FALSE(FindEntry("", "W_G_L_19743").has_value());
    EXPECT_FALSE(FindEntry(std::string(2048, '\xff'), "W_G_L_19743").has_value());
    // The entry reaches past the end of the image
    EXPECT_FALSE(FindEntry(Partition().substr(0, 1500), "W_G_L_19743").has_value());
}

Unit SomeUnit() {
    Unit unit{std::string(kRecordSize, '\0'), "BUILD", "SERIAL", "0x1234abcd\n"};
    unit.record[0] = 24;
    for (size_t i = 1; i < kRecordSize; i++) unit.record[i] = static_cast<char>(i);
    return unit;
}

TEST(Compose, LaysOutHeaderDataAndTrailer) {
    const Unit unit = SomeUnit();
    const std::string file = Compose("dyn", "static", unit);
    ASSERT_EQ(file.size(), 16u + 3 + 6 + 400);

    EXPECT_EQ(file[0], 0x5a);
    EXPECT_EQ(Get32(file, 4), 3u);
    EXPECT_EQ(Get32(file, 8), 6u);
    EXPECT_EQ(Get32(file, 12), 400u);
    EXPECT_EQ(file.substr(16, 9), "dynstatic");

    const std::string trailer = file.substr(25);
    EXPECT_EQ(Get32(trailer, 0), 25u);
    EXPECT_EQ(Get32(trailer, 4) & 0xffff, 0x100u);
    // The record's start, then its signature right after
    EXPECT_EQ(trailer.substr(6, 31), unit.record.substr(0, 31));
    EXPECT_EQ(trailer.substr(37, 144), unit.record.substr(39, 144));
    EXPECT_EQ(trailer[262], '\x80');
    EXPECT_STREQ(trailer.c_str() + 263, "BUILD");
    EXPECT_STREQ(trailer.c_str() + 327, "SERIAL");
    EXPECT_EQ(trailer.substr(392, 4), "0x12");
    EXPECT_EQ(Get32(trailer, 396), 0u);
}

TEST(Compose, LeavesOutWhatIsMissing) {
    Unit unit = SomeUnit();
    unit.record[0] = 0;
    unit.serial = std::string(64, 'x');
    const std::string trailer = Compose("d", "s", unit).substr(18);
    EXPECT_EQ(Get32(trailer, 4), 0u);
    EXPECT_EQ(trailer.substr(6, 256), std::string(256, '\0'));
    // Stock writes both strings or neither
    EXPECT_EQ(trailer.substr(262, 129), std::string(129, '\0'));
}

}  // namespace
}  // namespace oppo_nv
