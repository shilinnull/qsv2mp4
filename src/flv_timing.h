#pragma once

#include <QFile>
#include <QList>
#include <QtEndian>
#include <filesystem>
#include <vector>

// Some segmented FLV files retain a common clock but each onMetaData tag
// advertises a rounded, local duration. Let concat use the true start-to-start
// intervals when both audio and video independently confirm that clock.
namespace flv_timing {
struct Span {
    qint64 firstVideo = -1, firstDts = -1, firstAudio = -1;
    qint64 lastVideo = -1, lastDts = -1, lastAudio = -1, end = -1;
    qint64 start() const { return qMin(firstVideo, firstAudio); }
};

inline bool readSpan(const std::filesystem::path &path, Span &span) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    const auto length = file.size();
    if (file.read(13) != QByteArray::fromHex("464c5601050000000900000000")) return false;
    auto u24 = [](const uchar *p) { return qFromBigEndian<quint32>(p) >> 8; };
    struct Tag {
        qint64 dts, pts, next;
        bool audio, video, key;
    };
    auto tagAt = [&](qint64 pos, Tag &tag) {
        uchar buf[16];
        if (pos < 13 || length - pos < 16 || !file.seek(pos) ||
            file.read(reinterpret_cast<char *>(buf), 16) != 16)
            return false;
        const qint64 size = u24(buf + 1);
        tag.next = pos + 15 + size;
        if (tag.next > length || size < 2) return false;
        tag.dts = u24(buf + 4) + (qint64(buf[7]) << 24);
        tag.audio = buf[0] == 8 && buf[11] >> 4 == 10 && buf[12] == 1; // AAC
        tag.video = buf[0] == 9 && size >= 5 && (buf[11] & 15) == 7 && buf[12] == 1; // AVC
        tag.key = (buf[11] >> 4) == 1;
        // FLV encodes the composition-time offset as a signed 24-bit number.
        qint64 offset = (quint32(buf[13]) << 16) | (quint32(buf[14]) << 8) | buf[15];
        if (offset >= 0x800000) offset -= 0x1000000;
        tag.pts = tag.dts + (tag.video ? offset : 0);
        return tag.pts >= 0;
    };
    qint64 pos = 13;
    for (int i = 0; i < 64 && span.start() < 0; ++i) {
        Tag tag;
        if (!tagAt(pos, tag)) return false;
        if (tag.video && span.firstVideo < 0) {
            if (!tag.key) return false;
            span.firstDts = tag.dts;
            span.firstVideo = tag.pts;
        }
        if (tag.audio && span.firstAudio < 0) span.firstAudio = tag.pts;
        pos = tag.next;
    }
    if (span.start() < 0 || qAbs(span.firstVideo - span.firstAudio) > 500) return false;
    // Traverse a bounded tail via PreviousTagSize. With B frames, the final
    // presentation timestamp need not be the last packet in decode order.
    pos = length;
    int videos = 0, audios = 0;
    qint64 videoStep = 0, audioStep = 0;
    for (int i = 0; i < 96 && (videos < 12 || audios < 2); ++i) {
        uchar footer[4];
        if (pos < 17 || !file.seek(pos - 4) ||
            file.read(reinterpret_cast<char *>(footer), 4) != 4) return false;
        const qint64 prev = pos - 4 - qFromBigEndian<quint32>(footer);
        Tag tag;
        if (!tagAt(prev, tag) || tag.next != pos) return false;
        if (tag.video) {
            if (!videos) span.lastDts = tag.dts;
            if (videos == 1) videoStep = span.lastDts - tag.dts;
            span.lastVideo = qMax(span.lastVideo, tag.pts);
            ++videos;
        }
        if (tag.audio) {
            if (!audios) span.lastAudio = tag.pts;
            if (audios == 1) audioStep = span.lastAudio - tag.pts;
            ++audios;
        }
        pos = prev;
    }
    if (videoStep <= 0 || videoStep > 150 || audioStep <= 0 || audioStep > 100 ||
        span.lastVideo <= span.firstVideo || span.lastAudio <= span.firstAudio ||
        qAbs(span.lastAudio - span.lastVideo) > 500)
        return false;
    span.end = qMax(span.lastVideo + videoStep, span.lastAudio + audioStep);
    return true;
}
} // namespace flv_timing

inline QList<qint64> flvDurationsMs(const std::vector<std::filesystem::path> &files) {
    if (files.size() < 2 || files.size() > 1024) return {};
    QList<qint64> durations;
    flv_timing::Span previous;
    for (const auto &file : files) {
        flv_timing::Span current;
        if (!flv_timing::readSpan(file, current)) return {};
        if (previous.start() >= 0) {
            auto follows = [](qint64 next, qint64 last) {
                return next > last && next - last <= 500;
            };
            if (!follows(current.firstDts, previous.lastDts) ||
                !follows(current.firstVideo, previous.lastVideo) ||
                !follows(current.firstAudio, previous.lastAudio)) return {};
            durations << current.start() - previous.start();
        }
        previous = current;
    }
    // The last duration supplies a duration estimate to ffprobe. No in/out
    // point or trimming is specified, so every packet is still read.
    durations << previous.end - previous.start();
    return durations;
}
