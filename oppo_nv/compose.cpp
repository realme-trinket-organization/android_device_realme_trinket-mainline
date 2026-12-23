/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#include "compose.h"

#include <algorithm>
#include <cstdint>

// The layout and the choice of boards follow what the stock rmt_storage does.

namespace oppo_nv {
namespace {

constexpr size_t kSectorSize = 512;
constexpr size_t kHeaderSize = 16;
constexpr size_t kTrailerSize = 400;
// The buffer the modem hands over for the file
constexpr size_t kMaxFileSize = 1024 * 1024;

// Indexed by the board id of the NV backups
constexpr std::string_view kBoards[] = {
        "",
        "W_G_L_19631",
        "W_G_L_19630",
        "W_G_L_19632",
        "W_G_L_19634",
        "W_G_L_19636",
        "W_G_L_19637",
        "W_G_L_19638",
        "W_G_L_19640",
        "W_G_L_19641",
        "W_G_L_19630_IN",
        "W_G_L_19636_IN",
        "W_G_L_19631_EUEX",
        "W_G_L_19743",
        "W_G_L_19743_IN",
        "W_G_L_19745",
        "W_G_L_19642",
        "W_G_L_19745_EUEX",
        "W_G_L_19743_PA2",
        "W_G_L_19743_PA2_IN",
};

uint32_t Get32(std::string_view data, size_t at) {
    uint32_t value = 0;
    for (int i = 0; i < 4; i++) {
        value |= static_cast<uint32_t>(static_cast<uint8_t>(data[at + i])) << (8 * i);
    }
    return value;
}

void Put32(std::string* data, size_t at, uint32_t value) {
    for (int i = 0; i < 4; i++) (*data)[at + i] = static_cast<char>(value >> (8 * i));
}

// The name of the whole variant, which picks the static NV data
std::optional<std::string> BoardName(const Identity& id) {
    const bool in = id.region == "IN";
    const bool euex = id.region == "EUEX";
    auto with = [](std::string_view name, bool suffixed, std::string_view suffix) {
        return std::string(name) + std::string(suffixed ? suffix : "");
    };

    switch (id.project) {
        case 19631:
            switch (id.op) {
                case 1:
                    return with("W_G_L_19630", in, "_IN");
                case 2:
                    return with("W_G_L_19631", euex, "_EUEX");
                case 3:
                    return "W_G_L_19632";
                case 5:
                case 7:
                case 8:
                    return "W_G_L_19634";
                case 6:
                    return "W_G_L_19641";
                case 9:
                case 11:
                    return "W_G_L_19642";
                case 31:
                    return with("W_G_L_19636", in, "_IN");
                case 32:
                    return "W_G_L_19637";
                case 33:
                    return "W_G_L_19638";
                case 34:
                    return "W_G_L_19640";
            }
            break;
        case 19632:
            if (id.op == 3 || id.op == 10) return "W_G_L_19632";
            break;
        case 19743:
            switch (id.op) {
                case 31:
                case 36:
                    return with(id.modem == 101 ? "W_G_L_19743_PA2" : "W_G_L_19743", in, "_IN");
                case 32:
                    return with("W_G_L_19745", euex, "_EUEX");
                case 33:
                case 34:
                    return "W_G_L_19745";
            }
            break;
    }
    return std::nullopt;
}

// The dynamic NV data has no regional variants, and some boards share it
std::string DynamicName(const Identity& id, std::string name) {
    for (std::string_view suffix : {"_IN", "_EUEX"}) {
        if (name.ends_with(suffix)) name.resize(name.size() - suffix.size());
    }
    if (id.project == 19631) {
        // The regional variants of 19630, 19631 and 19636 go by operator
        if (!id.region.empty() &&
            (name == "W_G_L_19630" || name == "W_G_L_19636" || name == "W_G_L_19631")) {
            if (id.op == 6) return "W_G_L_19641";
            if (id.op == 1 || id.op == 31) return "W_G_L_19630";
            if (id.op == 2) return "W_G_L_19631";
        }
        if (name == "W_G_L_19642" && id.op == 9) return "W_G_L_19631";
        if (name == "W_G_L_19642" && id.op == 11) return "W_G_L_19634";
    }
    if (id.project == 19743) {
        if (name == "W_G_L_19743" && id.op == 31) return "W_G_L_19630";
        if (name == "W_G_L_19745" && id.op == 32) return "W_G_L_19631";
        if (name == "W_G_L_19745" && (id.op == 33 || id.op == 34)) return "W_G_L_19634";
    }
    return name;
}

}  // namespace

std::string RegionFromId(std::string_view id) {
    // The ids that stock's self_init_config.xml marks "IN" or "EUEX"
    static constexpr std::string_view kEurope[] = {
            "01000100", "01000110", "01001010", "01010000", "01010001", "01010010", "01010011",
            "01010111", "01011000", "01011011", "01011100", "01011101", "01011110", "01011111",
            "01100101", "01100110", "01100111", "01101000", "01101001", "01101010", "01101011",
            "01101101", "01110000", "01110001", "01110010", "01110011", "01110111", "01111101",
            "10000101", "10000110", "10000111", "10001000", "10001010", "10001100", "10001101",
    };
    if (id == "00011011") return "IN";
    if (std::find(std::begin(kEurope), std::end(kEurope), id) != std::end(kEurope)) return "EUEX";
    return {};
}

std::optional<Boards> SelectBoards(const Identity& identity) {
    auto name = BoardName(identity);
    if (!name) return std::nullopt;
    return Boards{*name, DynamicName(identity, *name)};
}

std::optional<std::string> FindEntry(std::string_view partition, std::string_view board) {
    // Seven words, the last one counting the 16-byte entries that follow
    constexpr size_t kTableAt = 28;
    if (partition.size() < kTableAt) return std::nullopt;

    const uint32_t count = Get32(partition, 24);
    if (count > (partition.size() - kTableAt) / 16) return std::nullopt;

    for (uint32_t i = 0; i < count; i++) {
        const size_t at = kTableAt + 16 * i;
        const uint32_t id = Get32(partition, at + 4);
        if (id >= std::size(kBoards) || kBoards[id] != board) continue;

        const uint64_t start = static_cast<uint64_t>(Get32(partition, at)) * kSectorSize;
        const uint64_t size = Get32(partition, at + 8);
        if (!size || size > kMaxFileSize || start + size > partition.size()) return std::nullopt;
        return std::string(partition.substr(start, size));
    }
    return std::nullopt;
}

std::string Compose(std::string_view dyn, std::string_view stat, const Unit& unit) {
    std::string header(kHeaderSize, '\0');
    header[0] = 0x5a;
    Put32(&header, 4, dyn.size());
    Put32(&header, 8, stat.size());
    Put32(&header, 12, kTrailerSize);

    std::string trailer(kTrailerSize, '\0');
    Put32(&trailer, 0, kHeaderSize + dyn.size() + stat.size());

    // The record starts with a length. Its head is followed by its signature.
    const size_t length =
            unit.record.size() == kRecordSize ? static_cast<uint8_t>(unit.record[0]) : 0;
    if (length) {
        std::string pcba = unit.record.substr(0, length + 7) + unit.record.substr(39);
        pcba.resize(256, '\0');
        trailer[5] = 1;
        trailer.replace(6, pcba.size(), pcba);
    }

    const size_t sw = unit.swVersion.size();
    const size_t serial = unit.serial.size();
    if (sw >= 1 && sw <= 63 && serial >= 1 && serial <= 63) {
        trailer[262] = static_cast<char>(0x80);
        trailer.replace(263, sw, unit.swVersion);
        trailer.replace(327, serial, unit.serial);
    }

    // Stock keeps the first four characters of the eMMC serial number
    trailer.replace(392, std::min<size_t>(unit.emmcId.size(), 4), unit.emmcId.substr(0, 4));
    // The last four bytes are for an IMEI software version from stock's build
    // number, which this build does not have.

    return header + std::string(dyn) + std::string(stat) + trailer;
}

}  // namespace oppo_nv
