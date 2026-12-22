// Release smoke test. Pass the absolute path of the deployed executable.
// Uses only QtCore, the deployed tools, and locally generated synthetic media.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtEndian>
#include <algorithm>
#include <cstring>
#include <stdexcept>

static void check(bool ok, const QString &reason) {
    if (!ok) throw std::runtime_error(reason.toUtf8().constData());
}

static QByteArray readFile(const QString &path) {
    QFile f(path);
    check(f.open(QFile::ReadOnly), "Cannot open " + path);
    return f.readAll();
}

static void writeFile(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    check(f.open(QFile::WriteOnly | QFile::NewOnly) && f.write(bytes) == bytes.size() && f.flush(),
          "Cannot create " + path);
}

// Corrupt only the AMF end marker and duration. Leave every media packet intact.
static QByteArray segment(QByteArray data, int startMs) {
    auto u24 = [&](qsizetype i) { return qFromBigEndian<quint32>(data.constData() + i) >> 8; };
    check(data.size() >= 28 && data.startsWith("FLV") && data[13] == 18, "Unexpected FLV header");
    const qsizetype end = 24 + u24(14);
    const auto field = data.indexOf("duration");
    check(end < data.size() && field >= 24 && field + 17 < end && data[field + 8] == 0 &&
          data[end - 1] == 9, "Unexpected AMF metadata layout");
    data[end - 1] = 0;
    const double staleDuration = 4.973;
    quint64 bits;
    static_assert(sizeof(bits) == sizeof(staleDuration));
    std::memcpy(&bits, &staleDuration, sizeof(bits));
    qToBigEndian(bits, data.data() + field + 9);
    for (qsizetype i = 13; i < data.size();) {
        check(i + 15 <= data.size(), "Incomplete generated FLV tag");
        const auto size = u24(i + 1);
        check(size >= 2 && i + 15 + size <= data.size(), "Invalid generated FLV tag length");
        if ((data[i] == 8 || data[i] == 9) && data[i + 12] == 1) {
            const quint32 tick = u24(i + 4) + startMs;
            check(tick < (1u << 24) && data[i + 7] == 0, "Test timeline too long");
            qToBigEndian(tick << 8, data.data() + i + 4);
        }
        i += 15 + size;
    }
    return data;
}

// Two unprotected v1 test segments, no metadata, one bitmap byte.
static QByteArray fixture(const QByteArray &a, const QByteArray &b) {
    QByteArray result(91 + 2 * 28, '\0');
    result.replace(0, 10, "QIYI VIDEO");
    qToLittleEndian<quint32>(1, result.data() + 10);
    qToLittleEndian<quint32>(2, result.data() + 86);
    qsizetype index = 91 + 16;
    for (auto part : {a, b}) {
        qToLittleEndian<quint64>(result.size(), result.data() + index);
        qToLittleEndian<quint32>(part.size(), result.data() + index + 8);
        index += 28;
        check(part.size() >= 1024, "Generated segment is too small");
        for (int i = 0; i < 1024; ++i) part[i] ^= "ypgb"[i % 4];
        result.append(part);
    }
    return result;
}

static void test(const QString &exe) {
    const QFileInfo app(exe);
    const auto ffmpeg = app.dir().filePath("tools/ffmpeg.exe");
    const auto ffprobe = app.dir().filePath("tools/ffprobe.exe");
    check(app.isAbsolute() && app.isFile(), "Expected the absolute path of the packaged app");
    check(QFileInfo(ffmpeg).isFile() && QFileInfo(ffprobe).isFile(), "Packaged media tools missing");
    QTemporaryDir tmp;
    check(tmp.isValid(), "Cannot create isolated test workspace");
    auto env = QProcessEnvironment::systemEnvironment();
    for (const auto key : {"TEMP", "TMP", "LOCALAPPDATA", "APPDATA"})
        env.insert(key, QDir::toNativeSeparators(tmp.path()));
    // Keep developer tools and Qt installations out of the deployed app's search path.
    env.insert("PATH", env.value("SystemRoot") + "\\System32");
    env.remove("QT_PLUGIN_PATH");
    env.remove("QT_QPA_PLATFORM_PLUGIN_PATH");
    struct Result { QByteArray out, err; };
    auto run = [&](const QString &program, const QStringList &args, int expected = 0) {
        QProcess p;
        p.setWorkingDirectory(tmp.path());
        p.setProcessEnvironment(env);
        p.start(program, args, QIODevice::ReadOnly);
        check(p.waitForStarted(10000), "Cannot start " + program + " " + p.errorString());
        check(p.waitForFinished(90000), "Timeout running " + program);
        const Result result{p.readAllStandardOutput(), p.readAllStandardError()};
        check(p.exitStatus() == QProcess::NormalExit && p.exitCode() == expected,
              program + " exited with " + QString::number(p.exitCode()) + " " +
              QString::fromUtf8(result.err.right(1000)));
        return result;
    };
    auto packetTimes = [&](const QString &path) {
        const auto data = run(ffprobe, {"-v", "error", "-select_streams", "v:0", "-show_entries",
                              "packet=pts_time,dts_time", "-of", "json", path});
        const auto packets = QJsonDocument::fromJson(data.out).object()["packets"].toArray();
        check(packets.size() == 250, path + " expected 250 video packets");
        QList<qint64> pts;
        qint64 previous = 0;
        for (const auto &value : packets) {
            const auto packet = value.toObject();
            bool p, d;
            const auto presentation = qRound64(packet["pts_time"].toString().toDouble(&p) * 1000000.);
            const auto decode = qRound64(packet["dts_time"].toString().toDouble(&d) * 1000000.);
            check(p && d && (pts.isEmpty() || decode > previous), path + " missing time or invalid DTS");
            previous = decode;
            pts.append(presentation);
        }
        std::sort(pts.begin(), pts.end());
        check(std::adjacent_find(pts.begin(), pts.end()) == pts.end(), path + " duplicate PTS");
        return pts;
    };
    const QStringList ff{"-nostdin", "-v", "error", "-threads", "1", "-filter_threads", "1"};
    auto verify = [&](const QString &path, bool demux) {
        auto args = ff;
        args << "-xerror" << "-err_detect" << "explode" << "-i" << path << "-map" << "0:V:0"
             << "-map" << "0:a" << "-fps_mode:v" << "passthrough";
        if (demux) args << "-enc_time_base:v" << "demux";
        const auto err = run(ffmpeg, args << "-f" << "null" << "-").err;
        check(demux ? err.isEmpty() : err.contains("non monotonically increasing dts"),
              path + " unexpected decoder diagnostics " + QString::fromUtf8(err.right(500)));
    };
    run(ffmpeg, ff + QStringList{"-f", "lavfi", "-i", "testsrc2=d=5:s=224x126:r=25", "-f", "lavfi",
        "-i", "sine=d=5", "-c:v", "libx264", "-bf", "0", "-g", "25", "-threads:v", "1",
        "-c:a", "aac", "-f", "flv", "base.flv"});
    const auto original = readFile(tmp.filePath("base.flv"));
    const auto a = segment(original, 0), b = segment(original, 5100);
    writeFile(tmp.filePath("a.flv"), a);
    writeFile(tmp.filePath("b.flv"), b);
    writeFile(tmp.filePath("segments.ffconcat"), "ffconcat version 1.0\nfile a.flv\nfile b.flv\n");
    const auto rounded = tmp.filePath("rounded.qsv");
    const auto copied = run(ffmpeg, ff + QStringList{"-fflags", "+genpts", "-f", "concat", "-safe",
        "1", "-i", "segments.ffconcat", "-c", "copy", "-f", "mp4", rounded});
    check(copied.err.contains("Missing AMF_END_OF_OBJECT"), "Missing AMF regression stimulus");
    const auto reference = packetTimes(rounded);
    check(reference[125] - reference[124] == 13000, "Expected a 13 ms boundary interval");
    verify(rounded, false);
    verify(rounded, true);
    QTextStream(stdout) << "PASS reproduced malformed AMF and 25 fps clock rounding" << Qt::endl;

    const auto continuous = fixture(a, b);
    QMap<QString, QByteArray> inputs{{"continuous", continuous}, {"restart", fixture(a, a)},
                                    {"broken", continuous.chopped(4096)}, {"rounded", readFile(rounded)}};
    const QDir out(tmp.filePath("out"));
    QStringList args{"--batch-test", out.path(), "0"};
    for (auto it = inputs.cbegin(); it != inputs.cend(); ++it) {
        const auto path = tmp.filePath(it.key() + ".qsv");
        if (it.key() != "rounded") writeFile(path, it.value());
        args << path;
    }
    run(exe, args, 5); // Deliberately includes one truncated source.
    const auto reports = out.entryList({"result-*.json"}, QDir::Files);
    check(reports.size() == 1, "Expected one batch result");
    const auto results = QJsonDocument::fromJson(readFile(out.filePath(reports.first()))).array();
    check(results.size() == inputs.size(), "Incorrect batch size");
    for (const auto &value : results) {
        const auto result = value.toObject();
        const auto name = QFileInfo(result["source"].toString()).completeBaseName();
        check(inputs.contains(name), "Unexpected or duplicate result " + name);
        check(readFile(tmp.filePath(name + ".qsv")) == inputs.take(name), "Source changed " + name);
        const auto output = out.filePath(name + ".mp4");
        const auto status = result["status"].toString();
        if (name == "broken") {
            check(status == "失败" && !QFileInfo::exists(output), "Truncated input accepted");
            QTextStream(stdout) << "PASS rejected truncated source" << Qt::endl;
            continue;
        }
        check(status == "已完成" && result["log"].toString().contains("已完整解码 250 帧"),
              name + " " + result["message"].toString() + " " + result["log"].toString());
        const auto times = packetTimes(output);
        verify(output, true);
        if (name == "continuous")
            check(times[125] - times[0] == 5100000, "Lost continuous 5.100 s segment timeline");
        if (name == "rounded") check(times == reference, "Rounded input timestamps changed");
        QTextStream(stdout) << "PASS " << name << " 250 unique timestamps and full decode" << Qt::endl;
    }
    check(out.entryList({"*.mp4"}, QDir::Files).size() == 3, "Unexpected MP4 files");
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    try {
        check(app.arguments().size() == 2, "Usage: flv_release.exe <absolute-packaged-exe>");
        test(app.arguments().at(1));
        return 0;
    } catch (const std::exception &error) {
        QTextStream(stderr) << "FAIL " << QString::fromUtf8(error.what()) << Qt::endl;
        return 1;
    }
}
