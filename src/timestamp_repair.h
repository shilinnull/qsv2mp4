#pragma once
#include <QByteArray>
#include <QHash>
#include <QList>
#include <QRegularExpression>
#include <QString>

// Only consume ffprobe output from our own temporary MP4. Match actual
// presentation order to demux packet indices by byte offset, not by PTS
// (the bad values may occur more than once) or by decode order (B-frames).
class TimestampRepair {
    struct Frame { qint64 pts, dts; int index; };
    QHash<qint64, Frame> pending;
    QList<Frame> frames;
    const qint64 scale;
    qint64 lastDts = 0;
    int count = 0;
    bool valid = true;
public:
    explicit TimestampRepair(qint64 ticksPerSecond) : scale(ticksPerSecond) {}

    static bool onlyClockErrors(const QString &text) {
        static const QRegularExpression error(
            R"(^\[null @ (?:0x)?[0-9a-fA-F]+\] Application provided invalid, non monotonically increasing dts to muxer in stream 0: -?\d+ >= -?\d+$)");
        const auto lines = text.split('\n', Qt::SkipEmptyParts);
        if (lines.isEmpty() || lines.size() > 16) return false;
        for (const auto &line : lines)
            if (!error.match(line.trimmed()).hasMatch()) return false;
        return true;
    }

    void add(const QByteArray &line) {
        if (!valid) return;
        const bool packet = line.startsWith("packet|");
        if (!packet && !line.startsWith("frame|")) return;
        bool hasPts = false, hasDts = false, hasPos = false;
        qint64 pts = 0, dts = 0, pos = 0;
        for (const auto &field : line.split('|')) {
            if (field.startsWith("pts=")) pts = field.mid(4).toLongLong(&hasPts);
            if (field.startsWith("dts=")) dts = field.mid(4).toLongLong(&hasDts);
            if (field.startsWith(packet ? "pos=" : "pkt_pos="))
                pos = field.mid(packet ? 4 : 8).toLongLong(&hasPos);
        }
        constexpr qint64 limit = qint64(1) << 52;
        if (!hasPos || !hasPts || pos < 0 || pts < -limit || pts > limit) {
            valid = false;
            return;
        }
        if (packet) {
            if (!hasDts || dts < -limit || dts > pts || (count && dts <= lastDts) ||
                pending.contains(pos) || pending.size() >= 512 || count >= 1000000) {
                valid = false;
                return;
            }
            lastDts = dts;
            pending.insert(pos, {pts, dts, count++});
        } else {
            auto match = pending.find(pos);
            if (match == pending.end() || match->pts != pts) {
                valid = false;
                return;
            }
            frames.append(*match);
            pending.erase(match);
        }
    }

    QString filter(qint64 expected) const {
        if (!valid || !pending.isEmpty() || count != expected || frames.size() != count ||
            scale < 1 || scale > 1000000000) return {};
        // Interpolate only a short run between two stable presentation
        // times. Leave every strictly increasing interval, including VFR,
        // alone. Never fabricate a missing end, flatten a reset or move DTS.
        int changes = 0;
        QString expr = "PTS";
        for (int i = 1; i < count; ++i) {
            const qint64 left = frames[i - 1].pts;
            if (frames[i].pts > left) continue;
            int right = i;
            while (right < count && (frames[right].pts <= left ||
                   (right + 1 < count && frames[right + 1].pts <= frames[right].pts))) {
                if (right - i >= 4 || qAbs(frames[right].pts - left) * 4 > scale) return {};
                ++right;
            }
            if (right == count || changes + right - i > 16) return {};
            const qint64 span = frames[right].pts - left;
            const int intervals = right - i + 1;
            if (span < intervals || span * 4 > scale) return {};
            for (int j = i; j < right; ++j) {
                const qint64 pts = left + (span * (j - i + 1) + intervals / 2) / intervals;
                if (pts < frames[j].dts || qAbs(pts - frames[j].pts) * 4 > scale) return {};
                expr = QString("if(eq(N,%1),%2,%3)").arg(frames[j].index).arg(pts).arg(expr);
                ++changes;
            }
            i = right;
        }
        return changes ? "setts=pts='" + expr + "'" : QString();
    }
};
