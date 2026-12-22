#include "app.h"

SourceState Item::sourceState() const {
    return status == Failed ? SourceState(meta.value("sourceState").toInt()) : SourceState::Match;
}

bool Item::missingCandidate() const {
    return status == Failed && (sourceState() == SourceState::Missing ||
        msg == "源文件已被移动或更改，请移除后重新添加。");
}

QString Item::statusText() const {
    if (sourceState() == SourceState::Missing) return "缺少原件";
    if (sourceState() == SourceState::Changed) return "原件已变";
    return labels.value(status);
}

QString Item::sourceHint() const {
    if (sourceState() == SourceState::Missing)
        return "缺少原件。请将原文件放回原路径，保留文件大小和修改时间，再点击“重试失败”。";
    if (sourceState() == SourceState::Changed)
        return "原件已变化。请核对文件大小和修改时间，恢复原文件后再重试。";
    if (missingCandidate())
        return "原件待核对。点击“重试失败”检查原路径、文件大小和修改时间。";
    return {};
}

QString Item::logText() const {
    const auto hint = sourceHint();
    if (hint.isEmpty()) return log;
    QString text = hint;
    if (!msg.isEmpty() && msg != hint) text += "\n上次提示  " + msg;
    if (!log.isEmpty()) text += "\n\n" + log;
    return text;
}

QString sizeText(qint64 n) {
    if (n < 0) return "—";
    static const QStringList units{"B", "KB", "MB", "GB", "TB", "PB", "EB"};
    double value = double(n);
    int unit = 0;
    while (value >= 1024 && unit + 1 < units.size()) {
        value /= 1024;
        ++unit;
    }
    const int digits = !unit ? 0 : (value < 10 ? 2 : 1);
    return QString::number(value, 'f', digits) + " " + units[unit];
}

QString clockText(double seconds) {
    if (!qIsFinite(seconds) || seconds < 0 || seconds >= double(std::numeric_limits<qint64>::max())) return "—";
    const qint64 total = qRound64(seconds);
    const auto digits = [](qint64 n) { return QString::number(n).rightJustified(2, '0'); };
    const QString mmss = digits(total / 60 % 60) + ":" + digits(total % 60);
    return total < 3600 ? mmss : digits(total / 3600) + ":" + mmss;
}

QString infoText(const Entry &t) {
    if (!t) return {};
    const auto &meta = t->meta;
    QStringList parts;
    const double duration = meta.value("duration").toDouble();
    const int w = meta.value("width").toInt(), h = meta.value("height").toInt();
    if (duration > 0) parts << clockText(duration);
    if (w > 0 && h > 0) parts << QString("%1 × %2").arg(w).arg(h);
    QString video = meta.value("video").toString().toUpper();
    if (video == "H264") video = "H.264";
    if (video == "HEVC" || video == "H265") video = "H.265";
    if (!video.isEmpty()) parts << video;
    const QString audio = meta.value("audio").toString().toUpper();
    if (!audio.isEmpty()) parts << audio;
    return parts.isEmpty() ? QStringLiteral("QSV 视频") : parts.join("  ·  ");
}

QVariant TaskModel::data(const QModelIndex &idx, int role) const {
    if (!idx.isValid() || idx.row() >= items.size() || idx.column() >= columnCount()) return {};
    const auto &t = items.at(idx.row());
    if (!t) return {};
    const int col = idx.column();
    if (role == Qt::UserRole && col == 0) return int(t->status);
    if (role == Qt::UserRole + 1) return QVariant::fromValue<Entry>(t);
    if (role == Qt::UserRole + 2) return history;
    if (role == Qt::SizeHintRole) {
        static constexpr int widths[]{300, 105, 165, 106, 60};
        return QSize(widths[col], 76);
    }
    const bool output = history && t->status == Done && !t->target.isEmpty();
    if (role == Qt::ToolTipRole) {
        if (col == 0) {
            QString text = QDir::toNativeSeparators(t->path);
            if (output) text += "\n" + QDir::toNativeSeparators(t->target);
            return text + "\n" + infoText(t);
        }
        if (col == 2 && !history && t->status == Working) {
            QStringList parts;
            if (!t->stage.isEmpty()) parts << t->stage;
            if (!t->speed.isEmpty()) parts << "速度 " + t->speed;
            if (!t->eta.isEmpty()) parts << "剩余 " + t->eta;
            return parts.join("  ·  ");
        }
        if (col == 3) {
            const auto hint = t->sourceHint();
            return hint.isEmpty() ? t->msg : hint;
        }
        if (col == 4) return "更多操作";
        return {};
    }
    if (role != Qt::DisplayRole && role != Qt::AccessibleTextRole) return {};
    switch (col) {
    case 0: return QFileInfo(output ? t->target : t->path).fileName();
    case 1: return sizeText(output && t->outputSize > 0 ? t->outputSize : t->bytes);
    case 2:
        if (history) return t->date;
        return QString::number(t->status == Done ? 100 : int(qBound(0., t->progress, 99.))) + "%";
    case 3: return t->statusText();
    case 4: if (role == Qt::AccessibleTextRole) return "更多操作";
    }
    return {};
}

QVariant TaskModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || section < 0 || section >= columnCount()) return {};
    if (role == Qt::TextAlignmentRole) return int(Qt::AlignLeft | Qt::AlignVCenter);
    if (role != Qt::DisplayRole) return {};
    static const QStringList names{"文件名", "大小", "进度", "状态", "操作"};
    return section == 2 && history ? QStringLiteral("转换时间") : names.at(section);
}

void TaskModel::add(QList<Entry> list, bool first) {
    if (list.isEmpty()) return;
    const int start = first ? 0 : rowCount();
    beginInsertRows({}, start, start + int(list.size()) - 1);
    if (first) {
        list.append(items);
        items.swap(list);
    } else {
        items.append(list);
    }
    endInsertRows();
}

void TaskModel::erase(const Entry &t) {
    const int row = items.indexOf(t);
    if (row < 0) return;
    beginRemoveRows({}, row, row);
    items.removeAt(row);
    endRemoveRows();
}

void TaskModel::updateRow(const Entry &t) {
    const int row = items.indexOf(t);
    if (row >= 0) emit dataChanged(index(row, 0), index(row, columnCount() - 1));
}

void TaskModel::moveRowAt(int from, int to) {
    if (from < 0 || from >= rowCount() || to < 0 || to >= rowCount() || from == to) return;
    if (!beginMoveRows({}, from, from, {}, to > from ? to + 1 : to)) return;
    items.move(from, to);
    endMoveRows();
}

void TaskView::paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &idx) const {
    const auto t = idx.data(Qt::UserRole + 1).value<Entry>();
    if (!t) return;
    const bool history = idx.data(Qt::UserRole + 2).toBool();
    const bool selected = opt.state & QStyle::State_Selected;
    const bool hovered = opt.state & QStyle::State_MouseOver;
    const auto tone = [this](const char *light, const char *night) { return QColor(dark ? night : light); };
    const QColor ink = tone("#192a30", "#e8efef"), muted = tone("#61727d", "#a3b6bb");
    const QColor accent = tone("#049c75", "#40d7a7"), tint = tone("#e2f8ef", "#183f37");
    const QRect cell = opt.rect;
    const int x = cell.x() + 10, y = cell.y() + cell.height() / 2, width = cell.width() - 20;
    const QString text = idx.data().toString();

    p->save();
    p->setClipRect(cell, Qt::IntersectClip);
    p->setRenderHint(QPainter::Antialiasing);
    if (selected) p->fillRect(cell, tint);
    else if (hovered) p->fillRect(cell, tone("#f5f8f9", "#29353a"));
    p->fillRect(cell.x(), cell.bottom(), cell.width(), 1, tone("#edf1f2", "#303d42"));

    const auto draw = [&](QRect rect, const QString &s, QColor color, int px,
                          QFont::Weight weight = QFont::Normal, Qt::Alignment align = Qt::AlignLeft,
                          Qt::TextElideMode elide = Qt::ElideRight) {
        if (rect.width() < 1 || s.isEmpty()) return;
        QFont f = opt.font;
        f.setPixelSize(px);
        f.setWeight(weight);
        p->setFont(f);
        p->setPen(color);
        p->drawText(rect, int(align | Qt::AlignVCenter) | Qt::TextSingleLine,
                    p->fontMetrics().elidedText(s, elide, rect.width()));
    };
    const auto rounded = [&](QRectF rect, QColor color, qreal radius) {
        p->setPen(Qt::NoPen);
        p->setBrush(color);
        p->drawRoundedRect(rect, radius, radius);
    };
    switch (idx.column()) {
    case 0: {
        if (selected) rounded(QRectF(cell.x(), y - 17, 3, 34), accent, 1.5);
        int left = x;
        if (width >= 155) {
            const QRect thumb(x, y - 21, 74, 42);
            const QByteArray bytes = t->meta.value("thumb").toByteArray();
            QPixmap pix;
            if (!bytes.isEmpty()) {
                const QString key = "preview/" + QString::number(qHash(bytes));
                if (!QPixmapCache::find(key, &pix) && pix.loadFromData(bytes, "JPEG"))
                    QPixmapCache::insert(key, pix);
            }
            if (pix.isNull()) {
                rounded(thumb, tone("#eaf6f2", "#284641"), 7);
                symbol("convert", tone("#148266", "#73dcc0").name(), 22)
                    .paint(p, QRect(thumb.x() + 26, y - 11, 22, 22));
            } else {
                p->save();
                QPainterPath clip;
                clip.addRoundedRect(thumb, 7, 7);
                p->setClipPath(clip, Qt::IntersectClip);
                p->setRenderHint(QPainter::SmoothPixmapTransform);
                QRectF crop(QPointF(), QSizeF(thumb.size()).scaled(pix.size(), Qt::KeepAspectRatio));
                crop.moveCenter(QRectF(pix.rect()).center());
                p->drawPixmap(QRectF(thumb), pix, crop);
                p->restore();
            }
            left = thumb.right() + 13;
        }
        const int available = x + width - left;
        draw(QRect(left, y - 22, available, 22), text, ink, 14, QFont::Medium, Qt::AlignLeft, Qt::ElideMiddle);
        draw(QRect(left, y + 3, available, 19), infoText(t), muted, 12);
        break;
    }
    case 1:
        draw(QRect(x, y - 12, width, 24), text, ink, 13);
        break;
    case 2: {
        if (history) {
            draw(QRect(x, y - 12, width, 24), text, muted, 12);
            break;
        }
        QString detail;
        if (t->status == Working) {
            QStringList parts;
            if (!t->speed.isEmpty()) parts << t->speed;
            if (!t->eta.isEmpty()) parts << "剩余 " + t->eta;
            detail = parts.isEmpty() ? t->stage : parts.join("  ·  ");
        }
        const int cy = detail.isEmpty() ? y : y - 11;
        const int barWidth = qMax(0, width - 49);
        const double ratio = t->status == Done ? 1. : qBound(0., t->progress / 100., 1.);
        QColor fill = accent;
        if (t->status == Paused) fill = tone("#dea546", "#edb863");
        else if (t->status == Failed) fill = tone("#da625d", "#fa918b");
        else if (t->status == Stopped) fill = muted;
        rounded(QRectF(x, cy - 3, barWidth, 6), tone("#e6eeed", "#374549"), 3);
        if (ratio > 0) rounded(QRectF(x, cy - 3, barWidth * ratio, 6), fill, 3);
        draw(QRect(x + barWidth, cy - 11, 45, 22), text, ink, 12, QFont::Medium, Qt::AlignRight);
        draw(QRect(x, y + 2, width, 20), detail, muted, 12);
        break;
    }
    case 3: {
        QColor fg = muted, bg = tone("#eff3f5", "#303e46");
        switch (t->status) {
        case Working: fg = tone("#0865ad", "#8ecbff"); bg = tone("#e8f3ff", "#193c59"); break;
        case Done: fg = tone("#00795d", "#65e1bb"); bg = tone("#dcf7ec", "#174b3c"); break;
        case Paused: fg = tone("#946011", "#ffcc7c"); bg = tone("#fff3da", "#4b3822"); break;
        case Failed: fg = tone("#bc3d38", "#ffa09d"); bg = tone("#ffedeb", "#512c30"); break;
        default: break;
        }
        const int badgeWidth = qMin(width, text.size() >= 4 ? 85 : text.size() > 2 ? 73 : 61);
        rounded(QRectF(x, y - 13, badgeWidth, 26), bg, 8);
        rounded(QRectF(x + 10, y - 3, 6, 6), fg, 3);
        draw(QRect(x + 22, y - 13, badgeWidth - 24, 26), text, fg, 12, QFont::Medium);
        break;
    }
    case 4: {
        const int cx = cell.x() + cell.width() / 2;
        if (hovered) rounded(QRectF(cx - 16, y - 16, 32, 32), tone("#e6eeed", "#3a494e"), 8);
        symbol("more", (hovered ? ink : muted).name(), 20).paint(p, QRect(cx - 10, y - 10, 20, 20));
        break;
    }
    }
    p->restore();
}
