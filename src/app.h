#pragma once
#include <QtWidgets>
#include <QtSql>
#include "job.h"
#include <memory>

enum Status { Ready, Working, Paused, Done, Failed, Stopped };
enum class SourceState { Match, Missing, Changed };
const QStringList labels{"等待中", "转换中", "已暂停", "已完成", "失败", "已取消"};
const QStringList modes{"原画质优先", "兼容模式 · H.264", "压缩模式"};
struct Item {
    QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    QString path, relative, target, stage, msg, speed, eta, date, fingerprint, log;
    qint64 bytes = 0, outputSize = 0, modified = 0, outputTime = 0;
    int pos = 0, retry = 0, applied = -1, cleanup = 0;
    QString archive;
    QVariantMap meta;
    double progress = 0;
    Status status = Ready;
    Job *job = nullptr;
    bool canceled = false, removed = false, previewAttempted = false;
    SourceState sourceState() const;
    bool missingCandidate() const;
    QString statusText() const;
    QString sourceHint() const;
    QString logText() const;
};
using Entry = std::shared_ptr<Item>;
QString sizeText(qint64 n);
QString clockText(double seconds);
QString infoText(const Entry &t);
QIcon symbol(const QString &key, QString color, int px = 19);
QString styleSheetFor(bool dark);
QLabel *label(QString text, QString id = "");
QPushButton *button(QString title, QString icon = "", QString id = "", QString tip = "");
QWidget *panel(QString id = "card");
QVariant setting(const QString &key, QVariant value = {});
void setPref(const QString &key, const QVariant &value);
QString dataRoot();
QString mediaTool(const QString &name);

class TaskModel : public QAbstractTableModel {
  public:
    QList<Entry> items;
    bool history = false;
    int rowCount(const QModelIndex &p = {}) const override {
        return p.isValid() ? 0 : items.size();
    }
    int columnCount(const QModelIndex &p = {}) const override {
        return p.isValid() ? 0 : 5;
    }
    QVariant data(const QModelIndex &, int) const override;
    QVariant headerData(int, Qt::Orientation, int) const override;
    void add(QList<Entry> list, bool first = false);
    void erase(const Entry &t);
    void updateRow(const Entry &t);
    void moveRowAt(int, int);
};
class TaskView : public QStyledItemDelegate {
  public:
    bool dark = false;
    explicit TaskView(QObject *parent) : QStyledItemDelegate(parent) {}
    void paint(QPainter *, const QStyleOptionViewItem &, const QModelIndex &) const override;
};
class DropBox : public QWidget {
  public:
    bool dark = false, hovering = false;
    std::function<void()> pick;
    DropBox();
    void paintEvent(QPaintEvent *) override;
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()))
            pick();
    }
};
struct ImportFile {
    QString path, relative;
    qint64 size, modified;
};
class App final : public QMainWindow {
  public:
    App();
    ~App();
    void importPaths(QStringList);
    void renderTest(QString path, QString page);
    void batchTest(QStringList files, QString target, int mode);

  private:
    QString base = dataRoot();
    QSqlDatabase db;
    TaskModel queue, history;
    QSortFilterProxyModel filter;
    QThreadPool probes;
    bool dark = false, processing = false, closing = false, quitNow = false, testing = false,
         diskPaused = false;
    bool eventQueued = false, retryScanning = false, checkingOutputs = false, removingMissing = false;
    int activePreviews = 0;
    QString retryNotice;
    int imports = 0, selectedFilter = -1, sessionOk = 0, sessionFail = 0, nextNumber = 1;
    QSet<QString> paths;
    QStackedWidget *pages, *body;
    QTableView *table, *records;
    DropBox *drop;
    QComboBox *mode, *threads, *power;
    QPushButton *folder, *start, *bulk, *themeBtn, *more, *stop, *open, *retryFailed;
    QList<QPushButton *> nav, tabs;
    QLabel *disk, *total, *details, *output, *overview, *historyEmpty;
    QProgressBar *bar;
    QSystemTrayIcon *tray;
    QTimer refresh, storage;
    QMap<QString, QWidget *> settings;
    QWidget *taskPage(), *historyPage(), *preferences(), *about();
    QTableView *makeTable(bool);
    void selectPage(int);
    void applyTheme();
    void updateAll();
    void updatePath();
    void showTasksMenu();
    void chooseFiles(bool directory);
    void browsePath();
    void openFolder(QString path);
    void showTaskMenu(Entry t, QPoint point, bool hist = false);
    void showDetails(Entry);
    void showNaming();
    void setFilter(int);
    void play(Entry);
    void erase(Entry, bool alreadyDeleted = false);
    void reorder(Entry, int);
    void clearHistory();
    void save(Entry, bool historic = false);
    void restore();
    void checkOutputs();
    void retryAvailable();
    bool canRemoveMissing() const;
    void removeMissing(QSet<QString> confirmed = {});
    void probeVisibleRows();
    void maybeProbe(Entry);
    JobOptions options(Entry, int) const;
    QString destination(Entry t, int n, QSet<QString> &claimed, bool check = true) const;
    void schedule();
    void pump();
    void run(Entry);
    void finish(Entry, bool, QString, bool);
    void pause(Entry, bool);
    void cancel(Entry);
    void retry(Entry, int overrideMode = -1, bool batch = false);
    void toggleAll();
    void stopAll();
    void afterQueue();
    void setBusy(bool);
    void hideToTray();
    void exportLog(Entry t = {});
    void closeEvent(QCloseEvent *) override;
    void dragEnterEvent(QDragEnterEvent *) override;
    void dragLeaveEvent(QDragLeaveEvent *) override;
    void dropEvent(QDropEvent *) override;
    void changeEvent(QEvent *) override;
};
