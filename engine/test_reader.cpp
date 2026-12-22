// Standalone smoke test: test_reader path/to/input.qsv path/to/empty/tempDir
#include "qsv.h"
#include <QCoreApplication>
#include <QFile>
#include <QTemporaryDir>
#include <iostream>

namespace fs = std::filesystem;

static void require(bool truth, const char* message) {
    if (!truth)
        throw std::runtime_error(message);
}

int main(int argc, char** argv) try {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    require(args.size() == 3, "usage: test_reader input.qsv output-dir");
    const auto source = QFile(args[1]).filesystemFileName();
    const auto target = QFile(args[2]).filesystemFileName();
    require(fs::is_directory(target) && fs::is_empty(target), "expected empty output-dir");
    auto summary = qsv::inspect(source);
    require(summary.bytes && !summary.format.empty(), "bad metadata");
    std::cout << "version=" << summary.version << " format=" << summary.format
              << " bytes=" << summary.bytes << " duration=" << summary.durationSeconds << '\n';
    QTemporaryDir work;
    require(work.isValid(), "unable to create scratch directory");
    auto scratch = QFile(work.path()).filesystemFileName();
    auto sample = qsv::preview(source, scratch);
    require(sample.files.size() == 1 && fs::file_size(sample.files[0]), "invalid preview");
    if (summary.version)
        require(fs::file_size(sample.files[0]) <= 4194304, "oversized preview");
    try {
        qsv::unpack(source, scratch, [](int percent) { return percent < 1; });
        require(false, "cancellation ignored");
    } catch (const qsv::Cancelled&) {}
    int last = -1;
    auto result = qsv::unpack(source, target, [&](int percent) {
        require(percent >= last && percent <= 100, "invalid progress");
        last = percent;
        return true;
    });
    require(last == 100, "incomplete copy");
    require(!result.files.empty(), "empty file list");
    for (const auto& path : result.files) {
        require(fs::file_size(path), "empty media");
        std::cout << "file=" << path.u8string() << '\n';
    }
    if (!result.audio.empty()) {
        require(fs::file_size(result.audio), "empty audio");
        std::cout << "audio=" << result.audio.u8string() << '\n';
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
