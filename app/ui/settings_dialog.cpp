#include "settings_dialog.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QScrollArea>
#include <QSet>
#include <QTabWidget>
#include <QVBoxLayout>

#include "backend.h"
#include "first_run_dialog.h"

static QLabel *note(const QString &text) {
    auto *label = new QLabel(text);
    label->setWordWrap(true);
    label->setStyleSheet("color:#888; font-size:11px;");
    return label;
}

SettingsDialog::SettingsDialog(Backend *backend, QWidget *parent) : QDialog(parent), backend(backend) {
    setWindowTitle("Settings");
    setMinimumSize(580, 500);
    setModal(true);
    auto *layout = new QVBoxLayout(this);
    auto *tabs = new QTabWidget;
    tabs->addTab(general(), "General");
    tabs->addTab(ai(), "AI");
    tabs->addTab(scanRules(), "Scan Rules");
    tabs->addTab(runtime(), "Runtime Info");
    layout->addWidget(tabs);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    refreshModel();
}

QWidget *SettingsDialog::general() {
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(12, 16, 12, 12);
    column->setSpacing(12);
    auto *form = new QFormLayout;
    form->setSpacing(12);
    theme = new QComboBox;
    theme->addItems({"light", "dark"});
    theme->setCurrentText(backend->setting("theme").toString());
    form->addRow("Theme:", theme);
    auto *rootRow = new QWidget;
    auto *row = new QHBoxLayout(rootRow);
    row->setContentsMargins(0, 0, 0, 0);
    root = new QLineEdit(backend->setting("allowed_root").toString());
    auto *browse = new QPushButton("Browse…");
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString folder = QFileDialog::getExistingDirectory(this, "Select Root", root->text());
        if (!folder.isEmpty())
            root->setText(folder);
    });
    row->addWidget(root);
    row->addWidget(browse);
    form->addRow("Allowed root:", rootRow);
    shortcuts = new QCheckBox("Allow moving shortcuts (.lnk, .url)");
    shortcuts->setChecked(backend->setting("shortcuts_movable").toBool());
    form->addRow(shortcuts);
    executables = new QCheckBox("Allow moving executables (.exe, .bat, .msi…)");
    executables->setChecked(backend->setting("executables_movable").toBool());
    form->addRow(executables);
    column->addLayout(form);

    auto *features = new QGroupBox("Features");
    auto *featureColumn = new QVBoxLayout(features);
    watch = new QCheckBox("Watch for new files");
    watch->setChecked(backend->setting("watch_new_files").toBool());
    featureColumn->addWidget(watch);
    featureColumn->addWidget(note("New files in your scanned folder are sorted automatically, and you'll be told where "
                                  "each one went. Keep QuickFiles running to watch for new files; closing it exits the app."));
    column->addWidget(features);
    column->addStretch();
    return page;
}

QWidget *SettingsDialog::ai() {
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(12, 16, 12, 12);
    column->setSpacing(12);
    auto *modelGroup = new QGroupBox("AI Model");
    auto *modelRow = new QHBoxLayout(modelGroup);
    auto *name = new QLabel(QString("<b>%1</b>").arg(backend->text("context.model_manager.model_info['label']")));
    name->setTextFormat(Qt::RichText);
    modelRow->addWidget(name);
    modelStatus = new QLabel;
    modelRow->addWidget(modelStatus);
    modelRow->addStretch();
    column->addWidget(modelGroup);
    auto *engineGroup = new QGroupBox("AI Engine (llama-server)");
    auto *engineRow = new QHBoxLayout(engineGroup);
    engineStatus = new QLabel;
    engineRow->addWidget(engineStatus);
    engineRow->addStretch();
    installButton = new QPushButton("Install Everything");
    installButton->setObjectName("applyBtn");
    connect(installButton, &QPushButton::clicked, this, [this] {
        FirstRunDialog(backend, this).exec();
        refreshModel();
    });
    engineRow->addWidget(installButton);
    column->addWidget(engineGroup);
    column->addWidget(note("One local AI model reads text and pictures, for organizing and for search."));
    column->addStretch();
    return page;
}

QWidget *SettingsDialog::scanRules() {
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(12, 16, 12, 12);
    column->setSpacing(12);
    auto *locked = new QGroupBox("Permanently Blocked System Paths  (read-only)");
    auto *lockedColumn = new QVBoxLayout(locked);
    lockedColumn->addWidget(note("These locations are always protected and cannot be scanned."));
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFixedHeight(150);
    scroll->setFrameShape(QFrame::StyledPanel);
    auto *paths = new QWidget;
    auto *pathColumn = new QVBoxLayout(paths);
    pathColumn->setSpacing(3);
    pathColumn->setContentsMargins(4, 4, 4, 4);
    QStringList shown = backend->blockedRoots();
#ifdef Q_OS_WIN
    shown.append(R"(Any drive:\$Recycle.Bin, System Volume Information, Recovery)");
#endif
    QSet<QString> seen;
    for (const QString &path : shown) {
        if (seen.contains(path.toCaseFolded()))
            continue;
        seen.insert(path.toCaseFolded());
        auto *label = new QLabel(QString("  🚫  %1").arg(path));
        label->setTextFormat(Qt::PlainText);
        label->setStyleSheet("color:#888; font-size:11px; font-family:Consolas,monospace;");
        pathColumn->addWidget(label);
    }
    pathColumn->addStretch();
    scroll->setWidget(paths);
    lockedColumn->addWidget(scroll);
    column->addWidget(locked);
    auto *user = new QGroupBox("User-Defined Exclusion Patterns");
    auto *userColumn = new QVBoxLayout(user);
    userColumn->addWidget(new QLabel("One pattern per line. Wildcards: *.tmp  ~$*  my_folder"));
    exclusions = new QPlainTextEdit(backend->setting("exclude_patterns").toStringList().join('\n'));
    exclusions->setFixedHeight(100);
    exclusions->setPlaceholderText("*.tmp\n~$*\nThumbs.db");
    userColumn->addWidget(exclusions);
    column->addWidget(user);
    column->addStretch();
    return page;
}

QWidget *SettingsDialog::runtime() {
    auto *page = new QWidget;
    auto *column = new QVBoxLayout(page);
    column->setContentsMargins(12, 16, 12, 12);
    column->setSpacing(10);
    auto *group = new QGroupBox("Hardware");
    auto *groupColumn = new QVBoxLayout(group);
    auto *info = new QLabel(backend->text(
        "f\"CPU: {context.hardware.cpu_name} ({context.hardware.cpu_cores} cores)\\n\""
        "f\"RAM: {context.hardware.ram_gb:.1f} GB  |  Backend: {context.hardware.backend.upper()}\\n\""
        "f\"GPU: {context.hardware.gpu_name or 'none detected'}\\n\""
        "f\"Application data: {context.config.app_data_dir}\""));
    info->setTextFormat(Qt::PlainText);
    info->setWordWrap(true);
    info->setTextInteractionFlags(Qt::TextSelectableByMouse);
    info->setStyleSheet("font-size:12px; font-family:Consolas,monospace;");
    groupColumn->addWidget(info);
    column->addWidget(group);
    column->addWidget(new QLabel("Active backend: " + backend->backendLabel()));
    storage = new QLabel;
    column->addWidget(storage);
    column->addStretch();
    return page;
}

void SettingsDialog::refreshModel() {
    const bool installed = backend->text("context.model_manager.is_downloaded") == "True";
    modelStatus->setText(installed ? backend->text("f'✅  {context.model_manager.disk_usage_mb:.0f} MB installed'") : "⬜  Not installed");
    const bool engine = backend->text("context.binary_manager.is_available") == "True";
    engineStatus->setText(engine ? "✅  Installed" : "⬜  Not installed");
    installButton->setVisible(!(engine && installed));
    storage->setText(backend->text("f'Model storage: {context.model_manager.disk_usage_mb:.0f} MB'"));
}

void SettingsDialog::save() {
    const QString problem = backend->rootProblem(root->text().trimmed());
    if (!problem.isEmpty()) {
        QMessageBox::warning(this, "Invalid folder", problem);
        return;
    }
    QStringList patterns;
    for (const QString &line : exclusions->toPlainText().split('\n'))
        if (!line.trimmed().isEmpty())
            patterns.append(line.trimmed());
    backend->saveSettings({{"theme", theme->currentText()},
                           {"allowed_root", backend->resolved(root->text().trimmed())},
                           {"shortcuts_movable", shortcuts->isChecked()},
                           {"executables_movable", executables->isChecked()},
                           {"exclude_patterns", patterns},
                           {"watch_new_files", watch->isChecked()}});
    accept();
}
