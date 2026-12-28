#include "reading/pdf.h"

#include "text.h"

#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdfview.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>

namespace {

// How deep objects drawn inside other objects are followed.
constexpr int NESTING = 15;

void stop_if(const Cancelled &cancelled) {
    if (cancelled && cancelled())
        throw Interrupted("File reading stopped");
}

// PDFium for one caller: taken in turn, and started on the first turn.
class Turn {
public:
    explicit Turn(const Cancelled &cancelled) : held(guard, std::defer_lock) {
        stop_if(cancelled);
        while (!held.try_lock_for(std::chrono::milliseconds(50)))
            stop_if(cancelled);
        stop_if(cancelled);
        static bool started = false;
        if (!started)
            FPDF_InitLibrary();
        started = true;
    }

private:
    static inline std::timed_mutex guard;
    std::unique_lock<std::timed_mutex> held;
};

// What PDFium hands out, closed again when it is no longer used.
template <typename Handle, void (*close)(Handle)> class Held {
public:
    Held(Handle handle, const char *missing) : handle(handle) {
        if (!handle)
            throw Failure::runtime(missing);
    }
    ~Held() { close(handle); }
    Held(const Held &) = delete;
    Held &operator=(const Held &) = delete;
    operator Handle() const { return handle; }

private:
    Handle handle;
};
using Page = Held<FPDF_PAGE, FPDF_ClosePage>;
using PageText = Held<FPDF_TEXTPAGE, FPDFText_ClosePage>;
using Bitmap = Held<FPDF_BITMAP, FPDFBitmap_Destroy>;

class Document {
public:
    explicit Document(const Text &path) : handle(FPDF_LoadDocument(path.c_str(), nullptr)) {
        pages = handle ? FPDF_GetPageCount(handle) : 0;
        if (pages >= 1)
            return;
        static const char *const reasons[] = {"Success", "Unknown error", "File access error", "Data format error",
                                              "Incorrect password error", "Unsupported security scheme error",
                                              "Page not found or content error"};
        const unsigned long code = FPDF_GetLastError();
        FPDF_CloseDocument(handle);
        if (code == FPDF_ERR_PASSWORD)
            throw PdfPasswordRequired();
        throw Failure::runtime(Text("Failed to load document (PDFium: ") + (code < std::size(reasons) ? reasons[code] : "Unknown error")
                               + ").");
    }
    ~Document() { FPDF_CloseDocument(handle); }
    Document(const Document &) = delete;
    Document &operator=(const Document &) = delete;
    operator FPDF_DOCUMENT() const { return handle; }

    int pages;

private:
    FPDF_DOCUMENT handle;
};

// Every object of a page; the objects inside one that holds others (form) come right after it.
template <typename Visit> void each_object(FPDF_PAGE page, FPDF_PAGEOBJECT form, int level, const Visit &visit) {
    const int count = form ? FPDFFormObj_CountObjects(form) : FPDFPage_CountObjects(page);
    if (count < 0)
        throw Failure::runtime("Failed to get number of pageobjects.");
    for (int index = 0; index < count; ++index) {
        const FPDF_PAGEOBJECT object = form ? FPDFFormObj_GetObject(form, static_cast<unsigned long>(index))
                                            : FPDFPage_GetObject(page, index);
        if (!object)
            throw Failure::runtime("Failed to get pageobject.");
        const int type = FPDFPageObj_GetType(object);
        visit(object, type);
        if (type == FPDF_PAGEOBJ_FORM && level < NESTING - 1)
            each_object(page, object, level + 1, visit);
    }
}

}  // namespace

Text pdf_text(const Text &path, const Cancelled &cancelled) {
    Text text;
    const Turn turn(cancelled);
    const Document document(path);
    for (int index = 0; index < std::min(PDF_PREVIEW_PAGES, document.pages); ++index) {
        stop_if(cancelled);
        const Page page(FPDF_LoadPage(document, index), "Failed to load page.");
        const PageText words(FPDFText_LoadPage(page), "Failed to load text page.");
        FS_RECTF box;
        if (!FPDF_GetPageBoundingBox(page, &box))
            throw Failure::runtime("Failed to get page bounding box.");
        std::u16string units(static_cast<size_t>(
            std::max(FPDFText_GetBoundedText(words, box.left, box.top, box.right, box.bottom, nullptr, 0), 0)), u'\0');
        if (!units.empty())
            FPDFText_GetBoundedText(words, box.left, box.top, box.right, box.bottom,
                                    reinterpret_cast<unsigned short *>(units.data()), static_cast<int>(units.size()));
        text += (index ? " " : "") + first(from_utf16(units, true), PDF_PREVIEW_LIMIT);
    }
    stop_if(cancelled);
    return first(text, PDF_PREVIEW_LIMIT);
}

bool pdf_preview_valid(const Text &path, const Cancelled &cancelled) {
    bool valid = false;
    const Turn turn(cancelled);
    try {
        const Document document(path);
        valid = FPDF_DocumentHasValidCrossReferenceTable(document);
        for (int index = 0; valid && index < std::min(PDF_PREVIEW_PAGES, document.pages); ++index) {
            stop_if(cancelled);
            FS_SIZEF size{};
            valid = FPDF_GetPageSizeByIndexF(document, index, &size) && size.width > 0 && size.height > 0;
        }
    } catch (const Failure &) {
        valid = false;
    }
    stop_if(cancelled);
    return valid;
}

PdfLayout pdf_layout(const Text &path, const Cancelled &cancelled) {
    PdfLayout layout;
    {
        const Turn turn(cancelled);
        const Document document(path);
        for (int index = 0; index < std::min(PDF_PREVIEW_PAGES, document.pages); ++index) {
            stop_if(cancelled);
            const Page page(FPDF_LoadPage(document, index), "Failed to load page.");
            const double width = FPDF_GetPageWidthF(page), height = FPDF_GetPageHeightF(page);
            double image_area = 0;
            // Poll on the first object and in small batches, including nested forms.
            // Each poll can acquire the Python GIL on pages with thousands of paths.
            size_t visited = 0;
            each_object(page, nullptr, 0, [&](FPDF_PAGEOBJECT object, int type) {
                if (visited++ % 64 == 0)
                    stop_if(cancelled);
                if (type == FPDF_PAGEOBJ_PATH || type == FPDF_PAGEOBJ_SHADING)
                    ++layout.shapes;
                if (type != FPDF_PAGEOBJ_IMAGE)
                    return;
                ++layout.images;
                float left, bottom, right, top;
                if (!FPDFPageObj_GetBounds(object, &left, &bottom, &right, &top))
                    throw Failure::runtime("Failed to locate pageobject.");
                // The part of the picture that is on the page.
                image_area += std::max(0., std::min<double>(width, right) - std::max<double>(0, left))
                              * std::max(0., std::min<double>(height, top) - std::max<double>(0, bottom));
            });
            layout.image_coverage = std::max(layout.image_coverage, std::min(1., image_area / std::max(width * height, 1.)));
        }
    }
    stop_if(cancelled);
    return layout;
}

Picture pdf_page_picture(const Text &path, int side) {
    const Turn turn(nullptr);
    const Document document(path);
    const Page page(FPDF_LoadPage(document, 0), "Failed to load page.");
    const double width = FPDF_GetPageWidthF(page), height = FPDF_GetPageHeightF(page);
    const double scale = side / std::max({width, height, 1.});
    Picture picture;
    picture.width = static_cast<int>(std::ceil(width * scale));
    picture.height = static_cast<int>(std::ceil(height * scale));
    if (picture.width < 1 || picture.height < 1)
        throw Failure::value("The page has no size");
    const int row = picture.width * 3;
    picture.rgb.resize(static_cast<size_t>(row) * static_cast<size_t>(picture.height));
    const Bitmap bitmap(FPDFBitmap_CreateEx(picture.width, picture.height, FPDFBitmap_BGR, picture.rgb.data(), row),
                        "Failed to create the bitmap.");
    FPDFBitmap_FillRect(bitmap, 0, 0, picture.width, picture.height, 0xFFFFFFFF);
    FPDF_RenderPageBitmap(bitmap, page, 0, 0, picture.width, picture.height, 0, FPDF_ANNOT);
    // PDFium draws blue first.
    for (size_t at = 0; at + 2 < picture.rgb.size(); at += 3)
        std::swap(picture.rgb[at], picture.rgb[at + 2]);
    return picture;
}
