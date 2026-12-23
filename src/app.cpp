#include "app.h"
#include <windows.h>
#include <shobjidl.h>

namespace {
QHBoxLayout *row(int spacing = 10) {
    auto *l = new QHBoxLayout;
    l->setContentsMargins(0, 0, 0, 0);
    l->setSpacing(spacing);
    return l;
}
QVBoxLayout *stack(QWidget *p, int space = 16, int margin = 0) {
    auto *l = new QVBoxLayout(p);
    l->setContentsMargins(margin, margin, margin, margin);
    l->setSpacing(space);
    return l;
}
QWidget *sep() {
    auto *w = panel("sep");
    w->setFixedHeight(1);
    return w;
}
void taskbar(HWND w, int pct, int state) {
    static ITaskbarList3 *bar = nullptr;
    if (!bar &&
        SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&bar))))
        bar->HrInit();
    if (!bar)
        return;
    bar->SetProgressState(w, TBPFLAG(state));
    if (state)
        bar->SetProgressValue(w, pct, 100);
}
} // namespace
App::App() {
    setWindowTitle("qsv2mp4");
    setAcceptDrops(true);
    setMinimumSize(960, 660);
    probes.setMaxThreadCount(2);
    history.history = true;
    restore();
    auto root = panel("root");
    setCentralWidget(root);
    auto shell = new QHBoxLayout(root);
    shell->setContentsMargins(0, 0, 0, 0);
    shell->setSpacing(0);
    auto side = panel("side");
    side->setFixedWidth(192);
    shell->addWidget(side);
    auto left = stack(side, 7);
    left->setContentsMargins(14, 30, 14, 20);
    auto logoRow = row(11);
    logoRow->addSpacing(8);
    auto logo = label("");
    logo->setPixmap(QIcon(":/logo.svg").pixmap(QSize(38, 38)));
    logoRow->addWidget(logo);
    logoRow->addWidget(label("qsv2mp4", "brand"));
    logoRow->addStretch();
    left->addLayout(logoRow);
    left->addSpacing(32);
    const QStringList titles{"视频转换", "转换记录", "参数设置", "关于软件"},
        keys{"convert", "history", "settings", "info"};
    for (int i = 0; i < 4; i++) {
        auto b = button("   " + titles[i], keys[i], "nav");
        b->setCheckable(true);
        b->setIconSize({20, 20});
        nav << b;
        left->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, i] { selectPage(i); });
    }
    left->addStretch();
    auto dr = row(6);
    dr->addSpacing(7);
    auto dicon = label("", "drive");
    dr->addWidget(dicon);
    disk = label("", "small");
    dr->addWidget(disk);
    dr->addStretch();
    left->addLayout(dr);
    left->addSpacing(7);
    left->addWidget(sep());
    auto bottom = row();
    bottom->addSpacing(8);
    bottom->addWidget(label("v" + qApp->applicationVersion(), "small"));
    bottom->addStretch();
    themeBtn = button("", "moon", "flat", "切换浅色或深色主题");
    bottom->addWidget(themeBtn);
    left->addLayout(bottom);
    pages = new QStackedWidget;
    pages->setContentsMargins(30, 26, 30, 24);
    shell->addWidget(pages, 1);
    pages->addWidget(taskPage());
    pages->addWidget(historyPage());
    pages->addWidget(preferences());
    pages->addWidget(about());
    connect(themeBtn, &QPushButton::clicked, this, [this] {
        int v = dark ? 1 : 2;
        setPref("theme", v);
        if (auto c = qobject_cast<QComboBox *>(settings.value("theme")))
            c->setCurrentIndex(v);
        applyTheme();
    });
    tray = new QSystemTrayIcon(windowIcon(), this);
    auto menu = new QMenu(this);
    auto showMain = [this] {
        showNormal();
        raise();
        activateWindow();
    };
    menu->addAction("打开 qsv2mp4", this, showMain);
    menu->addAction("退出", this, [this] {
        quitNow = true;
        close();
    });
    connect(tray, &QSystemTrayIcon::activated, this, [showMain](QSystemTrayIcon::ActivationReason r) {
        if (r == QSystemTrayIcon::Trigger || r == QSystemTrayIcon::DoubleClick)
            showMain();
    });
    tray->setContextMenu(menu);
    tray->setToolTip("qsv2mp4");
    if (!qApp->property("testRoot").isValid() && QSystemTrayIcon::isSystemTrayAvailable())
        tray->show();
    selectPage(0);
    setFilter(-1);
    applyTheme();
    updatePath();
    updateAll();
    connect(&refresh, &QTimer::timeout, this, [this]() {
        if (processing)
            updateAll();
        else
            probeVisibleRows();
    });
    refresh.start(250);
    connect(&storage, &QTimer::timeout, this, [this] {
        updatePath();
        if (processing)
            for (auto &t : queue.items)
                if (t->job && !t->target.isEmpty()) {
                    QStorageInfo vol(QFileInfo(t->target).absolutePath());
                    if (vol.isReady() && vol.bytesAvailable() < 64 * 1024 * 1024) {
                        toggleAll();
                        diskPaused = true;
                        power->setCurrentIndex(0);
                        QMessageBox::warning(this, "转换已暂停",
                                             "磁盘可用空间不足 64 MB，释放空间后请点击继续。");
                        break;
                    }
                }
    });
    storage.start(3500);
    connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (!setting("theme", 0).toInt())
            applyTheme();
    });
    auto hot = new QShortcut(QKeySequence::Open, this);
    connect(hot, &QShortcut::activated, this, [this] { chooseFiles(false); });
    auto rect = screen()->availableGeometry();
    resize(qMin(rect.width() - 20, 1180), qMin(rect.height() - 48, 760));
    if (!qApp->property("testRoot").isValid())
        restoreGeometry(setting("geometry").toByteArray());
    checkOutputs();
}
App::~App() {
    closing = true;
    setBusy(false);
    probes.clear();
    for (auto &t : queue.items)
        if (t->job)
            t->job->cancel();
    for (auto &t : queue.items)
        if (t->job)
            t->job->wait();
    probes.waitForDone();
    db.close();
}
QWidget *App::taskPage() {
    auto page = new QWidget;
    auto l = stack(page, 18);
    auto head = row();
    head->addWidget(label("视频转换", "h1"));
    head->addStretch();
    retryFailed = button("重试失败", "history", "", "检查失败任务的源文件，仅恢复可用项目。需手动开始转换。");
    head->addWidget(retryFailed);
    connect(retryFailed, &QPushButton::clicked, this, &App::retryAvailable);
    auto addFolder = button("  添加文件夹", "folder");
    auto add = button("  添加文件", "plus", "primary", "选择 QSV 文件 (Ctrl+O)");
    head->addWidget(addFolder);
    head->addWidget(add);
    l->addLayout(head);
    connect(addFolder, &QPushButton::clicked, this, [this] { chooseFiles(true); });
    connect(add, &QPushButton::clicked, this, [this] { chooseFiles(false); });
    body = new QStackedWidget;
    drop = new DropBox;
    drop->pick = [this] { chooseFiles(false); };
    body->addWidget(drop);
    auto list = panel();
    auto col = stack(list, 8, 12);
    auto actions = row(4);
    for (int k : {-1, int(Working), int(Ready), int(Paused), int(Done), int(Failed)}) {
        auto b = button("", "", "filter");
        b->setCheckable(true);
        b->setProperty("key", k);
        tabs << b;
        actions->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, k] { setFilter(k); });
    }
    actions->addStretch();
    bulk = button("  批量操作", "more", "flat");
    actions->addWidget(bulk);
    col->addLayout(actions);
    connect(bulk, &QPushButton::clicked, this, &App::showTasksMenu);
    filter.setSourceModel(&queue);
    filter.setFilterRole(Qt::UserRole);
    filter.setFilterKeyColumn(0);
    table = makeTable(false);
    col->addWidget(table);
    body->addWidget(list);
    l->addWidget(body, 1);
    auto controls = panel();
    auto cfg = stack(controls, 12, 18);
    auto first = row(12);
    first->addWidget(label("转换模式", "field"));
    mode = new QComboBox;
    mode->addItems(modes);
    mode->setMinimumWidth(177);
    mode->setCurrentIndex(qBound(0, setting("mode", 0).toInt(), 2));
    first->addWidget(mode);
    connect(mode, &QComboBox::currentIndexChanged, this, [this](int v) { setPref("mode", v); });
    first->addSpacing(12);
    first->addWidget(label("并发数量", "field"));
    threads = new QComboBox;
    threads->addItem("自动 (2)");
    for (int i = 1; i <= 8; i++)
        threads->addItem(QString("%1 个任务").arg(i));
    threads->setCurrentIndex(qBound(0, setting("count", 0).toInt(), 8));
    first->addWidget(threads);
    first->addStretch();
    connect(threads, &QComboBox::currentIndexChanged, this, [this](int v) {
        setPref("count", v);
        schedule();
    });
    more = button("  高级设置", "tune", "link");
    first->addWidget(more);
    cfg->addLayout(first);
    connect(more, &QPushButton::clicked, this, [this] {
        selectPage(2);
        if (auto tab = pages->widget(2)->findChild<QTabWidget *>())
            tab->setCurrentIndex(1);
    });
    auto second = row(12);
    second->addWidget(label("输出目录", "field"));
    output = label("", "muted");
    output->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    second->addWidget(output, 1);
    folder = button("浏览…", "", "", "选择统一的输出文件夹");
    open = button("  打开", "open", "", "打开输出目录");
    second->addWidget(folder);
    second->addWidget(open);
    cfg->addLayout(second);
    l->addWidget(controls);
    connect(folder, &QPushButton::clicked, this, &App::browsePath);
    connect(open, &QPushButton::clicked, this, [this]() {
        if (setting("out", 0).toInt() == 2) {
            openFolder(setting("folder").toString());
            return;
        }
        if (queue.items.isEmpty())
            return;
        auto t = table->currentIndex().data(Qt::UserRole + 1).value<Entry>();
        if (!t)
            t = queue.items.first();
        QSet<QString> s;
        auto dir = QFileInfo(destination(t, t->pos, s, false)).absolutePath();
        openFolder(QDir(dir).exists() ? dir : QFileInfo(t->path).absolutePath());
    });
    auto foot = row(12);
    auto counts = new QVBoxLayout;
    counts->setSpacing(7);
    total = label("", "field");
    details = label("", "small");
    details->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto stats = row();
    stats->addWidget(total);
    stats->addWidget(details, 1);
    counts->addLayout(stats);
    bar = new QProgressBar;
    bar->setRange(0, 1000);
    bar->setTextVisible(false);
    counts->addWidget(bar);
    auto animation = new QPropertyAnimation(bar, "value", bar);
    animation->setDuration(210);
    animation->setEasingCurve(QEasingCurve::OutCubic);
    foot->addLayout(counts, 1);
    foot->addSpacing(12);
    power = new QComboBox;
    power->addItems({"完成后无操作", "完成后关机", "完成后休眠"});
    power->setToolTip("仅本轮生效。全部成功后，倒计时 60 秒再执行。");
    foot->addWidget(power);
    stop = button("", "stop", "", "停止全部");
    foot->addWidget(stop);
    connect(stop, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, "停止转换", "取消运行中和正在等待的任务？已完成的文件会保留。",
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
            stopAll();
    });
    start = button("  开始转换", "play", "start");
    foot->addWidget(start);
    l->addLayout(foot);
    connect(start, &QPushButton::clicked, this, &App::toggleAll);
    return page;
}
QWidget *App::historyPage() {
    auto page = new QWidget;
    auto l = stack(page, 19);
    auto head = row();
    head->addWidget(label("转换记录", "h1"));
    head->addStretch();
    auto logs = button("  导出日志", "log");
    auto clear = button("  清空记录", "bin");
    head->addWidget(logs);
    head->addWidget(clear);
    connect(logs, &QPushButton::clicked, this, [this] { exportLog(); });
    connect(clear, &QPushButton::clicked, this, &App::clearHistory);
    l->addLayout(head);
    auto card = panel();
    auto v = stack(card, 12, 15);
    records = makeTable(true);
    historyEmpty = label("暂无记录，转换完成后可在这里查看详情", "muted");
    historyEmpty->setAlignment(Qt::AlignCenter);
    v->addWidget(historyEmpty);
    v->addWidget(records);
    l->addWidget(card, 1);
    return page;
}
QTableView *App::makeTable(bool hist) {
    auto v = new QTableView;
    if (hist)
        v->setModel(&history);
    else
        v->setModel(&filter);
    v->setSelectionBehavior(QAbstractItemView::SelectRows);
    v->setSelectionMode(QAbstractItemView::SingleSelection);
    v->setMouseTracking(true);
    v->setShowGrid(false);
    v->verticalHeader()->hide();
    v->verticalHeader()->setDefaultSectionSize(76);
    v->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    v->horizontalHeader()->setHighlightSections(false);
    v->horizontalHeader()->setFixedHeight(38);
    v->setColumnWidth(1, 100);
    v->setColumnWidth(2, 165);
    v->setColumnWidth(3, 106);
    v->setColumnWidth(4, 60);
    v->setEditTriggers(QAbstractItemView::NoEditTriggers);
    v->setItemDelegate(new TaskView(v));
    v->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(v, &QTableView::doubleClicked, this, [this](QModelIndex idx) {
        auto t = idx.data(Qt::UserRole + 1).value<Entry>();
        if (t && idx.column() != 4) {
            if (t->status == Done)
                play(t);
            else
                showDetails(t);
        }
    });
    connect(v, &QTableView::clicked, this, [this, v, hist](QModelIndex idx) {
        if (idx.column() == 4)
            showTaskMenu(idx.data(Qt::UserRole + 1).value<Entry>(),
                         v->viewport()->mapToGlobal(v->visualRect(idx).bottomLeft()), hist);
    });
    connect(v, &QTableView::customContextMenuRequested, this, [this, v, hist](QPoint p) {
        auto t = v->indexAt(p).data(Qt::UserRole + 1).value<Entry>();
        if (t)
            showTaskMenu(t, v->viewport()->mapToGlobal(p), hist);
    });
    return v;
}
void App::selectPage(int index) {
    pages->setCurrentIndex(index);
    for (int i = 0; i < nav.size(); ++i) {
        auto b = nav[i];
        b->setChecked(i == index);
        b->setIcon(symbol(b->property("glyph").toString(),
                          b->isChecked() ? (dark ? "#55ddaf" : "#007959") : (dark ? "#a4b7bd" : "#586c78")));
    }
}
void App::applyTheme() {
    int pref = setting("theme", 0).toInt();
    dark = pref == 2 || (pref == 0 && qApp->styleHints()->colorScheme() == Qt::ColorScheme::Dark);
    QPalette p = qApp->style()->standardPalette();
    if (dark) {
        p.setColor(QPalette::Window, QColor("#141b20"));
        p.setColor(QPalette::Base, QColor("#20292e"));
        p.setColor(QPalette::Button, QColor("#20292e"));
        for (auto r : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText})
            p.setColor(r, QColor("#e8efef"));
    }
    p.setColor(QPalette::Highlight, QColor("#009d73"));
    p.setColor(QPalette::HighlightedText, Qt::white);
    qApp->setPalette(p);
    qApp->setStyleSheet(styleSheetFor(dark));
    drop->dark = dark;
    drop->update();
    themeBtn->setProperty("glyph", dark ? "sun" : "moon");
    for (auto b : findChildren<QPushButton *>()) {
        auto k = b->property("glyph").toString();
        if (k.isEmpty())
            continue;
        QString c = dark ? "#a3b6bb" : "#4b646a";
        if (b->objectName() == "primary" || b == start)
            c = "#ffffff";
        if (b->objectName() == "link")
            c = dark ? "#51e0ab" : "#068066";
        b->setIcon(symbol(k, c));
    }
    findChild<QLabel *>("drive")->setPixmap(symbol("drive", dark ? "#85abac" : "#698088").pixmap(16));
    for (auto v : {table, records}) {
        static_cast<TaskView *>(v->itemDelegate())->dark = dark;
        v->viewport()->update();
    }
    selectPage(pages->currentIndex());
}
void App::setFilter(int k) {
    selectedFilter = k;
    filter.setFilterRegularExpression(k < 0 ? "" : QString("^%1$").arg(k));
    for (auto b : tabs)
        b->setChecked(b->property("key").toInt() == k);
}
void App::updateAll() {
    int count[6] = {}, n = queue.items.size();
    double sum = 0;
    bool live = false;
    QString eta;
    for (auto &t : queue.items) {
        ++count[t->status];
        sum += t->progress;
        if (t->job)
            live = true;
        if (t->status == Working && eta.isEmpty())
            eta = t->stage + (t->speed.isEmpty() ? "" : "  ·  " + t->speed) +
                  (t->eta.isEmpty() ? "" : "  ·  剩余 " + t->eta);
    }
    int value = n ? qRound(sum * 10 / n) : 0;
    body->setCurrentIndex(n ? 1 : 0);
    historyEmpty->setVisible(history.items.isEmpty());
    records->setVisible(!history.items.isEmpty());
    for (auto b : tabs) {
        int k = b->property("key").toInt();
        b->setText(k < 0 ? QString("全部  %1").arg(n) : QString("%1  %2").arg(labels[k]).arg(count[k]));
        if (k == Paused)
            b->setVisible(count[k] || selectedFilter == k);
    }
    bool paused = diskPaused || count[Paused];
    retryFailed->setVisible(count[Failed] || retryScanning);
    retryFailed->setEnabled(!retryScanning && !removingMissing && !processing && !live && !imports);
    retryFailed->setText(retryScanning ? "  检查源文件…" : QString("  重试失败 (%1)").arg(count[Failed]));
    bulk->setEnabled(!removingMissing);
    start->setEnabled(!retryScanning && !removingMissing && (processing || paused || count[Ready]));
    start->setText(processing ? "  暂停全部" : paused ? "  继续转换" : "  开始转换");
    start->setIcon(symbol(processing ? "pause" : "play", "#ffffff"));
    stop->setVisible(processing || live || paused);
    mode->setEnabled(!live && !processing);
    folder->setEnabled((!live && !processing) || diskPaused);
    if (auto book = qobject_cast<QTabWidget *>(settings.value("tabs"))) {
        book->widget(0)->setEnabled(!live && !processing);
        book->widget(1)->setEnabled(!live && !processing);
    }
    open->setEnabled(n || (!setting("folder").toString().isEmpty() && setting("out", 0).toInt() == 2));
    total->setText(QString("总进度   %1%").arg(value / 10));
    auto slide = bar->findChild<QPropertyAnimation *>();
    if (processing && value > bar->value()) {
        slide->stop();
        slide->setStartValue(qMax(0, bar->value()));
        slide->setEndValue(value);
        slide->start();
    } else {
        slide->stop();
        bar->setValue(value);
    }
    if (removingMissing)
        details->setText("正在核对缺失记录…");
    else if (retryScanning)
        details->setText("正在检查失败任务的源文件…");
    else if (imports)
        details->setText("正在扫描文件…");
    else if (!processing && !retryNotice.isEmpty())
        details->setText(retryNotice);
    else if (!n)
        details->setText("等待添加文件");
    else
        details->setText(QString("完成 %1/%2").arg(count[Done]).arg(n) +
                         (count[Failed] ? QString("  ·  %1 失败").arg(count[Failed]) : "") +
                         (eta.isEmpty() ? "" : "  ·  " + eta));
    if (!processing && !retryScanning && !removingMissing && retryNotice.isEmpty() && count[Failed])
        for (auto &t : queue.items)
            if (t->status == Failed) {
                const auto hint = t->sourceHint();
                details->setText(details->text() + "  ·  " + (hint.isEmpty() ? t->msg : hint));
                break;
            }
    details->setWordWrap(!retryNotice.isEmpty() && !processing);
    details->setToolTip(details->text());
    tray->setToolTip(QString("qsv2mp4    %1%   %2/%3 已完成").arg(value / 10).arg(count[Done]).arg(n));
    if (!testing && isVisible())
        taskbar(HWND(winId()), value / 10,
                paused && !processing ? TBPF_PAUSED
                : processing          ? TBPF_NORMAL
                                      : TBPF_NOPROGRESS);
}
void App::updatePath() {
    int k = setting("out", 0).toInt();
    QString dir = setting("folder").toString();
    QString text = k == 2   ? (dir.isEmpty() ? "尚未选择输出目录" : QDir::toNativeSeparators(dir))
                   : k == 1 ? "与源文件相同"
                            : "源文件所在位置的 MP4 子文件夹";
    output->setText(output->fontMetrics().elidedText(text, Qt::ElideMiddle, qMax(290, output->width())));
    output->setToolTip(text);
    if (k != 2 || dir.isEmpty())
        dir = queue.items.isEmpty() ? base : QFileInfo(queue.items.first()->path).absolutePath();
    QStorageInfo vol(dir);
    disk->setText(vol.isReady() ? vol.rootPath().left(2) + "   可用 " + sizeText(vol.bytesAvailable())
                                : "存储空间未知");
    disk->setToolTip(QDir::toNativeSeparators(dir));
}
void App::browsePath() {
    auto path = QFileDialog::getExistingDirectory(this, "选择统一输出目录", setting("folder").toString());
    if (path.isEmpty())
        return;
    setPref("folder", path);
    setPref("out", 2);
    if (auto f = qobject_cast<QLineEdit *>(settings.value("folder")))
        f->setText(QDir::toNativeSeparators(path));
    if (auto c = qobject_cast<QComboBox *>(settings.value("out")))
        c->setCurrentIndex(2);
    updatePath();
    updateAll();
}
void App::chooseFiles(bool dir) {
    QStringList names;
    if (dir) {
        auto path =
            QFileDialog::getExistingDirectory(this, "选择含 QSV 的文件夹", setting("lastDir").toString());
        if (path.isEmpty())
            return;
        setPref("lastDir", path);
        names << path;
    } else {
        names = QFileDialog::getOpenFileNames(this, "添加 QSV 文件", setting("lastDir").toString(),
                                              "QSV 视频 (*.qsv)");
        if (names.isEmpty())
            return;
        setPref("lastDir", QFileInfo(names[0]).absolutePath());
    }
    importPaths(names);
}
void App::openFolder(QString path) {
    if (path.isEmpty() || !QDir(path).exists() || !QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
        QMessageBox::information(this, "打开目录", "目录不存在或暂时无法打开。");
}
void App::play(Entry t) {
    if (!QFileInfo::exists(t->target) || !QDesktopServices::openUrl(QUrl::fromLocalFile(t->target)))
        QMessageBox::warning(this, "播放失败", "找不到文件，或系统未设置 MP4 播放器。");
}
void App::showTasksMenu() {
    QMenu m(this);
    auto preview = m.addAction("预览输出文件名");
    auto failed = m.addAction("重试失败任务（检查原件）");
    failed->setEnabled(retryFailed->isEnabled() && !retryFailed->isHidden());
    auto missing = m.addAction("移除原件缺失的失败记录…");
    missing->setEnabled(canRemoveMissing());
    auto canceled = m.addAction("恢复已取消任务");
    m.addSeparator();
    auto logs = m.addAction("导出任务日志");
    auto done = m.addAction("移除已完成任务");
    auto all = m.addAction("清空队列（保留文件）");
    all->setEnabled(!processing && std::none_of(queue.items.begin(), queue.items.end(),
                                                [](const Entry &t) { return t->job; }));
    auto a = m.exec(bulk->mapToGlobal(QPoint(0, bulk->height())));
    if (!a)
        return;
    if (a == logs) {
        exportLog();
        return;
    }
    if (a == preview) {
        showNaming();
        return;
    }
    if (a == failed) {
        retryAvailable();
        return;
    }
    if (a == missing) {
        removeMissing();
        return;
    }
    if (a == all &&
        QMessageBox::question(this, "清空队列", "移除列表内的所有任务？磁盘上的视频文件将保留。",
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    db.transaction();
    for (auto &t : QList<Entry>(queue.items)) {
        if (a == all || (a == done && t->status == Done))
            erase(t);
        else if (a == canceled && t->status == Stopped)
            retry(t, -1, true);
    }
    db.commit();
    if (!queue.items.isEmpty())
        emit queue.dataChanged(queue.index(0, 0), queue.index(queue.rowCount() - 1, queue.columnCount() - 1));
    retryNotice.clear();
    setFilter(-1);
    updateAll();
    updatePath();
    schedule();
}
void App::showTaskMenu(Entry t, QPoint pt, bool hist) {
    if (!t || removingMissing)
        return;
    QMenu m(this);
    m.addAction("视频信息与日志", this, [this, t] { showDetails(t); });
    if (t->status == Done) {
        m.addAction("播放 MP4", this, [this, t] { play(t); });
        m.addAction("打开输出目录", this, [this, t] { openFolder(QFileInfo(t->target).absolutePath()); });
    }
    m.addAction("打开源文件目录", this, [this, t] { openFolder(QFileInfo(t->path).absolutePath()); });
    m.addAction("导出本条日志", this, [this, t] { exportLog(t); });
    m.addSeparator();
    if (hist)
        m.addAction("添加到转换队列", this, [this, t] { importPaths({t->path}); });
    else {
        if (t->job)
            m.addAction(t->status == Paused ? "继续此任务" : "暂停此任务", this, [this, t] {
                if (!t->job)
                    return;
                if (t->status == Paused && !processing) {
                    processing = true;
                    diskPaused = false;
                    setBusy(true);
                }
                pause(t, t->status != Paused);
                schedule();
            });
        if (t->job || t->status == Ready)
            m.addAction("取消此任务", this, [this, t] {
                cancel(t);
                schedule();
            });
        if (!t->job && t->status != Ready) {
            m.addAction("重新加入等待队列", this, [this, t] { retry(t); });
            if (t->status == Failed)
                m.addAction("允许重新编码 · 兼容模式", this, [this, t] {
                    if (QMessageBox::question(
                            this, "使用兼容模式",
                            "仅此任务改用 H.264 和 AAC 重新编码。画质可能变化，是否加入等待队列？",
                            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
                        retry(t, 1);
                });
        }
        m.addSeparator();
        m.addAction("上移", this, [this, t] { reorder(t, -1); })->setEnabled(t != queue.items.first());
        m.addAction("下移", this, [this, t] { reorder(t, 1); })->setEnabled(t != queue.items.last());
        m.addAction("从列表移除", this, [this, t] {
             erase(t);
             updateAll();
         })->setEnabled(!t->job);
    }
    m.exec(pt);
    updateAll();
}
void App::showDetails(Entry t) {
    QDialog dialog(this);
    dialog.setWindowTitle("任务详情");
    dialog.resize(660, 540);
    auto layout = stack(&dialog, 12, 22);
    auto title = label(QFileInfo(t->path).fileName(), "h2");
    title->setWordWrap(true);
    layout->addWidget(title);
    auto info = label(infoText(t) + (t->applied >= 0 ? "    ·    " + modes.value(t->applied) : ""), "muted");
    info->setWordWrap(true);
    layout->addWidget(info);
    const auto hint = t->sourceHint();
    auto desc = label(hint.isEmpty() ? t->statusText() + "    " + t->msg : hint);
    desc->setWordWrap(true);
    desc->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(desc);
    auto txt = new QPlainTextEdit;
    txt->setReadOnly(true);
    const auto log = t->logText();
    txt->setPlainText("原始文件   " + sizeText(t->bytes) + "\n" + QDir::toNativeSeparators(t->path) +
                      "\n\n输出文件   " + (t->outputSize ? sizeText(t->outputSize) : "—") + "\n" +
                      QDir::toNativeSeparators(t->target) + "\n\n转换日志\n" +
                      (log.isEmpty() ? "暂无日志" : log));
    layout->addWidget(txt, 1);
    auto btns = row();
    auto saveLog = button("  导出日志", "log");
    saveLog->setIcon(symbol("log", "#0a9978"));
    btns->addWidget(saveLog);
    btns->addStretch();
    auto ok = button("关闭", "", "primary");
    btns->addWidget(ok);
    layout->addLayout(btns);
    connect(saveLog, &QPushButton::clicked, this, [this, t] { exportLog(t); });
    connect(ok, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}
void App::exportLog(Entry t) {
    auto list = t ? QList<Entry>{t} : pages->currentIndex() == 1 ? history.items : queue.items;
    if (list.isEmpty())
        return;
    auto name = QFileDialog::getSaveFileName(
        this, "导出日志", "qsv2mp4-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss") + ".txt",
        "文本文件 (*.txt)");
    if (name.isEmpty())
        return;
    QSaveFile f(name);
    if (f.open(QIODevice::WriteOnly)) {
        for (auto &i : list)
            f.write((i->date + "   " + i->statusText() + "   " + i->msg + "\n" + i->path + "\n" +
                     i->target + "\n" + infoText(i) + "\n" + i->logText() + "\n\n")
                        .toUtf8());
        if (f.commit())
            return;
    }
    QMessageBox::warning(this, "导出失败", f.errorString());
}
void App::hideToTray() {
    if (tray->isVisible())
        hide();
}
void App::changeEvent(QEvent *e) {
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::WindowStateChange && isMinimized() && setting("minimize", false).toBool())
        QTimer::singleShot(0, this, [this] {
            if (isMinimized())
                hideToTray();
        });
}
void App::closeEvent(QCloseEvent *e) {
    if (closing || testing) {
        e->accept();
        return;
    }
    bool busy = processing || imports;
    for (auto &t : queue.items)
        if (t->job)
            busy = true;
    if (busy) {
        QMessageBox prompt(QMessageBox::Question, "仍有任务", "退出将中断当前任务，下次打开后可从头转换。",
                           QMessageBox::NoButton, this);
        QPushButton *bg = nullptr;
        if (tray->isVisible() && !quitNow)
            bg = prompt.addButton("后台运行", QMessageBox::AcceptRole);
        auto exit = prompt.addButton("退出程序", QMessageBox::DestructiveRole);
        auto no = prompt.addButton("取消", QMessageBox::RejectRole);
        prompt.setDefaultButton(bg ? bg : no);
        prompt.exec();
        quitNow = false;
        if (prompt.clickedButton() != exit) {
            if (bg && prompt.clickedButton() == bg)
                hideToTray();
            e->ignore();
            return;
        }
    }
    closing = true;
    setPref("geometry", saveGeometry());
    tray->hide();
    e->accept();
    qApp->quit();
}
void App::dragEnterEvent(QDragEnterEvent *e) {
    if (e->mimeData()->hasUrls()) {
        e->acceptProposedAction();
        drop->hovering = true;
        drop->update();
    }
}
void App::dragLeaveEvent(QDragLeaveEvent *e) {
    drop->hovering = false;
    drop->update();
    e->accept();
}
void App::dropEvent(QDropEvent *e) {
    QStringList names;
    for (auto &u : e->mimeData()->urls())
        if (u.isLocalFile())
            names << u.toLocalFile();
    drop->hovering = false;
    drop->update();
    e->acceptProposedAction();
    importPaths(names);
}
void App::renderTest(QString path, QString page) {
    selectPage(qBound(0, page.toInt(), 3));
    resize(1180, 760);
    QTimer::singleShot(180, this, [this, path] { qApp->exit(grab().save(path) ? 0 : 3); });
}
