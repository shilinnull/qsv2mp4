/*
PowerShell, from the project root after building LightQSV with MinGW and Ninja.
Use the same Qt, MinGW and FFmpeg binaries on PATH as for the main application.
The executable runs offscreen, using a private SQLite database and generated media.

$qt = qmake6 -query QT_INSTALL_PREFIX
$dir = '.toolchain\queuetest'
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$objs = Get-ChildItem -LiteralPath 'build\CMakeFiles\LightQSV.dir' -Recurse -Filter '*.obj' | Where-Object { $_.Name -notin @('main.cpp.obj','app.rc.obj') } | ForEach-Object {
    Copy-Item -LiteralPath $_.FullName -Destination $dir
    Join-Path $dir $_.Name
}
g++.exe -std=c++17 -O0 -DNDEBUG -DNOMINMAX -DWIN32_LEAN_AND_MEAN -I"$qt/include" -I"$qt/include/QtCore" -I"$qt/include/QtGui" -I"$qt/include/QtWidgets" -I"$qt/include/QtSql" -Iengine -Isrc -L"$qt/lib" tests\queue_test.cpp @objs -lQt6Widgets -lQt6Sql -lQt6Svg -lQt6Concurrent -lQt6Gui -lQt6Core -lole32 -luuid -lz -luser32 -o .toolchain\queuetest\queue_test.exe
if ($LASTEXITCODE -ne 0) { throw "Build failed" }
& .\.toolchain\queuetest\queue_test.exe
if ($LASTEXITCODE -ne 0) { throw "Queue tests failed" }
*/
#include <QtWidgets>
#include <QtSql>
#include "job.h"
#define private public
#include "app.h"
#undef private
#undef main
#define main unusedApplicationMain
#include "../src/main.cpp"
#undef main

namespace {
void check(bool condition, QString text) {
    if (!condition) throw std::runtime_error(text.toUtf8().constData());
}
void pass(const QString &text) { QTextStream(stdout) << "PASS " << text << Qt::endl; }

template<class Predicate>
void until(Predicate done) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QThread::msleep(3);
        check(t.elapsed() < 60000, "Queue timeout");
    }
}

// Simulate an application restart by destroying all widgets and closing the
// database connection. Only the private files in testRoot survive a restart.
template<class Test>
void session(Test test) {
    QString connection;
    {
        App window;
        window.testing = true;
        window.setProperty("testOutput", dataRoot());
        window.power->setCurrentIndex(0);
        connection = window.db.connectionName();
        check(!window.isVisible() && !window.tray->isVisible(), "Unexpected visible UI");
        check(window.db.isOpen() && window.db.databaseName() == dataRoot() + "/queue.sqlite",
              "Not using isolated SQLite");
        until([&] { return !window.checkingOutputs; });
        test(window);
    }
    QSqlDatabase::removeDatabase(connection);
}
void add(App &w, QStringList files) {
    w.importPaths(files);
    until([&] { return w.imports == 0 && !w.eventQueued; });
}
void convert(App &w) {
    w.toggleAll();
    until([&] { return !w.processing && !w.eventQueued; });
    check(w.sessionOk == 1 && w.sessionFail == 0 && w.queue.items.first()->status == Done,
          "Conversion failed: " + w.queue.items.first()->msg);
}
void write(const QString &path) {
    QFile f(path);
    check(f.open(QFile::WriteOnly | QFile::NewOnly) && f.write("test") == 4, "Fixture creation failed");
}
void confirmMissing(App &w, const QList<Entry> &expected, bool accept,
                    std::function<void()> beforeClick = {}) {
    bool inspected = false;
    QString observed;
    QTimer timer;
    QObject::connect(&timer, &QTimer::timeout, &w, [&] {
        auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (!box) return;
        timer.stop();
        observed = box->text() + " " + (box->defaultButton() ? box->defaultButton()->text() : "") +
                   "\n" + box->detailedText();
        inspected = box->text().contains(QString("移除 %1 条").arg(expected.size())) &&
                    box->defaultButton() && box->defaultButton()->text() == "取消" &&
                    box->detailedText().split('\n').size() == expected.size();
        for (auto &t : expected)
            inspected &= box->detailedText().contains(QString("#%1  %2").arg(t->pos)
                                                      .arg(QDir::toNativeSeparators(t->path)));
        if (beforeClick) beforeClick();
        if (accept)
            for (auto button : box->buttons())
                if (box->buttonRole(button) == QMessageBox::DestructiveRole) {
                    button->click();
                    return;
                }
        box->reject();
    });
    timer.start(5);
    w.removeMissing();
    check(w.removingMissing && !w.start->isEnabled(), "Removal scan not guarded");
    until([&] { return !w.removingMissing; });
    check(inspected, "Wrong count, default button or paths in confirmation: " + observed +
                     "\n" + w.retryNotice);
}
void execute(QString program, QStringList args) {
    QProcess p;
    p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *a) {
        a->flags |= CREATE_NO_WINDOW;
    });
    p.start(program, args, QIODevice::ReadOnly);
    check(p.waitForStarted(5000) && p.waitForFinished(60000), "Timeout " + program);
    check(p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0,
          program + " failed " + QString::fromUtf8(p.readAllStandardError()));
}

void testRemoval() {
    int expectedHistory = 0;
    QString removedId;
    session([&](App &w) {
        const auto dir = dataRoot() + "/missing";
        check(QDir().mkpath(dir + "/offline"), "Missing directory fixture");
        for (int i = 0; i < 6; ++i)
            write(dir + "/" + QString::number(i) + ".qsv");
        write(dir + "/offline/7.qsv");
        add(w, {dir});
        check(w.queue.rowCount() == 7, "Missing fixture import");
        const auto files = w.queue.items;
        const auto lost = files[0], restored = files[1], changed = files[2], other = files[3];
        const auto waiting = files[4], touched = files[5], offline = files[6];
        check(offline->path.contains("/offline/"), "Offline fixture not last");
        const QString legacy = "源文件已被移动或更改，请移除后重新添加。";
        for (const auto &t : {lost, restored, changed, other, offline}) {
            t->status = Failed;
            t->msg = t == other ? "non monotonically increasing dts" : legacy;
            w.save(t);
        }
        auto record = std::make_shared<Item>(*lost);
        record->id = QUuid::createUuid().toString();
        w.save(record, true);
        w.history.add({record}, true);
        expectedHistory = w.history.rowCount();
        removedId = lost->id;
        for (const auto &t : {lost, restored, other, waiting})
            check(QFile::rename(t->path, t->path + ".moved"), "Hide test file");
        check(QDir().rename(dir + "/offline", dir + "/away"), "Hide parent directory");
        QFile altered(changed->path);
        check(altered.open(QFile::Append) && altered.write("x") == 1, "Change old failure source");
        altered.close();
        QFile touch(touched->path);
        check(touch.open(QFile::ReadWrite) &&
              touch.setFileTime(QDateTime::fromMSecsSinceEpoch(touched->modified + 5000),
                                QFileDevice::FileModificationTime), "Change timestamp only");
        touch.close();
        w.updateAll();
        w.activePreviews = 1;
        check(!w.canRemoveMissing(), "Allowed removal while probing");
        w.activePreviews = 0;
        confirmMissing(w, {lost, restored}, false);
        check(w.queue.rowCount() == 7, "Canceled removal changed queue");
        bool restoredOK = false;
        confirmMissing(w, {lost, restored}, true, [&] {
            restoredOK = QFile::rename(restored->path + ".moved", restored->path);
        });
        check(restoredOK && w.queue.rowCount() == 7 && w.retryNotice.contains("未移除"),
              "Changed set did not abort removal");
        confirmMissing(w, {lost}, true);
        check(w.queue.rowCount() == 6 && !w.queue.items.contains(lost) &&
              w.history.rowCount() == expectedHistory && w.retryNotice.contains("已移除 1") &&
              QFileInfo::exists(lost->path + ".moved") && QFileInfo::exists(restored->path) &&
              QFileInfo(changed->path).size() == 5 && QFileInfo::exists(dir + "/away/7.qsv"),
              "Removal affected a file, history or unrelated queue item");
        pass("Queue-only removal, cancel, changed set, offline directory and existing file safeguards");
        w.run(waiting);
        w.run(touched);
        until([&] { return !w.eventQueued; });
        check(waiting->status == Failed && waiting->sourceState() == SourceState::Missing &&
              touched->status == Failed && touched->sourceState() == SourceState::Changed &&
              !w.processing && !waiting->job && !touched->job, "Preflight source classification");
        expectedHistory += 2;
        w.retryFailed->click();
        until([&] { return !w.retryScanning; });
        check(restored->status == Ready && w.retryNotice == "加入等待 1 · 缺少原件 3 · 已变化 2",
              "Legacy status recovery");
        pass("Legacy messages, missing waiting items and timestamp-only changes");
    });
    session([&](App &w) {
        check(w.queue.rowCount() == 6 && w.history.rowCount() == expectedHistory,
              "Queue-only deletion did not persist");
        for (const auto &t : w.queue.items)
            check(t->id != removedId, "Missing item reappeared");
        pass("Removal persisted without deleting historical rows");
    });
}
void tests() {
    setPref("cleanup", 0);
    setPref("toast", false);
    setPref("awake", false);
    setPref("recursive", true);
    const auto imports = dataRoot() + "/imports";
    const auto sample = dataRoot() + "/短片 01.qsv";
    const auto output = dataRoot() + "/mp4";
    setPref("folder", output);
    setPref("out", 2);
    config().sync();
    check(QDir().mkpath(imports + "/nested"), "Fixture directory creation failed");
    for (int i = 0; i < 1000; ++i)
        write(imports + (i % 2 ? "/nested/" : "/") + QString::number(i)
              + (i % 3 ? ".qsv" : ".QSV"));
    write(imports + "/ignored.mp4");
    QString firstId;
    session([&](App &w) {
        QElapsedTimer timer;
        timer.start();
        add(w, {imports, imports + "/nested", imports + "/0.QSV"});
        check(w.queue.rowCount() == 1000, "Folder deduplication");
        add(w, {imports, imports + "/0.qsv"});
        check(w.queue.rowCount() == 1000 && w.paths.size() == 1000, "Queue deduplication");
        pass(QString("1000 files, nested and duplicate imports in %1 ms").arg(timer.elapsed()));
        check(w.activePreviews == 0, "Hidden window submitted previews");
        w.threads->setCurrentIndex(8);
        check(w.options(w.queue.items.first(), 0).parallelism == 8, "Parallelism cap ignored");
        w.reorder(w.queue.items[1], -1);
        firstId = w.queue.items.first()->id;
        check(w.db.transaction(), "Cannot start transaction");
        for (int i = 0; i < 1000; ++i) {
            auto t = w.queue.items[i];
            if (i < 2) {
                t->status = i ? Working : Paused;
                t->progress = 37;
                t->applied = 2;
            }
            w.save(t);
        }
        check(w.db.commit(), "Cannot save queue");
    });
    session([&](App &w) {
        check(w.queue.rowCount() == 1000 && w.queue.items.first()->id == firstId, "Lost queue order");
        for (const auto &t : w.queue.items)
            check(t->status == Ready && t->progress == 0 && t->applied == -1, "Unrestored task state");
        check(!w.processing, "Started without confirmation");
        pass("SQLite reopen, persisted order, interrupted and paused tasks reset to Ready");
        w.testing = false;
        w.setAttribute(Qt::WA_DontShowOnScreen);
        w.show();
        w.processing = true;
        w.probeVisibleRows();
        check(!w.activePreviews, "Background probes running during conversion");
        w.processing = false;
        w.probeVisibleRows();
        check(w.activePreviews == 2 && !w.queue.items.at(40)->previewAttempted, "Preview limit");
        w.testing = true;
        w.hide();
        until([&] { return w.activePreviews == 0; });
        pass("Visible previews only, two at a time and none during processing");
        check(w.db.transaction(), "Cannot prepare retry fixture");
        for (int i = 0; i < 370; ++i) {
            auto t = w.queue.items.at(i);
            t->status = Failed;
            t->msg = i % 2 ? "缺少独立音轨索引" : "non monotonically increasing dts";
            t->log = "原始失败日志";
            t->progress = 99;
            w.save(t);
        }
        check(w.db.commit(), "Cannot prepare retry fixture");
        check(QFile::rename(w.queue.items[12]->path, imports + "/moved"), "Move fixture");
        QFile changed(w.queue.items[69]->path);
        check(changed.open(QFile::Append) && changed.write("x") == 1, "Change fixture");
    });
    session([&](App &w) {
        auto completed = w.queue.items.last();
        completed->status = Done;
        completed->target = "untouched";
        w.updateAll();
        check(!w.retryFailed->isHidden() && w.retryFailed->isEnabled(), "No retry entry point");
        w.retryFailed->click();
        check(w.retryScanning && !w.start->isEnabled(), "Background source checks not used");
        until([&] { return !w.retryScanning; });
        check(!w.processing && !w.eventQueued && w.start->isEnabled(), "Retry started without consent");
        check(w.queue.items[12]->status == Failed && w.queue.items[69]->status == Failed,
              "Missing or changed file requeued");
        check(completed->status == Done && completed->target == "untouched", "Changed completed row");
        check(w.retryNotice == "加入等待 368 · 缺少原件 1 · 已变化 1" &&
              w.details->text() == w.retryNotice, "Retry summary");
        check(w.queue.index(12, 3).data().toString() == "缺少原件" &&
              w.queue.index(69, 3).data().toString() == "原件已变" &&
              w.queue.items[12]->logText().contains("缺少原件") &&
              w.queue.items[12]->logText().contains("原始失败日志") &&
              w.queue.items[12]->logText().contains("non monotonically") &&
              w.retryFailed->text().contains("(2)"), "Source diagnostics or failure counts");
        for (int i = 0; i < 370; ++i) {
            auto t = w.queue.items.at(i);
            if (i != 12 && i != 69)
                check(t->status == Ready && !t->job && t->progress == 0, "Unexpected retry state");
        }
        pass("370 failures restored, 368 requeued, 1 missing and 1 changed, no auto-start");
    });
    session([&](App &w) {
        const auto t = w.queue.items[12];
        check(w.queue.items[0]->status == Ready && t->status == Failed &&
              t->sourceState() == SourceState::Missing,
              "Requeue failed to persist");
        w.retry(t);
        check(t->status == Failed && !w.processing, "Single retry bypassed source check");
        check(QFile::rename(imports + "/moved", t->path), "Restore missing fixture");
        w.retryFailed->click();
        until([&] { return !w.retryScanning; });
        check(w.retryNotice == "加入等待 1 · 缺少原件 0 · 已变化 1" && !w.processing &&
              t->status == Ready && !t->meta.contains("sourceState") &&
              w.queue.items[69]->status == Failed, "Restored source did not requeue");
        pass("Missing source survives restart and requeues only after restoration");
        w.db.transaction();
        while (!w.queue.items.isEmpty()) w.erase(w.queue.items.last());
        check(w.db.commit() && w.paths.isEmpty(), "Queue erase");
    });
    execute(mediaTool("ffmpeg"), {"-v","error","-f","lavfi","-i","testsrc2=s=320x180:r=25:d=2",
        "-f","lavfi","-i","sine=d=2","-c:v","libx264","-threads","2","-c:a","aac","-f","mp4",sample});
    QString original;
    session([&](App &w) {
        add(w, {sample, sample});
        check(w.queue.rowCount() == 1, "Sample deduplication");
        auto t0 = w.queue.items.first();
        check(w.options(t0, 0).parallelism == 1, "Incorrect final job parallelism");
        setPref("quickCheck", true);
        check(w.options(t0, 0).quickCheck && !w.options(t0, 1).quickCheck, "Remux setting");
        setPref("cleanup", 1);
        check(!w.options(t0, 0).quickCheck, "Unsafe quick check for trash");
        setPref("cleanup", 2);
        check(!w.options(t0, 0).quickCheck, "Unsafe quick check for archive");
        setPref("cleanup", 0);
        setPref("quickCheck", false);
        convert(w);
        const auto t = w.queue.items.first();
        original = t->target;
        check(QFileInfo(original).size() > 0 && t->log.contains("完整解码") &&
              w.history.rowCount() == 1, "No real conversion");
        pass("Real conversion, decode verification and history insertion");
    });
    session([&](App &w) {
        check(w.queue.rowCount() == 1 && w.queue.items.first()->status == Done &&
              w.history.rowCount() == 1, "Completed item did not persist");
        w.erase(w.queue.items.first());
        add(w, {sample});
        convert(w);
        auto t = w.queue.items.first();
        check(t->msg.contains("跳过") && t->target == original && t->log.isEmpty() &&
              QDir(output).entryList({"*.mp4"}).size() == 1, "History skip failed");
        pass("Re-import used history and did not create a duplicate");
        QFile f(original);
        check(f.open(QFile::Append) && f.write("x") == 1, "Unable to alter test output");
    });
    session([&](App &w) {
        check(w.queue.items.first()->status == Failed, "Altered output not detected on reopen");
        auto t = w.queue.items.first();
        w.retry(t);
        convert(w);
        check(t->target != original && QFileInfo::exists(original) && t->log.contains("完整解码"),
              "Reused invalid output");
        pass("Changed output invalidates history and forces a fresh, non-overwriting conversion");
        w.erase(t);
    });
    session([&](App &w) {
        const QString quick = dataRoot() + "/quick.qsv";
        check(QFile::copy(sample, quick), "Cannot prepare quick check test");
        setPref("quickCheck", true);
        add(w, {quick});
        convert(w);
        const auto t = w.queue.items.first();
        const auto fastSignature = t->fingerprint;
        const auto firstTarget = t->target;
        setPref("quickCheck", false);
        w.retry(t);
        convert(w);
        check(t->fingerprint != fastSignature && t->target != firstTarget && t->log.contains("完整解码"),
              "Quick check was reused as a verified output");
        pass("Quick history never substituted for full decoding");
    });
    if (QFileInfo::exists("build/LightQSV.exe")) {
        const auto dst = dataRoot() + "/standalone";
        execute(QFileInfo("build/LightQSV.exe").absoluteFilePath(),
                {"--batch-test", dst, "0", sample, sample});
        check(QDir(dst).entryList({"*.mp4"}).size() == 1, "Standalone batch test");
        pass("build/LightQSV.exe --batch-test with duplicate input");
    }
}
} // namespace

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir temp(QDir::current().absoluteFilePath(".toolchain/queuetest/isolated-XXXXXX"));
    if (!temp.isValid()) return 2;
    qputenv("TEMP", temp.path().toLocal8Bit());
    qputenv("TMP", temp.path().toLocal8Bit());
    QApplication app(argc, argv);
    app.setProperty("testRoot", temp.path());
    app.setQuitOnLastWindowClosed(false);
    app.setStyle("Fusion");
    try {
        // Batch-mode conversions call qApp->exit(), so test the modal
        // confirmation first, in a separate private queue.
        app.setProperty("testRoot", temp.path() + "/removal");
        testRemoval();
        app.setProperty("testRoot", temp.path());
        tests();
        config().sync();
        return 0;
    } catch (const std::exception &e) {
        QTextStream(stderr) << "FAIL " << QString::fromUtf8(e.what()) << Qt::endl;
        return 1;
    }
}
