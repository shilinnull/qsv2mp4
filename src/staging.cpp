#include "staging.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QThread>
#include <QtCore/qt_windows.h>
#include <winioctl.h>
#include <io.h>
#include <algorithm>
#include <limits>
#include <mutex>
#include <stdexcept>

namespace {
constexpr qint64 MiB = 1024 * 1024;
constexpr qint64 destinationReserve = 64 * MiB;
constexpr qint64 tempReserve = 2048 * MiB;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toUtf8().constData());
}

std::wstring nativePath(const QString &path) {
    QString full = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath());
    if (full.startsWith("\\\\?\\")) return full.toStdWString();
    if (full.startsWith("\\\\")) return ("\\\\?\\UNC\\" + full.mid(2)).toStdWString();
    return ("\\\\?\\" + full).toStdWString();
}

struct Volume {
    QString root; // Free space and reservations refer to a volume.
    QString lane; // Seek pressure refers to a physical device. Empty = SSD.
    bool local = false;
};

Volume describe(const QString &directory) {
    const QStorageInfo disk(directory);
    QString root = QDir::toNativeSeparators(disk.rootPath());
    if (root.isEmpty()) root = QDir::toNativeSeparators(QDir(directory).rootPath());
    if (!root.endsWith('\\')) root += '\\';
    Volume v{root.toCaseFolded(), root.toCaseFolded(), false};
    const auto mount = root.toStdWString();
    v.local = GetDriveTypeW(mount.c_str()) == DRIVE_FIXED;
    if (!v.local) return v;
    wchar_t guid[MAX_PATH] = {};
    QString device;
    if (GetVolumeNameForVolumeMountPointW(mount.c_str(), guid, MAX_PATH)) {
        device = QString::fromWCharArray(guid).chopped(1);
    } else if (root.size() == 3) {
        device = "\\\\.\\" + root.left(2);
    }
    const auto path = device.toStdWString();
    HANDLE volume = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    // If the driver hides the hardware type, keep parallelism on the system
    // volume. Treat an unknown external destination conservatively.
    bool slow = root.left(2).compare(qEnvironmentVariable("SystemDrive", "C:"), Qt::CaseInsensitive) != 0;
    if (volume != INVALID_HANDLE_VALUE) {
        DWORD n = 0;
        STORAGE_DEVICE_NUMBER number{};
        if (DeviceIoControl(volume, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0, &number, sizeof(number),
                            &n, nullptr) && number.DeviceNumber != DWORD(-1))
            v.lane = QString("disk-%1").arg(number.DeviceNumber);
        STORAGE_PROPERTY_QUERY query{};
        query.QueryType = PropertyStandardQuery;
        query.PropertyId = StorageDeviceSeekPenaltyProperty;
        DEVICE_SEEK_PENALTY_DESCRIPTOR penalty{};
        if (DeviceIoControl(volume, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &penalty,
                            sizeof(penalty), &n, nullptr) && n >= sizeof(penalty))
            slow = penalty.IncursSeekPenalty != FALSE;
        query.PropertyId = StorageDeviceProperty;
        STORAGE_DEVICE_DESCRIPTOR deviceInfo{};
        if (DeviceIoControl(volume, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), &deviceInfo,
                            sizeof(deviceInfo), &n, nullptr) &&
            n >= offsetof(STORAGE_DEVICE_DESCRIPTOR, BusType) + sizeof(deviceInfo.BusType)) {
            // Several SATA/USB bridges incorrectly advertise no seek penalty.
            if (deviceInfo.BusType == BusTypeUsb) slow = true;
            if (deviceInfo.BusType == BusTypeNvme) slow = false;
        }
        CloseHandle(volume);
    }
    if (!slow) v.lane.clear();
    return v;
}

qint64 available(const Volume &v) {
    ULARGE_INTEGER free{};
    if (!GetDiskFreeSpaceExW(v.root.toStdWString().c_str(), &free, nullptr, nullptr))
        fail("无法读取磁盘空间，请检查磁盘连接和访问权限。");
    return static_cast<qint64>(free.QuadPart);
}

struct Request {
    QSet<QString> lanes;
};
struct Pool {
    std::mutex mutex;
    QHash<QString, qint64> reservations;
    QSet<QString> busy;
    QList<Request *> waiting;
};
Pool &pool() {
    static Pool shared;
    return shared;
}

void publish(const QString &path, const QString &target) {
    if (MoveFileExW(nativePath(path).c_str(), nativePath(target).c_str(), MOVEFILE_WRITE_THROUGH))
        return;
    const auto err = GetLastError();
    if (err == ERROR_FILE_EXISTS || err == ERROR_ALREADY_EXISTS || QFileInfo::exists(target))
        fail("目标文件已存在，请更改文件名后重试。");
    if (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL)
        fail("目标磁盘空间不足，请清理后重试。");
    fail(QString("无法保存 MP4，请检查目标目录权限及文件占用情况（Windows %1）。").arg(err));
}
} // namespace

struct Staging::State {
    QString target;
    Volume input, output, temp;
    Checkpoint check;
    Paused paused;
    bool buffered = false;
    QHash<QString, qint64> reserved;
    std::unique_ptr<QTemporaryDir> work;
    Request request;
    bool acquired = false;

    ~State() {
        work.reset(); // Reclaim disk space before returning the reservation.
        release();
        auto &p = pool();
        std::lock_guard<std::mutex> lock(p.mutex);
        for (auto it = reserved.cbegin(); it != reserved.cend(); ++it)
            p.reservations[it.key()] -= it.value();
    }

    // No callback, filesystem I/O or pause wait runs under the shared mutex.
    // Reserve both volumes as a single operation to avoid lock inversion.
    void plan(qint64 size) {
        if (size <= 0 || size > (std::numeric_limits<qint64>::max() - tempReserve) / 3)
            fail("源文件大小异常，无法分配临时空间。");
        const qint64 cacheBytes = size * 2 + destinationReserve;
        const qint64 finalBytes = size + destinationReserve;
        const bool candidate = output.root != temp.root && !output.lane.isEmpty() &&
                               temp.local && temp.lane.isEmpty();
        for (;;) {
            check();
            const auto outFree = available(output);
            const auto tmpFree = candidate ? available(temp) : 0;
            {
                auto &p = pool();
                std::lock_guard<std::mutex> lock(p.mutex);
                const auto outHeld = p.reservations.value(output.root);
                const auto tmpHeld = p.reservations.value(temp.root);
                buffered = candidate && tmpFree - tmpHeld >= cacheBytes + tempReserve;
                const bool canWaitForTemp = candidate && !buffered && tmpHeld > 0;
                const auto outBytes = buffered ? finalBytes : cacheBytes;
                if (!canWaitForTemp && outFree - outHeld >= outBytes) {
                    reserved[output.root] = outBytes;
                    if (buffered) reserved[temp.root] = cacheBytes;
                    for (auto it = reserved.cbegin(); it != reserved.cend(); ++it)
                        p.reservations[it.key()] += it.value();
                    return;
                }
                if (!canWaitForTemp && !outHeld)
                    fail("目标磁盘空间不足，请释放空间或更改输出目录。");
            }
            QThread::msleep(180);
        }
    }

    void release() {
        if (request.lanes.isEmpty()) return;
        auto &p = pool();
        std::lock_guard<std::mutex> lock(p.mutex);
        p.waiting.removeOne(&request);
        if (acquired) p.busy.subtract(request.lanes);
        acquired = false;
        request.lanes.clear();
    }

    void acquire(QSet<QString> lanes) {
        lanes.remove(QString());
        if (acquired && lanes == request.lanes) return;
        release();
        if (lanes.isEmpty()) return;
        for (;;) {
            if (paused && paused()) release();
            check();
            {
                auto &p = pool();
                std::lock_guard<std::mutex> lock(p.mutex);
                if (request.lanes.isEmpty()) {
                    request.lanes = lanes;
                    p.waiting.append(&request);
                }
                bool wait = p.busy.intersects(lanes);
                for (auto *prior : std::as_const(p.waiting)) {
                    if (prior == &request) break;
                    if (prior->lanes.intersects(lanes)) wait = true;
                }
                if (!wait) {
                    p.waiting.removeOne(&request);
                    p.busy.unite(lanes);
                    acquired = true;
                    return;
                }
            }
            QThread::msleep(80);
        }
    }

    void poll() {
        if (acquired && paused && paused()) {
            const auto lanes = request.lanes;
            release();
            check();
            acquire(lanes);
        } else {
            check();
        }
    }
};

Staging::Staging(const QString &source, const QString &target, qint64 inputSize, Checkpoint check,
                 Paused paused)
    : d(std::make_unique<State>()) {
    d->target = QFileInfo(target).absoluteFilePath();
    d->check = std::move(check);
    d->paused = std::move(paused);
    QString directory = QFileInfo(d->target).absolutePath();
    const QString temp = QDir::tempPath();
    d->input = describe(QFileInfo(source).absolutePath());
    d->output = describe(directory);
    d->temp = describe(temp);
#ifdef LIGHTQSV_STAGING_TEST
    // Exercise cross-volume copy and disk scheduling on a single test volume.
    if (qEnvironmentVariableIsSet("LIGHTQSV_EMULATE_EXTERNAL")) {
        d->input.lane = d->output.lane = "mock-hdd";
        d->temp.lane.clear();
        d->temp.local = true;
        d->output.root = d->output.root.toUpper();
        d->temp.root = d->temp.root.toLower();
    }
#endif
    d->plan(inputSize);
    if (d->buffered) directory = temp;
    d->acquire({d->input.lane, d->buffered ? QString() : d->output.lane});
    d->work = std::make_unique<QTemporaryDir>(QDir(directory).filePath(".qsvjob-XXXXXX"));
    if (!d->work->isValid()) fail("无法创建临时目录。" + d->work->errorString());
}

Staging::~Staging() = default;
QString Staging::path() const { return d->work->path(); }
QString Staging::filePath(const QString &name) const { return d->work->filePath(name); }
bool Staging::accelerated() const { return d->buffered; }

void Staging::checkpoint() { d->poll(); }

void Staging::inputComplete(bool extracted) {
    if (extracted) d->acquire({d->buffered ? QString() : d->output.lane});
}

void Staging::commit(const QString &staged, const Progress &progress) {
    const QFileInfo file(staged);
    if (!file.isFile() || file.isSymLink() || file.size() <= 0 ||
        file.absolutePath() != QFileInfo(path()).absoluteFilePath())
        fail("待提交的临时视频无效。");
    d->acquire({d->output.lane});
    d->poll();
    if (QFileInfo::exists(d->target)) fail("目标文件已存在，请更改文件名后重试。");
    if (!d->buffered) {
        publish(staged, d->target);
        return;
    }
    // Never hand a cross-volume path to MoveFileEx. Copy to a private
    // sibling, flush and verify its contents, then use a same-volume rename.
    const qint64 expected = file.size();
    if (available(d->output) < expected + destinationReserve)
        fail("目标磁盘空间不足，无法写回已校验的视频。");
    QTemporaryDir partial(QFileInfo(d->target).absolutePath() + "/.qsvjob-XXXXXX");
    if (!partial.isValid()) fail("无法在目标磁盘上创建临时目录。" + partial.errorString());
    const QString onDisk = partial.filePath("copy.mp4");
    QFile src(staged), dst(onDisk);
    if (!src.open(QIODevice::ReadOnly) || !dst.open(QIODevice::WriteOnly | QIODevice::NewOnly))
        fail("无法打开临时视频或写入目标目录。");
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray chunk(4 * MiB, Qt::Uninitialized);
    qint64 done = 0;
    auto readChunk = [&](QFile &f) {
        const qint64 n = std::min<qint64>(chunk.size(), expected - done);
        if (f.read(chunk.data(), n) != n) fail("读取临时成品不完整，请检查磁盘连接。");
        hash.addData(QByteArrayView(chunk.constData(), n));
        done += n;
        return n;
    };
    const auto writeError = [&] {
        if (dst.error() == QFileDevice::ResourceError || available(d->output) < destinationReserve)
            fail("目标磁盘空间不足，写入已取消。");
        fail("目标写入失败，请检查磁盘连接和目录权限。" + dst.errorString());
    };
    while (done < expected) {
        d->poll();
        const auto n = readChunk(src);
        if (dst.write(chunk.constData(), n) != n) writeError();
        if (progress) progress(0.8 * done / expected);
    }
    if (!dst.flush() || !FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(dst.handle()))))
        writeError();
    src.close();
    dst.close();
    const QByteArray original = hash.result();
    hash.reset();
    if (!dst.open(QIODevice::ReadOnly) || dst.size() != expected)
        fail("写回后的文件大小不一致，已放弃提交。");
    done = 0;
    while (done < expected) {
        d->poll();
        readChunk(dst);
        if (progress) progress(0.8 + 0.2 * done / expected);
    }
    dst.close();
    if (hash.result() != original)
        fail("写回后的文件校验失败，请检查磁盘状态。");
    d->poll();
    publish(onDisk, d->target);
}
