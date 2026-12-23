/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

// Writes the NV file the modem of an OPPO or realme phone asks its storage
// service for. It comes from the phone's own partitions, which are only read.

#include <fcntl.h>
#include <string>

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/parseint.h>
#include <android-base/properties.h>
#include <android-base/strings.h>
#include <android-base/unique_fd.h>

#include "compose.h"

namespace {

constexpr char kProjectDir[] = "/sys/devices/platform/oppo-project-info/";
constexpr char kEmmcSerial[] = "/sys/bus/mmc/devices/mmc0:0001/serial";
constexpr char kByName[] = "/dev/block/by-name/";

std::string Read(const std::string& path) {
    std::string content;
    // The entries of /dev/block/by-name are symlinks
    if (!android::base::ReadFileToString(path, &content, true))
        PLOG(FATAL) << "Cannot read " << path;
    return content;
}

int ReadNumber(const char* name) {
    int value = 0;
    const std::string text = android::base::Trim(Read(std::string(kProjectDir) + name));
    if (!android::base::ParseInt(text, &value)) LOG(FATAL) << "Bad " << name << ": " << text;
    return value;
}

std::string Entry(const std::string& partition, const std::string& board) {
    auto data = oppo_nv::FindEntry(Read(kByName + partition), board);
    if (!data) LOG(FATAL) << partition << " has no data for " << board;
    return *data;
}

std::string Part(const std::string& data, size_t offset, size_t size) {
    return data.size() >= offset + size ? data.substr(offset, size) : std::string();
}

}  // namespace

int main(int argc, char** argv) {
    android::base::InitLogging(argv, android::base::KernelLogger);
    if (argc != 2) LOG(FATAL) << "usage: " << argv[0] << " <output file>";

    const std::string reserve = Read(std::string(kByName) + "opporeserve1");
    const oppo_nv::Identity identity{
            ReadNumber("project"),
            ReadNumber("operator"),
            ReadNumber("modem"),
            oppo_nv::RegionFromId(Part(reserve, oppo_nv::kRegionIdOffset, oppo_nv::kRegionIdSize)),
    };
    const auto boards = oppo_nv::SelectBoards(identity);
    if (!boards) {
        LOG(FATAL) << "No board for project " << identity.project << ", operator " << identity.op;
    }

    const oppo_nv::Unit unit{
            Part(reserve, oppo_nv::kRecordOffset, oppo_nv::kRecordSize),
            android::base::GetProperty("ro.build.display.id", ""),
            android::base::GetProperty("ro.serialno", ""),
            Read(kEmmcSerial),
    };
    const std::string file = oppo_nv::Compose(Entry("oppodycnvbk", boards->dyn),
                                              Entry("oppostanvbk", boards->stat), unit);

    android::base::unique_fd fd(open(argv[1], O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600));
    if (fd < 0 || !android::base::WriteStringToFd(file, fd))
        PLOG(FATAL) << "Cannot write " << argv[1];

    LOG(INFO) << "NV data: " << boards->stat << ", dynamic from " << boards->dyn;
    return 0;
}
