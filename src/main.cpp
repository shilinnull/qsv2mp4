#include "app.h"
#include <windows.h>
#include <objbase.h>

// 旧版以 LightQSV 作为应用名，配置与队列落在同名目录。改名后首次启动时
// 把这些文件复制过来，保留用户偏好和转换记录。
static void migrateLegacyData(const QString &dir) {
    if (QFileInfo::exists(dir + "/preferences.ini") || QFileInfo::exists(dir + "/queue.sqlite"))
        return;
    const QString local = qEnvironmentVariable(
        "LOCALAPPDATA", QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation));
    const QString legacy = local + "/LightQSV";
    if (!QFileInfo(legacy).isDir() ||
        QFileInfo(legacy).canonicalFilePath() == QFileInfo(dir).canonicalFilePath())
        return;
    for (const char *name : {"preferences.ini", "queue.sqlite", "queue.sqlite-wal", "queue.sqlite-shm"}) {
        const QString source = legacy + "/" + name;
        if (QFileInfo::exists(source))
            QFile::copy(source, dir + "/" + name);
    }
}
QString dataRoot() {
    const bool test = qApp->property("testRoot").isValid();
    QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (test)
        dir = qApp->property("testRoot").toString();
    QDir().mkpath(dir);
    if (!test)
        migrateLegacyData(dir);
    return dir;
}
static QSettings &config() {
    static QSettings st(dataRoot() + "/preferences.ini", QSettings::IniFormat);
    return st;
}
QVariant setting(const QString &key, QVariant value) {
    return config().value(key, value);
}
void setPref(const QString &key, const QVariant &value) {
    config().setValue(key, value);
}
QString mediaTool(const QString &name) {
    const QString local = QCoreApplication::applicationDirPath() + "/tools/" + name + ".exe";
    return QFileInfo::exists(local) ? local : QStandardPaths::findExecutable(name + ".exe");
}
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setApplicationName("qsv2mp4");
    app.setApplicationVersion("1.1.1");
    app.setApplicationDisplayName("qsv2mp4");
    app.setStyle("Fusion");
    QTranslator translator;
    if (translator.load("qtbase_zh_CN", QLibraryInfo::path(QLibraryInfo::TranslationsPath)))
        app.installTranslator(&translator);
    app.setWindowIcon(QIcon(":/logo.svg"));
    QStringList args = app.arguments().mid(1);
    bool shot = args.value(0) == "--render-ui", test = args.value(0) == "--batch-test";
    QTemporaryDir temp;
    if (shot || test) {
        if (!temp.isValid())
            return 3;
        app.setProperty("testRoot", temp.path());
        if (args.contains("--dark"))
            setPref("theme", 2);
    }
    QLockFile lock(dataRoot() + "/app.lock");
    lock.setStaleLockTime(0);
    if (!lock.tryLock(100)) {
        QMessageBox::information(nullptr, "qsv2mp4", "程序已在运行，请检查任务栏或系统托盘。");
        return 1;
    }
    if (shot && args.size() < 2)
        return 2;
    if (test && args.size() < 4)
        return 2;
    App win;
    if (test)
        win.batchTest(args.mid(3), args.at(1), args.at(2).toInt());
    else if (shot) {
        win.setAttribute(Qt::WA_DontShowOnScreen);
        win.show();
        if (args.size() > 3 && !args.at(3).startsWith("--"))
            win.importPaths({args.at(3)});
        QTimer::singleShot(args.size() > 3 ? 2600 : 500, &win,
                           [&] { win.renderTest(args.at(1), args.value(2)); });
    } else {
        win.show();
        if (!args.isEmpty())
            win.importPaths(args);
    }
    return app.exec();
}
