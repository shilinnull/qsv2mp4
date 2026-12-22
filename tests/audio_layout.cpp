// Standalone parser regression test. Compile this one translation unit only.
// It includes the implementation to exercise the private layout decision
// without serialising any real download metadata or media into the tests.
#include "../engine/qsv.cpp"
#include <QCoreApplication>
#include <QProcess>
#include <QTemporaryDir>
#include <QTextStream>
#include <iostream>

static void check(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

static void layoutTests() {
    const auto meta = QJsonDocument::fromJson(
        R"({"independentaudio":true,"ad":{},"avid":"","vd":{"seg":{"size":["1128",1504]}}})").object();
    const std::vector<qsv::Part> parts{{250,1128}, {1378,1504}};
    auto matches = [&](QJsonObject values) {
        return qsv::embeddedAudioLayout(2, values, parts, 2882, 2882);
    };
    auto segments = [](const QJsonArray& sizes) {
        return QJsonObject{{"seg", QJsonObject{{"size", sizes}}}};
    };
    auto withSizes = [&](const QJsonArray& sizes) {
        auto copy = meta;
        copy["vd"] = segments(sizes);
        return copy;
    };
    check(matches(meta), "Rejected self-contained layout");
    check(matches(withSizes({"1128", "1504"})), "Rejected string sizes from a v2 download");
    check(matches(withSizes({1128, 1504})), "Rejected integer sizes");
    check(qsv::embeddedAudioLayout(2, withSizes({"2147483648"}), {{250,2147483648LL}},
                                  2147483898LL, 2147483898LL),
          "Truncated a valid single segment or file offset to signed 32 bits");
    check(!qsv::embeddedAudioLayout(1, meta, parts, 2882, 2882), "Accepted wrong version");
    check(!qsv::embeddedAudioLayout(2, withSizes({}), {}, 250, 250), "Accepted two empty indices");
    check(!qsv::embeddedAudioLayout(2, meta, parts, 2882, 2928), "Ignored possible audio tail");
    check(!qsv::embeddedAudioLayout(2, meta, parts, 2882, 2881), "Accepted truncated file");
    check(!qsv::embeddedAudioLayout(2, meta, {{250,1129}, {1379,1503}}, 2882, 2882),
          "Accepted different segment sizes with identical total");
    check(!qsv::embeddedAudioLayout(2, meta, {{250,2632}}, 2882, 2882), "Ignored segment count");
    check(!matches(withSizes({1504,1128})), "Ignored segment order");
    check(!matches(withSizes({1128,1505})), "Skipped last segment validation");
    check(!matches(withSizes({1128,1504.5})), "Rounded fractional segment size");
    check(!matches(withSizes({1128,"1504 bytes"})), "Accepted invalid size text");
    check(!matches(withSizes({1128,QJsonValue::Null})), "Accepted null segment size");
    for (const char* key : {"ad", "vd", "avid"}) {
        auto bad = meta;
        bad.remove(key);
        check(!matches(bad), "Accepted missing metadata");
        bad[key] = QJsonValue::Null;
        check(!matches(bad), "Accepted null metadata");
    }
    auto conflict = meta;
    conflict["avid"] = "selected";
    check(!matches(conflict), "Ignored explicit audio selection");
    conflict = meta;
    conflict["ad"] = QJsonObject{{"seg", QJsonObject{}}};
    check(!matches(conflict), "Ignored malformed independent audio index");
    conflict["ad"] = segments({"4096", "32768"});
    check(!matches(conflict), "Replaced a valid independent audio index with embedded audio");
    conflict["ad"] = QJsonArray{};
    check(!matches(conflict), "Treated an array as an empty audio descriptor");
    conflict = meta;
    conflict["avid"] = 0;
    check(!matches(conflict), "Coerced numeric audio ID to empty text");
    std::cout << "PASS embedded audio layout and rejection checks\n";
}

static void previewSample(const QString &filename, bool expectEmbedded) {
    QTemporaryDir tmp;
    check(tmp.isValid(), "No temporary directory");
    auto info = qsv::preview(filename.toStdWString(), tmp.path().toStdWString());
    check(info.requireEmbeddedAudio == expectEmbedded, "Unexpected audio layout");
    check(info.version == 2 && info.files.size() == 1, "Unexpected preview");
    check(std::filesystem::file_size(info.files[0]) <= 4*1024*1024, "Preview too large");
    if (!expectEmbedded) {
        std::cout << "PASS original indexed audio path\n";
        return;
    }
    QProcess ff;
    ff.start("ffmpeg.exe", QStringList{"-nostdin","-v","error","-threads","1","-protocol_whitelist","file",
        "-i", QString::fromStdWString(info.files[0].wstring()),"-map","0:a:0","-t","3",
        "-ar","8000","-ac","1","-f","s16le","pipe:1"});
    check(ff.waitForFinished(30000) && ff.exitStatus()==QProcess::NormalExit && ff.exitCode()==0,
          "Could not decode embedded audio preview");
    auto pcm = ff.readAllStandardOutput();
    check(pcm.size() > 8000 && pcm.count(char(0)) < pcm.size()*0.99, "Too little audio in preview");
    std::cout << "PASS embedded audio preview, " << pcm.size() << " decoded PCM bytes\n";
}

int main(int argc, char** argv) try {
    QCoreApplication app(argc,argv);
    if (app.arguments().value(1) == "--inspect-list") {
        // Accept one UTF-8 path per line. Report only the parser outcome.
        std::string line;
        while (std::getline(std::cin, line)) {
            const auto path = QString::fromUtf8(line.data(), line.size());
            try {
                const auto info = qsv::inspect(path.toStdWString());
                std::cout << (info.requireEmbeddedAudio ? "embedded" : "other")
                          << " " << info.format << " " << info.durationSeconds << std::endl;
            } catch (const std::exception& e) {
                std::cout << "error " << e.what() << std::endl;
            }
        }
        return 0;
    }
    layoutTests();
    bool embedded=false;
    for (const QString& arg: app.arguments().mid(1)) {
        if (arg == "--embedded") embedded = true;
        else previewSample(arg, embedded);
    }
    return 0;
} catch(const std::exception& exc) {
    std::cerr << exc.what() << '\n';
    return 1;
}
