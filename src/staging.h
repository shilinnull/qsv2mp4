#pragma once

#include <QString>
#include <functional>
#include <memory>

// One worker owns a staging directory and its disk reservations. Call
// inputComplete only once the extracted files no longer reference the source.
class Staging final {
public:
    using Checkpoint = std::function<void()>;
    using Paused = std::function<bool()>;
    using Progress = std::function<void(double)>;

    Staging(const QString &source, const QString &target, qint64 inputSize,
            Checkpoint check, Paused paused = {});
    ~Staging();
    Staging(const Staging &) = delete;
    Staging &operator=(const Staging &) = delete;

    QString path() const;
    QString filePath(const QString &name) const;
    bool accelerated() const;
    void checkpoint();
    void inputComplete(bool extracted);
    void commit(const QString &staged, const Progress &progress = {});

private:
    struct State;
    std::unique_ptr<State> d;
};
