#include "app.h"

namespace {
// Scrolling the page should never silently change an encoding or cleanup rule.
class Choice final : public QComboBox {
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
};

class Number final : public QSpinBox {
    void wheelEvent(QWheelEvent *event) override { event->ignore(); }
    void paintEvent(QPaintEvent *event) override {
        QSpinBox::paintEvent(event);
        QStyleOptionSpinBox option;
        initStyleOption(&option);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        for (auto part : {QStyle::SC_SpinBoxUp, QStyle::SC_SpinBoxDown}) {
            const bool up = part == QStyle::SC_SpinBoxUp;
            const QRect rect = style()->subControlRect(QStyle::CC_SpinBox, &option, part, this);
            QColor color = palette().color(QPalette::Text);
            color.setAlpha(isEnabled() && (up ? value() < maximum() : value() > minimum()) ? 185 : 65);
            painter.setPen(QPen(color, 1.4, Qt::SolidLine, Qt::RoundCap));
            const QPoint c = rect.center();
            painter.drawLine(c - QPoint(4, 0), c + QPoint(4, 0));
            if (up) painter.drawLine(c - QPoint(0, 4), c + QPoint(0, 4));
        }
    }
};

QLabel *note(const QString &text) {
    auto *w = label(text, "muted");
    w->setWordWrap(true);
    w->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    return w;
}

QVBoxLayout *scrollBody(QScrollArea *scroll, int padding) {
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *content = new QWidget;
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(padding, padding, padding, padding);
    layout->setSpacing(14);
    layout->setAlignment(Qt::AlignTop);
    scroll->setWidget(content);
    return layout;
}

QGridLayout *section(QVBoxLayout *body, const QString &title, bool card = false) {
    auto *box = card ? panel() : new QWidget;
    auto *grid = new QGridLayout(box);
    int padding = card ? 20 : 0;
    grid->setContentsMargins(padding, padding, padding, padding);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(10);
    grid->addWidget(label(title, "h2"), 0, 0, 1, 4);
    grid->setColumnStretch(1, 1);
    body->addWidget(box);
    return grid;
}

void field(QGridLayout *grid, int row, int column, const QString &title, QWidget *control, int span = 1) {
    auto *caption = label(title, "field");
    caption->setMinimumWidth(78);
    caption->setBuddy(control);
    control->setAccessibleName(title);
    grid->addWidget(caption, row, column);
    grid->addWidget(control, row, column + 1, 1, span);
}

void divider(QVBoxLayout *body) {
    auto *line = panel("sep");
    line->setFixedHeight(1);
    body->addWidget(line);
}

bool validPart(const QString &part) {
    static const QRegularExpression invalid(R"([<>:"/\\|?*\x00-\x1f])");
    static const QRegularExpression reserved(R"(^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\.|$))",
                                               QRegularExpression::CaseInsensitiveOption);
    return !part.isEmpty() && !part.endsWith('.') && !part.endsWith(' ') && part.size() <= 255
        && !invalid.match(part).hasMatch() && !reserved.match(part).hasMatch();
}

bool validFolder(QString path) {
    path = QDir::fromNativeSeparators(path);
    const bool share = path.startsWith("//");
    if (!share && !QRegularExpression("^[A-Za-z]:/").match(path).hasMatch()) return false;
    const auto parts = path.mid(share ? 2 : 3).split('/', Qt::SkipEmptyParts);
    if (share && parts.size() < 2) return false;
    for (const auto &part : parts) if (!validPart(part)) return false;
    const QFileInfo f(path);
    return !f.exists() || f.isDir();
}
} // namespace

QWidget *App::preferences() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(18);
    auto *heading = new QHBoxLayout;
    heading->addWidget(label("参数设置", "h1"));
    heading->addStretch();
    heading->addWidget(label("更改自动保存", "muted"));
    layout->addLayout(heading);
    auto *book = new QTabWidget;
    settings["tabs"] = book;
    layout->addWidget(book, 1);
    auto tab = [book](const QString &title) {
        auto *scroll = new QScrollArea;
        book->addTab(scroll, title);
        return scrollBody(scroll, 22);
    };
    auto choices = [this](QString key, QStringList labels, int fallback = 0) {
        auto *box = new Choice;
        box->addItems(labels);
        box->setCurrentIndex(qBound(0, setting(key, fallback).toInt(), box->count() - 1));
        settings[key] = box;
        return box;
    };
    auto check = [this](QString key, QString text, bool fallback = true) {
        auto *box = new QCheckBox(text);
        box->setChecked(setting(key, fallback).toBool());
        connect(box, &QCheckBox::toggled, this, [this, key](bool checked) {
            setPref(key, checked);
            if (key == "relative") updatePath();
        });
        settings[key] = box;
        return box;
    };
    auto directory = [this](QString key, QString title) {
        auto *row = new QWidget;
        auto *h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(10);
        auto *edit = new QLineEdit(QDir::toNativeSeparators(setting(key).toString()));
        edit->setPlaceholderText("选择文件夹或输入完整路径");
        edit->setAccessibleName(title);
        settings[key] = edit;
        auto *pick = button("浏览…", "folder");
        h->addWidget(edit, 1);
        h->addWidget(pick);
        auto commit = [this, edit, key](const QString &text) {
            if (!validFolder(text)) {
                edit->setText(QDir::toNativeSeparators(setting(key).toString()));
                QMessageBox::warning(this, "文件夹路径无效",
                    "请输入带盘符的完整目录或网络共享路径。目录名不能包含 < > : \" | ? *，也不能以空格或句点结尾。");
                return;
            }
            const QString path = QDir::cleanPath(QDir::fromNativeSeparators(text));
            setPref(key, path);
            edit->setText(QDir::toNativeSeparators(path));
            edit->setToolTip(edit->text());
            if (key == "folder") updatePath();
        };
        connect(edit, &QLineEdit::editingFinished, this, [edit, commit] {
            if (edit->isModified()) commit(edit->text());
        });
        connect(pick, &QPushButton::clicked, this, [this, title, edit, commit] {
            const QString path = QFileDialog::getExistingDirectory(this, title, edit->text());
            if (!path.isEmpty()) commit(path);
        });
        return row;
    };

    auto *files = tab("输出与命名");
    auto *dest = section(files, "保存位置");
    auto *out = choices("out", {"源文件旁的 MP4 子文件夹", "与源文件同一目录", "自定义文件夹"});
    field(dest, 1, 0, "输出目录", out, 3);
    auto *custom = directory("folder", "选择输出文件夹");
    auto *relative = check("relative", "保留导入文件夹的子目录结构");
    dest->addWidget(custom, 2, 1, 1, 3);
    dest->addWidget(relative, 3, 1, 1, 3);
    custom->setVisible(out->currentIndex() == 2);
    relative->setVisible(out->currentIndex() == 2);
    connect(out, &QComboBox::currentIndexChanged, this, [this, custom, relative](int i) {
        custom->setVisible(i == 2);
        relative->setVisible(i == 2);
        setPref("out", i);
        updatePath();
    });
    divider(files);
    auto *naming = section(files, "文件命名");
    auto *name = choices("name", {"保留原文件名", "智能清理画质和音效后缀", "按序号命名（001、002…）", "自定义模板"});
    field(naming, 1, 0, "命名规则", name, 2);
    auto *preview = button("命名预览");
    naming->addWidget(preview, 1, 3);
    connect(preview, &QPushButton::clicked, this, &App::showNaming);
    auto *pattern = new QLineEdit(setting("pattern", "{序号}_{标题}").toString());
    pattern->setMaxLength(180);
    pattern->setAccessibleName("自定义命名模板");
    pattern->setPlaceholderText("{序号}_{标题}");
    auto *help = note("可用 {序号}、{标题}、{原名}。标题会去除画质和音效后缀，扩展名自动添加。");
    settings["pattern"] = pattern;
    naming->addWidget(pattern, 2, 1, 1, 3);
    naming->addWidget(help, 3, 1, 1, 3);
    naming->addWidget(note("同名文件会自动追加 (1)、(2)…，不会覆盖已有文件。"), 4, 1, 1, 3);
    pattern->setVisible(name->currentIndex() == 3);
    help->setVisible(name->currentIndex() == 3);
    connect(name, &QComboBox::currentIndexChanged, this, [this, pattern, help](int i) {
        pattern->setVisible(i == 3);
        help->setVisible(i == 3);
        setPref("name", i);
        updatePath();
    });
    connect(pattern, &QLineEdit::editingFinished, this, [this, pattern] {
        if (!pattern->isModified()) return;
        const QString text = pattern->text().trimmed();
        const QString sample = QString(text).replace("{序号}", "001").replace("{标题}", "标题").replace("{原名}", "原名");
        if (!validPart(sample) || sample.contains('{') || sample.contains('}')) {
            pattern->setText(setting("pattern", "{序号}_{标题}").toString());
            QMessageBox::warning(this, "模板无效", "请输入有效文件名。变量仅支持 {序号}、{标题}、{原名}，不能包含路径或非法字符。");
            return;
        }
        pattern->setText(text);
        setPref("pattern", text);
        updatePath();
    });
    divider(files);
    auto *source = section(files, "源文件处理");
    auto *cleanup = choices("cleanup", {"保留原始 QSV", "移入系统回收站", "移动到指定文件夹"});
    field(source, 1, 0, "校验通过后", cleanup, 3);
    auto *archive = directory("archive", "选择源文件归档目录");
    source->addWidget(archive, 2, 1, 1, 3);
    archive->setVisible(cleanup->currentIndex() == 2);
    connect(cleanup, &QComboBox::currentIndexChanged, this, [this, cleanup, archive](int i) {
        if (i == 1 && QMessageBox::question(this, "移入回收站",
                "转换并校验成功后，原始 QSV 会离开原目录，原播放器可能无法继续使用缓存。确定启用吗？",
                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            const QSignalBlocker block(cleanup);
            cleanup->setCurrentIndex(setting("cleanup", 0).toInt());
            return;
        }
        archive->setVisible(i == 2);
        setPref("cleanup", i);
    });

    auto *encoding = tab("编码参数");
    auto *video = section(encoding, "视频与音频");
    video->setColumnStretch(3, 1);
    video->addWidget(note("兼容模式固定使用 H.264。原画质优先直接封装，跳过下方编码参数。"), 1, 0, 1, 4);
    auto optionsBox = [this](QString key, QString fallback, QList<QPair<QString, QString>> items) {
        auto *box = new Choice;
        for (const auto &item : items) box->addItem(item.first, item.second);
        box->setCurrentIndex(qMax(0, box->findData(setting(key, fallback).toString())));
        connect(box, &QComboBox::currentIndexChanged, this, [box, key] { setPref(key, box->currentData()); });
        settings[key] = box;
        return box;
    };
    auto number = [this](QString key, int value, int low, int high, int step, QString suffix, QString automatic) {
        auto *box = new Number;
        box->setButtonSymbols(QAbstractSpinBox::PlusMinus);
        box->setStyleSheet(R"(
            QSpinBox {padding-right:30px;}
            QSpinBox::up-button, QSpinBox::down-button {border:0; width:28px; background:transparent;}
            QSpinBox::up-arrow, QSpinBox::down-arrow {width:14px; height:14px;}
        )");
        box->setRange(low, high);
        box->setSuffix(suffix);
        box->setSingleStep(step);
        box->setSpecialValueText(automatic);
        box->setValue(setting(key, value).toInt());
        box->setKeyboardTracking(false);
        connect(box, &QSpinBox::valueChanged, this, [key](int n) { setPref(key, n); });
        settings[key] = box;
        return box;
    };
    field(video, 2, 0, "压缩编码", optionsBox("codec", "libx265", {{"H.265 / HEVC", "libx265"}, {"H.264 / AVC", "libx264"}}));
    field(video, 2, 2, "硬件加速", optionsBox("hardware", "auto", {
        {"自动选择", "auto"}, {"仅 CPU", "cpu"}, {"NVIDIA NVENC", "nvenc"}, {"Intel QSV", "qsv"}, {"AMD AMF", "amf"}}));
    field(video, 3, 0, "分辨率", optionsBox("height", "", {
        {"保持原尺寸", ""}, {"2160p", "2160"}, {"1440p", "1440"}, {"1080p", "1080"},
        {"720p", "720"}, {"480p", "480"}, {"360p", "360"}}));
    field(video, 3, 2, "帧率", number("fps", 0, 0, 240, 1, " fps", "跟随源文件"));
    auto *bitrate = number("vbit", 0, 0, 200000, 250, " kbps", "按质量控制");
    auto *quality = number("crf", 23, 0, 51, 1, "", "");
    field(video, 4, 0, "视频码率", bitrate);
    field(video, 4, 2, "质量值", quality);
    quality->setEnabled(!bitrate->value());
    connect(bitrate, &QSpinBox::valueChanged, quality, [quality](int n) { quality->setEnabled(n == 0); });
    field(video, 5, 0, "音频码率", number("abit", 192, 32, 512, 32, " kbps", ""));
    field(video, 5, 2, "编码速度", optionsBox("preset", "medium", {
        {"极快", "ultrafast"}, {"很快", "veryfast"}, {"快速", "fast"}, {"均衡", "medium"},
        {"慢速", "slow"}, {"很慢", "veryslow"}}));
    video->addWidget(note("视频码率为 0 时按质量控制，质量值越小，画面越清晰，文件通常越大。硬件编码失败时会改用 CPU 重试。"), 6, 0, 1, 4);
    divider(encoding);
    auto *resources = section(encoding, "性能与播放");
    field(resources, 1, 0, "CPU 线程", number("cpu", 0, 0, qMax(1, QThread::idealThreadCount()), 1, " 个", "自动分配"), 3);
    resources->addWidget(check("fast", "将 MP4 索引放到文件开头，方便边下载边播放"), 2, 0, 1, 4);
    auto *quickCheck = check("quickCheck", "原画质快速校验（仅在保留原始 QSV 时启用）", false);
    resources->addWidget(quickCheck, 3, 0, 1, 4);
    resources->addWidget(note("快速校验读取全部视频包、解码音频并抽查画面，可能漏掉局部画面错误。"
        "移入回收站、移动源文件或重新编码时，始终逐帧校验。"), 4, 0, 1, 4);
    quickCheck->setEnabled(cleanup->currentIndex() == 0);
    connect(cleanup, &QComboBox::currentIndexChanged, quickCheck, [cleanup, quickCheck] {
        quickCheck->setEnabled(cleanup->currentIndex() == 0);
    });

    auto *general = tab("通用设置");
    auto *appearance = section(general, "外观");
    auto *theme = choices("theme", {"跟随系统", "浅色", "深色"});
    field(appearance, 1, 0, "主题", theme, 3);
    connect(theme, &QComboBox::currentIndexChanged, this, [this](int i) { setPref("theme", i); applyTheme(); });
    divider(general);
    auto *behavior = section(general, "导入与运行");
    behavior->addWidget(check("recursive", "添加文件夹时同时扫描子文件夹"), 1, 0, 1, 4);
    behavior->addWidget(check("awake", "转换期间保持电脑唤醒"), 2, 0, 1, 4);
    behavior->addWidget(check("toast", "队列完成后显示桌面通知"), 3, 0, 1, 4);
    behavior->addWidget(check("minimize", "最小化时隐藏到系统托盘", false), 4, 0, 1, 4);
    return page;
}

void App::showNaming() {
    QDialog dialog(this);
    dialog.setWindowTitle("命名预览");
    dialog.resize(qBound(620, width() - 120, 1080), qBound(365, height() - 190, 630));
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(22, 20, 22, 18);
    layout->setSpacing(14);
    layout->addWidget(label("命名预览", "h2"));
    QList<Entry> entries = queue.items;
    const bool example = entries.isEmpty();
    if (example) {
        auto t = std::make_shared<Item>();
        t->pos = 1;
        t->path = QDir(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation))
                      .filePath("示例视频-高清1080P-标准音效.qsv");
        entries.append(t);
    }
    layout->addWidget(note(example ? "队列为空，以下使用示例文件。预览不会创建文件或修改原名。"
                                   : "按当前规则预览输出路径。原文件名保持不变，同名时自动编号，已有文件不会被覆盖。"));
    auto *grid = new QTableWidget(int(entries.size()), 2);
    grid->setHorizontalHeaderLabels({"原始路径", "预期输出路径"});
    grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    grid->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    grid->horizontalHeader()->setFixedHeight(40);
    grid->verticalHeader()->hide();
    grid->verticalHeader()->setDefaultSectionSize(46);
    grid->setSelectionBehavior(QAbstractItemView::SelectRows);
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setTextElideMode(Qt::ElideMiddle);
    grid->setShowGrid(false);
    grid->setWordWrap(false);
    grid->setStyleSheet("QTableWidget::item{padding:0 10px;}");
    QSet<QString> claimed;
    for (const auto &t : entries) {
        if (t->job) claimed.insert(QDir::cleanPath(QDir::fromNativeSeparators(t->target)).toCaseFolded());
    }
    for (int row = 0; row < entries.size(); ++row) {
        const auto &t = entries.at(row);
        const QString path = t->job ? t->target : destination(t, t->pos, claimed);
        const auto put = [grid, row](int col, const QString &s) {
            auto *item = new QTableWidgetItem(QDir::toNativeSeparators(s));
            item->setToolTip(item->text());
            grid->setItem(row, col, item);
        };
        put(0, t->path);
        put(1, path.isEmpty() ? QStringLiteral("请先选择输出文件夹") : path);
    }
    layout->addWidget(grid, 1);
    auto *close = button("完成", "", "primary");
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    layout->addWidget(close, 0, Qt::AlignRight);
    dialog.exec();
}

QWidget *App::about() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(18);
    layout->addWidget(label("关于软件", "h1"));
    auto *scroll = new QScrollArea;
    layout->addWidget(scroll, 1);
    auto *body = scrollBody(scroll, 0);
    auto *intro = panel();
    auto *hero = new QHBoxLayout(intro);
    hero->setContentsMargins(22, 22, 22, 22);
    hero->setSpacing(16);
    auto *logo = label("");
    logo->setPixmap(qApp->windowIcon().pixmap(QSize(58, 58)));
    hero->addWidget(logo);
    auto *title = new QVBoxLayout;
    title->addWidget(label("qsv2mp4", "brand"));
    title->addWidget(label("版本 " + qApp->applicationVersion() + "  ·  Windows 64 位", "muted"));
    hero->addLayout(title, 1);
    auto *guide = button("使用说明", "log");
    hero->addWidget(guide);
    body->addWidget(intro);
    auto *usage = section(body, "使用提示", true);
    usage->addWidget(note("请仅转换你有权处理的视频。文件损坏、分段缺失或格式不受支持时，转换可能失败。"), 1, 0, 1, 4);
    usage->addWidget(note("优先尝试原画质封装。如果播放器无法正常播放，可改用兼容模式。转换时请保留源文件并确保磁盘空间充足。"), 2, 0, 1, 4);
    auto *deps = section(body, "运行组件", true);
    deps->addWidget(note(QString("界面使用 Qt %1 和 MinGW-w64 运行库。FFmpeg 负责转换，FFprobe 读取音视频信息。").arg(qVersion())), 1, 0, 1, 4);
    auto *licenses = button("查看第三方许可", "folder");
    deps->addWidget(licenses, 2, 0, 1, 4, Qt::AlignLeft);
    auto localPath = [](const QString &name) {
        const QDir bin(QCoreApplication::applicationDirPath());
        QString path = bin.filePath(name);
        if (!QFileInfo::exists(path) && bin.dirName() == "build") path = bin.absoluteFilePath("../" + name);
        return QDir::cleanPath(path);
    };
    connect(guide, &QPushButton::clicked, this, [this, localPath] {
        QFile file(localPath("使用说明.md"));
        if (!file.open(QIODevice::ReadOnly)) {
            QMessageBox::information(this, "无法读取使用说明", QDir::toNativeSeparators(file.fileName()));
            return;
        }
        QDialog reader(this);
        reader.setWindowTitle("qsv2mp4 使用说明");
        reader.resize(qBound(560, width() - 160, 780), qBound(380, height() - 100, 680));
        auto *layout = new QVBoxLayout(&reader);
        auto *text = new QTextBrowser;
        text->setOpenLinks(false);
        text->setFrameShape(QFrame::NoFrame);
        text->document()->setDocumentMargin(20);
        QTextDocument::MarkdownFeatures features = QTextDocument::MarkdownDialectGitHub;
        text->document()->setMarkdown(QString::fromUtf8(file.readAll()), features | QTextDocument::MarkdownNoHTML);
        layout->addWidget(text);
        reader.exec();
    });
    connect(licenses, &QPushButton::clicked, this, [this, localPath] {
        openFolder(localPath("licenses"));
    });
    return page;
}
