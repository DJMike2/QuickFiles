"""Download the Qt libraries the window is built with.

usage: python tools/install_qt.py [FOLDER]   (needs `pip install py7zr`)
Prints the folder to pass to the build as CMAKE_PREFIX_PATH."""
import hashlib
from pathlib import Path
import sys
import urllib.error
import urllib.request
import xml.etree.ElementTree as ElementTree

VERSION = "6.12.0"  # the last release series supporting Windows 10
REPOSITORY = "https://download.qt.io/online/qtsdkrepository/"
# platform: (repository folder, kit name, installed folder)
KITS = {
    "linux": ("linux_x64", "linux_gcc_64", "gcc_64"),
    "win32": ("windows_x86", "win64_msvc2022_64", "msvc2022_64"),
    "darwin": ("mac_x64", "clang_64", "macos"),
}
PARTS = ("qtbase", "icu")


def fetch(url):
    with urllib.request.urlopen(url, timeout=120) as response:
        return response.read()


def main():
    import py7zr

    destination = Path(sys.argv[1] if len(sys.argv) > 1 else "build/qt").resolve()
    host, kit, installed = KITS[sys.platform]
    prefix = destination / VERSION / installed
    if (prefix / "lib" / "cmake" / "Qt6").is_dir():
        print(prefix)
        return
    number = VERSION.replace(".", "")
    # Newer Windows kits have one repository per compiler; the others share one.
    for folder in (f"qt6_{number}_{installed}", f"qt6_{number}"):
        repository = f"{REPOSITORY}{host}/desktop/qt6_{number}/{folder}/"
        try:
            updates = ElementTree.fromstring(fetch(repository + "Updates.xml"))
            break
        except urllib.error.HTTPError:
            continue
    else:
        sys.exit(f"Qt {VERSION} was not found for {host}")
    package = next(item for item in updates.iter("PackageUpdate") if item.findtext("Name") == f"qt.qt6.{number}.{kit}")
    release = package.findtext("Version")
    (prefix / "lib").mkdir(parents=True, exist_ok=True)
    for archive in package.findtext("DownloadableArchives").split(", "):
        if not archive.startswith(PARTS):
            continue
        url = f"{repository}qt.qt6.{number}.{kit}/{release}{archive}"
        data = fetch(url)
        if hashlib.sha1(data).hexdigest() != fetch(url + ".sha1").decode().split()[0]:
            sys.exit(f"Checksum mismatch: {archive}")
        packed = destination / archive
        packed.write_bytes(data)
        with py7zr.SevenZipFile(packed) as contents:
            # The ICU archive holds bare libraries; the rest hold the kit's folders.
            contents.extractall(prefix / "lib" if archive.startswith("icu") else prefix)
        packed.unlink()
    print(prefix)


if __name__ == "__main__":
    main()
