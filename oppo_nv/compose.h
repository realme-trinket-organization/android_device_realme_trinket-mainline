/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace oppo_nv {

// Where opporeserve1 keeps the unit's signed record and the id of the region
// it was provisioned for, on eMMC.
constexpr size_t kRecordOffset = 0x419000;
constexpr size_t kRecordSize = 183;
constexpr size_t kRegionIdOffset = 0x440800;
constexpr size_t kRegionIdSize = 8;

struct Identity {
    int project;
    int op;  // the operator code of the project record
    int modem;
    std::string region;  // "IN", "EUEX" or empty
};

// The board names whose entries make up the file
struct Boards {
    std::string stat;
    std::string dyn;
};

// What the end of the file says about this unit
struct Unit {
    std::string record;
    std::string swVersion;
    std::string serial;
    std::string emmcId;
};

std::string RegionFromId(std::string_view id);
std::optional<Boards> SelectBoards(const Identity& identity);
// The data of one board in an NV backup partition
std::optional<std::string> FindEntry(std::string_view partition, std::string_view board);
std::string Compose(std::string_view dyn, std::string_view stat, const Unit& unit);

}  // namespace oppo_nv
