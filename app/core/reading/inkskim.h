// One InkSkim process per reading thread, started on the first uncached PDF.
#pragma once

#include "core.h"
#include "program.h"

Text inkskim_binary(const Text &scanner);
int pdf_workers();

class InkSkim {
public:
    explicit InkSkim(const Text &binary, bool inspect_layout = false)
        : binary(QString::fromStdString(binary)), inspect_layout(inspect_layout) {}

    struct Preview {
        Text text;
        bool drawings_only;
    };
    // No preview means the caller should try the other readers.
    std::optional<Preview> read(const Text &path, double deadline, const Cancelled &cancelled);

    // Valid until the next read. An empty hint leaves routing to PDFium.
    const Text &layout_hint() const { return layout; }

private:
    QString binary;
    std::unique_ptr<Program> process;
    bool disable_mmap = false;
    bool inspect_layout;
    Text layout;
};
