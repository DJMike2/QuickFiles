#include "location.h"

#include "files.h"

#include <QStandardPaths>

#include <algorithm>

namespace {
// In the order of STANDARD_FOLDERS.
constexpr QStandardPaths::StandardLocation LOCATIONS[] = {
    QStandardPaths::DesktopLocation,  QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation,
    QStandardPaths::PicturesLocation, QStandardPaths::MusicLocation,     QStandardPaths::MoviesLocation};
}  // namespace

Text standard_folder(const Text &name) {
    const auto known = std::find(STANDARD_FOLDERS.begin(), STANDARD_FOLDERS.end(), name);
    if (known == STANDARD_FOLDERS.end())
        return "";
    // Qt reads Windows known-folder redirection and the Linux desktop settings.
    const QString folder = QStandardPaths::writableLocation(LOCATIONS[known - STANDARD_FOLDERS.begin()]);
    return folder.isEmpty() ? "" : clean(folder.toStdString());
}
