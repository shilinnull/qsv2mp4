#include "app.h"
#include <QtConcurrent/QtConcurrentRun>
#include <windows.h>
#include <shobjidl.h>

namespace {
QString keyPath(QString path) {
    return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded();
}
QString safeName(QString s) {
    s.replace(QRegularExpression(R"([<>:"/\\|?*\x00-\x1f])"), "_");
    s = s.trimmed().left(180);
    if (!s.isEmpty() && s.back().isHighSurrogate())
        s.chop(1);
    s.remove(QRegularExpression("[. ]+$"));
    if (s.isEmpty())
        s = "视频";
    if (QRegularExpression(R"(^(CON|PRN|AUX|NUL|COM\d|LPT\d)(\.|$))",
                           QRegularExpression::CaseInsensitiveOption)
            .match(s)
            .hasMatch())
        s.prepend('_');
    return s;
}
QString uniquePath(const QString &dir, const QString &name, const QString &extension,
                   QSet<QString> &claimed) {
    QString path = QDir(dir).filePath(name + extension);
    for (int i = 1; QFileInfo::exists(path) || claimed.contains(keyPath(path)); i++)
        path = QDir(dir).filePath(name + QString(" (%1)").arg(i) + extension);
    claimed.insert(keyPath(path));
    return path;
}
QList<ImportFile> discover(QStringList input, bool recursive) {
    QList<ImportFile> files;
    QSet<QString> found;
    auto take = [&](const QFileInfo &f, const QString &rel) {
        if (!f.isFile() || f.suffix().compare("qsv", Qt::CaseInsensitive))
            return;
        QString s = f.canonicalFilePath();
        if (s.isEmpty())
            s = f.absoluteFilePath();
        if (found.contains(keyPath(s)))
            return;
        found.insert(keyPath(s));
        files.append({s, rel, f.size(), f.lastModified().toMSecsSinceEpoch()});
    };
    for (auto &path : input) {
        QFileInfo f(path);
        if (!f.isDir()) {
            take(f, {});
            continue;
        }
        QDir root(f.absoluteFilePath());
        QDirIterator it(root.absolutePath(), QDir::Files | QDir::NoSymLinks,
                        recursive ? QDirIterator::Subdirectories : QDirIterator::NoIteratorFlags);
        while (it.hasNext()) {
            QFileInfo fi(it.next());
            QString rel = root.relativeFilePath(fi.absolutePath());
            take(fi, rel == "." ? "" : rel);
        }
    }
    QCollator sorter;
    sorter.setNumericMode(true);
    sorter.setCaseSensitivity(Qt::CaseInsensitive);
    std::sort(files.begin(), files.end(),
              [&](const ImportFile &a, const ImportFile &b) { return sorter.compare(a.path, b.path) < 0; });
    return files;
}
// The worker receives snapshots, never shared Item instances or SQLite handles.
// File status queries on hundreds of USB or network paths can take seconds.
struct FileStamp {
    QString id, path;
    qint64 bytes, modified;
};
SourceState checkSource(const FileStamp &item) {
    QFileInfo f(item.path);
    if (item.path.isEmpty() || !f.exists())
        return SourceState::Missing;
    if (!f.isFile() || f.isSymLink() || f.size() != item.bytes ||
        f.lastModified().toMSecsSinceEpoch() != item.modified)
        return SourceState::Changed;
    return SourceState::Match;
}
SourceState checkItem(const Entry &t) {
    return checkSource({t->id, t->path, t->bytes, t->modified});
}
using SourceChecks = QHash<QString, SourceState>;
SourceChecks checkSources(const QList<FileStamp> &files) {
    SourceChecks results;
    for (const auto &item : files)
        results.insert(item.id, checkSource(item));
    return results;
}
// An inaccessible path, an offline drive and a missing directory must never
// qualify for removal. Require Windows to report the file itself as absent.
QSet<QString> missingFiles(const QMap<QString, QString> &paths) {
    QSet<QString> matches;
    for (auto it = paths.cbegin(); it != paths.cend(); ++it) {
        QFileInfo file(it.value());
        if (!file.isAbsolute() || file.suffix().compare("qsv", Qt::CaseInsensitive) ||
            !QFileInfo(file.absolutePath()).isDir())
            continue;
        const auto path = QDir::toNativeSeparators(file.absoluteFilePath()).toStdWString();
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetLastError() == ERROR_FILE_NOT_FOUND)
            matches.insert(it.key());
    }
    return matches;
}
QSet<QString> matchingFiles(const QList<FileStamp> &files) {
    QSet<QString> matches;
    for (const auto &item : files) {
        QFileInfo f(item.path);
        if (!item.path.isEmpty() && f.isFile() && f.size() == item.bytes &&
            f.lastModified().toMSecsSinceEpoch() == item.modified)
            matches.insert(item.id);
    }
    return matches;
}
QString signature(const JobOptions &o) {
    QByteArray b;
    QDataStream s(&b, QIODevice::WriteOnly);
    s << o.mode << o.codec << o.resolution << o.preset << o.hardware << o.videoKbps << o.audioKbps << o.fps
      << o.crf << o.faststart;
    // Existing 1.0.0 records all used full decoding. Keep their exact bytes
    // for strict mode and place quick checks in a separate history namespace.
    if (o.quickCheck)
        s << true;
    return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex();
}
} // namespace
void App::restore() {
    db = QSqlDatabase::addDatabase("QSQLITE");
    db.setDatabaseName(base + "/queue.sqlite");
    if (!db.open() ||
        !QSqlQuery(
             "CREATE TABLE IF NOT EXISTS tasks(id TEXT PRIMARY KEY,hist INTEGER,ord INTEGER,payload BLOB)",
             db)
             .isActive()) {
        QMessageBox::critical(this, "保存失败", "无法打开本地任务库。请检查目录权限和剩余空间。\n" + base);
        std::exit(1);
    }
    QSqlQuery("PRAGMA journal_mode=WAL", db);
    QSqlQuery q("SELECT hist,payload FROM tasks ORDER BY hist,ord,rowid", db);
    while (q.next()) {
        auto t = std::make_shared<Item>();
        QDataStream s(q.value(1).toByteArray());
        s.setVersion(QDataStream::Qt_6_5);
        int state;
        s >> t->id >> t->path >> t->relative >> t->target >> t->stage >> t->msg >> t->date >>
            t->fingerprint >> t->log >> t->bytes >> t->outputSize >> t->modified >> t->outputTime >> t->pos >>
            t->applied >> t->meta >> t->progress >> state;
        if (s.status() != QDataStream::Ok || state < 0 || state > Stopped)
            continue;
        t->status = Status(state);
        if (q.value(0).toInt()) {
            history.items.prepend(t);
            continue;
        }
        nextNumber = qMax(nextNumber, t->pos + 1);
        if (t->status == Working || t->status == Paused) {
            t->status = Ready;
            t->progress = 0;
            t->stage = "等待重新开始";
            t->applied = -1;
        }
        queue.items.append(t);
        paths.insert(keyPath(t->path));
    }
}
void App::checkOutputs() {
    QList<FileStamp> files;
    for (const auto &t : std::as_const(queue.items))
        if (t->status == Done)
            files.append({t->id, t->target, t->outputSize, t->outputTime});
    if (files.isEmpty())
        return;
    checkingOutputs = true;
    auto *w = new QFutureWatcher<QSet<QString>>(this);
    connect(w, &QFutureWatcherBase::finished, this, [this, w, files] {
        checkingOutputs = false;
        w->deleteLater();
        if (closing || w->isCanceled())
            return;
        const auto matches = w->result();
        QHash<QString, FileStamp> changed;
        for (const auto &item : files)
            if (!matches.contains(item.id))
                changed.insert(item.id, item);
        if (changed.isEmpty())
            return;
        for (const auto &t : std::as_const(queue.items)) {
            auto old = changed.constFind(t->id);
            if (old == changed.cend() || t->status != Done || t->target != old->path ||
                t->outputSize != old->bytes || t->outputTime != old->modified)
                continue;
            t->status = Failed;
            t->msg = "上次输出已被移动或修改，可重新转换。";
            t->progress = 0;
            queue.updateRow(t);
        }
        updateAll();
    });
    w->setFuture(QtConcurrent::run(matchingFiles, files));
}
void App::save(Entry t, bool hist) {
    QByteArray data;
    QDataStream s(&data, QIODevice::WriteOnly);
    s.setVersion(QDataStream::Qt_6_5);
    s << t->id << t->path << t->relative << t->target << t->stage << t->msg << t->date << t->fingerprint
      << t->log << t->bytes << t->outputSize << t->modified << t->outputTime << t->pos << t->applied
      << t->meta << t->progress << int(t->status);
    QSqlQuery q(db);
    q.prepare("INSERT OR REPLACE INTO tasks VALUES (?,?,?,?)");
    q.addBindValue(t->id);
    q.addBindValue(hist ? 1 : 0);
    q.addBindValue(hist ? 0 : t->pos);
    q.addBindValue(data);
    if (!q.exec())
        details->setText("记录写入失败 · " + q.lastError().text());
}
void App::erase(Entry t, bool alreadyDeleted) {
    if (t->job)
        return;
    retryNotice.clear();
    if (auto w = findChild<QFutureWatcherBase *>(t->id))
        w->cancel();
    paths.remove(keyPath(t->path));
    t->removed = true;
    queue.erase(t);
    if (!alreadyDeleted) {
        QSqlQuery q(db);
        q.prepare("DELETE FROM tasks WHERE hist=0 AND id=?");
        q.addBindValue(t->id);
        q.exec();
    }
    if (queue.items.isEmpty())
        nextNumber = 1;
}
void App::clearHistory() {
    if (QMessageBox::question(this, "清空记录", "清空本地转换记录？视频文件将保留。",
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    QSqlQuery("DELETE FROM tasks WHERE hist=1", db);
    for (auto &t : QList<Entry>(history.items))
        history.erase(t);
    updateAll();
}
void App::reorder(Entry t, int delta) {
    int i = queue.items.indexOf(t), j = i + delta;
    if (i < 0 || j < 0 || j >= queue.items.size())
        return;
    Entry other = queue.items[j];
    std::swap(other->pos, t->pos);
    queue.moveRowAt(i, j);
    db.transaction();
    save(t);
    save(other);
    db.commit();
}
void App::importPaths(QStringList names) {
    if (names.isEmpty())
        return;
    retryNotice.clear();
    ++imports;
    selectPage(0);
    setFilter(-1);
    updateAll();
    auto w = new QFutureWatcher<QList<ImportFile>>(this);
    connect(w, &QFutureWatcherBase::finished, this, [this, w]() {
        auto list = w->result();
        w->deleteLater();
        --imports;
        QList<Entry> entries;
        db.transaction();
        for (auto &f : list) {
            if (paths.contains(keyPath(f.path)))
                continue;
            auto t = std::make_shared<Item>();
            t->path = f.path;
            t->relative = f.relative;
            t->bytes = f.size;
            t->modified = f.modified;
            t->pos = nextNumber++;
            paths.insert(keyPath(t->path));
            entries.append(t);
            save(t);
        }
        db.commit();
        queue.add(entries);
        if (testing && list.isEmpty()) {
            qApp->exit(4);
            return;
        }
        if (entries.isEmpty() && !testing)
            QMessageBox::information(this, "添加文件",
                                     list.isEmpty() ? "未找到 .qsv 文件，请检查目录及子文件夹扫描设置。"
                                                    : "这些文件已在队列内。");
        updateAll();
        schedule();
    });
    w->setFuture(QtConcurrent::run(discover, names, setting("recursive", true).toBool()));
}
void App::probeVisibleRows() {
    if (testing || processing || closing || retryScanning || removingMissing || imports || activePreviews >= 2 ||
        isMinimized() || !table->isVisible() || stop->isVisible())
        return;
    // Re-evaluate the proxy's current viewport on each idle tick. Off-screen
    // tasks incur no worker, thumbnail, seek or subprocess startup costs.
    const int height = table->viewport()->height();
    for (int r = table->rowAt(0); r >= 0 && r < filter.rowCount() && activePreviews < 2; ++r) {
        if (table->rowViewportPosition(r) >= height)
            break;
        auto t = filter.index(r, 0).data(Qt::UserRole + 1).value<Entry>();
        if (t && t->status == Ready && !t->previewAttempted && t->meta.value("thumb").toByteArray().isEmpty())
            maybeProbe(t);
    }
}
void App::maybeProbe(Entry t) {
    t->previewAttempted = true;
    ++activePreviews;
    auto w = new QFutureWatcher<QVariantMap>(this);
    w->setObjectName(t->id);
    connect(w, &QFutureWatcherBase::finished, this, [this, t, w]() {
        --activePreviews;
        w->deleteLater();
        if (w->isCanceled() || t->removed || t->status != Ready)
            return;
        auto meta = w->result();
        if (t->removed || meta.isEmpty() || t->status != Ready)
            return;
        t->meta.insert(meta);
        queue.updateRow(t);
        save(t);
    });
    w->setFuture(QtConcurrent::run(&probes, probeSource, options(t, 0)));
}
JobOptions App::options(Entry t, int m) const {
    JobOptions o;
    o.source = t->path;
    o.target = t->target;
    o.mode = m;
    o.ffmpeg = mediaTool("ffmpeg");
    o.ffprobe = mediaTool("ffprobe");
    o.cpu = setting("cpu", 0).toInt();
    o.faststart = setting("fast", true).toBool();
    o.hasThumbnail = !t->meta.value("thumb").toByteArray().isEmpty();
    o.quickCheck = m == 0 && setting("cleanup", 0).toInt() == 0 && setting("quickCheck", false).toBool();
    int possible = 0;
    const int limit = threads->currentIndex() ? threads->currentIndex() : 2;
    for (const auto &entry : queue.items) {
        if (entry->status == Ready || entry->status == Working)
            ++possible;
        if (possible >= limit)
            break;
    }
    o.parallelism = qMax(1, possible);
    if (m) {
        o.codec = m == 1 ? "libx264" : setting("codec", "libx265").toString();
        o.hardware = setting("hardware", "auto").toString();
        o.preset = setting("preset", "medium").toString();
        o.crf = setting("crf", 23).toInt();
        o.fps = setting("fps", 0).toInt();
        o.videoKbps = setting("vbit", 0).toInt();
        o.audioKbps = setting("abit", 192).toInt();
        o.resolution = setting("height", "").toString();
    }
    return o;
}
QString App::destination(Entry t, int n, QSet<QString> &claimed, bool check) const {
    QFileInfo file(t->path);
    QString dir = file.absolutePath();
    switch (setting("out", 0).toInt()) {
    case 0:
        dir += "/MP4";
        break;
    case 2:
        dir = setting("folder").toString();
        if (dir.isEmpty())
            return {};
        if (setting("relative", true).toBool() && !t->relative.isEmpty())
            dir += "/" + t->relative;
        break;
    }
    QString raw = file.completeBaseName(), name = raw;
    QString clean = QString(raw).remove(QRegularExpression(
        R"(([-_ ]+(高清|超清|标清|蓝光|流畅|臻彩|杜比|全高清|超高清|标准音效|立体声|高品质音效|4K|8K|[0-9]{3,4}P)+)+$)",
        QRegularExpression::CaseInsensitiveOption));
    QString serial = QString("%1").arg(n, 3, 10, QChar('0'));
    switch (setting("name", 0).toInt()) {
    case 1:
        name = clean;
        break;
    case 2:
        name = serial;
        break;
    case 3:
        name = setting("pattern", "{序号}_{标题}")
                   .toString()
                   .replace("{序号}", serial)
                   .replace("{标题}", clean)
                   .replace("{原名}", raw);
        break;
    }
    if (!check)
        return QDir(dir).filePath(safeName(name) + ".mp4");
    return uniquePath(dir, safeName(name), ".mp4", claimed);
}
void App::schedule() {
    if (eventQueued)
        return;
    eventQueued = true;
    QTimer::singleShot(0, this, [this] {
        eventQueued = false;
        pump();
    });
}
void App::pump() {
    updateAll();
    if (!processing || closing || diskPaused)
        return;
    int active = 0;
    bool paused = false;
    for (auto &t : queue.items) {
        if (t->job)
            active++;
        if (t->status == Paused)
            paused = true;
    }
    int max = threads->currentIndex() ? threads->currentIndex() : 2;
    for (auto &t : queue.items) {
        if (active >= max || !processing || diskPaused)
            break;
        if (t->status != Ready)
            continue;
        run(t);
        if (t->job)
            active++;
        else {
            schedule();
            return;
        }
    }
    if (!active && !imports) {
        processing = false;
        setBusy(false);
        updateAll();
        if (!paused)
            afterQueue();
    }
}
void App::run(Entry t) {
    if (auto w = findChild<QFutureWatcherBase *>(t->id))
        w->cancel();
    t->canceled = false;
    t->progress = 0;
    t->stage = "准备中";
    t->msg.clear();
    t->speed.clear();
    t->eta.clear();
    t->meta.remove("verifiedSize");
    t->meta.remove("verifiedTime");
    if (t->applied < 0)
        t->applied = mode->currentIndex();
    auto o = options(t, t->applied);
    t->cleanup = setting("cleanup", 0).toInt();
    t->archive = setting("archive").toString();
    const auto state = checkItem(t);
    if (state != SourceState::Match) {
        t->meta.insert("sourceState", int(state));
        finish(t, false, state == SourceState::Missing ? "缺少原件" : "原件已变化", false);
        return;
    }
    t->meta.remove("sourceState");
    QSet<QString> reserved;
    for (auto &i : queue.items)
        if (i->job)
            reserved.insert(keyPath(i->target));
    auto planned = destination(t, t->pos, reserved, false);
    if (planned.isEmpty() || !QDir::isAbsolutePath(planned)) {
        finish(t, false, "请指定有效的输出目录。", false);
        return;
    }
    t->fingerprint = signature(o);
    auto strict = o;
    strict.quickCheck = false;
    const auto strictSignature = o.quickCheck ? signature(strict) : t->fingerprint;
    for (auto &old : history.items) {
        if (old->status != Done || old->path != t->path || old->modified != t->modified ||
            old->bytes != t->bytes || !old->outputSize ||
            (old->fingerprint != t->fingerprint && old->fingerprint != strictSignature))
            continue;
        QFileInfo want(planned), out(old->target);
        if (out.absolutePath() != want.absolutePath() || !out.exists() || out.size() != old->outputSize ||
            out.lastModified().toMSecsSinceEpoch() != old->outputTime)
            continue;
        QRegularExpression match("^" + QRegularExpression::escape(want.completeBaseName()) +
                                 R"(( \(\d+\))?$)");
        if (!match.match(out.completeBaseName()).hasMatch())
            continue;
        t->target = old->target;
        t->meta = old->meta;
        t->fingerprint = old->fingerprint;
        t->cleanup = 0;
        finish(t, true, "已跳过 · 与校验通过的记录一致", false);
        return;
    }
    o.target = t->target = destination(t, t->pos, reserved);
    QString dir = QFileInfo(t->target).absolutePath();
    if (!QDir().mkpath(dir)) {
        finish(t, false, "无法创建输出目录，请检查权限。", false);
        return;
    }
    QStorageInfo vol(dir);
    if (vol.isReady() && vol.bytesAvailable() >= 0 &&
        vol.bytesAvailable() < t->bytes + 64 * 1024 * 1024) {
        finish(t, false, "空间不足，请预留至少 " + sizeText(t->bytes + 64 * 1024 * 1024), false);
        return;
    }
    t->status = Working;
    queue.updateRow(t);
    save(t);
    Job *j = t->job = new Job(o, this);
    connect(j, &Job::progress, this, [this, t](double p, QString stage, QString speed, QString eta) {
        t->progress = qBound(0., p, 100.);
        t->stage = stage;
        t->speed = speed;
        t->eta = eta;
        queue.updateRow(t);
    });
    connect(j, &Job::metadata, this, [this, t](QVariantMap meta) {
        t->meta.insert(meta);
        queue.updateRow(t);
    });
    connect(j, &Job::logLine, this, [t](QString s) { t->log = (t->log + s + "\n").right(32768); });
    connect(j, &Job::result, this,
            [this, t](bool ok, QString msg, bool retryable) { finish(t, ok, msg, retryable); });
    j->start();
}
void App::finish(Entry t, bool ok, QString msg, bool retryable) {
    if (t->job) {
        t->job->wait();
        t->job->deleteLater();
        t->job = nullptr;
    }
    t->speed.clear();
    t->eta.clear();
    t->date = QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss");
    t->msg = msg;
    t->stage.clear();
    if (ok) {
        t->status = Done;
        t->progress = 100;
        QFileInfo out(t->target);
        t->outputSize = out.size();
        t->outputTime = out.lastModified().toMSecsSinceEpoch();
        if (t->cleanup && !testing) {
            const bool outputMatches = out.isFile() && !out.isSymLink() && t->outputSize > 0 &&
                t->meta.contains("verifiedSize") && t->meta.contains("verifiedTime") &&
                t->meta.value("verifiedSize").toLongLong() == t->outputSize &&
                t->meta.value("verifiedTime").toLongLong() == t->outputTime;
            if (t->canceled || closing || !outputMatches || checkItem(t) != SourceState::Match) {
                t->msg += "\n任务已中断或文件状态发生变化，已保留原文件。";
            } else if (t->cleanup == 1) {
                if (!QFile::moveToTrash(t->path))
                    t->msg += "\n无法移至回收站，已保留原文件。";
            } else if (t->cleanup == 2) {
                QSet<QString> claimed;
                if (!QDir::isAbsolutePath(t->archive) || !QDir().mkpath(t->archive) ||
                    !QFile::rename(t->path, uniquePath(t->archive, QFileInfo(t->path).completeBaseName(),
                                                       ".qsv", claimed)))
                    t->msg += "\n无法移动源文件，已留在原处。";
            }
        }
        sessionOk++;
    } else if (t->canceled || closing) {
        t->status = Stopped;
        t->msg = "已取消";
        t->progress = 0;
        power->setCurrentIndex(0);
    } else if (msg.contains("空间不足") && !testing) {
        t->status = Ready;
        diskPaused = true;
        processing = false;
        power->setCurrentIndex(0);
        for (auto &i : queue.items)
            if (i->job)
                pause(i, true);
        setBusy(false);
        QMessageBox::warning(this, "队列已暂停", msg + "\n腾出空间或更改输出目录后可继续。");
    } else if (retryable && t->retry < 2 && processing) {
        ++t->retry;
        t->log += QString("\n第 %1 次重试 · %2\n").arg(t->retry).arg(msg);
        t->progress = 0;
        t->status = Ready;
    } else {
        t->status = Failed;
        ++sessionFail;
    }
    db.transaction();
    save(t);
    if (t->status == Done || t->status == Failed) {
        auto record = std::make_shared<Item>(*t);
        record->id = QUuid::createUuid().toString();
        save(record, true);
        history.add({record}, true);
    }
    db.commit();
    queue.updateRow(t);
    schedule();
}
void App::pause(Entry t, bool paused) {
    if (t->job && !t->canceled) {
        t->job->setPaused(paused);
        t->status = paused ? Paused : Working;
        queue.updateRow(t);
        save(t);
    }
}
void App::cancel(Entry t) {
    if (t->job) {
        t->canceled = true;
        t->job->cancel();
    } else if (t->status == Ready) {
        t->status = Stopped;
        queue.updateRow(t);
        save(t);
    }
    power->setCurrentIndex(0);
}
bool App::canRemoveMissing() const {
    if (processing || closing || imports || retryScanning || checkingOutputs || removingMissing || activePreviews)
        return false;
    bool candidate = false;
    for (const auto &t : queue.items) {
        if (t->job)
            return false;
        candidate |= t->missingCandidate();
    }
    return candidate;
}
void App::removeMissing(QSet<QString> confirmed) {
    if (!canRemoveMissing())
        return;
    QMap<QString, QString> candidates;
    for (const auto &t : std::as_const(queue.items))
        if (t->missingCandidate())
            candidates.insert(t->id, t->path);
    removingMissing = true;
    retryNotice.clear();
    updateAll();
    auto *w = new QFutureWatcher<QSet<QString>>(this);
    connect(w, &QFutureWatcherBase::finished, this, [this, w, candidates, confirmed] {
        w->deleteLater();
        removingMissing = false;
        if (closing)
            return;
        const auto missing = w->result();
        QList<Entry> recordsToRemove;
        QStringList list;
        QMap<QString, QString> current;
        for (const auto &t : std::as_const(queue.items)) {
            if (!t->missingCandidate())
                continue;
            current.insert(t->id, t->path);
            if (missing.contains(t->id)) {
                recordsToRemove.append(t);
                list << QString("#%1  %2").arg(t->pos).arg(QDir::toNativeSeparators(t->path));
            }
        }
        if (!canRemoveMissing() || candidates != current || (!confirmed.isEmpty() && confirmed != missing)) {
            retryNotice = "队列或原件已变化，未移除任何记录";
        } else if (missing.isEmpty()) {
            retryNotice = "没有确认缺少原件的失败记录";
        } else if (confirmed.isEmpty()) {
            QMessageBox prompt(QMessageBox::Warning, "移除原件缺失的失败记录",
                               QString("仅从队列移除 %1 条原件缺失的失败记录？\n保留所有文件和转换历史。")
                                   .arg(list.size()), QMessageBox::NoButton, this);
            prompt.setDetailedText(list.join('\n'));
            auto remove = prompt.addButton(QString("移除 %1 条记录").arg(list.size()), QMessageBox::DestructiveRole);
            prompt.setDefaultButton(prompt.addButton("取消", QMessageBox::RejectRole));
            removingMissing = true;
            prompt.exec();
            removingMissing = false;
            if (prompt.clickedButton() == remove && canRemoveMissing()) {
                removeMissing(missing); // Recheck the entire candidate set after confirmation.
                return;
            }
        } else {
            // Commit queue-only deletions together. A missing row or SQL error
            // leaves both the visible queue and conversion history untouched.
            bool ok = db.transaction();
            QSqlQuery q(db);
            ok = ok && q.prepare("DELETE FROM tasks WHERE hist=0 AND id=?");
            for (const auto &t : recordsToRemove) {
                if (!ok)
                    break;
                q.bindValue(0, t->id);
                ok = q.exec() && q.numRowsAffected() == 1;
            }
            if (ok && db.commit()) {
                for (const auto &t : recordsToRemove)
                    erase(t, true);
                retryNotice = QString("已移除 %1 条记录，文件和历史均保留").arg(recordsToRemove.size());
            } else {
                db.rollback();
                retryNotice = "队列写入失败，未移除任何记录";
            }
        }
        updateAll();
    });
    w->setFuture(QtConcurrent::run(missingFiles, candidates));
}
void App::retryAvailable() {
    if (processing || closing || retryScanning || removingMissing || imports)
        return;
    QList<FileStamp> files;
    for (const auto &t : std::as_const(queue.items)) {
        if (t->job)
            return;
        if (t->status == Failed)
            files.append({t->id, t->path, t->bytes, t->modified});
    }
    if (files.isEmpty())
        return;
    retryScanning = true;
    retryNotice.clear();
    updateAll();
    auto *w = new QFutureWatcher<SourceChecks>(this);
    connect(w, &QFutureWatcherBase::finished, this, [this, w] {
        retryScanning = false;
        w->deleteLater();
        if (closing || processing || w->isCanceled())
            return;
        const auto results = w->result();
        int ready = 0, missing = 0, changed = 0;
        db.transaction();
        for (const auto &t : std::as_const(queue.items)) {
            auto state = results.constFind(t->id);
            if (t->status != Failed || t->job || state == results.cend())
                continue;
            if (*state != SourceState::Match) {
                if (*state == SourceState::Missing)
                    ++missing;
                else
                    ++changed;
                if (t->sourceState() != *state) {
                    t->meta.insert("sourceState", int(*state));
                    save(t);
                }
                continue;
            }
            retry(t, -1, true);
            ++ready;
        }
        db.commit();
        if (ready || missing || changed) {
            emit queue.dataChanged(queue.index(0, 0), queue.index(queue.rowCount() - 1, queue.columnCount() - 1));
            setFilter(ready ? Ready : Failed);
            table->scrollToTop();
        }
        retryNotice = QString("加入等待 %1 · 缺少原件 %2 · 已变化 %3").arg(ready).arg(missing).arg(changed);
        updateAll();
    });
    w->setFuture(QtConcurrent::run(checkSources, files));
}
void App::retry(Entry t, int overrideMode, bool batch) {
    if (t->job || t->removed || removingMissing)
        return;
    if (!batch && t->status == Failed) {
        const auto state = checkItem(t);
        if (state != SourceState::Match) {
            t->meta.insert("sourceState", int(state));
            save(t);
            retryNotice = t->sourceHint();
            queue.updateRow(t);
            updateAll();
            return;
        }
    }
    t->meta.remove("sourceState");
    t->status = Ready;
    t->progress = 0;
    t->retry = 0;
    t->applied = overrideMode;
    t->canceled = false;
    t->previewAttempted = false;
    t->msg.clear();
    t->log.clear();
    t->target.clear();
    t->outputSize = 0;
    t->outputTime = 0;
    save(t);
    if (batch)
        return;
    retryNotice.clear();
    queue.updateRow(t);
    setFilter(-1);
    schedule();
}
void App::toggleAll() {
    if (retryScanning || removingMissing)
        return;
    retryNotice.clear();
    if (processing) {
        processing = false;
        for (auto &t : queue.items)
            if (t->job)
                pause(t, true);
        setBusy(false);
    } else {
        if (setting("out", 0).toInt() == 2 && setting("folder").toString().isEmpty()) {
            browsePath();
            if (setting("folder").toString().isEmpty())
                return;
        }
        if (setting("cleanup", 0).toInt() == 2 && !QDir::isAbsolutePath(setting("archive").toString())) {
            QMessageBox::information(this, "需要归档目录", "请先在参数设置里选择源文件归档目录。");
            selectPage(2);
            return;
        }
        if (setting("cleanup", 0).toInt() == 1 && !testing &&
            QMessageBox::question(this, "确认源文件处理方式",
                                  "本次转换通过校验后，会将对应的原始 QSV 移入回收站。确定开始吗？",
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
        if (selectedFilter == Ready)
            setFilter(-1);
        sessionOk = sessionFail = 0;
        processing = true;
        diskPaused = false;
        for (auto &t : queue.items)
            if (t->status == Paused)
                pause(t, false);
        setBusy(true);
        schedule();
    }
    updateAll();
}
void App::stopAll() {
    processing = false;
    diskPaused = false;
    setBusy(false);
    power->setCurrentIndex(0);
    for (auto &t : queue.items)
        cancel(t);
    updateAll();
}
void App::setBusy(bool on) {
    SetThreadExecutionState(on && setting("awake", true).toBool() ? ES_CONTINUOUS | ES_SYSTEM_REQUIRED
                                                                  : ES_CONTINUOUS);
}
void App::afterQueue() {
    if (testing) {
        QJsonArray json;
        for (auto &t : queue.items)
            json.append(QJsonObject{{"source", t->path},
                                    {"output", t->target},
                                    {"status", labels[t->status]},
                                    {"message", t->msg},
                                    {"info", infoText(t)},
                                    {"log", t->log}});
        QFile file(property("testOutput").toString() + "/result-" +
                   QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json");
        if (file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            file.write(QJsonDocument(json).toJson());
        qApp->exit(sessionFail ? 5 : 0);
        return;
    }
    if (setting("toast", true).toBool() && tray->isVisible())
        tray->showMessage("qsv2mp4 · 本轮已结束",
                          QString("%1 个完成，%2 个失败").arg(sessionOk).arg(sessionFail));
    int action = power->currentIndex();
    power->setCurrentIndex(0);
    if (!action || !sessionOk || sessionFail)
        return;
    for (auto &t : queue.items)
        if (t->status != Done)
            return;
    showNormal();
    raise();
    activateWindow();
    QProgressDialog dialog(this);
    dialog.setWindowTitle("任务全部完成");
    dialog.setCancelButtonText("取消");
    dialog.setRange(0, 60);
    dialog.setAutoClose(false);
    dialog.setAutoReset(false);
    dialog.setMinimumDuration(0);
    QTimer timer;
    auto tick = [&] {
        int n = dialog.value() + 1;
        dialog.setLabelText(
            QString("将在 %1 秒后%2，请保存其他程序的工作。").arg(60 - n).arg(action == 1 ? "关机" : "休眠"));
        dialog.setValue(n);
        if (n >= 60)
            dialog.accept();
    };
    connect(&timer, &QTimer::timeout, &dialog, tick);
    tick();
    timer.start(1000);
    if (dialog.exec() == QDialog::Accepted && !dialog.wasCanceled() && !processing && dialog.value() == 60)
        QProcess::startDetached(qEnvironmentVariable("SystemRoot") + "/System32/shutdown.exe",
                                action == 1 ? QStringList{"/s", "/t", "0"} : QStringList{"/h"});
}
void App::batchTest(QStringList files, QString target, int m) {
    testing = true;
    tray->hide();
    if (m < 0 || m > 2 || !QDir().mkpath(target)) {
        QTimer::singleShot(0, [] { qApp->exit(2); });
        return;
    }
    setProperty("testOutput", QDir(target).absolutePath());
    setPref("folder", QDir(target).absolutePath());
    setPref("out", 2);
    mode->setCurrentIndex(m);
    processing = true;
    importPaths(files);
}
