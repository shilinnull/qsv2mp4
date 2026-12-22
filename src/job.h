#pragma once

#include <QThread>
#include <QVariantMap>
#include <atomic>

struct JobOptions {
    QString source, target, ffmpeg, ffprobe;
    int mode = 0; // 0: remux, 1: H.264, 2: custom compression
    QString codec = "libx265", resolution, preset = "medium", hardware = "auto";
    int videoKbps = 0, audioKbps = 192, fps = 0, crf = 23, cpu = 0;
    bool faststart = true;
    int parallelism = 1;
    bool hasThumbnail = false;
    bool quickCheck = false; // Only for remuxes which keep their input.
};

// For a background preview. Unknown metadata is omitted. Never unpacks a full QSV.
QVariantMap probeSource(const JobOptions &opt);

class Job final : public QThread {
    Q_OBJECT
public:
    explicit Job(JobOptions opt, QObject *parent = nullptr);
    ~Job() override;
    void setPaused(bool pause);
    void cancel();

signals:
    void progress(double percent, QString stage, QString speed, QString eta);
    void metadata(QVariantMap info);
    void logLine(QString text);
    void result(bool ok, QString message, bool retryable);

protected:
    void run() override;

private:
    friend class JobRunner;
    const JobOptions options;
    std::atomic_bool paused{false};
    std::atomic_bool stopping{false};
};
