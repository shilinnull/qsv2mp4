#include "timestamp_repair.h"
#include <QTextStream>
#include <stdexcept>

static void expect(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

static QString plan(QList<qint64> display, qint64 dtsOffset = 120) {
    TimestampRepair track(1000);
    for (int i = 0; i < display.size(); ++i) {
        const auto pos = QByteArray::number(i * 1024 + 1);
        const auto pts = QByteArray::number(display[i]);
        track.add("packet|pts=" + pts + "|dts=" + QByteArray::number(i*40 - dtsOffset) + "|pos=" + pos);
        track.add("frame|pts=" + pts + "|pkt_pos=" + pos);
    }
    return track.filter(display.size());
}

int main() try {
    expect(TimestampRepair::onlyClockErrors("[null @ 0x123] Application provided invalid, non monotonically increasing dts to muxer in stream 0: 4 >= 4"), "missed video clock diagnostic");
    expect(!TimestampRepair::onlyClockErrors("[null @ 0x123] Application provided invalid, non monotonically increasing dts to muxer in stream 0: 4 >= 4\n[hevc] damaged frame"), "ignored corrupt video");
    expect(!TimestampRepair::onlyClockErrors("[null @ 0x123] Application provided invalid, non monotonically increasing dts to muxer in stream 1: 4 >= 4"), "accepted an audio error");
    expect(plan({0,40,80,120,120,200,240}).contains("eq(N,4),160,"), "duplicate");
    expect(plan({0,40,80,120,80,200,240}).contains("eq(N,4),160,"), "backwards");
    expect(plan({0,40,80,120,160,173,240}).isEmpty(), "valid VFR");
    expect(plan({0,40,80,120,80,200,240}, 0).isEmpty(), "invalid source composition offset");
    expect(plan({0,40,80,120,120}).isEmpty(), "no right anchor");
    expect(plan({0,40,80,120,80,800,840}).isEmpty(), "large gap");
    expect(plan({0,40,80,120,160,200,240,280,320,360,400,0,480}).isEmpty(), "clock reset");
    TimestampRepair track(90000);
    // Packet indices are in decode order. Decoded frames arrive in presentation order.
    const qint64 pts[] = {18000, 7200, 10800, 14400, 14400};
    for (int i : {0,1,2,3,4})
        track.add("packet|pts=" + QByteArray::number(pts[i]) + "|dts=" + QByteArray::number(i*3600) +
                  "|pos=" + QByteArray::number(i+1));
    for (int i : {1,2,3,4,0})
        track.add("frame|pts=" + QByteArray::number(pts[i]) + "|pkt_pos=" + QByteArray::number(i+1));
    expect(track.filter(5).contains("eq(N,4),16200,"), "B-frame packet index");
    expect(track.filter(6).isEmpty(), "wrong frame count");
    track.add("frame|pts=18000|pkt_pos=1");
    expect(track.filter(5).isEmpty(), "reused packet");
    QTextStream(stdout) << "PASS timestamp repair, packet order and rejection checks" << Qt::endl;
    return 0;
} catch (const std::exception &e) {
    QTextStream(stderr) << "FAIL " << e.what() << Qt::endl;
    return 1;
}
