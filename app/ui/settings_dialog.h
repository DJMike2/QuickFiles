// Preferences and model management without a second settings database.
#pragma once
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>

class Backend;

class SettingsDialog : public QDialog {
    Q_OBJECT
public:
    SettingsDialog(Backend *backend, QWidget *parent = nullptr);
    QComboBox *theme;
    QLineEdit *root;
    QCheckBox *shortcuts, *executables, *watch;
    QPlainTextEdit *exclusions;
    QLabel *modelStatus, *engineStatus, *storage;
    QPushButton *installButton;
    void save();

private:
    QWidget *general();
    QWidget *ai();
    QWidget *scanRules();
    QWidget *runtime();
    void refreshModel();
    Backend *backend;
};
