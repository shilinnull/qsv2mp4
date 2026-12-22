// Standalone integration tests for the same Qt worker linked by the GUI.
#include "job.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <algorithm>
#include <stdexcept>

static void require(bool ok, const QString &description) {
    if (!ok) throw std::runtime_error(description.toUtf8().constData());
}

static QByteArray run(const QString &program, const QStringList &args) {
    QProcess p;
    p.start(program, args, QIODevice::ReadOnly);
    require(p.waitForStarted(5000), "Cannot start " + program);
    require(p.waitForFinished(180000), "Tool timeout");
    require(p.exitStatus() == QProcess::NormalExit && !p.exitCode(),
            program + ": " + QString::fromUtf8(p.readAllStandardError()));
    return p.readAllStandardOutput();
}

static QByteArray digest(const QString &path) {
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    require(file.open(QFile::ReadOnly) && hash.addData(&file), "Cannot hash " + path);
    return hash.result();
}

enum class Action { Normal, Pause, Cancel, Conflict };
struct Outcome {
    bool ok = false, retry = false;
    QString message, log;
    double progress = 0;
    QVariantMap metadata;
};

static Outcome convert(const JobOptions &o, Action action = Action::Normal) {
    Job job(o);
    QEventLoop loop;
    Outcome r;
    bool triggered = false, resumed = false, valid = true, timeout = false;
    QObject::connect(&job, &Job::progress, &loop, [&](double p, QString stage, QString, QString) {
        if (p < r.progress || p > 100) valid = false;
        r.progress = p;
        if (triggered || !stage.contains("校验")) return;
        triggered = true;
        if (action == Action::Conflict) {
            QFile competing(o.target);
            if (!competing.open(QFile::NewOnly | QFile::WriteOnly) ||
                competing.write("original") != 8) valid = false;
        }
        if (action == Action::Pause || action == Action::Cancel) {
            job.setPaused(true);
            QTimer::singleShot(300, &loop, [&] {
                if (action == Action::Cancel) job.cancel();
                else {
                    resumed = true;
                    job.setPaused(false);
                }
            });
        }
    });
    // The worker reports stream details first, then the committed file's size and time.
    QObject::connect(&job, &Job::metadata, &loop, [&](QVariantMap data) { r.metadata.insert(data); });
    QObject::connect(&job, &Job::logLine, &loop, [&](QString text) { r.log += text + "\n"; });
    QObject::connect(&job, &Job::result, &loop, [&](bool ok, QString msg, bool retry) {
        r.ok = ok;
        r.message = msg;
        r.retry = retry;
        loop.quit();
    });
    QTimer::singleShot(900000, &loop, [&] { timeout = true; job.cancel(); });
    job.start();
    loop.exec();
    job.wait();
    require(!timeout && valid, "Timeout, progress regression or test setup failure");
    require(action == Action::Normal || triggered, "Did not reach verification: " + r.message);
    require(action != Action::Pause || resumed, "Finished before resume");
    if (r.ok) {
        const auto saved = QFileInfo(o.target);
        const bool quick = r.log.contains("快速校验通过");
        const bool full = r.log.contains("已完整解码");
        require(quick != full && (!quick || (o.quickCheck && !o.mode)),
                "Unexpected verification mode: " + r.log);
        require(r.progress == 100 && saved.isFile() && saved.size() > 0,
                "Worker reported success without a verified MP4");
        require(r.metadata.value("verifiedSize").toLongLong() == saved.size() &&
                r.metadata.value("verifiedTime").toLongLong() == saved.lastModified().toMSecsSinceEpoch(),
                "Verification metadata does not match the committed MP4");
    } else {
        require(!r.metadata.contains("verifiedSize") && !r.metadata.contains("verifiedTime"),
                "Failed job returned verification metadata");
    }
    const auto tmp = QFileInfo(o.target).dir().entryList({".qsvjob-*"}, QDir::Dirs | QDir::Hidden);
    require(tmp.isEmpty(), "Left intermediate files behind");
    return r;
}

static void checkVideo(const JobOptions &o, const QString &codec, int height, int audio,
                       int frames = 0) {
    const auto raw = run(o.ffprobe, {"-v", "error", "-show_entries",
        "stream=codec_name,codec_type,width,height,nb_frames", "-of", "json", o.target});
    const auto streams = QJsonDocument::fromJson(raw).object()["streams"].toArray();
    int v = 0, a = 0;
    for (const auto &s : streams) {
        const auto st = s.toObject();
        if (st["codec_type"] == "audio") ++a;
        if (st["codec_type"] != "video") continue;
        ++v;
        require(st["codec_name"] == codec && st["height"].toInt() == height, "Wrong codec or size");
        if (frames) require(st["nb_frames"].toString().toInt() == frames, "Wrong frame count");
    }
    require(v == 1 && a == audio, "Wrong stream count");
}

// B-frames can put consecutive packets in decode order. Sort their presentation
// timestamps before testing uniqueness and the spacing of the displayed frames.
static void checkPts(const JobOptions &o) {
    auto raw = run(o.ffprobe, {"-v", "error", "-select_streams", "v:0", "-show_entries",
                              "packet=pts", "-of", "csv=p=0", o.target});
    QList<qint64> pts;
    for (const auto &line : raw.split('\n')) {
        if (line.trimmed().isEmpty()) continue;
        bool valid = false;
        pts << line.split(',').first().trimmed().toLongLong(&valid);
        require(valid, "Missing presentation timestamp");
    }
    std::sort(pts.begin(), pts.end());
    require(pts.size() >= 2, "Not enough packets to verify timestamps");
    const auto step = pts[1] - pts[0];
    bool uniform = true;
    for (qsizetype i = 1; i < pts.size(); ++i) {
        require(pts[i] > pts[i-1], "Duplicate PTS");
        if (pts[i] - pts[i-1] != step) uniform = false;
    }
    QTextStream(stdout) << "  " << pts.size() << " unique PTS, "
                        << (uniform ? "constant interval " + QString::number(step) : "variable intervals")
                        << Qt::endl;
}

static void tests(const QString &sample) {
    QTemporaryDir dir;
    require(dir.isValid(), "Cannot create a private test directory");
    JobOptions o;
    o.ffmpeg = QStandardPaths::findExecutable("ffmpeg.exe");
    o.ffprobe = QStandardPaths::findExecutable("ffprobe.exe");
    require(!o.ffmpeg.isEmpty() && !o.ffprobe.isEmpty(), "Put FFmpeg and FFprobe on PATH");
    o.cpu = 4;
    o.hardware = "cpu";
    o.preset = "veryfast";
    const auto src = dir.filePath("测试 '样本' 1.qsv");
    o.source = src;
    run(o.ffmpeg, {"-v", "error", "-f", "lavfi", "-i", "testsrc2=s=640x360:r=30:d=4",
        "-f", "lavfi", "-i", "sine=d=4", "-c:v", "libx264", "-threads", "3", "-c:a", "aac",
        "-movflags", "+faststart", "-f", "mp4", src});
    const auto original = digest(src);
    const auto preview = probeSource(o);
    require(preview["width"] == 640 && preview["height"] == 360 &&
            preview["duration"].toDouble() == 4 && preview["thumb"].toByteArray().startsWith("\xFF\xD8"),
            "Metadata or JPEG preview failed");

    auto good = [&](const QString &name, Action action = Action::Normal) {
        o.target = dir.filePath(name + ".mp4");
        const auto r = convert(o, action);
        require(r.ok && !r.metadata["video"].toString().isEmpty(), name + ": " + r.message + r.log);
        QTextStream(stdout) << "PASS " << name << Qt::endl;
        return r;
    };
    good("remux-and-resume", Action::Pause);
    checkVideo(o, "h264", 360, 1, 120);
    checkPts(o);
    const auto before = digest(o.target);
    require(!convert(o).ok && before == digest(o.target), "Replaced an existing destination");
    o.target = dir.filePath("raced.mp4");
    require(!convert(o, Action::Conflict).ok, "Did not detect a destination race");
    QFile raced(o.target);
    require(raced.open(QFile::ReadOnly) && raced.readAll() == "original", "Overwrote a late file");
    o.target = dir.filePath("cancelled.mp4");
    auto canceled = convert(o, Action::Cancel);
    require(!canceled.ok && !canceled.retry && canceled.message.contains("取消") &&
            !QFileInfo::exists(o.target), "Cancellation left an output");
    QTextStream(stdout) << "PASS no-overwrite and cancel-while-paused" << Qt::endl;

    for (int count : {0, 2}) {
        o.source = dir.filePath(QString("tracks%1.qsv").arg(count));
        QStringList args{"-v", "error", "-i", src, "-map", "0:v:0"};
        for (int i = 0; i < count; ++i) args << "-map" << "0:a:0";
        args << "-c" << "copy" << "-f" << "mp4" << o.source;
        run(o.ffmpeg, args);
        good(QString("audio-tracks-%1").arg(count));
        checkVideo(o, "h264", 360, count, 120);
    }
    o.source = dir.filePath("truncated.qsv");
    o.target = dir.filePath("truncated.mp4");
    require(QFile::copy(src, o.source) && QFile::resize(o.source, QFileInfo(src).size() / 3),
            "Cannot make a damaged sample");
    require(!convert(o).ok && !QFileInfo::exists(o.target), "Accepted a truncated video");
    QTextStream(stdout) << "PASS damaged-file rejection" << Qt::endl;

    // Quick checks are opt-in, only for long remuxes with a known frame count.
    o.quickCheck = true;
    o.source = src;
    require(good("quick-short-fallback").log.contains("已完整解码 120 帧"),
            "Short clip did not receive a full decode");
    o.source = dir.filePath("long.qsv");
    run(o.ffmpeg, {"-v", "error", "-f", "lavfi", "-i", "testsrc2=s=320x180:r=25:d=15",
        "-f", "lavfi", "-i", "sine=d=15", "-c:v", "libx264", "-threads", "3", "-c:a", "aac",
        "-movflags", "+faststart", "-f", "mp4", o.source});
    const auto longHash = digest(o.source);
    o.hasThumbnail = true;
    const auto quick = good("quick-remux");
    require(quick.log.contains("快速校验通过，核对 375 个视频包") && !quick.metadata.contains("thumb"),
            "Quick check or thumbnail reuse failed: " + quick.log);
    checkVideo(o, "h264", 180, 1, 375);
    checkPts(o);
    o.quickCheck = false;
    require(good("full-remux").log.contains("已完整解码 375 帧"),
            "Long clip did not receive a full decode by default");
    require(digest(o.source) == longHash, "Remux modified the source");
    o.hasThumbnail = false;
    o.mode = 1;
    o.quickCheck = true;
    require(good("quick-transcode-fallback").log.contains("已完整解码 375 帧"),
            "Transcoding skipped full decoding");
    o.quickCheck = false;
    o.source = src;
    o.resolution = "480";
    o.fps = 24;
    good("h264-cpu");
    checkVideo(o, "h264", 480, 1, 96);
    o.hardware = "auto";
    good("h264-auto");
    checkVideo(o, "h264", 480, 1, 96);
    o.mode = 2;
    o.videoKbps = 640;
    o.hardware = "missing_test_encoder"; // deliberately unavailable on every PC
    auto fallback = good("hevc-hardware-fallback");
    require(fallback.log.contains("改用 CPU"), "No CPU fallback recorded");
    checkVideo(o, "hevc", 480, 1, 96);
    require(digest(src) == original, "Synthetic source changed");

    if (!sample.isEmpty()) {
        o = JobOptions{QFileInfo(sample).absoluteFilePath(), {}, o.ffmpeg, o.ffprobe};
        const auto sha = digest(o.source);
        const auto meta = probeSource(o);
        QTextStream(stdout) << "  preview " << meta["width"].toInt() << "x" << meta["height"].toInt()
                            << ", JPEG bytes " << meta["thumb"].toByteArray().size() << Qt::endl;
        auto real = good("user-sample");
        QTextStream(stdout) << real.log << "  bytes " << QFileInfo(o.target).size() << Qt::endl;
        checkPts(o);
        require(digest(o.source) == sha, "Sample changed");
    }
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    try {
        require(argc <= 2, "Usage: job_test.exe [path-to-sample.qsv]");
        tests(app.arguments().value(1));
        QTextStream(stdout) << "All tests passed." << Qt::endl;
        return 0;
    } catch (const std::exception &e) {
        QTextStream(stderr) << "FAIL " << QString::fromUtf8(e.what()) << Qt::endl;
        return 1;
    }
}
