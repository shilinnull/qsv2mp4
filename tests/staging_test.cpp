// Build in project root using the Qt 6 / MinGW kit on PATH.
// $qt = qmake6 -query QT_INSTALL_PREFIX
// g++ -std=c++17 -DLIGHTQSV_STAGING_TEST -DNOMINMAX -DWIN32_LEAN_AND_MEAN -I"$qt/include" -I"$qt/include/QtCore" -Isrc -L"$qt/lib" tests/staging_test.cpp src/staging.cpp -lQt6Core -o build/staging_test.exe
// & .\build\staging_test.exe
#include "staging.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>

using namespace std::chrono_literals;
namespace {
void expect(bool ok, const char *reason) {
    if (!ok) throw std::runtime_error(reason);
}
void write(const QString &file, const QByteArray &content) {
    QFile f(file);
    expect(f.open(QIODevice::WriteOnly | QIODevice::NewOnly) && f.write(content) == content.size() &&
           f.flush(), "fixture write");
}
QByteArray read(const QString &file) {
    QFile f(file);
    expect(f.open(QIODevice::ReadOnly), "fixture read");
    return f.readAll();
}
void test() {
    QTemporaryDir dir(QDir::current().filePath("build/io-test-XXXXXX"));
    expect(dir.isValid(), "test directory");
    const auto src = dir.filePath("源文件.qsv");
    const QByteArray bytes(5 * 1024 * 1024 + 85, 'A');
    write(src, "source");
    const auto nativeTarget = dir.filePath("same.mp4");
    {
        Staging stage(src, nativeTarget, bytes.size(), [] {});
        expect(!stage.accelerated(), "same drive must use atomic rename");
        auto staged = stage.filePath("x.mp4");
        write(staged, bytes);
        stage.inputComplete(true);
        stage.commit(staged);
        expect(read(nativeTarget) == bytes && !QFileInfo::exists(staged), "rename bytes");
    }
    qputenv("LIGHTQSV_EMULATE_EXTERNAL", "1");
    const auto result = dir.filePath("result.mp4");
    {
        Staging stage(src, result, bytes.size(), [] {});
        expect(stage.accelerated(), "external drive staging");
        auto staged = stage.filePath("x.mp4");
        write(staged, bytes);
        stage.inputComplete(true);
        double ratio = 0;
        stage.commit(staged, [&](double n) {
            expect(n >= ratio && n <= 1, "progress"); ratio = n;
        });
        expect(ratio == 1 && read(result) == bytes, "external transfer bytes");
    }
    {
        const auto other = dir.filePath("race.mp4");
        Staging stage(src, other, bytes.size(), [] {});
        stage.inputComplete(true);
        write(stage.filePath("x.mp4"), bytes);
        bool thrown = false;
        try {
            stage.commit(stage.filePath("x.mp4"), [&](double n) { if (n == 1) write(other, "keep"); });
        } catch (const std::runtime_error &) { thrown = true; }
        expect(thrown && read(other) == "keep", "late conflict");
    }
    {
        const auto canceled = dir.filePath("cancel.mp4");
        struct Cancel {};
        bool abort = false;
        Staging stage(src, canceled, bytes.size(), [&] { if (abort) throw Cancel{}; });
        stage.inputComplete(false);
        write(stage.filePath("x.mp4"), bytes);
        bool thrown = false;
        try {
            stage.commit(stage.filePath("x.mp4"), [&](double) { abort = true; });
        } catch (const Cancel &) { thrown = true; }
        expect(thrown && !QFileInfo::exists(canceled), "cancellation");
    }
    {
        const auto damaged = dir.filePath("damaged.mp4");
        Staging stage(src, damaged, bytes.size(), [] {});
        stage.inputComplete(true);
        write(stage.filePath("x.mp4"), bytes);
        bool touched = false, rejected = false;
        try {
            stage.commit(stage.filePath("x.mp4"), [&](double n) {
                if (n <= 0.8 || n >= 1 || touched) return;
                const auto scratch = QDir(dir.path()).entryList({".qsvjob-*"}, QDir::Dirs | QDir::Hidden);
                expect(scratch.size() == 1, "unexpected temporary output");
                QFile copy(dir.filePath(scratch.first() + "/copy.mp4"));
                expect(copy.open(QIODevice::ReadWrite) && copy.seek(copy.size() - 1) &&
                       copy.write("B") == 1 && copy.flush(), "insert test corruption");
                touched = true;
            });
        } catch (const std::runtime_error &e) {
            rejected = QString::fromUtf8(e.what()).contains("校验失败");
        }
        expect(touched && rejected && !QFileInfo::exists(damaged), "corruption accepted");
    }
    {
        const auto blocked = dir.filePath("blocked.mp4");
        Staging first(src, blocked, bytes.size(), [] {});
        std::atomic<bool> exit{false};
        auto wait = std::async(std::launch::async, [&] {
            try {
                Staging next(src, blocked, bytes.size(), [&] { if (exit) throw 1; });
            } catch (int) { return true; }
            return false;
        });
        auto state = wait.wait_for(250ms);
        exit = true;
        expect(wait.get() && state == std::future_status::timeout, "busy disk should wait and cancel");
        first.inputComplete(true);
        Staging second(src, blocked, bytes.size(), [] {});
        second.inputComplete(true);
    }
    {
        const auto target = dir.filePath("pause.mp4");
        std::atomic<bool> paused{false};
        Staging first(src, target, bytes.size(), [&] {
            while (paused) std::this_thread::sleep_for(10ms);
        }, [&] { return paused.load(); });
        paused = true;
        auto resume = std::async(std::launch::async, [&] { first.checkpoint(); });
        auto other = std::async(std::launch::async, [&] {
            Staging second(src, target, bytes.size(), [] {});
            second.inputComplete(true);
        });
        auto status = other.wait_for(3000ms);
        paused = false;
        resume.get();
        first.inputComplete(true);
        other.get();
        expect(status == std::future_status::ready, "pause kept device busy");
    }
    {
        bool rejected = false;
        try {
            Staging invalid(src, dir.filePath("tooLarge.mp4"), 1024LL * 1024 * 1024 * 1024, [] {});
        } catch (const std::runtime_error &e) {
            rejected = QString::fromUtf8(e.what()).contains("空间不足");
        }
        expect(rejected, "space budget");
    }
    expect(read(src) == "source", "source changed");
    expect(QDir(dir.path()).entryList({".qsvjob-*"}, QDir::Dirs | QDir::Hidden).isEmpty(),
           "work left behind");
}
}
int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    try {
        test();
        QTextStream(stdout) << "PASS staging" << Qt::endl;
        return 0;
    } catch (const std::exception &e) {
        QTextStream(stderr) << "FAIL " << QString::fromUtf8(e.what()) << Qt::endl;
        return 1;
    }
}
