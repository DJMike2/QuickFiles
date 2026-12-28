// PDFs through PDFium: their text, what their pages hold, and a page as a picture.
//
// PDFium is not thread-safe, including calls on different documents, so one caller at a time is
// served. The others wait for it, and can be stopped while they wait.
#pragma once

#include "core.h"

struct PdfPasswordRequired : Failure {
    PdfPasswordRequired() : Failure(Runtime, "Failed to load document (PDFium: Incorrect password error).") {}
};

// The PDF1 preview spans three pages. InkSkim and pdftotext count bytes, PDFium counts characters.
constexpr int PDF_PREVIEW_PAGES = 3, PDF_PREVIEW_LIMIT = 36'000;

// The text of the first pages, a space between them.
Text pdf_text(const Text &path, const Cancelled &cancelled = nullptr);

// Check PDFium can resolve the preview pages before relying on another reader's layout hint.
bool pdf_preview_valid(const Text &path, const Cancelled &cancelled = nullptr);

struct PdfLayout {
    int images = 0, shapes = 0;
    double image_coverage = 0;  // the largest part of a page that pictures cover, 0 to 1
};
// What the first three pages hold besides text, without rendering them.
PdfLayout pdf_layout(const Text &path, const Cancelled &cancelled = nullptr);

struct Picture {
    int width = 0, height = 0;
    Text rgb;  // three bytes a pixel, row after row
};
// The first page drawn on white, its longer side that many pixels.
Picture pdf_page_picture(const Text &path, int side);
