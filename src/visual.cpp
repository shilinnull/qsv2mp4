#include "app.h"
#include <QSvgRenderer>

QLabel *label(QString s, QString id) {
    auto *w = new QLabel(s);
    w->setObjectName(id);
    w->setTextFormat(Qt::PlainText);
    return w;
}
QWidget *panel(QString id) {
    auto *w = new QWidget;
    w->setObjectName(id);
    w->setAttribute(Qt::WA_StyledBackground);
    return w;
}
QPushButton *button(QString text, QString icon, QString id, QString tip) {
    auto *b = new QPushButton(text);
    b->setObjectName(id);
    b->setProperty("glyph", icon);
    b->setCursor(Qt::PointingHandCursor);
    b->setIconSize({18, 18});
    b->setToolTip(tip);
    if (!tip.isEmpty())
        b->setAccessibleName(tip);
    return b;
}
QIcon symbol(const QString &key, QString color, int px) {
    static const QHash<QString, QString> paths{
        {"convert",
         "M3 9h18v10q0 2-2 2H5q-2 0-2-2z M3 9V5q0-2 2-2h14q2 0 2 2v4 M7 3l3 6m4-6 3 6 M10 12.5v5l4-2.5z"},
        {"history", "M3 11a9 9 0 1 1 2 7M3 4v7h6M12 7v6l4 2"},
        {"settings", "M10 3l-1 2-2 1-2-.2-2 3 1.5 2v2L3 15l2 3 2-.2 2 1 1 2h4l1-2 2-1 2 .2 2-3-1.5-2v-2L21 "
                     "9l-2-3-2 .2-2-1L14 3z M15.5 12a3.5 3.5 0 1 1-7 0 3.5 3.5 0 1 1 7 0"},
        {"info", "M21 12a9 9 0 1 1-18 0 9 9 0 1 1 18 0M12 11v5m0-9v.3"},
        {"plus", "M5 12h14M12 5v14"},
        {"folder", "M2.5 18V6q0-2 2-2H9l2.5 3H19q2 0 2 2v9q0 2-2 2H5q-2.5 0-2.5-2Z M3 10h18"},
        {"open", "M3 17V6q0-2 2-2h4l2 3h8q1 0 1 1 M3 19l3-8h16l-3 9H3Z"},
        {"drive", "M3 13l3-9h12l3 9M3 13h18v6H3ZM6 16h.5M10 16h.5"},
        {"play", "M6 4L20 12L6 20Z"},
        {"pause", "M8 5v14M16 5v14"},
        {"stop", "M5 5h14v14H5Z"},
        {"more", "M5 11.5a.6.6 0 1 1 0 1.2.6.6 0 1 1 0-1.2 M12 11.5a.6.6 0 1 1 0 1.2.6.6 0 1 1 0-1.2 M19 "
                 "11.5a.6.6 0 1 1 0 1.2.6.6 0 1 1 0-1.2"},
        {"moon", "M20 14a8.5 8.5 0 0 1-10-11A9.2 9.2 0 1 0 20 14Z"},
        {"sun", "M17 12a5 5 0 1 1-10 0 5 5 0 1 1 10 0M12 1v2m0 18v2M1 12h2m18 0h2M4 4l1.6 1.6M18.4 18.4L20 "
                "20M20 4l-1.6 1.6M5.6 18.4L4 20"},
        {"tune", "M3 7h6m4 0h8M3 17h10m4 0h4M9 5h4v4H9zm4 10h4v4h-4z"},
        {"bin", "M4 6h16M9 6V3h6v3M6 7l1 14h10l1-14M10 10v7M14 10v7"},
        {"log", "M5 3h10l4 4v14H5ZM9 11h6M9 15h6"}};
    QString name = "ic" + key + color + QString::number(px);
    QPixmap pix;
    if (!QPixmapCache::find(name, &pix)) {
        pix = QPixmap(px * 2, px * 2);
        pix.fill(Qt::transparent);
        QSvgRenderer svg(
            QString(
                "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24'><path stroke='%1' "
                "stroke-width='1.85' stroke-linecap='round' stroke-linejoin='round' fill='%2' d='%3'/></svg>")
                .arg(color, key == "play" ? color : "none", paths.value(key))
                .toUtf8());
        QPainter p(&pix);
        svg.render(&p);
        p.end();
        pix.setDevicePixelRatio(2);
        QPixmapCache::insert(name, pix);
    }
    return QIcon(pix);
}
QString styleSheetFor(bool d) {
    QString s = R"QSS(
    * {outline:none;}
    QWidget{color:$ink;font-family:"Microsoft YaHei UI";font-size:14px;}
    QMainWindow,QDialog,QWidget#root {background:$bg;}
    QLabel,QStackedWidget,QScrollArea, QScrollArea>QWidget>QWidget {background:transparent;border:none;}
    QWidget#side{background:$panel;border-right:1px solid $line;}
    QWidget#card {background:$panel;border:1px solid $line;border-radius:14px;}
    QWidget#sep {background:$line;}
    QLabel#brand{font-size:19px;font-weight:700;}
    QLabel#h1{font-size:24px;font-weight:700;}
    QLabel#h2{font-size:16px;font-weight:600;}
    QLabel#small{font-size:12px;color:$muted;}
    QLabel#muted,QLabel#details{font-size:13px;color:$muted;}
    QLabel#pill{background:$tint;color:$deep;padding:5px 10px;border-radius:10px;font-size:12px;font-weight:600;}
    QLabel#field{font-size:13px;font-weight:600;}
    QPushButton,QLineEdit,QComboBox,QSpinBox,QPlainTextEdit {
       background:$panel;border:1px solid $line;border-radius:8px;padding:7px 12px;min-height:20px;}
    QPlainTextEdit{selection-background-color:#079871;}
    QPushButton{font-weight:500;}
    QPushButton:hover,QComboBox:hover,QLineEdit:focus,QSpinBox:focus {border-color:#10b981;background:$soft;}
    QPushButton:pressed{background:$tint;}
    QPushButton#primary,QPushButton#start{background:$accent;border:1px solid $accent;color:white;font-weight:600;padding:8px 16px;}
    QPushButton#start{font-size:15px;min-width:120px;padding:11px 15px;border-radius:10px;}
    QPushButton#primary:hover,QPushButton#start:hover{background:#008967;}
    QPushButton#primary:pressed,QPushButton#start:pressed{background:#00775d;}
    QPushButton#nav,QPushButton#flat,QPushButton#filter,QPushButton#link{border:none;background:transparent;color:$muted;}
    QPushButton#nav{text-align:left;padding:12px 16px;font-size:15px;border-radius:10px;}
    QPushButton#nav:hover,QPushButton#filter:hover,QPushButton#flat:hover{background:$soft;}
    QPushButton#nav:checked,QPushButton#filter:checked{color:$deep;background:$tint;font-weight:600;}
    QPushButton#filter{padding:6px 11px;font-size:13px;}
    QPushButton#link{color:$deep;padding:6px 8px;}
    QPushButton#link:hover{background:$tint;}
    QPushButton#flat{padding:7px;}
    QPushButton:disabled,QComboBox:disabled,QLabel:disabled,QSpinBox:disabled{color:$muted;}
    QPushButton#start:disabled{background:$disabled;border-color:$disabled;color:#ffffff;}
    QComboBox{padding-right:34px;}
    QComboBox::drop-down{border:0;width:30px;}
    QComboBox::down-arrow{image:url(:/down.svg);width:14px;height:14px;}
    QMenu,QComboBox QAbstractItemView{background:$panel;color:$ink;padding:5px;border:1px solid $line;border-radius:8px;selection-background-color:$tint;selection-color:$deep;}
    QMenu::item{padding:8px 28px 8px 18px;border-radius:5px;}
    QMenu::item:selected{background:$tint;color:$deep;}
    QMenu::separator{height:1px;background:$line;margin:4px;}
    QToolTip{background:$panel;color:$ink;padding:5px;border:1px solid $line;}
    QProgressBar{border:none;border-radius:3px;height:6px;background:$track;max-height:6px;}
    QProgressBar::chunk{border-radius:3px;background:#10b981;}
    QTableView{background:$panel;border:none;gridline-color:$line;selection-background-color:$tint;}
    QHeaderView{background:$soft;border:0;padding:0;}
    QHeaderView::section{background:$soft;color:$muted;font-size:12px;border:0;padding:7px 10px;text-align:left;}
    QScrollBar:vertical{width:9px;margin:0;background:transparent;}
    QScrollBar::handle:vertical{background:$line;min-height:30px;border-radius:4px;}
    QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical{height:0;}
    QCheckBox{spacing:9px;padding:5px 0;}
    QCheckBox::indicator{width:16px;height:16px;border:1px solid $disabled;border-radius:5px;background:$panel;}
    QCheckBox::indicator:checked{background:#059f78;border-color:#059f78;image:url(:/check.svg);}
    QTabWidget::pane{background:$panel;border:1px solid $line;border-radius:10px;}
    QTabBar::tab{color:$muted;padding:13px 20px;border-bottom:3px solid transparent;}
    QTabBar::tab:selected{color:$deep;border-color:#10b981;font-weight:600;}
    )QSS";
    return s.replace("$ink", d ? "#e8efef" : "#192a30")
        .replace("$muted", d ? "#a3b6bb" : "#61727d")
        .replace("$line", d ? "#354248" : "#dfe7e8")
        .replace("$panel", d ? "#20292e" : "#ffffff")
        .replace("$bg", d ? "#141b20" : "#f5f8fa")
        .replace("$soft", d ? "#29353a" : "#f5f8f9")
        .replace("$deep", d ? "#54deb5" : "#00795d")
        .replace("$tint", d ? "#183f37" : "#e2f8ef")
        .replace("$disabled", d ? "#47665e" : "#98cbbd")
        .replace("$accent", "#049c75")
        .replace("$track", d ? "#374549" : "#e6eeed");
}
DropBox::DropBox() {
    setMinimumHeight(246);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover);
    setAccessibleName("拖入 QSV 文件或文件夹，点击选择文件");
}
void DropBox::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    bool active = hovering || underMouse();
    p.setBrush(QColor(active ? (dark ? "#173831" : "#eefbf6") : (dark ? "#20292e" : "#ffffff")));
    QPen border(QColor(active ? "#0db487" : (dark ? "#41665e" : "#afcfc4")), 1.6, Qt::DashLine);
    border.setDashPattern({5, 4});
    p.setPen(border);
    p.drawRoundedRect(rect().adjusted(2, 2, -2, -2), 15, 15);
    int h = qBound(112, height() * 43 / 100, 185), top = (height() - h - 70) / 2;
    QSvgRenderer art(QStringLiteral(":/landscape.svg"));
    art.render(&p, QRectF((width() - h * 1.905) / 2, top, h * 1.905, h));
    p.setPen(QColor(dark ? "#e3f2ed" : "#1a3234"));
    QFont f = font();
    f.setBold(true);
    f.setPixelSize(20);
    p.setFont(f);
    p.drawText(0, top + h + 3, width(), 34, Qt::AlignCenter,
               hovering ? "松开鼠标，添加到队列" : "拖入 QSV 文件或文件夹");
    f.setBold(false);
    f.setPixelSize(14);
    p.setFont(f);
    p.setPen(QColor(dark ? "#91b5af" : "#70838b"));
    p.drawText(0, top + h + 42, width(), 25, Qt::AlignCenter, "点击此处选择文件，支持批量转换");
}
