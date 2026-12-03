#include "first_run_dialog.h"

#include <QHBoxLayout>
#include <QVBoxLayout>

#include "backend.h"

FirstRunDialog::FirstRunDialog(Backend *backend, QWidget *parent) : QDialog(parent), backend(backend) {
    setWindowTitle("QuickFiles — Setup AI");
    setMinimumWidth(540);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 24, 24, 20);
    auto *title = new QLabel("Set up local AI");
    QFont font = title->font();
    font.setPointSize(17);
    font.setBold(true);
    title->setFont(font);
    layout->addWidget(title);
    auto *info = new QLabel(backend->text(
        "f\"{context.hardware.cpu_name} · {context.hardware.cpu_cores} CPU cores · {context.hardware.ram_gb:.1f} GB RAM\\n\""
        "f\"GPU: {context.hardware.gpu_name or 'none detected'} ({context.hardware.backend.upper()})\\n\\n\""
        "f\"Install llama.cpp and {context.model_manager.model_info['label']} with text and image support \""
        "f\"(about {(context.model_manager.model_info['size_bytes'] + context.model_manager.model_info['mmproj']['size_bytes']) / 1e9:.1f} GB).\\n\""
        "\"The local AI engine and model are required to organize files.\""));
    info->setTextFormat(Qt::PlainText);
    info->setWordWrap(true);
    layout->addWidget(info);
    status = new QLabel("Ready to install.");
    status->setWordWrap(true);
    layout->addWidget(status);
    progress = new QProgressBar;
    progress->setRange(0, 1000);
    progress->setValue(0);
    layout->addWidget(progress);
    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    cancelButton = new QPushButton("Cancel");
    connect(cancelButton, &QPushButton::clicked, this, &FirstRunDialog::cancel);
    cancelButton->hide();
    buttons->addWidget(cancelButton);
    installButton = new QPushButton("Install AI");
    installButton->setObjectName("applyBtn");
    connect(installButton, &QPushButton::clicked, this, &FirstRunDialog::install);
    buttons->addWidget(installButton);
    layout->addLayout(buttons);
    if (backend->aiAvailable()) {
        status->setText("The local AI engine and model are installed.");
        installButton->setText("Close");
    }
    connect(backend, &Backend::status, this, [this](const QString &message) {
        if (working)
            status->setText(message);
    });
    connect(backend, &Backend::progress, this, [this](double done, double total, const QString &message) {
        if (!working)
            return;
        progress->setRange(0, total ? 1000 : 0);
        if (total)
            progress->setValue(int(done / total * 1000));
        status->setText(message);
    });
    connect(backend, &Backend::finished, this, [this](const QString &kind, const QString &error, bool stopped) {
        if (kind == "install")
            finished(error, stopped);
    });
}

void FirstRunDialog::install() {
    if (backend->aiAvailable()) {
        accept();
        return;
    }
    if (!backend->install())
        return;
    working = true;
    installButton->setEnabled(false);
    cancelButton->show();
    cancelButton->setEnabled(true);
}

void FirstRunDialog::finished(const QString &error, bool stopped) {
    working = false;
    cancelButton->hide();
    installButton->setEnabled(true);
    if (!error.isEmpty()) {
        status->setText("Installation failed: " + error);
        installButton->setText("Retry");
    } else if (stopped) {
        status->setText("Installation cancelled.");
    } else {
        status->setText("Installation complete. Local AI is ready.");
        progress->setRange(0, 1000);
        progress->setValue(1000);
        installButton->setText("Close");
    }
    if (closePending)
        reject();
}

void FirstRunDialog::cancel() {
    if (!working)
        return;
    backend->cancel();
    cancelButton->setEnabled(false);
    status->setText("Cancelling installation…");
}

void FirstRunDialog::reject() {
    if (working) {
        closePending = true;
        cancel();
        return;
    }
    QDialog::reject();
}
