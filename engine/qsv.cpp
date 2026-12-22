#include "qsv.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringTokenizer>
#include <QtEndian>
#include <zlib.h>

#include <algorithm>
#include <array>

namespace qsv {
namespace {
using Path = std::filesystem::path;
using Progress = std::function<bool(int)>;
constexpr int prefixSize = 1024;
constexpr int maxMetadata = 16 * 1024 * 1024;
constexpr qint64 previewSize = 4 * 1024 * 1024;
constexpr int chunkSize = 1024 * 1024;

struct Part {
    qint64 offset;
    qint64 size;
};

// Some v2 clients set independentaudio for a download whose TS segments
// already carry audio. Do not infer that layout from a missing index alone:
// a truncated independent track must never silently change the selected audio.
bool embeddedAudioLayout(int version, const QJsonObject& meta,
                         const std::vector<Part>& parts, qint64 end, qint64 length) {
    if (version != 2 || parts.empty() || end != length)
        return false;
    const auto descriptor = meta.value("ad");
    const auto id = meta.value("avid");
    if (!descriptor.isObject() || !descriptor.toObject().isEmpty() ||
        !id.isString() || !id.toString().isEmpty())
        return false;
    const auto sizes = meta.value("vd").toObject().value("seg").toObject().value("size").toArray();
    if (sizes.size() != static_cast<qsizetype>(parts.size()))
        return false;
    for (qsizetype i = 0; i < sizes.size(); ++i) {
        const auto value = sizes.at(i);
        const auto size = value.isString() ? value.toString().toLongLong() : value.toInteger();
        if (size != parts[static_cast<size_t>(i)].size)
            return false;
    }
    return true;
}

// QSV v1 uses one little-endian mask per complete word. QSV v2 retains
// this representation for the descriptive JSON block.
void unmask(QByteArray& data) {
    for (qsizetype i = 0; i + 4 <= data.size(); i += 4) {
        auto* p = data.data() + i;
        qToLittleEndian(qFromLittleEndian<quint32>(p) ^ 0x62677079u, p);
    }
}

// A v2 index or segment prefix is permuted independently. Reconstruct
// the permutation backwards, then restore the prefix in forward order.
void restore(char* bytes, int len) {
    std::array<quint16, prefixSize> positions;
    auto* data = reinterpret_cast<quint8*>(bytes);
    quint32 state = 0x62677079u;
    for (int n = len - 1; n > 0; --n) {
        positions[n] = static_cast<quint16>(state % n);
        state = ((state << 1) | (state >> 31)) ^ data[n];
    }
    for (int n = 1; n < len; ++n) {
        auto& slot = data[positions[n]];
        std::swap(data[n], slot);
        slot ^= data[n] ^ 0xffu;
    }
}

std::string mediaType(const QByteArray& data) {
    if (data.size() > 376 && data[0] == 0x47 && data[188] == 0x47 && data[376] == 0x47)
        return "ts";
    if (data.size() >= 12 && QByteArrayView(data).sliced(4, 4) == "ftyp")
        return "mp4";
    if (data.startsWith("FLV\x01"))
        return "flv";
    return {};
}

QByteArray expandHeader(const QByteArray& compressed) {
    // Gzip ISIZE is only a hint. Bound both allocation and the inflate output.
    if (compressed.size() < 18)
        throw std::runtime_error("独立音轨头部不完整");
    auto size = qFromLittleEndian<quint32>(compressed.constData() + compressed.size() - 4);
    if (!size || size > maxMetadata)
        throw std::runtime_error("独立音轨头部大小异常");
    QByteArray result(size, Qt::Uninitialized);
    z_stream z{};
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(compressed.constData()));
    z.avail_in = static_cast<uInt>(compressed.size());
    z.next_out = reinterpret_cast<Bytef*>(result.data());
    z.avail_out = size;
    if (inflateInit2(&z, MAX_WBITS + 16) != Z_OK)
        throw std::runtime_error("无法启动音频头解压");
    const int rc = inflate(&z, Z_FINISH);
    inflateEnd(&z);
    if (rc != Z_STREAM_END || z.total_out != size || z.avail_in != 0 || mediaType(result) != "mp4")
        throw std::runtime_error("独立音轨头部损坏或格式不受支持");
    return result;
}

class Reader {
    QFile source;
    std::vector<Part> parts;
    Part audio{0, 0};
    qint64 audioHeader = 0;

    QByteArray readAt(qint64 offset, qint64 size) {
        if (offset < 0 || size < 0 || !source.seek(offset))
            throw std::runtime_error("无法定位 QSV 分段，请检查文件是否完整");
        QByteArray data = source.read(size);
        if (data.size() != size)
            throw std::runtime_error("无法完整读取源文件，请检查下载状态");
        return data;
    }

    QByteArray prefix(const Part& part) {
        auto bytes = readAt(part.offset, prefixSize);
        if (info.version == 1)
            unmask(bytes);
        else
            restore(bytes.data(), prefixSize);
        return bytes;
    }

    void parseMetadata(const QByteArray& header, qint64 audioStart) {
        const auto offset = qFromLittleEndian<quint64>(header.constData() + 74);
        const auto size = qFromLittleEndian<quint32>(header.constData() + 82);
        const auto length = static_cast<quint64>(source.size());
        if (!size || size > maxMetadata || offset > length || size > length - offset)
            return;
        auto bytes = readAt(static_cast<qint64>(offset), size);
        unmask(bytes);
        if (!bytes.startsWith("QYVI") || bytes.size() < 10)
            return; // Old QSV may contain an XML block instead.
        auto json = bytes.mid(8);
        while (json.endsWith('\0'))
            json.chop(1);
        const auto doc = QJsonDocument::fromJson(json);
        const auto meta = doc.object().value("qsv_info").toObject();
        const auto playlist = meta.value("m3u8").toString();
        // Embedded URLs are never opened. Use only the advertised durations.
        for (auto line : QStringTokenizer{playlist, QChar('\n')}) {
            if (line.startsWith(u"#EXTINF:")) {
                const auto field = line.mid(8);
                const auto comma = field.indexOf(u',');
                const auto duration = (comma < 0 ? field : field.left(comma)).toDouble();
                if (duration > 0 && duration < 86400)
                    info.durationSeconds += duration;
            } else if (line.startsWith(u"#EXT-X-KEY:METHOD=") &&
                       !line.startsWith(u"#EXT-X-KEY:METHOD=NONE")) {
                throw std::runtime_error("该片源包含受保护的媒体流，请使用原播放器");
            }
        }
        if (!meta.value("independentaudio").toBool())
            return;
        const auto sizes = meta.value("ad").toObject().value("seg").toObject()
                               .value("size").toArray();
        if (sizes.isEmpty()) {
            if (embeddedAudioLayout(info.version, meta, parts, audioStart, source.size())) {
                info.requireEmbeddedAudio = true;
                return;
            }
            throw std::runtime_error("缺少独立音轨索引，请检查文件是否完整");
        }
        audio.offset = audioStart;
        for (const auto& value : sizes) {
            const auto size = value.isString() ? value.toString().toLongLong() : value.toInteger();
            if (size <= 0 || size > source.size() - audioStart - audio.size)
                throw std::runtime_error("独立音轨不完整，请检查下载状态");
            if (!audio.size)
                audioHeader = size;
            audio.size += size;
        }
        info.bytes += audio.size;
    }

public:
    Info info;

    explicit Reader(const Path& path) : source(path) {
        if (!source.open(QIODevice::ReadOnly))
            throw std::runtime_error("无法打开源文件，请检查路径和读取权限");
        const auto head = source.read(prefixSize);
        if (!head.startsWith("QIYI VIDEO")) {
            info.format = mediaType(head);
            if (info.format.empty())
                throw std::runtime_error("无法识别文件格式，请选择完整的 QSV 文件");
            info.files.push_back(path);
            info.bytes = source.size();
            return;
        }
        if (head.size() < 90)
            throw std::runtime_error("QSV 文件头不完整");
        const auto version = qFromLittleEndian<quint32>(head.constData() + 10);
        if (version != 1 && version != 2)
            throw std::runtime_error("暂不支持此 QSV 版本");
        info.version = static_cast<int>(version);
        const auto count = qFromLittleEndian<quint32>(head.constData() + 86);
        if (!count || count > 65535)
            throw std::runtime_error("QSV 分段数量异常");
        const qint64 firstIndex = 90 + (count + 7) / 8;
        auto entries = readAt(firstIndex, 28 * count);
        const auto length = static_cast<quint64>(source.size());
        parts.reserve(count);
        for (quint32 i = 0; i < count; ++i) {
            auto* entry = entries.data() + 28 * i;
            if (version == 2)
                restore(entry, 28);
            const auto pos = qFromLittleEndian<quint64>(entry + 16);
            const auto size = qFromLittleEndian<quint32>(entry + 24);
            if (pos < static_cast<quint64>(firstIndex + entries.size()) ||
                pos > length || size < prefixSize || size > length - pos)
                throw std::runtime_error("QSV 分段缺失或索引损坏，请检查下载状态");
            parts.push_back({static_cast<qint64>(pos), size});
            info.bytes += size;
        }
        // Index order is playback order. Check physical overlaps independently.
        auto physical = parts;
        std::sort(physical.begin(), physical.end(),
                  [](const Part& a, const Part& b) { return a.offset < b.offset; });
        qint64 end = 0;
        for (const auto& part : physical) {
            if (part.offset < end)
                throw std::runtime_error("QSV 分段索引重叠");
            end = part.offset + part.size;
        }
        parseMetadata(head, end);
        info.format = mediaType(prefix(parts.front()));
        if (info.format.empty())
            throw std::runtime_error("QSV 内的媒体格式无法识别，可能受保护或已损坏");
    }

    Info extract(const Path& dir, bool sample, const Progress& progress) {
        quint64 done = 0;
        auto advance = [&](qint64 count) {
            done += count;
            if (progress && !progress(static_cast<int>(100 * done / info.bytes)))
                throw Cancelled();
        };
        if (!info.version) {
            advance(info.bytes);
            return info;
        }
        advance(0);
        QFile out;
        auto finish = [&]() {
            if (!out.isOpen())
                return;
            if (!out.flush())
                throw std::runtime_error("无法写完临时文件，请检查剩余磁盘空间");
            out.close();
        };
        auto create = [&](const Path& path) {
            finish();
            out.setFileName(path);
            if (!out.open(QIODevice::WriteOnly | QIODevice::NewOnly))
                throw std::runtime_error("无法创建临时文件，请检查目录权限和可用空间");
        };
        auto write = [&](const QByteArray& bytes) {
            if (out.write(bytes) != bytes.size())
                throw std::runtime_error("写入临时文件失败，请检查剩余磁盘空间");
        };
        auto copy = [&](qint64 remaining) {
            while (remaining > 0) {
                const auto count = std::min<qint64>(chunkSize, remaining);
                auto bytes = source.read(count);
                if (bytes.size() != count)
                    throw std::runtime_error("源文件读取中断，文件可能已更改");
                write(bytes);
                advance(count);
                remaining -= count;
            }
        };
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto& part = parts[i];
            auto start = prefix(part);
            if (mediaType(start) != info.format)
                throw std::runtime_error("视频分段格式不一致或分段已损坏");
            if (!i || info.format != "ts") {
                std::string name = sample ? "preview" : "part" + std::to_string(i);
                info.files.push_back(dir / (name + "." + info.format));
                create(info.files.back());
            }
            write(start);
            advance(prefixSize);
            qint64 size = part.size;
            if (sample && size > previewSize)
                size = info.format == "ts" ? previewSize / 188 * 188 : previewSize;
            copy(size - prefixSize);
            if (sample)
                break;
        }
        if (!sample && audio.size) {
            info.audio = dir / "audio.m4a";
            create(info.audio);
            if (readAt(audio.offset, 2) == QByteArray::fromHex("1f8b")) {
                if (audioHeader > maxMetadata)
                    throw std::runtime_error("独立音轨头部过大");
                write(expandHeader(readAt(audio.offset, audioHeader)));
                advance(audioHeader);
                copy(audio.size - audioHeader);
            } else {
                if (mediaType(readAt(audio.offset, 12)) != "mp4")
                    throw std::runtime_error("独立音轨格式不受支持");
                if (!source.seek(audio.offset))
                    throw std::runtime_error("无法定位独立音轨");
                copy(audio.size);
            }
        }
        finish();
        return info;
    }
};
} // namespace

Info inspect(const Path& input) {
    return Reader(input).info;
}

Info preview(const Path& input, const Path& outputDir) {
    return Reader(input).extract(outputDir, true, {});
}

Info unpack(const Path& input, const Path& outputDir, Progress progress) {
    return Reader(input).extract(outputDir, false, progress);
}
} // namespace qsv
