// Desktop scan → preview → apply → undo workflow.
#pragma once
#include <QButtonGroup>
#include <QFileSystemWatcher>
#include <QFrame>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QSystemTrayIcon>
#include <QTimer>
#include <functional>

#include "backend.h"
#include "preview_panel.h"
#include "search_panel.h"
#include "startup.h"
#include "title_bar.h"

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(Backend *backend, const EarlySettings &settings);
    void backendReady();
    void showFirstRunIfNeeded();
    void showView(int index);
    void setTheme(const QString &name);  // "light" or "dark"
    // The operation this window started and is waiting for; empty when idle.
    QString job() const { return jobKind; }

    PreviewPanel *preview;
    SearchPanel *searchPanel;
    TitleBar *titleBar;
    QStackedWidget *pages;
    QLineEdit *path;
    QPushButton *browse, *scan, *apply, *undo, *setup, *settings;
    QLabel *banner, *status, *backendLabel;
    QProgressBar *progress;
    QButtonGroup *viewButtons;
    QWidget *organizeTools;
    QSystemTrayIcon *tray;
    std::shared_ptr<Inventory> inventory;
    std::shared_ptr<Plan> plan;
    // Replace the confirmation question in tests: returns whether the user said yes.
    std::function<bool(const QString &title, const QString &question)> confirm;
    std::function<void(const QString &title, const QString &text)> warn;

    void startScan();
    void applyPlan();
    void undoBatch();
    void startSearch(const QString &query);
    void cancelSearch();
    void openSetup();
    void openSettings();
    void invalidate();
    // Puts a finished scan on screen.
    void showPlan(std::shared_ptr<Inventory> scanned, std::shared_ptr<Plan> planned);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    class QHBoxLayout *buildToolbar(class QVBoxLayout *layout);
    void buttons();
    bool watching() const;
    void armWatch();
    QString watchRoot() const;
    void learnScan();
    void checkArrivals();
    void askModel(const QString &root, const QStringList &names);
    void started(const QString &kind);
    void jobFinished(const QString &kind, const QString &error, bool stopped);
    void searchFinished(const QString &error, bool stopped);
    void showBanner(const QString &text);
    bool working() const;  // a scan, apply, undo or new-file filing is running

    Backend *backend;
    QString themesDir;
    QFileSystemWatcher *watcher;
    QTimer *arrivalTimer;
    QString jobKind;  // the operation the window started
    bool cancelRequested = false, closePending = false, aiAvailable = false, undoAvailable = false;
    bool watchReady = false;  // a scan of the watched folder has recorded what an apply needs
    // Results held until the operation's end is reported.
    std::shared_ptr<Inventory> scannedInventory;
    std::shared_ptr<Plan> scannedPlan;
    ExecutionResult applyResult;
    UndoResult undoResult;
    QList<QPair<QString, QString>> filed;
    QJsonObject searchPayload;
};
