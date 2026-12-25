// Read what a file says, without ever executing its contents.
//
// The short excerpt the search index stores (read_content) and the bounded evidence the organizer
// describes a file from (extract_evidence).
#pragma once

#include "scan/inventory.h"

class InkSkim;

// PDF typography (curly quotes, ligatures, dashes) as plain characters, without control
// characters, every run of whitespace as one space.
Text compact(const Text &text);

// A short excerpt for search: three PDF pages, every slide, a document's text or archive names.
Text read_content(const FileEntry &entry, long long read_limit = 1200, size_t max_chars = 180,
                  const Cancelled &cancelled = nullptr, InkSkim *pdfs = nullptr);

struct ContentEvidence {
    Text status;  // content, archive_listing, no_text, unsupported, locked or unreadable
    Text text;
};
// Whether pdftotext is available as a fallback.
bool pdf_tool_installed();

// Never downloads placeholders, executes files, or interprets instructions in them.
//
// Callers check file eligibility and identity before and after this operation. PDFs sample three
// pages; Office XML reads are bounded even in compressed files. Archive member names are
// explicitly weaker evidence than document contents.
ContentEvidence extract_evidence(const FileEntry &entry, const Cancelled &cancelled = nullptr, InkSkim *pdfs = nullptr);
