// The Python backend inside this process (pybind11).
// Background operations run on a worker thread and report back as signals on the window's thread;
// the short questions a window asks while it is idle are answered directly.
#pragma once
#include <QJsonObject>
#include <QObject>
#include <QVariant>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>

#include "plan.h"

struct BackendOptions {
    QString codebase;        // the folder that holds the `app` package
    QString sitePackages;    // the backend's Python packages
    QString pythonHome;      // the Python runtime shipped with the program; empty for the system's
    QString appDataDir;      // preferences, journal, caches and models; empty for the user's own
    // For tests: "module:function" returning stand-in services, and the folders to import it from.
    QString contextFactory;
    QStringList extraPaths;
};

struct ExecutionResult {
    int succeeded = 0, failed = 0, skipped = 0;
    QStringList errors;
};

struct UndoTarget {
    qint64 id = 0;
    QString root;
};

struct UndoResult {
    int reversed = 0, skipped = 0;
    QStringList errors;
};

class Backend : public QObject {
    Q_OBJECT
public:
    explicit Backend(const BackendOptions &options, QObject *parent = nullptr);
    ~Backend() override;
    void start();
    bool isReady() const { return ready; }
    void shutdown();

    // Background operations. Each returns false when another one is still running.
    bool scan(const QString &root);
    bool apply(const QVector<PlanAction> &actions);
    bool undo(const UndoTarget &confirmed);
    bool fileArrivals(const QString &root, const QStringList &names);
    bool search(const QString &root, const QString &query);
    bool install();
    void cancel();

    // Preferences.
    QVariant setting(const QString &key) const;
    void saveSettings(const QVariantMap &values);

    // The local AI.
    bool aiAvailable() const;
    QString backendLabel() const;
    void prepareSearch();
    void releaseModel();
    void setSearchExclusions(const QStringList &patterns);

    // Folders and names.
    QString rootProblem(const QString &root) const;  // why a folder cannot be selected; empty when it can
    QString resolved(const QString &root) const;
    QStringList blockedRoots() const;
    QString typeLabel(const QString &name, bool isDir, bool executable) const;
    bool validFilename(const QString &name) const;

    // The plan on screen.
    bool checkEdit(const QVector<PlanAction> &actions, QVector<PlanAction> &valid, QString &reason);
    UndoTarget undoTarget() const;  // empty root when there is nothing to undo

    // New files in the watched folder.
    void notePresent(const QString &root);
    void forgetPending();
    QStringList readyArrivals(const QString &root, bool &waiting);

    // Facts shown by the dialogs.
    QString text(const QString &expression) const;  // a Python expression over the services object (`context`), as text

signals:
    void started();
    void startFailed(const QString &message);
    void status(const QString &message);
    void progress(double done, double total, const QString &name);
    void scanned(std::shared_ptr<Inventory> inventory, std::shared_ptr<Plan> plan);
    void applied(const ExecutionResult &result);
    void undone(const UndoResult &result);
    void arrivalsFiled(const QList<QPair<QString, QString>> &moved);
    void searched(const QJsonObject &payload);
    // Every operation ends with this: error is a message for the user, stopped means it was cancelled.
    void finished(const QString &kind, const QString &error, bool stopped);

private:
    bool run(const QString &kind, std::function<void()> prepare, const char *operation, std::function<void()> deliver);
    BackendOptions options;
    std::thread startupThread;
    std::atomic<bool> ready{false}, cancelRequested{false};
    QString kind;  // the operation in progress: "scan", "apply", "undo", "watch", "search" or "install"; empty when idle
    struct Objects;
    Objects *objects = nullptr;  // Python objects; touched only with the interpreter lock held
    double openedAt = 0;
};
Q_DECLARE_METATYPE(ExecutionResult)
Q_DECLARE_METATYPE(UndoResult)
