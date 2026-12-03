// Required local AI installation, run by the backend in the background.
#pragma once
#include <QDialog>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>

class Backend;

class FirstRunDialog : public QDialog {
    Q_OBJECT
public:
    FirstRunDialog(Backend *backend, QWidget *parent = nullptr);
    bool installing() const { return working; }
    void install();
    void reject() override;
    QLabel *status;
    QProgressBar *progress;
    QPushButton *cancelButton, *installButton;

private:
    void finished(const QString &error, bool stopped);
    void cancel();
    Backend *backend;
    bool working = false, closePending = false;
};
