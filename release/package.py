"""Assemble dist/QuickFiles or dist/QuickFiles.app: the window, the Python backend with its own Python, and Qt.

usage: python release/package.py QT_FOLDER   (after tools/build_scanner.py and tools/build_ui.py)
Run with the Python the window was built against; that Python is the one shipped."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import sysconfig

ROOT = Path(__file__).resolve().parent.parent
MAC = sys.platform == "darwin"
BUNDLE = ROOT / "dist" / "QuickFiles.app"
DIST = BUNDLE / "Contents/Resources" if MAC else ROOT / "dist/QuickFiles"
WINDOWS = sys.platform == "win32"
# Parts of the standard library a packaged program never uses.
UNUSED = shutil.ignore_patterns("__pycache__", "site-packages", "dist-packages", "test", "tests", "idlelib", "tkinter",
                                "turtledemo", "ensurepip", "venv", "lib2to3", "config-*")
QT_PLUGINS = ("platforms", "platforminputcontexts", "platformthemes", "xcbglintegrations", "egldeviceintegrations",
              "imageformats", "iconengines", "wayland-decoration-client", "wayland-graphics-integration-client",
              "wayland-shell-integration")


def copy_backend():
    shutil.copy2(ROOT / "LICENSE", DIST / "LICENSE")
    shutil.copy2(ROOT / "docs" / "Pillow-LICENSE.txt", DIST / "Pillow-LICENSE.txt")
    for path in (ROOT / "app").rglob("*.py"):
        target = DIST / path.relative_to(ROOT)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    shutil.copytree(ROOT / "app" / "ui" / "themes", DIST / "app" / "ui" / "themes")
    # Keep the native modules and PDF library together under app/core.
    (DIST / "app" / "core").mkdir(parents=True, exist_ok=True)
    pdfium = {"darwin": "libpdfium.dylib", "win32": "pdfium.dll"}.get(sys.platform, "libpdfium.so")
    suffix = sysconfig.get_config_var("EXT_SUFFIX")
    for name in ("api" + suffix, "_preview" + suffix, "_pngdecode" + suffix, pdfium):
        shutil.copy2(ROOT / "app" / "core" / name, DIST / "app" / "core" / name)
    tools = Path("app/core/scan/bin")
    (DIST / tools).mkdir(parents=True, exist_ok=True)
    for name in ("fastscan", "inkskim-worker"):
        binary = tools / (name + (".exe" if WINDOWS else ""))
        shutil.copy2(ROOT / binary, DIST / binary)
    shutil.copytree(ROOT / "build" / "ui" / "inkskim", DIST / "inkskim")
    (DIST / "models").mkdir()
    shutil.copy2(ROOT / "models" / "settings.json", DIST / "models" / "settings.json")
    (DIST / "release").mkdir()
    shutil.copy2(ROOT / "release" / "check.py", DIST / "release" / "check.py")


def copy_python():
    """The interpreter library, its standard library and the backend's packages, under python/."""
    home = DIST / "python"
    base = Path(sys.base_prefix)
    version = f"{sys.version_info.major}.{sys.version_info.minor}"
    if WINDOWS:
        for library in base.glob("*.dll"):
            shutil.copy2(library, DIST / library.name)
        shutil.copytree(base / "DLLs", home / "DLLs")
        shutil.copytree(base / "Lib", home / "Lib", ignore=UNUSED)
    else:
        (home / "lib").mkdir(parents=True)
        if not MAC:
            library = Path(sysconfig.get_config_var("LIBDIR")) / sysconfig.get_config_var("INSTSONAME")
            shutil.copy2(library, home / "lib" / library.name)
        shutil.copytree(sysconfig.get_path("stdlib"), home / "lib" / f"python{version}", ignore=UNUSED)
    subprocess.run([sys.executable, "-m", "pip", "install", "--quiet", "--no-compile", "--target", str(home / "site-packages"),
                    "-r", str(ROOT / "requirements.txt")], check=True)
    shutil.rmtree(home / "site-packages" / "bin", ignore_errors=True)  # command-line tools of the packages


def copy_qt(qt):
    if WINDOWS:
        subprocess.run([str(qt / "bin" / "windeployqt.exe"), "--release", "--no-translations", "--no-opengl-sw",
                        "--no-system-d3d-compiler", "--no-compiler-runtime", str(DIST / "QuickFiles.exe")], check=True)
        # The package check runs the window without a screen, on Qt's offscreen platform.
        shutil.copy2(qt / "plugins" / "platforms" / "qoffscreen.dll", DIST / "platforms" / "qoffscreen.dll")
        # The C++ runtime of the Visual Studio that built the program, beside it as Microsoft allows.
        vswhere = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
        studio = subprocess.run([str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
                                capture_output=True, text=True, check=True).stdout.strip()
        runtime = max(Path(studio).glob("VC/Redist/MSVC/*/x64/Microsoft.VC*.CRT"))
        for library in runtime.glob("*.dll"):
            shutil.copy2(library, DIST / library.name)
        return
    for name in QT_PLUGINS:
        if (qt / "plugins" / name).is_dir():
            shutil.copytree(qt / "plugins" / name, DIST / "plugins" / name)
    (DIST / "lib").mkdir()
    # Every Qt library the program or a plugin names, followed through the libraries themselves.
    pending = [DIST / "QuickFiles", *(DIST / "plugins").rglob("*.so")]
    while pending:
        listed = subprocess.run(["ldd", str(pending.pop())], capture_output=True, text=True).stdout
        for line in listed.splitlines():
            fields = line.split()
            if not fields or "/" in fields[0]:
                continue
            source = qt / "lib" / fields[0]
            target = DIST / "lib" / fields[0]
            if source.is_file() and not target.exists():
                shutil.copy2(source, target)
                pending.append(target)
    (DIST / "qt.conf").write_text("[Paths]\nPrefix = .\n")


def main():
    qt = Path(sys.argv[1]).resolve()
    shutil.rmtree(BUNDLE if MAC else DIST, ignore_errors=True)
    DIST.mkdir(parents=True)
    if MAC:
        # Let macdeployqt inspect the Qt executable before adding unrelated native extensions.
        from macos import deploy_qt, package
        deploy_qt(ROOT, DIST, qt)
    copy_backend()
    copy_python()
    if MAC:
        print(package(DIST))
        return
    program = ROOT / "build" / "ui" / ("quickfiles.exe" if WINDOWS else "quickfiles")
    shutil.copy2(program, DIST / ("QuickFiles.exe" if WINDOWS else "QuickFiles"))
    copy_qt(qt)
    print(DIST)


if __name__ == "__main__":
    main()
