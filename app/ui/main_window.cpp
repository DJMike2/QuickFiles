#include "main_window.h"

#include <QCloseEvent>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QMenu>
#include <QMessageBox>
#include <QStatusBar>
#include <QStyle>
#include <QVBoxLayout>

#include "first_run_dialog.h"
#include "settings_dialog.h"
#include "theme.h"

namespace {
const char *APP_NAME = "QuickFiles";
}

MainWindow::MainWindow(Backend *backend, const EarlySettings &early) : backend(backend), themesDir(early.themesDir) {
    setWindowTitle(APP_NAME);
    setObjectName("mainWindow");
    // The minimize/maximize hints keep taskbar minimize and Win+arrow snapping on a frameless window.
    setWindowFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowSystemMenuHint | Qt::WindowMinMaxButtonsHint);
    setAttribute(Qt::WA_TranslucentBackground);
    titleBar = new TitleBar(this);
    setMenuWidget(titleBar);
    resize(1200, 750);
    setMinimumSize(1060, 680);
    auto *central = new QWidget;
    setCentralWidget(central);
    auto *layout = new QVBoxLayout(central);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    QHBoxLayout *toolbar = buildToolbar(layout);
    path->setText(early.allowedRoot);
    banner = new QLabel;
    banner->setObjectName("banner");
    banner->setTextFormat(Qt::PlainText);
    banner->setWordWrap(true);
    banner->hide();
    layout->addWidget(banner);
    pages = new QStackedWidget;
    layout->addWidget(pages, 1);
    preview = new PreviewPanel;
    preview->typeLabel = [backend](const QString &name, bool isDir, bool executable) { return backend->typeLabel(name, isDir, executable); };
    preview->validFilename = [backend](const QString &name) { return backend->validFilename(name); };
    preview->checkEdit = [backend](const QVector<PlanAction> &actions, QVector<PlanAction> &checked, QString &reason) {
        return backend->checkEdit(actions, checked, reason);
    };
    connect(preview, &PreviewPanel::planChanged, this, [this] {
        plan = preview->plan;
        status->setText(QString("Plan updated: %1 operations").arg(grouped(plan->actions.size())));
        buttons();
    });
    connect(preview, &PreviewPanel::editRejected, this, [this](const QString &reason) { status->setText("Edit rejected: " + reason); });
    pages->addWidget(preview);
    searchPanel = new SearchPanel(this);
    searchPanel->folder->setText(early.searchRoot);
    connect(searchPanel, &SearchPanel::searchRequested, this, &MainWindow::startSearch);
    connect(searchPanel, &SearchPanel::cancelRequested, this, &MainWindow::cancelSearch);
    connect(searchPanel->query, &QLineEdit::textEdited, this, [this](const QString &text) {
        // Typing takes seconds, about as long as loading the models after they were released.
        if (!text.trimmed().isEmpty() && jobKind.isEmpty() && this->backend->isReady())
            this->backend->prepareSearch();
    });
    pages->addWidget(searchPanel);
    toolbar->insertWidget(1, searchPanel->scopeBar, 1);
    progress = new QProgressBar;
    progress->setFixedSize(160, 14);
    progress->setTextVisible(false);
    progress->hide();
    statusBar()->setSizeGripEnabled(true);
    statusBar()->addWidget(progress);
    status = new QLabel("Ready");
    status->setObjectName("statusLabel");
    status->setTextFormat(Qt::PlainText);
    statusBar()->addWidget(status, 1);
    backendLabel = new QLabel;
    backendLabel->setObjectName("statusLabel");
    statusBar()->addPermanentWidget(backendLabel);
    showView(0);
    if (!early.windowGeometry.isEmpty())
        restoreGeometry(QByteArray::fromBase64(early.windowGeometry));
    watcher = new QFileSystemWatcher(this);
    arrivalTimer = new QTimer(this);
    arrivalTimer->setSingleShot(true);
    arrivalTimer->setInterval(2000);
    connect(watcher, &QFileSystemWatcher::directoryChanged, this, [this] {
        if (!closePending && watching())
            arrivalTimer->start();
    });
    connect(arrivalTimer, &QTimer::timeout, this, &MainWindow::checkArrivals);
    tray = new QSystemTrayIcon(style()->standardIcon(QStyle::SP_DirIcon), this);
    tray->setToolTip(APP_NAME);
    auto *trayMenu = new QMenu(this);
    auto showFromTray = [this] {
        showNormal();
        raise();
        activateWindow();
    };
    trayMenu->addAction("Show", this, showFromTray);
    trayMenu->addAction("Quit", this, &QWidget::close);
    tray->setContextMenu(trayMenu);
    connect(tray, &QSystemTrayIcon::activated, this, [showFromTray](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger)
            showFromTray();
    });
    winId();
    new EdgeResizer(this);
    setTheme(early.theme);
    buttons();

    connect(backend, &Backend::status, this, [this](const QString &message) {
        if (jobKind == "search")
            searchPanel->setStatus(message);
        else if (working())
            status->setText(message);
    });
    connect(backend, &Backend::progress, this, [this](double done, double total, const QString &name) {
        if (jobKind == "search") {
            searchPanel->setStatus(name);
        } else if (working()) {
            progress->setRange(0, total ? 1000 : 0);
            if (total)
                progress->setValue(int(done / total * 1000));
            status->setText(QString("%1 %2/%3: %4").arg(jobKind.left(1).toUpper() + jobKind.mid(1), grouped(qlonglong(done)),
                                                         grouped(qlonglong(total)), QFileInfo(name).fileName()));
        }
    });
    connect(backend, &Backend::scanned, this, [this](std::shared_ptr<Inventory> scanned, std::shared_ptr<Plan> planned) {
        scannedInventory = scanned;
        scannedPlan = planned;
    });
    connect(backend, &Backend::applied, this, [this](const ExecutionResult &result) { applyResult = result; });
    connect(backend, &Backend::undone, this, [this](const UndoResult &result) { undoResult = result; });
    connect(backend, &Backend::arrivalsFiled, this, [this](const QList<QPair<QString, QString>> &moved) { filed = moved; });
    connect(backend, &Backend::searched, this, [this](const QJsonObject &payload) { searchPayload = payload; });
    connect(backend, &Backend::finished, this, [this](const QString &kind, const QString &error, bool stopped) {
        if (kind == "search")
            searchFinished(error, stopped);
        else if (kind != "install")
            jobFinished(kind, error, stopped);
    });
}

QHBoxLayout *MainWindow::buildToolbar(QVBoxLayout *layout) {
    auto *toolbarFrame = new QFrame;
    toolbarFrame->setObjectName("toolbar");
    toolbarFrame->setFixedHeight(44);
    auto *toolbar = new QHBoxLayout(toolbarFrame);
    toolbar->setContentsMargins(10, 5, 10, 5);
    toolbar->setSpacing(6);
    layout->addWidget(toolbarFrame);
    // Organize and AI Search share the toolbar; folder controls only apply to Organize.
    organizeTools = new QWidget;
    organizeTools->setObjectName("organizeTools");
    auto *tools = new QHBoxLayout(organizeTools);
    tools->setContentsMargins(0, 0, 0, 0);
    tools->setSpacing(6);
    auto *folderLabel = new QLabel("Folder:");
    folderLabel->setObjectName("toolbarLabel");
    tools->addWidget(folderLabel);
    path = new QLineEdit;
    path->setMinimumWidth(200);
    connect(path, &QLineEdit::textEdited, this, [this] { invalidate(); });
    tools->addWidget(path, 1);
    browse = new QPushButton("Browse…");
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, "Select folder", path->text());
        if (!folder.isEmpty()) {
            path->setText(folder);
            backend->saveSettings({{"allowed_root", folder}});
            invalidate();
        }
    });
    scan = new QPushButton("Scan");
    connect(scan, &QPushButton::clicked, this, &MainWindow::startScan);
    apply = new QPushButton("Apply");
    apply->setObjectName("applyBtn");
    connect(apply, &QPushButton::clicked, this, &MainWindow::applyPlan);
    undo = new QPushButton("⟲ Undo");
    undo->setObjectName("undoBtn");
    connect(undo, &QPushButton::clicked, this, &MainWindow::undoBatch);
    for (QPushButton *button : {browse, scan, apply, undo}) {
        button->setFixedHeight(28);
        tools->addWidget(button);
    }
    toolbar->addWidget(organizeTools, 1);
    toolbar->addStretch();
    auto *separator = new QFrame;
    separator->setFrameShape(QFrame::VLine);
    separator->setStyleSheet("color:#ccc;");
    toolbar->addWidget(separator);
    toolbar->addWidget(new QLabel("View:"));
    viewButtons = new QButtonGroup(this);
    const std::pair<QString, QString> views[] = {{"Organize", "left"}, {"AI Search", "right"}};
    for (int index = 0; index < 2; ++index) {
        auto *button = new QPushButton(views[index].first);
        button->setObjectName("viewBtn");
        button->setCheckable(true);
        button->setFixedHeight(28);
        button->setStyleSheet(QString("QPushButton#viewBtn { border-top-%1-radius:4px; border-bottom-%1-radius:4px; }").arg(views[index].second));
        viewButtons->addButton(button, index);
        toolbar->addWidget(button);
    }
    connect(viewButtons, &QButtonGroup::idClicked, this, &MainWindow::showView);
    setup = new QPushButton("⬇ Setup AI");
    setup->setFixedHeight(28);
    setup->setToolTip("Download AI engine and model");
    connect(setup, &QPushButton::clicked, this, &MainWindow::openSetup);
    toolbar->addWidget(setup);
    settings = new QPushButton("⚙");
    settings->setObjectName("iconBtn");
    settings->setFixedSize(28, 28);
    settings->setToolTip("Settings");
    connect(settings, &QPushButton::clicked, this, &MainWindow::openSettings);
    toolbar->addWidget(settings);
    return toolbar;
}

void MainWindow::backendReady() {
    // The saved preferences are the backend's; the early copy only bridged the moment before it loaded.
    path->setText(backend->setting("allowed_root").toString());
    searchPanel->folder->setText(backend->setting("search_root").toString());
    setTheme(backend->setting("theme").toString());
    buttons();
    if (watching())
        armWatch();
}

void MainWindow::setTheme(const QString &name) {
    applyTheme(name, themesDir);
    preview->setDark(name == "dark");
    searchPanel->setDark(name == "dark");
}

void MainWindow::showView(int index) {
    viewButtons->button(index)->setChecked(true);
    pages->setCurrentIndex(index);
    organizeTools->setVisible(index == 0);
    searchPanel->scopeBar->setVisible(index == 1);
}

bool MainWindow::working() const { return !jobKind.isEmpty() && jobKind != "search"; }

void MainWindow::buttons() {
    const bool ready = backend->isReady();
    const bool busy = !jobKind.isEmpty();
    if (ready && !busy) {
        // Asked only while idle: the backend answers at once then, and nothing changes during an operation.
        aiAvailable = backend->aiAvailable();
        undoAvailable = !backend->undoableRoot().isEmpty();
        backendLabel->setText(QString("  %1  ").arg(backend->backendLabel()));
    }
    apply->setEnabled(ready && !busy && aiAvailable && plan && !plan->actions.isEmpty());
    undo->setEnabled(ready && !busy && undoAvailable);
    const bool scanning = jobKind == "scan";
    scan->setText(scanning ? "Stop" : "Scan");
    scan->setObjectName(scanning ? "stopBtn" : "");
    scan->style()->unpolish(scan);
    scan->style()->polish(scan);
    scan->setEnabled(ready && (!busy || scanning));
    for (QWidget *widget : std::initializer_list<QWidget *>{path, browse, setup, settings})
        widget->setEnabled(ready && !busy);
    // Preview edits only change the pending plan; search never consumes it.
    preview->setEnabled(!working());
    setup->setVisible(ready && !aiAvailable);
    searchPanel->setExternalBusy(!ready || working());
}

// ---- watching for new files

bool MainWindow::watching() const { return backend->isReady() && backend->setting("watch_new_files").toBool(); }

void MainWindow::armWatch() {
    if (!watcher->directories().isEmpty())
        watcher->removePaths(watcher->directories());
    arrivalTimer->stop();
    backend->forgetPending();
    if (closePending || !watching()) {
        tray->hide();
        return;
    }
    const QString root = watchRoot();
    if (!root.isEmpty()) {
        watcher->addPath(root);
        backend->notePresent(root);
    }
    if (QSystemTrayIcon::isSystemTrayAvailable())
        tray->show();
}

QString MainWindow::watchRoot() const {
    const QString root = path->text().trimmed();
    if (!backend->rootProblem(root).isEmpty())
        return {};
    const QString resolved = backend->resolved(root);
    return QFileInfo(resolved).isDir() ? resolved : QString();
}

void MainWindow::learnScan() {
    if (inventory)
        watchReady = inventory->authorized;
    const QString root = watchRoot();
    if (!root.isEmpty() && watching())
        backend->notePresent(root);
}

void MainWindow::checkArrivals() {
    if (closePending)
        return;
    if (!watching() || !jobKind.isEmpty()) {
        if (watching())
            arrivalTimer->start();
        return;
    }
    const QString root = watchRoot();
    if (root.isEmpty() || !watchReady)
        return;
    bool waiting = false;
    const QStringList ready = backend->readyArrivals(root, waiting);
    if (!ready.isEmpty())
        askModel(root, ready);
    if (waiting)
        arrivalTimer->start();
}

void MainWindow::askModel(const QString &root, const QStringList &names) {
    if (!watchReady) {
        status->setText("New files will be organized after the next scan.");
        return;
    }
    if (!backend->aiAvailable()) {
        status->setText("Local AI is not set up, so the new file was left in place.");
        return;
    }
    if (!jobKind.isEmpty())
        return;
    started("watch");
    backend->fileArrivals(root, names);
}

// ---- the organizer

void MainWindow::invalidate() {
    plan.reset();
    inventory.reset();
    watchReady = false;
    preview->clear();
    buttons();
    if (watching())
        armWatch();
}

void MainWindow::showPlan(std::shared_ptr<Inventory> scanned, std::shared_ptr<Plan> planned) {
    inventory = scanned;
    plan = planned;
    preview->setPlan(inventory, plan);
    status->setText(QString("%1 files · %2 changes · %3 unchanged · %4 skipped · %5 scan errors")
                        .arg(grouped(inventory->totalFiles), grouped(plan->actions.size()), grouped(plan->excludedCount),
                             grouped(inventory->skippedCount), grouped(inventory->errorCount)));
    showBanner(plan->warnings.mid(0, 5).join('\n'));
    learnScan();
    buttons();
}

void MainWindow::showBanner(const QString &text) {
    banner->setText(text);
    banner->setVisible(!text.isEmpty());
}

void MainWindow::startScan() {
    if (jobKind == "search" || !backend->isReady())
        return;
    if (working()) {
        cancelRequested = true;
        backend->cancel();
        scan->setEnabled(false);
        status->setText("Stopping…");
        return;
    }
    if (!backend->aiAvailable()) {
        invalidate();
        const QString text = "Install the local AI engine and model using Setup AI before scanning and organizing files.";
        warn ? warn("Local AI required", text) : void(QMessageBox::warning(this, "Local AI required", text));
        return;
    }
    const QString problem = backend->rootProblem(path->text().trimmed());
    if (!problem.isEmpty()) {
        qWarning("Organizer scan rejected: %s", qPrintable(problem));
        warn ? warn("Cannot scan", problem) : void(QMessageBox::warning(this, "Cannot scan", problem));
        return;
    }
    const QString root = backend->resolved(path->text().trimmed());
    path->setText(root);
    backend->saveSettings({{"allowed_root", root}});
    invalidate();
    showBanner("");
    started("scan");
    backend->scan(root);
}

void MainWindow::applyPlan() {
    if (!backend->isReady() || !backend->aiAvailable() || !plan || plan->actions.isEmpty() || !jobKind.isEmpty())
        return;
    int duplicates = 0;
    for (const PlanAction &action : plan->actions)
        duplicates += action.type == "trash";
    QString question = QString("Apply %1 file operations?").arg(grouped(plan->actions.size()));
    if (duplicates)
        question += QString("\n%1 exact duplicate%2 will go to the Trash.").arg(grouped(duplicates), duplicates == 1 ? "" : "s");
    const bool agreed = confirm ? confirm("Apply plan", question)
                                : QMessageBox::question(this, "Apply plan", question, QMessageBox::Yes | QMessageBox::Cancel) == QMessageBox::Yes;
    if (!agreed)
        return;
    started("apply");
    backend->apply(plan->actions);
}

void MainWindow::undoBatch() {
    if (!backend->isReady() || !jobKind.isEmpty())
        return;
    const QString root = backend->undoableRoot();
    if (root.isEmpty())
        return;
    const QString question = QString("Undo the most recent batch in %1?\nConflicting files will be skipped.").arg(root);
    const bool agreed = confirm ? confirm("Undo batch", question)
                                : QMessageBox::question(this, "Undo batch", question, QMessageBox::Yes | QMessageBox::Cancel) == QMessageBox::Yes;
    if (!agreed)
        return;
    started("undo");
    backend->undo();
}

void MainWindow::started(const QString &kind) {
    jobKind = kind;
    cancelRequested = false;
    progress->setRange(0, 0);
    progress->show();
    status->setText(kind == "scan" ? "Scanning…" : kind == "apply" ? "Applying…" : kind == "undo" ? "Undoing…"
                                                                                                  : "Asking local AI about the new file…");
    buttons();
}

void MainWindow::jobFinished(const QString &kind, const QString &error, bool stopped) {
    if (jobKind != kind)
        return;
    jobKind.clear();
    progress->hide();
    if (!error.isEmpty() && kind == "watch") {
        status->setText("New file left in place: " + error);
    } else if (!error.isEmpty()) {
        invalidate();
        status->setText("Operation failed: " + error);
        showBanner(error);
    } else if (kind == "watch" && (stopped || cancelRequested)) {
        status->setText("Stopped. The new file was left in place.");
    } else if (stopped || (kind == "scan" && cancelRequested)) {
        status->setText("Stopped. No new plan was applied.");
    } else if (kind == "watch") {
        for (const auto &move : filed)
            tray->showMessage(APP_NAME, QString("%1 moved to %2").arg(move.first, move.second), QSystemTrayIcon::Information, 5000);
        status->setText(filed.isEmpty() ? QString("New file left in place.")
                                        : QString("%1 moved to %2").arg(filed.last().first, filed.last().second));
    } else if (kind == "scan") {
        showPlan(scannedInventory, scannedPlan);
    } else {
        invalidate();
        if (kind == "apply") {
            status->setText(QString("%1 applied and verified · %2 failed · %3 skipped")
                                .arg(grouped(applyResult.succeeded), grouped(applyResult.failed), grouped(applyResult.skipped)));
            showBanner(applyResult.errors.mid(0, 5).join('\n'));
        } else {
            status->setText(QString("%1 undone · %2 skipped").arg(grouped(undoResult.reversed), grouped(undoResult.skipped)));
            showBanner(undoResult.errors.mid(0, 5).join('\n'));
        }
    }
    scannedInventory.reset();
    scannedPlan.reset();
    filed.clear();
    buttons();
    if (closePending)
        close();
}

// ---- search

void MainWindow::startSearch(const QString &query) {
    if (!jobKind.isEmpty() || !backend->isReady())
        return;
    const QString folder = searchPanel->folder->text().trimmed();
    const QString problem = backend->rootProblem(folder);
    if (!problem.isEmpty()) {
        qWarning("File search rejected: %s", qPrintable(problem));
        searchPanel->setStatus(problem);
        return;
    }
    if (!backend->aiAvailable()) {
        searchPanel->setStatus("Set up the local AI engine and Qwen model before searching.");
        openSetup();
        return;
    }
    const QString root = backend->resolved(folder);
    backend->saveSettings({{"search_root", root}});
    searchPanel->setSearching(true);
    jobKind = "search";
    cancelRequested = false;
    buttons();
    backend->search(root, query);
}

void MainWindow::cancelSearch() {
    if (jobKind != "search")
        return;
    cancelRequested = true;
    backend->cancel();
    searchPanel->cancelButton->setEnabled(false);
    searchPanel->setStatus("Stopping search…");
}

void MainWindow::searchFinished(const QString &error, bool stopped) {
    jobKind.clear();
    searchPanel->setSearching(false);
    if (!error.isEmpty())
        searchPanel->setStatus("Search failed: " + error);
    else if (stopped || cancelRequested)
        searchPanel->setStatus("Search stopped.");
    else
        searchPanel->graph->showSearchResults(searchPayload);
    buttons();
    if (closePending)
        close();
}

// ---- dialogs

void MainWindow::openSetup() {
    FirstRunDialog(backend, this).exec();
    if (closePending) {
        close();
        return;
    }
    invalidate();
}

void MainWindow::openSettings() {
    const QStringList keys = {"allowed_root", "shortcuts_movable", "executables_movable", "exclude_patterns"};
    QVariantList before;
    for (const QString &key : keys)
        before.append(backend->setting(key));
    if (SettingsDialog(backend, this).exec()) {
        path->setText(backend->setting("allowed_root").toString());
        setTheme(backend->setting("theme").toString());
        // Only settings that change the scan or its plan discard the current preview.
        QVariantList after;
        for (const QString &key : keys)
            after.append(backend->setting(key));
        if (before != after)
            invalidate();
        backend->releaseModel();
        backend->setSearchExclusions(backend->setting("exclude_patterns").toStringList());
        armWatch();
        if (watching())
            status->setText("Watching for new files. They are compared to the next scan of this folder.");
    }
    buttons();
}

void MainWindow::showFirstRunIfNeeded() {
    if (closePending)
        return;
    if (!backend->aiAvailable())
        openSetup();
}

void MainWindow::closeEvent(QCloseEvent *event) {
    // Closing the window exits, even when folder watching is enabled.
    closePending = true;
    if (backend->isReady())
        armWatch();
    bool installing = false;
    for (QDialog *dialog : findChildren<QDialog *>()) {
        if (dialog->isVisible())
            dialog->reject();
        if (auto *setupDialog = qobject_cast<FirstRunDialog *>(dialog))
            installing = installing || setupDialog->installing();
    }
    if (installing) {
        // openSetup resumes and closes this window after the install stops.
        event->ignore();
        return;
    }
    if (!jobKind.isEmpty()) {
        if (jobKind == "search") {
            cancelSearch();
        } else {
            cancelRequested = true;
            backend->cancel();
        }
        status->setText("Finishing the current operation before closing…");
        event->ignore();
        return;
    }
    if (backend->isReady())
        backend->saveSettings({{"window_geometry", QString::fromLatin1(saveGeometry().toBase64())}});
    tray->hide();
    backend->shutdown();
    event->accept();
}
