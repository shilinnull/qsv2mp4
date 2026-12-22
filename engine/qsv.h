#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace qsv {

struct Info {
    int version = 0;        // 0 for a directly readable media file.
    std::uint64_t bytes = 0;
    std::string format;     // "ts", "mp4" or "flv".
    double durationSeconds = 0; // Playlist estimate. Zero if unavailable.
    std::vector<std::filesystem::path> files;
    std::filesystem::path audio; // Optional independent audio track.
    // A v2 download explicitly flagged independent audio, but contains only
    // the video segments. The caller must verify a complete in-band track.
    bool requireEmbeddedAudio = false;
};

struct Cancelled final : std::runtime_error {
    Cancelled() : std::runtime_error("已取消") {}
};

// All errors are exceptions. The message in what() is encoded in UTF-8.
// Direct inputs return their original path in files. Never delete these paths.
Info inspect(const std::filesystem::path& input);

// outputDir must be an existing private temporary directory owned by the caller.
// The caller is responsible for removing that directory after use.
Info preview(const std::filesystem::path& input, const std::filesystem::path& outputDir);
Info unpack(const std::filesystem::path& input, const std::filesystem::path& outputDir,
            std::function<bool(int)> progress = {});

} // namespace qsv
