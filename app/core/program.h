// A program the core runs to read from.
#pragma once

#include <QProcess>

// It only reads, so it is stopped outright when its caller ends before it does.
struct Program : QProcess {
    ~Program() override {
        if (state() != NotRunning) {
            kill();
            waitForFinished(-1);
        }
    }
};
