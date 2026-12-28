"""Build a relocatable QuickFiles.app from a standalone CPython and the Qt kit."""
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import sysconfig


def deploy_qt(root, resources, qt):
    contents = resources.parent
    bundle = contents.parent
    executable = contents / "MacOS/QuickFiles"
    executable.parent.mkdir()
    shutil.copy2(root / "build/ui/quickfiles", executable)
    info = {
        "CFBundleIdentifier": "io.github.djmike2.QuickFiles",
        "CFBundleName": "QuickFiles",
        "CFBundleExecutable": executable.name,
        "CFBundlePackageType": "APPL",
        "CFBundleVersion": "1",
        "NSHighResolutionCapable": True,
        "NSDownloadsFolderUsageDescription": "Scan and organize files you select in Downloads.",
        "NSDocumentsFolderUsageDescription": "Scan and organize files you select in Documents.",
        "NSDesktopFolderUsageDescription": "Scan and organize files you select on the Desktop.",
    }
    (contents / "Info.plist").write_bytes(plistlib.dumps(info))
    subprocess.run([qt / "bin/macdeployqt", bundle, "-no-strip", "-no-codesign"], check=True)
    plugins = contents / "PlugIns/platforms"
    plugins.mkdir(parents=True, exist_ok=True)
    for name in ("cocoa", "offscreen"):
        plugin = qt / f"plugins/platforms/libq{name}.dylib"
        if not (plugins / plugin.name).exists():
            shutil.copy2(plugin, plugins)


def package(resources):
    contents = resources.parent
    bundle = contents.parent
    executable = contents / "MacOS/QuickFiles"
    plugins = contents / "PlugIns/platforms"
    # The interpreter is embedded. Ship its dynamic library alongside the Qt frameworks.
    version = f"{sys.version_info.major}.{sys.version_info.minor}"
    library = Path(sys.base_prefix) / f"lib/libpython{version}.dylib"
    if not library.is_file():
        raise SystemExit("Use a standalone CPython with a shared libpython (uv python install 3.12).")
    frameworks = contents / "Frameworks"
    shutil.copy2(library, frameworks / library.name)
    native = resources / "app/core"
    modules = native.glob("*" + sysconfig.get_config_var("EXT_SUFFIX"))
    # Remove search paths pointing to the Qt and Python installations on the builder.
    for binary in (executable, *modules, *plugins.glob("*.dylib")):
        args = ["install_name_tool"]
        deps = subprocess.check_output(["otool", "-L", binary], text=True)
        for line in deps.splitlines()[1:]:
            dep = line.strip().split(" (compatibility")[0]
            if "libpython" in dep:
                args += ["-change", dep, "@executable_path/../Frameworks/" + library.name]
            elif "libpdfium" in dep:
                args += ["-change", dep, "@loader_path/libpdfium.dylib"]
            elif ".framework/" in dep:
                prefix, leaf = dep.split(".framework/", 1)
                name = Path(prefix).name
                if name.startswith("Qt"):
                    args += ["-change", dep, f"@executable_path/../Frameworks/{name}.framework/{leaf}"]
        commands = subprocess.check_output(["otool", "-l", binary], text=True)
        for command in commands.split("cmd LC_RPATH")[1:]:
            path = command.split("path ", 1)[1].split(" (offset", 1)[0]
            if path.startswith("/"):
                args += ["-delete_rpath", path]
        if len(args) > 1:
            subprocess.run([*args, binary], check=True)
    # Ad hoc signatures allow native tests on Apple silicon. Distribution signing is separate.
    subprocess.run(["codesign", "--force", "--deep", "--sign", "-", bundle], check=True)
    subprocess.run(["codesign", "--verify", "--deep", "--strict", bundle], check=True)
    return bundle
