#include "reading/inkskim.h"

#include "filesystem/files.h"
#include "reading/pdf.h"
#include "text.h"

#include <QFileInfo>
#include <QThread>

#include <algorithm>
#include <charconv>

Text inkskim_binary(const Text &scanner) {
    if (scanner.empty())
        return "";
    const Text path = joined(parent_of(scanner), WINDOWS ? "inkskim-worker.exe" : "inkskim-worker");
    const QFileInfo file(QString::fromStdString(path));
    return file.isFile() && file.isExecutable() ? path : "";
}

int pdf_workers() {
    // Leave room for the UI and model. Each worker has its own decoder and file mapping.
    return std::clamp(QThread::idealThreadCount() / 2, 1, 8);
}

std::optional<InkSkim::Preview> InkSkim::read(const Text &path, double deadline, const Cancelled &cancelled) {
    layout.clear();
    if (binary.isEmpty() || path.find('\0') != NONE)
        return std::nullopt;
    const auto failed = [&]() -> std::optional<Preview> {
        // A file truncated while mapped can stop a worker. Start its replacement without mappings.
        if (process->exitStatus() == QProcess::CrashExit && !disable_mmap)
            disable_mmap = true;
        else
            binary.clear();
        process.reset();
        log(Level::Warning, "app.core.file_reading", "InkSkim failed. Trying the fallback PDF readers.");
        return std::nullopt;
    };
    if (!process) {
        process = std::make_unique<Program>();
        process->setStandardErrorFile(QProcess::nullDevice());
        if (disable_mmap) {
            auto environment = QProcessEnvironment::systemEnvironment();
            environment.insert(QStringLiteral("INKSKIM_DISABLE_MMAP"), QStringLiteral("1"));
            process->setProcessEnvironment(environment);
        }
        process->start(binary, inspect_layout ? QStringList{QStringLiteral("--layout")} : QStringList{});
    }
    // PDF1 takes one NUL-terminated path and replies with a header and a byte-counted body.
    const qint64 bytes = static_cast<qint64>(path.size()) + 1;
    if (process->write(path.c_str(), bytes) != bytes)
        return failed();
    QByteArray reply;
    int needed = -1;
    bool plain = false;
    while (true) {
        if (cancelled && cancelled()) {
            process.reset();
            throw Interrupted("File reading stopped");
        }
        if (monotonic() >= deadline) {
            process.reset();
            throw Failure::io("InkSkim took too long");
        }
        process->waitForReadyRead(50);
        reply += process->readAllStandardOutput();
        if (needed < 0) {
            const auto end = reply.indexOf('\n');
            if (end >= 0) {
                if (reply == "PDF1 error\n")
                    return std::nullopt;
                if (reply == "PDF1 paths\n")
                    return Preview{"", true};
                if (inspect_layout && reply == "PDF1 painted\n") {
                    layout = "painted";
                    return Preview{"", true};
                }
                plain = inspect_layout && reply.startsWith("PDF1 plain ");
                const auto offset = plain ? 11 : 5;
                if (!reply.startsWith("PDF1 ") || end <= offset || end > offset + 5 || reply[offset] == '-')
                    return failed();
                const char *last = reply.constData() + end;
                const auto parsed = std::from_chars(reply.constData() + offset, last, needed);
                if (parsed.ec != std::errc() || parsed.ptr != last || needed > PDF_PREVIEW_LIMIT)
                    return failed();
                reply.remove(0, end + 1);
            } else if (reply.size() > 16) {
                return failed();
            }
        }
        if (needed >= 0 && reply.size() == needed) {
            if (plain && needed)
                layout = "plain";
            return Preview{decoded(reply.toStdString()), false};
        }
        if ((needed >= 0 && reply.size() > needed) || process->state() == QProcess::NotRunning)
            return failed();
    }
}
