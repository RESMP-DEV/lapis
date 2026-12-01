"""Build the downloadable lapis for macOS: lapis.app in a signed, notarized DMG.

The official Qt binaries leave Vulkan out and Homebrew's Qt needs macOS 26 and a
dozen more libraries, so the first step builds Qt from its pinned source with
Vulkan on and everything else bundled (arm64, macOS 14 and later).

    uv run --no-project python scripts/package_macos.py qt        # once, ~30 min
    uv run --no-project python scripts/package_macos.py app       # lapis.app
    uv run --no-project python scripts/package_macos.py dmg       # signed DMG
    uv run --no-project python scripts/package_macos.py notarize --profile NAME
    uv run --no-project python scripts/package_macos.py all --profile NAME
    uv run --no-project python scripts/package_macos.py release --tag v0.1.0

Signing uses the keychain's Developer ID Application identity (or
LAPIS_SIGN_IDENTITY). Notarizing uses a notarytool keychain profile, made once
with `xcrun notarytool store-credentials NAME`.
"""

import argparse
import ctypes
import getpass
import hashlib
import json
import os
import plistlib
import re
import shutil
import signal
import socket
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.request
import xml.etree.ElementTree as ET
from pathlib import Path
from xml.parsers.expat import ExpatError

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
from lapis import SetupError, ghostty_prefix  # noqa: E402
from release_manifest import (  # noqa: E402
    ManifestError,
    bind_appcast,
    bind_candidate_gates,
    dependency_snapshot,
    digest as artifact_digest,
    load_manifest,
    new_manifest,
    preflight_release,
    project_version,
    set_artifacts,
    set_notarized,
    set_verification,
    source_snapshot,
    sync_directory,
    write_manifest,
)

RELEASE = ROOT / "build" / "release"
DOWNLOADS = RELEASE / "downloads"
SOURCES = RELEASE / "sources"
QT_PREFIX = RELEASE / "qt"
# The prefix compiled into QtCore. Qt finds its files relative to itself at
# run time, so this only has to be neutral: never a path on this machine.
QT_RUNTIME_PREFIX = "/opt/lapis-qt"
QT_VERSION = "6.11.2"
QT_URL = "https://download.qt.io/official_releases/qt/6.11/6.11.2/submodules"
QT_MODULES = {
    "qtbase": "5b2e00eccaf5a4d8c14134ffa0ea8dfd0a35ae1ffc7f8d87fa4305a1ed23cf22",
    "qtshadertools": "805046b8b7757665586890b375940047e874ae3ab00adb6d3f2b38fc6b200b1c",
    "qtdeclarative": "215b7b70517e380123eabc6b92243f3c47b6f016a91d126057dbe53551c6b430",
    # The visual view shows SVG and plays audio and video in the thread.
    "qtsvg": "d594337feca84c26fb67fe87b85e6a5c12fda404b611d905f9d138210c311876",
    "qtmultimedia": "967b5e02ec6b793cdb360622cd6e703132836af983208d678dae4b50f109cd9f",
}
# Shipped modules whose SBOM the notices read (qtshadertools is a build tool).
QT_NOTICE_MODULES = ("qtbase", "qtdeclarative", "qtsvg", "qtmultimedia")
ARCHIVE_MARKER = ".lapis-archive.json"
QTMULTIMEDIA_FEATURES = {
    # Playback goes through the system's AVFoundation, so no FFmpeg (and
    # none of Homebrew's GPL build of it) is linked or carried.
    "ffmpeg": "OFF",
    "spatialaudio": "OFF",
    "spatialaudio_quick3d": "OFF",
    "gstreamer": "OFF",
}
VULKAN_HEADERS = Path("/opt/homebrew/opt/vulkan-headers/include")
# The app carries this MoltenVK (Apache-2.0, system frameworks only) as its
# Vulkan library; Qt's Cocoa plugin also compiles against its headers.
MOLTENVK = Path("/opt/homebrew/opt/molten-vk")
MACOS_TARGET = "14.0"
ARCHITECTURE = "arm64"
# Leave cores for whoever is using the Mac while Qt builds.
JOBS = max(2, (os.cpu_count() or 4) - 4)
VULKAN_INCLUDE = RELEASE / "vulkan-headers" / "include"
MOLTENVK_LIBRARY = MOLTENVK / "lib" / "libMoltenVK.dylib"
APP_BUILD = RELEASE / "lapis-build"
# Sparkle updates the downloaded app from the appcast on the latest release.
SPARKLE_VERSION = "2.10.0"
SPARKLE_SHA256 = "c2bf58aa8387266ac179357b1415d6f2635f044da8be41042af32425dae6da0c"
SPARKLE_URL = (
    "https://github.com/sparkle-project/Sparkle/releases/download/"
    f"{SPARKLE_VERSION}/Sparkle-{SPARKLE_VERSION}.tar.xz"
)
SPARKLE = RELEASE / "sparkle"
APPCAST = RELEASE / "appcast.xml"
CANDIDATE_GATE_MAP = RELEASE / "candidate-gate-map.json"
RELEASES = "https://github.com/RESMP-DEV/lapis/releases"
APP = RELEASE / "stage" / "lapis.app"
PACKAGE_MANIFEST = RELEASE / "package-manifest.json"
APP_ZIP = RELEASE / "lapis-app.zip"
DMG = RELEASE / "lapis-macos-arm64.dmg"
ENTITLEMENTS = ROOT / "apps/desktop/macos/lapis.entitlements"
NOTICES = {
    "lapis-LICENSE.txt": ROOT / "LICENSE",
    "Qt-NOTICES.txt": ROOT / "third_party/qt/NOTICES.txt",
    "MoltenVK-NOTICES.txt": ROOT / "third_party/moltenvk/NOTICES.txt",
    "Ghostty-NOTICES.txt": ROOT / "third_party/ghostty/NOTICES.txt",
    "Sparkle-NOTICES.txt": ROOT / "third_party/sparkle/NOTICES.txt",
}
# lapis never asks for camera, contacts and the like through Qt.
UNUSED_PLUGINS = ("permissions",)
# The headless host (login helper, phone host) draws nothing. The visual view
# draws SVGs through Qt's image plugin, which macdeployqt only copies for apps
# that link QtSvg themselves.
EXTRA_PLUGINS = ("platforms/libqoffscreen.dylib", "imageformats/libqsvg.dylib")
MACHO_MAGIC = {
    b"\xcf\xfa\xed\xfe",
    b"\xce\xfa\xed\xfe",
    b"\xca\xfe\xba\xbe",
    b"\xbe\xba\xfe\xca",
}
ALLOWED_LIBRARY_PREFIXES = (
    "@rpath/",
    "@executable_path/",
    "@loader_path/",
    "/System/Library/",
    "/usr/lib/",
)
ICON_SOURCE = ROOT / "assets/lapis.svg"
PHONE_ICON = ROOT / "apps/ios/Lapis/Assets.xcassets/AppIcon.appiconset/icon.png"
MAC_ICON = ROOT / "apps/desktop/macos/lapis.icns"


class PackageError(RuntimeError):
    """A step that cannot continue; the message says what to fix."""


class IconPublication:
    """Stage icon replacements and restore the previous set on failure.

    Each file is replaced atomically within its destination directory. The
    set as a whole is not power-loss atomic; a crash during publication can
    still leave a mixture of old and new files.
    """

    def __init__(self):
        self._entries = []

    def stage(self, source, target):
        """Copy a complete replacement, and the old file if there is one."""
        staged = self._temporary(target, ".lapis-new-")
        try:
            shutil.copy2(source, staged)
        except BaseException:
            _unlink(staged)
            raise

        backup = None
        try:
            if target.exists():
                backup = self._temporary(target, ".lapis-old-")
                shutil.copy2(target, backup)
        except BaseException:
            _unlink(staged)
            _unlink(backup)
            raise
        self._entries.append(
            {
                "target": target,
                "staged": staged,
                "backup": backup,
                "existed": backup is not None,
            }
        )

    def commit(self, announce):
        """Replace every staged target, restoring the old set on failure."""
        published = []
        try:
            for entry in self._entries:
                os.replace(entry["staged"], entry["target"])
                entry["staged"] = None
                published.append(entry)
                announce(entry["target"])
        except BaseException as error:
            self._rollback(published, error)
            raise
        # Backups are needed until every target and the receipt are replaced.
        for entry in self._entries:
            _unlink(entry["staged"])
            _unlink(entry["backup"])
            entry["backup"] = None

    def _temporary(self, target, prefix):
        descriptor, name = tempfile.mkstemp(prefix=prefix, dir=target.parent)
        os.close(descriptor)
        return Path(name)

    def abort(self, cause):
        """Discard staging after a failure before publication completed."""
        self._rollback([], cause)

    def _rollback(self, published, cause):
        failures = []
        for entry in reversed(published):
            try:
                if entry["backup"] is not None:
                    os.replace(entry["backup"], entry["target"])
                    entry["backup"] = None
                elif not entry["existed"]:
                    entry["target"].unlink(missing_ok=True)
            except OSError as error:
                failures.append(
                    f"{entry['target']}: {error}; recovery copy: {entry['backup']}"
                )

        for entry in self._entries:
            # A backup that could not be restored is the recovery copy. Keep
            # it and name it in the error instead of deleting the old asset.
            paths = [entry["staged"]]
            if entry not in published or entry["backup"] is None:
                paths.append(entry["backup"])
            for path in paths:
                try:
                    _unlink(path)
                except OSError as error:
                    failures.append(f"temporary file {path}: {error}")
        if failures:
            detail = "; ".join(failures)
            raise PackageError(f"Icon publication rollback failed: {detail}") from cause


def _unlink(path):
    if path is not None:
        path.unlink(missing_ok=True)


def run(command, **kwargs):
    print("$ " + " ".join(str(part) for part in command), flush=True)
    return subprocess.run([str(part) for part in command], check=True, **kwargs)


def sha256(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def fetch(name, expected):
    """Download one Qt module's source once and check it against its pin."""
    archive = DOWNLOADS / f"{name}-everywhere-src-{QT_VERSION}.tar.xz"
    if not archive.exists() or sha256(archive) != expected:
        DOWNLOADS.mkdir(parents=True, exist_ok=True)
        partial = archive.with_suffix(".part")
        print(f"Downloading {archive.name}", flush=True)
        try:
            with urllib.request.urlopen(f"{QT_URL}/{archive.name}") as response:
                with partial.open("wb") as stream:
                    shutil.copyfileobj(response, stream)
        except BaseException:
            partial.unlink(missing_ok=True)
            raise
        if sha256(partial) != expected:
            partial.unlink()
            raise PackageError(f"{archive.name} does not match its pinned SHA-256")
        partial.rename(archive)
    source = SOURCES / f"{name}-everywhere-src-{QT_VERSION}"
    marker = source / ARCHIVE_MARKER
    ownership = json.dumps({"schema_version": 1, "archive_sha256": expected}) + "\n"
    if source.exists():
        # Trust an existing tree only when it carries our marker for this pin,
        # so a killed extraction is rebuilt instead of silently reused.
        try:
            if marker.is_file() and marker.read_text() == ownership:
                return source
        except OSError:
            pass
        shutil.rmtree(source, ignore_errors=True)
    SOURCES.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=SOURCES) as temporary:
        with tarfile.open(archive) as bundle:
            bundle.extractall(temporary, filter="data")
        extracted = Path(temporary) / source.name
        if not extracted.is_dir():
            roots = [path for path in Path(temporary).iterdir() if path.is_dir()]
            if len(roots) != 1:
                raise PackageError(f"Expected one archive root: {archive}")
            extracted = roots[0]
        (extracted / ARCHIVE_MARKER).write_text(ownership)
        extracted.rename(source)
    return source


def common_cmake_arguments():
    """Settings every Qt module and lapis itself build with."""
    # Paths in __FILE__ and debug maps become relative, so no build path (and
    # no user name) is compiled into what ships.
    remap = f"-ffile-prefix-map={RELEASE}=. -ffile-prefix-map={ROOT}=."
    return [
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DCMAKE_OSX_ARCHITECTURES={ARCHITECTURE}",
        f"-DCMAKE_OSX_DEPLOYMENT_TARGET={MACOS_TARGET}",
        "-DCMAKE_C_COMPILER=/usr/bin/clang",
        "-DCMAKE_CXX_COMPILER=/usr/bin/clang++",
        "-DCMAKE_OBJCXX_COMPILER=/usr/bin/clang++",
        f"-DCMAKE_C_FLAGS={remap}",
        f"-DCMAKE_CXX_FLAGS={remap}",
        f"-DCMAKE_OBJCXX_FLAGS={remap}",
        # Nothing from Homebrew may be found and linked.
        "-DCMAKE_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local",
        "-DCMAKE_SYSTEM_IGNORE_PREFIX_PATH=/opt/homebrew;/usr/local",
        "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
    ]


def qt_module_arguments():
    return common_cmake_arguments() + [
        f"-DCMAKE_INSTALL_PREFIX={QT_RUNTIME_PREFIX}",
        f"-DCMAKE_STAGING_PREFIX={QT_PREFIX}",
        "-DQT_BUILD_EXAMPLES=OFF",
        "-DQT_BUILD_TESTS=OFF",
        "-DQT_GENERATE_SBOM=ON",
    ]


QTBASE_FEATURES = {
    "vulkan": "ON",
    # Bundled copies, so the app carries no other library.
    "system_pcre2": "OFF",
    "system_harfbuzz": "OFF",
    "system_freetype": "OFF",
    "system_png": "OFF",
    "system_jpeg": "OFF",
    "system_doubleconversion": "OFF",
    "system_libb2": "OFF",
    "system_textmarkdownreader": "OFF",
    # Not used by lapis.
    "pkg_config": "OFF",
    "dbus": "OFF",
    "glib": "OFF",
    "icu": "OFF",
    "openssl": "OFF",
    "zstd": "OFF",
    "brotli": "OFF",
    "gssapi": "OFF",
    "libproxy": "OFF",
    "sql": "OFF",
    "printsupport": "OFF",
    "widgets": "OFF",
    "testlib": "OFF",
}
QTDECLARATIVE_FEATURES = {
    # lapis uses the Basic style.
    "quickcontrols2_fusion": "OFF",
    "quickcontrols2_imagine": "OFF",
    "quickcontrols2_material": "OFF",
    "quickcontrols2_universal": "OFF",
    "quickcontrols2_macos": "OFF",
    "quickcontrols2_ios": "OFF",
    "quickcontrols2_windows": "OFF",
    "qml_debug": "OFF",
}


def build_module(name, source, features=None, extra=()):
    stamp = QT_PREFIX / f".{name}-{QT_VERSION}"
    configuration = module_configuration(name, features, extra)
    try:
        if stamp.is_file() and stamp.read_text() == configuration:
            print(f"{name} {QT_VERSION} already built", flush=True)
            return
    except OSError:
        pass
    build = RELEASE / "qt-build" / name
    options = [f"-DFEATURE_{key}={value}" for key, value in (features or {}).items()]
    run(
        ["cmake", "-S", source, "-B", build]
        + qt_module_arguments()
        + options
        + list(extra)
    )
    run(["nice", "-n", "10", "cmake", "--build", build, "--parallel", str(JOBS)])
    run(["cmake", "--install", build])
    QT_PREFIX.mkdir(parents=True, exist_ok=True)
    stamp.write_text(configuration)


def module_configuration(name, features, extra):
    """Everything that decides what a built module contains.

    The stamp used to record only the name and version, so a changed feature,
    a changed source pin or a changed extra flag left the previously installed
    module in place. The stamp body is that configuration, so any change
    rebuilds the module.
    """
    return (
        json.dumps(
            {
                "schema_version": 1,
                "module": name,
                "version": QT_VERSION,
                "archive_sha256": QT_MODULES.get(name, ""),
                "features": dict(sorted((features or {}).items())),
                "extra": list(extra),
            },
            sort_keys=True,
        )
        + "\n"
    )


def command_qt(_arguments):
    if sys.platform != "darwin":
        raise PackageError("The downloadable app is built on macOS")
    if not (VULKAN_HEADERS / "vulkan" / "vulkan.h").exists():
        raise PackageError("Vulkan headers are missing: brew install vulkan-headers")
    if not (MOLTENVK / "include" / "MoltenVK" / "mvk_vulkan.h").exists():
        raise PackageError("MoltenVK is missing: brew install molten-vk")
    # Only the Vulkan and MoltenVK headers, never the rest of Homebrew's
    # include folder.
    headers = RELEASE / "vulkan-headers" / "include"
    for part, origin in (
        ("vulkan", VULKAN_HEADERS),
        ("vk_video", VULKAN_HEADERS),
        ("MoltenVK", MOLTENVK / "include"),
    ):
        shutil.rmtree(headers / part, ignore_errors=True)
        shutil.copytree(origin / part, headers / part)
    sources = {name: fetch(name, digest) for name, digest in QT_MODULES.items()}
    vulkan = [f"-DVulkan_INCLUDE_DIR={headers}"]
    build_module("qtbase", sources["qtbase"], QTBASE_FEATURES, vulkan)
    # Modules on top of QtGui see its Vulkan API only with the same headers.
    after_base = [f"-DCMAKE_PREFIX_PATH={QT_PREFIX}"] + vulkan
    build_module("qtshadertools", sources["qtshadertools"], extra=after_base)
    build_module(
        "qtdeclarative",
        sources["qtdeclarative"],
        QTDECLARATIVE_FEATURES,
        after_base,
    )
    build_module("qtsvg", sources["qtsvg"], extra=after_base)
    build_module(
        "qtmultimedia", sources["qtmultimedia"], QTMULTIMEDIA_FEATURES, after_base
    )
    print(f"Qt {QT_VERSION} with Vulkan is in {QT_PREFIX}", flush=True)


def command_icon(_arguments):
    """Generate Mac, iPhone, in-app mark and website icons from the canonical SVG."""
    work = RELEASE / "icon"
    work.mkdir(parents=True, exist_ok=True)
    receipt = work / "receipt.json"
    receipt.unlink(missing_ok=True)
    renderer = shutil.which("rsvg-convert")
    if renderer is None:
        raise PackageError("SVG renderer is missing: brew install librsvg")
    if shutil.which("iconutil") is None:
        raise PackageError("Generating the Mac icon requires macOS iconutil")
    with tempfile.TemporaryDirectory(prefix="generate-", dir=work) as temporary:
        stage = Path(temporary)
        phone_source = stage / "phone.svg"
        write_phone_icon(phone_source)
        mark_source = stage / "mark.svg"
        write_mark_icon(mark_source)

        def render(source, target, pixels):
            run(
                [
                    renderer,
                    "--width",
                    pixels,
                    "--height",
                    pixels,
                    "--output",
                    target,
                    source,
                ]
            )

        # Render each size from vectors, including both Mac scale factors.
        iconset = stage / "lapis.iconset"
        iconset.mkdir()
        for points in (16, 32, 128, 256, 512):
            for factor, suffix in ((1, ""), (2, "@2x")):
                render(
                    ICON_SOURCE,
                    iconset / f"icon_{points}x{points}{suffix}.png",
                    points * factor,
                )
        run(
            ["iconutil", "--convert", "icns", "--output", stage / "lapis.icns", iconset]
        )
        render(phone_source, stage / "phone.png", 1024)
        mark_imageset = ROOT / "apps/ios/Lapis/Assets.xcassets/LapisMark.imageset"
        render(mark_source, stage / "mark2x.png", 48)
        render(mark_source, stage / "mark3x.png", 72)
        render(ICON_SOURCE, stage / "site.png", 1024)
        render(ICON_SOURCE, stage / "favicon.png", 32)
        shutil.copy2(ICON_SOURCE, stage / "icon.svg")
        outputs = {
            stage / "lapis.icns": MAC_ICON,
            stage / "phone.png": PHONE_ICON,
            stage / "mark2x.png": mark_imageset / "mark@2x.png",
            stage / "mark3x.png": mark_imageset / "mark@3x.png",
            stage / "site.png": ROOT / "site/icon.png",
            stage / "favicon.png": ROOT / "site/favicon.png",
            stage / "icon.svg": ROOT / "site/icon.svg",
        }
        # Hash staged bytes and publish the receipt last. Each replacement is
        # atomic; handled publication failures restore the previous asset set.
        staged_receipt = stage / "receipt.json"
        staged_receipt.write_text(
            json.dumps(
                {
                    "source": str(ICON_SOURCE.relative_to(ROOT)),
                    "source_sha256": sha256(ICON_SOURCE),
                    "renderer": capture([renderer, "--version"]).splitlines()[0],
                    "outputs": {
                        str(target.relative_to(ROOT)): sha256(source)
                        for source, target in outputs.items()
                    },
                },
                indent=2,
            )
            + "\n",
            encoding="utf-8",
        )
        publication = IconPublication()
        try:
            for source, target in outputs.items():
                publication.stage(source, target)
            publication.stage(staged_receipt, receipt)
        except BaseException as error:
            publication.abort(error)
            raise
        publication.commit(
            lambda target: print(f"Wrote {target.relative_to(ROOT)}", flush=True)
        )


def write_phone_icon(target):
    """Let iOS mask an opaque square; keep the stone's scale within the tile."""
    namespace = "http://www.w3.org/2000/svg"
    ET.register_namespace("", namespace)
    try:
        artwork = ET.parse(ICON_SOURCE).getroot()
    except (OSError, ET.ParseError) as error:
        raise PackageError(f"Cannot read the icon SVG: {error}") from error
    edge = artwork.find(".//*[@id='tile-edge']")
    face = artwork.find(".//*[@id='tile-face']")
    stone = artwork.find(".//*[@id='cabochon']")
    definitions = artwork.find(f"{{{namespace}}}defs")
    if any(element is None for element in (edge, face, stone, definitions)):
        raise PackageError("Icon SVG needs tile-edge, tile-face, cabochon and defs")
    geometry = {key: edge.get(key) for key in ("x", "y", "width", "height")}
    fill = face.get("fill")
    if any(value is None for value in geometry.values()) or not fill:
        raise PackageError("Icon SVG needs tile bounds and a solid face fill")
    phone = ET.Element(
        f"{{{namespace}}}svg",
        {
            "width": "1024",
            "height": "1024",
            "viewBox": " ".join(geometry.values()),
        },
    )
    phone.append(definitions)
    ET.SubElement(phone, f"{{{namespace}}}rect", {**geometry, "fill": fill})
    phone.append(stone)
    ET.ElementTree(phone).write(target, encoding="utf-8", xml_declaration=True)


def write_mark_icon(target):
    """Frame the stone alone on transparency for the phone's toolbar mark."""
    namespace = "http://www.w3.org/2000/svg"
    ET.register_namespace("", namespace)
    try:
        artwork = ET.parse(ICON_SOURCE).getroot()
    except (OSError, ET.ParseError) as error:
        raise PackageError(f"Cannot read the icon SVG: {error}") from error
    cabochon = artwork.find(".//*[@id='cabochon']")
    definitions = artwork.find(f"{{{namespace}}}defs")
    if cabochon is None or definitions is None:
        raise PackageError("Icon SVG needs cabochon and defs")
    stone = cabochon.find(f".//{{{namespace}}}g[@id='stone']")
    if stone is None:
        raise PackageError("Icon SVG cabochon needs a stone group")
    spans = []
    for ellipse in stone.findall(f"{{{namespace}}}ellipse"):
        try:
            cx, cy = float(ellipse.get("cx")), float(ellipse.get("cy"))
            rx, ry = float(ellipse.get("rx")), float(ellipse.get("ry"))
        except (TypeError, ValueError):
            continue
        spans.append((cx - rx, cy - ry, cx + rx, cy + ry))
    star = cabochon.find(f".//{{{namespace}}}g[@id='star']")
    if star is not None:
        for polygon in star.findall(f"{{{namespace}}}polygon"):
            tokens = (polygon.get("points") or "").replace(",", " ").split()
            try:
                coordinates = [float(value) for value in tokens]
            except ValueError as error:
                raise PackageError(
                    f"Icon SVG star polygon points are not numeric: {error}"
                ) from error
            if len(coordinates) % 2:
                raise PackageError("Icon SVG star polygon points need x/y pairs")
            if coordinates:
                spans.append(
                    (
                        min(coordinates[0::2]),
                        min(coordinates[1::2]),
                        max(coordinates[0::2]),
                        max(coordinates[1::2]),
                    )
                )
    if not spans:
        raise PackageError("Icon SVG stone needs ellipse or star geometry")
    blurs = []
    for blur in definitions.iter(f"{{{namespace}}}feGaussianBlur"):
        tokens = (blur.get("stdDeviation") or "").replace(",", " ").split()
        if not tokens:
            continue
        try:
            deviations = [float(value) for value in tokens]
        except ValueError as error:
            raise PackageError(
                f"Icon SVG feGaussianBlur stdDeviation is not numeric: {error}"
            ) from error
        if len(deviations) > 2:
            raise PackageError(
                "Icon SVG feGaussianBlur stdDeviation needs one or two numbers"
            )
        # The wider axis of a non-uniform blur governs the glow falloff.
        blurs.append(max(deviations))
    if not blurs:
        raise PackageError("Icon SVG defs need a feGaussianBlur stdDeviation")
    # Three standard deviations of the widest blur covers the glow falloff.
    margin = 3 * max(blurs)
    left = min(span[0] for span in spans) - margin
    top = min(span[1] for span in spans) - margin
    right = max(span[2] for span in spans) + margin
    bottom = max(span[3] for span in spans) + margin
    # Square frame so the mark fills the toolbar's square point size; the
    # narrower axis is padded symmetrically to keep the stone centered.
    side = max(right - left, bottom - top)
    left -= (side - (right - left)) / 2
    top -= (side - (bottom - top)) / 2
    mark = ET.Element(
        f"{{{namespace}}}svg",
        {
            "width": "1024",
            "height": "1024",
            "viewBox": " ".join(f"{value:.1f}" for value in (left, top, side, side)),
        },
    )
    mark.append(definitions)
    mark.append(cabochon)
    ET.ElementTree(mark).write(target, encoding="utf-8", xml_declaration=True)


KHRONOS = "https://raw.githubusercontent.com/KhronosGroup"
MOLTENVK_COMPONENTS = (
    # Name, revision, license, license file. The revisions are the ones
    # MoltenVK 1.4.2 builds with (its ExternalRevisions folder).
    ("MoltenVK", "v1.4.2", "Apache-2.0", f"{KHRONOS}/MoltenVK/v1.4.2/LICENSE"),
    (
        "SPIRV-Cross",
        "6c09849fe88c48eaed08413aa022aaa136a3a057",
        "Apache-2.0",
        f"{KHRONOS}/SPIRV-Cross/6c09849fe88c48eaed08413aa022aaa136a3a057/LICENSE",
    ),
    (
        "SPIRV-Tools",
        "0d6fd73ca73830ccab5fa1f00ed5ed40124e2c55",
        "Apache-2.0",
        f"{KHRONOS}/SPIRV-Tools/0d6fd73ca73830ccab5fa1f00ed5ed40124e2c55/LICENSE",
    ),
    (
        "SPIRV-Headers",
        "29981f65241605e08b0ede4cfeb999fe3b723c6a",
        "MIT-Khronos-old",
        f"{KHRONOS}/SPIRV-Headers/29981f65241605e08b0ede4cfeb999fe3b723c6a/LICENSE",
    ),
    (
        "Vulkan-Headers",
        "e3b1eec08173d6b825cd3ac88c885a63b621504a",
        "Apache-2.0 OR MIT",
        f"{KHRONOS}/Vulkan-Headers/e3b1eec08173d6b825cd3ac88c885a63b621504a/LICENSE.md",
    ),
    (
        "cereal",
        "a56bad8bbb770ee266e930c95d37fff2a5be7fea",
        "BSD-3-Clause",
        "https://raw.githubusercontent.com/USCiLab/cereal/"
        "a56bad8bbb770ee266e930c95d37fff2a5be7fea/LICENSE",
    ),
)
# Qt's command-line tools only run while building; nothing of them ships.
QT_BUILD_ONLY_LICENSE = "Qt-GPL-exception-1.0"
QT_MODULE_LICENSE = (
    "LicenseRef-Qt-Commercial OR LGPL-3.0-only OR GPL-2.0-only OR GPL-3.0-only"
)


def spdx_packages(path):
    """Name, version, license and copyright of each package in a tag-value SBOM."""
    packages, current, key, lines = [], {}, None, None
    for line in path.read_text().splitlines():
        if lines is not None:
            lines.append(line)
            if "</text>" in line:
                current[key] = "\n".join(lines)
                lines = None
            continue
        tag, separator, value = line.partition(": ")
        if not separator:
            continue
        if tag == "PackageName":
            current = {"name": value}
            packages.append(current)
        elif value.startswith("<text>") and "</text>" not in value:
            key, lines = tag, [value]
        else:
            current[tag] = value
    for package in packages:
        for field, value in package.items():
            package[field] = value.replace("<text>", "").replace("</text>", "").strip()
    return packages


def license_ids(expression):
    words = expression.replace("(", " ").replace(")", " ").split()
    return {word for word in words if word not in {"AND", "OR", "WITH"}}


def qt_notices():
    """Qt's own license, then every component its SBOM says the build holds."""
    modules, components = [], {}
    for module in QT_NOTICE_MODULES:
        for package in spdx_packages(
            QT_PREFIX / "sbom" / f"{module}-{QT_VERSION}.spdx"
        ):
            expression = package.get("PackageLicenseConcluded", "NOASSERTION")
            name = package["name"]
            if (
                expression == "NOASSERTION"
                or QT_BUILD_ONLY_LICENSE in expression
                or name.startswith("Bootstrap")
            ):
                continue
            if expression == QT_MODULE_LICENSE:
                modules.append(name)
                continue
            label = name.split("_Attribution_")[-1]
            label = label.removeprefix("Bundled").removesuffix("Private")
            version = package.get("PackageVersion", "unknown")
            copyright_text = package.get("PackageCopyrightText", "")
            components.setdefault((version, expression, copyright_text), label)
    used = {"LGPL-3.0-only", "GPL-3.0-only"}
    for version, expression, _ in components:
        used |= license_ids(expression)
    lines = [
        f"Qt {QT_VERSION} notices",
        "=" * len(f"Qt {QT_VERSION} notices"),
        "",
        "lapis.app contains Qt frameworks and plugins built without modification",
        f"from the official Qt {QT_VERSION} source archives (SHA-256):",
        "",
    ]
    lines += [
        f"  {QT_URL}/{name}-everywhere-src-{QT_VERSION}.tar.xz" for name in QT_MODULES
    ]
    lines += [f"    {digest}" for digest in QT_MODULES.values()]
    lines += [
        "",
        "The lapis release that carries this file attaches the same archives, and",
        "scripts/package_macos.py in the lapis repository is the exact build",
        "configuration. Qt is used under the GNU Lesser General Public License",
        "version 3 (LGPL-3.0-only); its texts follow. The Qt libraries are",
        "separate, dynamically loaded files in lapis.app/Contents/Frameworks and",
        "Contents/PlugIns, and you may replace them with your own build of Qt.",
        "Where a third-party component below offers a choice, lapis takes the",
        "first license listed other than GPL-2.0 or GPL-3.0.",
        "",
        "Qt modules in this build: " + ", ".join(sorted(set(modules))),
        "",
        "Third-party components inside those Qt libraries",
        "-------------------------------------------------",
    ]
    for (version, expression, copyright_text), label in sorted(
        components.items(), key=lambda item: item[1].lower()
    ):
        lines += ["", f"{label} {version}", f"License: {expression}", copyright_text]
    for identifier in sorted(used - {"LicenseRef-Qt-Commercial"}):
        text = next(
            (
                path.read_text(errors="replace")
                for module in QT_NOTICE_MODULES
                if (
                    path := SOURCES
                    / f"{module}-everywhere-src-{QT_VERSION}"
                    / "LICENSES"
                    / f"{identifier}.txt"
                ).exists()
            ),
            None,
        )
        if text is None:
            raise PackageError(f"No text for license {identifier} in the Qt sources")
        lines += ["", "", f"[{identifier}]", "", text.rstrip()]
    return "\n".join(lines) + "\n"


def moltenvk_notices():
    lines = [
        "MoltenVK notices",
        "================",
        "",
        "lapis.app/Contents/Frameworks/libMoltenVK.dylib is Homebrew's unmodified",
        "molten-vk 1.4.2 build (MoltenVK from KhronosGroup, Apache-2.0), which",
        "compiles in the components below at the revisions MoltenVK pins.",
        "SHA-256 of Homebrew's file, before lapis sets its install name and signs it:",
        f"  {sha256(MOLTENVK_LIBRARY)}",
    ]
    for name, revision, expression, url in MOLTENVK_COMPONENTS:
        with urllib.request.urlopen(url) as response:
            text = response.read().decode()
        lines += [
            "",
            "",
            f"{name} {revision}",
            f"License: {expression}",
            url,
            "",
            text.rstrip(),
        ]
    return "\n".join(lines) + "\n"


def command_notices(_arguments):
    """Regenerate the committed notices for Qt and MoltenVK."""
    for name, text in (("qt", qt_notices()), ("moltenvk", moltenvk_notices())):
        target = ROOT / "third_party" / name / "NOTICES.txt"
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text)
        print(f"Wrote {target.relative_to(ROOT)}", flush=True)


def macho_files(bundle):
    """Every Mach-O file in the bundle, symlinks skipped."""
    for path in sorted(bundle.rglob("*")):
        if path.is_symlink() or not path.is_file():
            continue
        with path.open("rb") as stream:
            if stream.read(4) in MACHO_MAGIC:
                yield path


def capture(command):
    return subprocess.run(
        [str(part) for part in command], capture_output=True, text=True, check=True
    ).stdout


def signing_identity():
    """The one Developer ID Application identity, by its certificate hash."""
    if configured := os.environ.get("LAPIS_SIGN_IDENTITY"):
        return configured
    found = re.findall(
        r"\d+\) ([0-9A-F]{40}) \"Developer ID Application: [^\"]+\"",
        capture(["security", "find-identity", "-v", "-p", "codesigning"]),
    )
    if len(set(found)) != 1:
        raise PackageError(
            "Need exactly one Developer ID Application identity in the keychain "
            f"(found {len(set(found))}); choose one with LAPIS_SIGN_IDENTITY"
        )
    return found[0]


SPARKLE_REQUIRED_FILES = (
    "Versions/B/Autoupdate",
    "Versions/B/Sparkle",
    "Versions/B/Resources/Info.plist",
)


def sparkle_ownership():
    """The marker that records which archive a release tree came from."""
    return json.dumps({"schema_version": 1, "archive_sha256": SPARKLE_SHA256}) + "\n"


def sparkle_framework_complete(framework):
    """A whole framework carries the payload files the app loads."""
    return framework.is_dir() and all(
        (framework / name).is_file() for name in SPARKLE_REQUIRED_FILES
    )


def sparkle_content_root(extracted):
    """The archive's content root: the tree that holds Sparkle.framework."""
    if (extracted / "Sparkle.framework").is_dir():
        return extracted
    roots = [child for child in extracted.iterdir() if child.is_dir()]
    if len(roots) == 1 and (roots[0] / "Sparkle.framework").is_dir():
        return roots[0]
    raise PackageError("Sparkle's archive does not contain Sparkle.framework")


def publish_sparkle(archive, ownership):
    """Unpack into a temporary tree, then publish it with one rename.

    Extracting in place let a killed tar leave a truncated framework that the
    next run happily deployed and signed. Here nothing replaces the previous
    tree until the new one is complete, and a failed extraction keeps it.
    """
    RELEASE.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        dir=RELEASE, prefix=".lapis-sparkle-"
    ) as temporary:
        workspace = Path(temporary)
        extracted = workspace / "extracted"
        extracted.mkdir()
        run(["tar", "-xJf", archive, "-C", extracted])
        root = sparkle_content_root(extracted)
        if root != extracted:
            # A wrapped archive: publish the wrapper's contents instead, so the
            # rest of this script keeps its flat layout.
            flat = workspace / "flat"
            flat.mkdir()
            for child in root.iterdir():
                os.replace(child, flat / child.name)
            root = flat
        (root / ARCHIVE_MARKER).write_text(ownership)
        previous = RELEASE / ".lapis-sparkle-old"
        shutil.rmtree(previous, ignore_errors=True)
        if SPARKLE.exists():
            os.replace(SPARKLE, previous)
        try:
            os.replace(root, SPARKLE)
        except BaseException:
            if previous.exists():
                os.replace(previous, SPARKLE)
            raise
        shutil.rmtree(previous, ignore_errors=True)


def fetch_sparkle():
    """Sparkle's pinned release, unpacked once; returns its framework."""
    framework = SPARKLE / "Sparkle.framework"
    archive = DOWNLOADS / f"Sparkle-{SPARKLE_VERSION}.tar.xz"
    if not archive.exists() or sha256(archive) != SPARKLE_SHA256:
        DOWNLOADS.mkdir(parents=True, exist_ok=True)
        partial = archive.with_suffix(".part")
        print(f"Downloading {archive.name}", flush=True)
        try:
            with urllib.request.urlopen(SPARKLE_URL) as response:
                with partial.open("wb") as stream:
                    shutil.copyfileobj(response, stream)
        except BaseException:
            partial.unlink(missing_ok=True)
            raise
        if sha256(partial) != SPARKLE_SHA256:
            partial.unlink()
            raise PackageError("Sparkle's archive does not match its pinned SHA-256")
        partial.rename(archive)
    ownership = sparkle_ownership()
    marker = SPARKLE / ARCHIVE_MARKER
    # Trust an existing tree only when it carries our marker for this pin and
    # its framework is whole, so a killed extraction is rebuilt instead of
    # silently reused.
    try:
        if marker.is_file() and marker.read_text() == ownership:
            if sparkle_framework_complete(framework):
                return framework
    except OSError:
        pass
    publish_sparkle(archive, ownership)
    if not sparkle_framework_complete(framework):
        raise PackageError("Sparkle's framework is incomplete after unpacking")
    return framework


def release_dependencies(ghostty):
    """Hash every release dependency input for the durable package manifest."""
    try:
        return dependency_snapshot(
            ROOT,
            qt_version=QT_VERSION,
            qt_modules=QT_MODULES,
            sparkle_version=SPARKLE_VERSION,
            sparkle_sha256=SPARKLE_SHA256,
            notices=NOTICES,
            ghostty_prefix=ghostty,
            moltenvk_library=MOLTENVK_LIBRARY,
        )
    except SetupError as error:
        raise PackageError(f"cannot verify release dependencies: {error}") from error
    except ManifestError as error:
        raise PackageError(str(error)) from error


def unchanged_release_source(manifest_path):
    """Reject any source change after the recorded snapshot was captured."""
    try:
        manifest = load_manifest(manifest_path)
        recorded = manifest.get("source")
        current = source_snapshot(ROOT, capture)
    except ManifestError as error:
        raise PackageError(str(error)) from error
    if recorded != current:
        # The old receipt cannot authorize a different source, but the
        # recorded source and dependency provenance remains useful evidence.
        manifest["notarized"] = {"app": False, "dmg": False}
        manifest["verification"] = {"passed": False}
        write_manifest(manifest_path, manifest)
        raise PackageError(
            "the release source changed after its snapshot was recorded; rebuild the app"
        )
    return manifest


def build_lapis():
    if not (QT_PREFIX / f".qtdeclarative-{QT_VERSION}").exists():
        raise PackageError("Build Qt first: package_macos.py qt")
    sparkle = fetch_sparkle()
    try:
        ghostty = ghostty_prefix()
    except SetupError as error:
        raise PackageError(str(error)) from error
    run(
        ["cmake", "-S", ROOT, "-B", APP_BUILD]
        + common_cmake_arguments()
        + [
            f"-DCMAKE_PREFIX_PATH={QT_PREFIX}",
            "-DLAPIS_BUILD_DESKTOP=ON",
            "-DLAPIS_PACKAGE=ON",
            "-DBUILD_TESTING=OFF",
            f"-DLAPIS_GHOSTTY_PREFIX={ghostty}",
            f"-DVulkan_INCLUDE_DIR={VULKAN_INCLUDE}",
            f"-DVulkan_LIBRARY={MOLTENVK_LIBRARY}",
            f"-DLAPIS_SPARKLE_FRAMEWORK={sparkle}",
        ]
    )
    run(
        ["cmake", "--build", APP_BUILD, "--target", "lapis_desktop"]
        + ["--parallel", str(JOBS)]
    )
    return APP_BUILD / "apps" / "desktop" / "lapis.app", ghostty


# Highway (inside Ghostty's library) names its header in assertion messages by
# the Zig cache path it was built in, which holds the builder's home folder.
ZIG_CACHE_PATH = re.compile(
    rb"(?<=\0)/[\x21-\x7e]*?/zig-local-cache/o/[0-9a-f]+/([\x21-\x7e]*?)\0"
)


def scrub_build_paths(path):
    """Keep only the header's own name, at the same length, in an executable."""
    data = path.read_bytes()

    def shorten(match):
        kept = match.group(1) + b"\0"
        return kept + b"\0" * (len(match.group(0)) - len(kept))

    scrubbed = ZIG_CACHE_PATH.sub(shorten, data)
    if scrubbed != data:
        path.write_bytes(scrubbed)


def deploy(built):
    """Copy the build into a bundle that carries Qt, MoltenVK and the notices."""
    shutil.rmtree(APP.parent, ignore_errors=True)
    APP.parent.mkdir(parents=True)
    run(["ditto", built, APP])
    contents = APP / "Contents"
    for executable in (contents / "MacOS").iterdir():
        scrub_build_paths(executable)
    extras = []
    for plugin in EXTRA_PLUGINS:
        target = contents / "PlugIns" / plugin
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(QT_PREFIX / "plugins" / plugin, target)
        extras.append(target)
    run(
        [QT_PREFIX / "bin" / "macdeployqt", APP]
        + [f"-qmldir={ROOT / 'apps/desktop/qml'}", "-always-overwrite"]
        + [f"-executable={path}" for path in extras]
        + [f"-executable={contents / 'MacOS' / 'lapis_session_service'}"]
    )
    for unused in UNUSED_PLUGINS:
        shutil.rmtree(contents / "PlugIns" / unused, ignore_errors=True)
    # Sparkle, without the XPC services only a sandboxed app needs, and arm64
    # like everything else.
    sparkle = contents / "Frameworks" / "Sparkle.framework"
    shutil.rmtree(sparkle, ignore_errors=True)
    run(["ditto", SPARKLE / "Sparkle.framework", sparkle])
    shutil.rmtree(sparkle / "Versions" / "B" / "XPCServices", ignore_errors=True)
    for path in macho_files(sparkle):
        if len(capture(["lipo", "-archs", path]).split()) > 1:
            run(["lipo", path, "-thin", ARCHITECTURE, "-output", path])
    moltenvk = contents / "Frameworks" / "libMoltenVK.dylib"
    shutil.copy2(MOLTENVK_LIBRARY, moltenvk)
    moltenvk.chmod(0o755)
    run(["install_name_tool", "-id", "@rpath/libMoltenVK.dylib", moltenvk])
    notices = contents / "Resources" / "Notices"
    notices.mkdir(exist_ok=True)
    for name, source in NOTICES.items():
        shutil.copy2(source, notices / name)
    # Build-machine rpaths go; the bundle's own Frameworks folder stays.
    for path in macho_files(APP):
        for rpath in re.findall(
            r"cmd LC_RPATH\n.*\n\s+path (\S+)", capture(["otool", "-l", path])
        ):
            if rpath.startswith("/"):
                run(["install_name_tool", "-delete_rpath", rpath, path])
        run(["strip", "-S", "-x", path], stderr=subprocess.DEVNULL)


def sign(identity):
    """Sign inside out with the hardened runtime and a secure timestamp."""
    base = ["codesign", "--force", "--timestamp", "--options", "runtime"]
    contents = APP / "Contents"
    frameworks = sorted((contents / "Frameworks").glob("*.framework"))
    loose = [
        path
        for path in macho_files(APP)
        if not any(framework in path.parents for framework in frameworks)
        and path.parent != contents / "MacOS"
    ]
    for path in loose:
        run(base + ["--sign", identity, path])
    for framework in frameworks:
        # Code nested in a framework (Sparkle's updater) is signed before it.
        nested = sorted(framework.rglob("*.app"))
        for bundle in nested:
            run(base + ["--sign", identity, bundle])
        for path in macho_files(framework):
            if path.name != framework.stem and not any(
                b in path.parents for b in nested
            ):
                run(base + ["--sign", identity, path])
        run(base + ["--sign", identity, framework])
    run(
        base
        + ["--identifier", "dev.lapis.session-service", "--sign", identity]
        + [contents / "MacOS" / "lapis_session_service"]
    )
    run(base + ["--entitlements", ENTITLEMENTS, "--sign", identity, APP])
    run(["codesign", "--verify", "--deep", "--strict", "--verbose=2", APP])


def command_app(_arguments):
    """Build the source once, bind its exact state, then sign the result."""
    source = source_snapshot(ROOT, capture)
    built, ghostty = build_lapis()
    if source_snapshot(ROOT, capture) != source:
        raise PackageError("the source changed while lapis was built")
    try:
        dependencies = release_dependencies(ghostty)
        manifest = new_manifest(source, dependencies)
        write_manifest(PACKAGE_MANIFEST, manifest)
    except ManifestError as error:
        raise PackageError(str(error)) from error

    deploy(built)
    sign(signing_identity())
    unchanged_release_source(PACKAGE_MANIFEST)
    try:
        set_artifacts(PACKAGE_MANIFEST, {"app": artifact_digest(APP)})
    except ManifestError as error:
        raise PackageError(str(error)) from error
    print(f"Signed {APP.relative_to(ROOT)}", flush=True)


def notarize(path, profile):
    """Submit, wait, and staple Apple's ticket to the file."""
    upload = path
    if path.suffix == ".app":
        APP_ZIP.unlink(missing_ok=True)
        run(["ditto", "-c", "-k", "--keepParent", path, APP_ZIP])
        upload = APP_ZIP
    result = json.loads(
        capture(
            ["xcrun", "notarytool", "submit", upload, "--keychain-profile", profile]
            + ["--wait", "--output-format", "json"]
        )
    )
    print(f"Notarization {result.get('id')}: {result.get('status')}", flush=True)
    if result.get("status") != "Accepted":
        run(
            [
                "xcrun",
                "notarytool",
                "log",
                result.get("id"),
                "--keychain-profile",
                profile,
            ]
        )
        raise PackageError(f"Apple did not accept {path.name}")
    run(["xcrun", "stapler", "staple", path])


def command_dmg(_arguments):
    """Create a DMG while recording the exact app bytes it copied."""
    if not APP.exists():
        raise PackageError("Build the app first: package_macos.py app")
    unchanged_release_source(PACKAGE_MANIFEST)
    try:
        manifest = load_manifest(PACKAGE_MANIFEST)
        artifacts = manifest.get("artifacts", {})
        states = manifest.get("notarized", {})
        expected = artifacts.get("app") if isinstance(artifacts, dict) else None
        if expected != artifact_digest(APP):
            raise ManifestError(
                "the staged app does not match the manifest; rebuild package_macos.py app"
            )
    except ManifestError as error:
        raise PackageError(str(error)) from error
    # A new DMG cannot inherit a staple from the bytes it replaces, even when
    # a deterministic-looking rebuild has the old digest.
    app_was_notarized = isinstance(states, dict) and states.get("app") is True
    try:
        set_notarized(PACKAGE_MANIFEST, app_was_notarized, False)
    except ManifestError as error:
        raise PackageError(str(error)) from error
    folder = RELEASE / "dmg"
    shutil.rmtree(folder, ignore_errors=True)
    folder.mkdir(parents=True)
    run(["ditto", APP, folder / "lapis.app"])
    (folder / "Applications").symlink_to("/Applications")
    DMG.unlink(missing_ok=True)
    run(
        ["hdiutil", "create", "-volname", "lapis", "-srcfolder", folder]
        + ["-fs", "HFS+", "-format", "UDZO", "-imagekey", "zlib-level=9", DMG]
    )
    run(["codesign", "--force", "--timestamp", "--sign", signing_identity(), DMG])
    # Hash the copy staged inside the DMG, not the build output it came from,
    # so the recorded provenance is an independent observation of the bytes
    # that actually shipped.
    shipped_app = artifact_digest(folder / "lapis.app")
    shutil.rmtree(folder)
    try:
        set_artifacts(
            PACKAGE_MANIFEST,
            {"app": artifact_digest(APP), "dmg": artifact_digest(DMG)},
            provenance={"dmg_source_app_sha256": shipped_app},
        )
    except ManifestError as error:
        raise PackageError(str(error)) from error
    print(f"{DMG.relative_to(ROOT)}  sha256 {sha256(DMG)}", flush=True)


def command_notarize(arguments):
    """Notarize and staple, refreshing byte bindings after every mutation."""
    unchanged_release_source(PACKAGE_MANIFEST)
    try:
        manifest = load_manifest(PACKAGE_MANIFEST)
        artifacts = manifest.get("artifacts", {})
        if not isinstance(artifacts, dict) or artifacts.get("app") != artifact_digest(
            APP
        ):
            raise ManifestError(
                "the staged app does not match the manifest; rebuild package_macos.py app"
            )
        if (
            isinstance(artifacts, dict)
            and artifacts.get("dmg") is not None
            and (artifacts.get("dmg") != artifact_digest(DMG))
        ):
            raise ManifestError(
                "the staged DMG does not match the manifest; rebuild package_macos.py dmg"
            )
    except ManifestError as error:
        raise PackageError(str(error)) from error

    notarize(APP, arguments.profile)
    try:
        set_artifacts(PACKAGE_MANIFEST, {"app": artifact_digest(APP)})
        # command_dmg rebuilds the DMG below, so its previous state can never
        # be carried forward through this intermediate manifest.
        set_notarized(PACKAGE_MANIFEST, True, False)
    except ManifestError as error:
        raise PackageError(str(error)) from error
    command_dmg(arguments)
    notarize(DMG, arguments.profile)
    unchanged_release_source(PACKAGE_MANIFEST)
    try:
        set_artifacts(
            PACKAGE_MANIFEST,
            {"app": artifact_digest(APP), "dmg": artifact_digest(DMG)},
        )
        set_notarized(PACKAGE_MANIFEST, True, True)
    except ManifestError as error:
        raise PackageError(str(error)) from error
    print(f"{DMG.relative_to(ROOT)}  sha256 {sha256(DMG)}", flush=True)


def check_binaries(problems):
    """arm64, macOS 14 or earlier, and nothing linked from outside the bundle."""
    for path in macho_files(APP):
        name = path.relative_to(APP)
        if capture(["lipo", "-archs", path]).split() != [ARCHITECTURE]:
            problems.append(f"{name} is not {ARCHITECTURE} only")
        for minimum in re.findall(r"minos (\S+)", capture(["otool", "-l", path])):
            if tuple(map(int, minimum.split("."))) > tuple(
                map(int, MACOS_TARGET.split("."))
            ):
                problems.append(f"{name} needs macOS {minimum}")
        for line in capture(["otool", "-L", path]).splitlines()[1:]:
            library = line.strip().split(" (")[0]
            if library and not library.startswith(ALLOWED_LIBRARY_PREFIXES):
                problems.append(f"{name} links {library}")


def check_identifying_strings(problems):
    """No user name, host name or build path of this Mac inside the bundle."""
    host = socket.gethostname()
    terms = {f"/Users/{getpass.getuser()}", "/opt/homebrew", host, host.split(".")[0]}
    terms.update(filter(None, os.environ.get("LAPIS_SWEEP_TERMS", "").split(",")))
    # Qt keeps string literals as UTF-16, so look for those spellings of what
    # names this Mac and its user too. Homebrew's prefix is only a build leak
    # in UTF-8; the app searches /opt/homebrew/bin for CLIs on purpose.
    needles = {term.encode() for term in terms if len(term) >= 4}
    needles.update(
        term.encode(encoding)
        for term in terms - {"/opt/homebrew"}
        if len(term) >= 4
        for encoding in ("utf-16-le", "utf-16-be")
    )
    for path in sorted(APP.rglob("*")):
        if path.is_symlink() or not path.is_file():
            continue
        data = path.read_bytes()
        for needle in needles:
            if needle.lower() in data.lower():
                problems.append(
                    f"{path.relative_to(APP)} contains an identifying string"
                )
                break


def check_moltenvk(problems):
    """The bundled MoltenVK answers Vulkan the way Qt asks it, with no loader."""
    library = ctypes.CDLL(str(APP / "Contents/Frameworks/libMoltenVK.dylib"))
    handle = ctypes.c_void_p

    class ApplicationInfo(ctypes.Structure):
        _fields_ = [
            ("sType", ctypes.c_int),
            ("pNext", handle),
            ("pApplicationName", ctypes.c_char_p),
            ("applicationVersion", ctypes.c_uint32),
            ("pEngineName", ctypes.c_char_p),
            ("engineVersion", ctypes.c_uint32),
            ("apiVersion", ctypes.c_uint32),
        ]

    class InstanceInfo(ctypes.Structure):
        _fields_ = [
            ("sType", ctypes.c_int),
            ("pNext", handle),
            ("flags", ctypes.c_uint32),
            ("pApplicationInfo", ctypes.POINTER(ApplicationInfo)),
            ("enabledLayerCount", ctypes.c_uint32),
            ("ppEnabledLayerNames", handle),
            ("enabledExtensionCount", ctypes.c_uint32),
            ("ppEnabledExtensionNames", ctypes.POINTER(ctypes.c_char_p)),
        ]

    extensions = (ctypes.c_char_p * 2)(b"VK_KHR_surface", b"VK_EXT_metal_surface")
    application = ApplicationInfo(
        0, None, b"lapis", 1, b"lapis", 1, (1 << 22) | (2 << 12)
    )
    info = InstanceInfo(1, None, 0, ctypes.pointer(application), 0, None, 2, extensions)
    instance = handle()
    library.vkCreateInstance.restype = ctypes.c_int
    if library.vkCreateInstance(ctypes.byref(info), None, ctypes.byref(instance)) != 0:
        problems.append(
            "MoltenVK could not create a Vulkan instance with a Metal surface"
        )
        return
    count = ctypes.c_uint32()
    library.vkEnumeratePhysicalDevices(instance, ctypes.byref(count), None)
    if count.value == 0:
        problems.append("MoltenVK found no GPU")
    library.vkDestroyInstance(instance, None)
    print(f"MoltenVK: {count.value} GPU(s) through VK_EXT_metal_surface", flush=True)


def check_headless_host(problems):
    """The app's windowless host starts, answers a request and stops cleanly."""
    home = Path(tempfile.mkdtemp(prefix="lapis-check-", dir="/tmp"))
    try:
        host = subprocess.Popen(
            [APP / "Contents/MacOS/lapis", "--serve"],
            env={**os.environ, "LAPIS_HOME": str(home)},
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        control = home / "runtime" / "workspace-control.sock"
        deadline = time.monotonic() + 20
        while (
            not control.exists() and time.monotonic() < deadline and host.poll() is None
        ):
            time.sleep(0.2)
        answer = b""
        if control.exists():
            with socket.socket(socket.AF_UNIX) as client:
                client.settimeout(10)
                client.connect(str(control))
                client.sendall(b'{"version":1,"request":"harnesses"}\n')
                while not answer.endswith(b"\n"):
                    chunk = client.recv(65536)
                    if not chunk:
                        break
                    answer += chunk
        if b'"harnesses"' not in answer:
            problems.append("The headless host did not answer a harnesses request")
        else:
            print(f"Headless host answered {len(answer)} bytes", flush=True)
        host.send_signal(signal.SIGTERM)
        try:
            output = host.communicate(timeout=10)[0].decode(errors="replace")
        except subprocess.TimeoutExpired:
            host.kill()
            output = host.communicate()[0].decode(errors="replace")
            problems.append("The headless host did not stop on SIGTERM")
        if problems:
            print(output[-4000:], flush=True)
    finally:
        shutil.rmtree(home, ignore_errors=True)


def check_launchd_start(problems):
    """Started by launchd, as from the Dock, the app takes the login shell's PATH."""
    shell = os.environ.get("SHELL", "/bin/zsh")
    bare = {
        "HOME": str(Path.home()),
        "USER": getpass.getuser(),
        "SHELL": shell,
        "PATH": "/usr/bin:/bin:/usr/sbin:/sbin",
    }
    expected = subprocess.run(
        [shell, "-i", "-l", "-c", 'printf "\\n%s" "$PATH"'],
        env=bare,
        stdin=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        text=True,
        timeout=20,
    ).stdout.splitlines()[-1]
    home = Path(tempfile.mkdtemp(prefix="lapis-launchd-", dir="/tmp"))
    log = home / "lapis.log"
    label = "dev.lapis.release-check"
    try:
        run(
            ["launchctl", "submit", "-l", label, "-o", log, "-e", log, "--"]
            + ["/usr/bin/env", f"LAPIS_HOME={home}", "QT_FORCE_STDERR_LOGGING=1"]
            + [APP / "Contents/MacOS/lapis", "--serve"]
        )
        control = home / "runtime" / "workspace-control.sock"
        deadline = time.monotonic() + 30
        while not control.exists() and time.monotonic() < deadline:
            time.sleep(0.2)
        output = log.read_text(errors="replace") if log.exists() else ""
        if not control.exists():
            problems.append("The app did not start under launchd")
        elif f"and PATH {expected}" not in output:
            problems.append(
                "Started by launchd, the app did not take the login shell's PATH"
            )
        else:
            print("Under launchd, the app took the login shell's PATH", flush=True)
    finally:
        subprocess.run(["launchctl", "remove", label], check=False)
        time.sleep(1)
        shutil.rmtree(home, ignore_errors=True)


def framework_files(root):
    """Every file and link under a framework, relative to it.

    Directory links are recorded but not followed, so the framework's
    ``Versions/Current`` link cannot walk the same payload twice.
    """
    found = set()
    for path, directories, files in os.walk(root, followlinks=False):
        base = Path(path)
        for name in list(directories):
            if (base / name).is_symlink():
                found.add(str((base / name).relative_to(root)))
                directories.remove(name)
        for name in files:
            found.add(str((base / name).relative_to(root)))
    return found


def sparkle_framework_problems(framework, released=None):
    """The shipped framework must carry the whole released tree."""
    if not framework.is_dir():
        return ["Sparkle's framework is missing"]
    missing = [
        name for name in SPARKLE_REQUIRED_FILES if not (framework / name).is_file()
    ]
    if missing:
        return [f"Sparkle's framework is missing {', '.join(missing)}"]
    if released is None or not released.is_dir():
        # Without the release tree there is nothing to compare against.
        return []
    expected = {
        name
        for name in framework_files(released)
        # The app ships without the XPC services a sandboxed app would need.
        if not name.startswith("Versions/B/XPCServices/")
    }
    absent = sorted(expected - framework_files(framework))
    if absent:
        return [
            "Sparkle's framework is missing "
            f"{len(absent)} of the released framework's files, "
            f"including {absent[0]}"
        ]
    return []


def check_updates(problems):
    """The app knows where its updates come from and whose key signs them."""
    info = plistlib.loads((APP / "Contents" / "Info.plist").read_bytes())
    key = (ROOT / "apps/desktop/macos/update-public-key.txt").read_text().strip()
    if info.get("SUPublicEDKey") != key or not str(
        info.get("SUFeedURL", "")
    ).startswith(RELEASES):
        problems.append("the app has no update feed or key")
    problems.extend(
        sparkle_framework_problems(
            APP / "Contents/Frameworks/Sparkle.framework",
            SPARKLE / "Sparkle.framework",
        )
    )


def command_verify(arguments):
    """Qualify this exact bundle and record its digest set only on success."""
    try:
        manifest = unchanged_release_source(PACKAGE_MANIFEST)
        artifacts = manifest.get("artifacts", {})
        if not isinstance(artifacts, dict) or artifacts.get("app") != artifact_digest(
            APP
        ):
            raise ManifestError(
                "the staged app does not match the manifest; rebuild package_macos.py app"
            )
        if arguments.notarized:
            states = manifest.get("notarized", {})
            if not (
                isinstance(states, dict)
                and states.get("app") is True
                and states.get("dmg") is True
            ):
                raise ManifestError(
                    "run package_macos.py notarize before verify --notarized"
                )
            if artifacts.get("dmg") != artifact_digest(DMG):
                raise ManifestError(
                    "the staged DMG does not match the manifest; rerun notarization"
                )
    except ManifestError as error:
        raise PackageError(str(error)) from error

    problems = []
    check_release_version(problems, manifest)
    check_updates(problems)
    run(["codesign", "--verify", "--deep", "--strict", "--verbose=2", APP])
    check_binaries(problems)
    check_identifying_strings(problems)
    check_moltenvk(problems)
    check_headless_host(problems)
    check_launchd_start(problems)
    if arguments.notarized:
        run(["spctl", "--assess", "--type", "execute", "--verbose=4", APP])
        run(["xcrun", "stapler", "validate", APP])
        run(["xcrun", "stapler", "validate", DMG])
        run(
            [
                "spctl",
                "--assess",
                "--type",
                "open",
                "--context",
                "context:primary-signature",
            ]
            + ["--verbose=4", DMG]
        )
    if problems:
        raise PackageError("\n  ".join(["the app is not ready:"] + problems))
    unchanged_release_source(PACKAGE_MANIFEST)
    qualified = {"app": artifact_digest(APP)}
    if arguments.notarized:
        qualified["dmg"] = artifact_digest(DMG)
    try:
        set_verification(
            PACKAGE_MANIFEST,
            scope="notarized" if arguments.notarized else "signed",
            artifacts=qualified,
        )
    except ManifestError as error:
        raise PackageError(str(error)) from error
    print("The app passed every check", flush=True)


def check_release_version(problems, manifest):
    """The staged bundle must carry the source's CMake version."""
    try:
        info = plistlib.loads((APP / "Contents" / "Info.plist").read_bytes())
    except (OSError, plistlib.InvalidFileException, ExpatError) as error:
        # The bundle was built and signed moments ago, so an unreadable or
        # malformed plist is a packaging defect rather than a finding the
        # operator could act on.  Name the bundle, not the absolute path.
        reason = error.strerror if isinstance(error, OSError) else error
        raise PackageError(
            f"cannot read the staged app's Contents/Info.plist: {reason}"
        ) from error
    version = manifest.get("version")
    if info.get("CFBundleShortVersionString") != version:
        problems.append(
            f"the app version {info.get('CFBundleShortVersionString')!r} "
            f"does not match source version {version!r}"
        )


def command_release(arguments):
    """Publish only the exact source, bytes, qualification and appcast manifest."""
    run(["xcrun", "stapler", "validate", DMG])
    arguments.notarized = True
    command_verify(arguments)
    try:
        ghostty = ghostty_prefix()
    except SetupError as error:
        raise PackageError(f"cannot verify release dependencies: {error}") from error
    try:
        dependencies = release_dependencies(ghostty)
        version = project_version(ROOT)
        source_manifest = preflight_release(
            PACKAGE_MANIFEST,
            root=ROOT,
            tag=arguments.tag,
            version=version,
            artifacts={"app": APP, "dmg": DMG},
            dependencies=dependencies,
            downloads=DOWNLOADS,
            appcast=None,
            release_url=RELEASES,
            capture=capture,
            require_appcast=False,
        )
        source = source_manifest.get("source")
        source_revision = source.get("commit") if isinstance(source, dict) else None
        if not isinstance(source_revision, str):
            raise ManifestError("package manifest has no source revision")
    except ManifestError as error:
        raise PackageError(str(error)) from error
    if not APPCAST.is_file():
        if APPCAST.exists():
            raise PackageError("the release appcast path is not a regular file")
        raise PackageError(
            "write the appcast and record candidate gates against that exact "
            "file before release"
        )
    signature, signed_length = update_signature(DMG)
    try:
        appcast_root = ET.parse(APPCAST).getroot()
    except (OSError, ET.ParseError) as error:
        raise PackageError(f"cannot read the release appcast: {error}") from error
    appcast_items = appcast_root.findall("./channel/item")
    appcast_enclosures = (
        appcast_items[0].findall("enclosure") if len(appcast_items) == 1 else []
    )
    appcast_enclosure = appcast_enclosures[0] if len(appcast_enclosures) == 1 else None
    sparkle_signature = ""
    sparkle_length = ""
    if appcast_enclosure is not None:
        sparkle_signature = appcast_enclosure.attrib.get(
            "{http://www.andymatuschak.org/xml-namespaces/sparkle}edSignature", ""
        )
        sparkle_length = appcast_enclosure.attrib.get("length", "")
    if sparkle_signature != signature or sparkle_length != signed_length:
        raise PackageError(
            "appcast EdDSA signature does not authenticate this DMG; "
            "regenerate it with package_macos.py appcast"
        )
    try:
        # The appcast and the gate map are one publication decision.  Stage
        # both bindings beside the manifest and swap them in with a single
        # replace, so a rejected gate map never leaves a manifest that looks
        # bound for release with an appcast but no candidate approval.
        staged_manifest = PACKAGE_MANIFEST.with_name(
            f".{PACKAGE_MANIFEST.name}.release-binding"
        )
        try:
            staged_manifest.unlink(missing_ok=True)
            shutil.copy2(PACKAGE_MANIFEST, staged_manifest)
        except OSError as error:
            raise ManifestError(
                f"cannot stage the release manifest: {error}"
            ) from error
        binding_failure: BaseException | None = None
        try:
            try:
                bind_appcast(
                    staged_manifest,
                    tag=arguments.tag,
                    version=version,
                    appcast=APPCAST,
                    dmg=DMG,
                    release_url=RELEASES,
                )
                bind_candidate_gates(
                    staged_manifest,
                    gate_map_path=Path(arguments.candidate_gate_map),
                    source_revision=source_revision,
                    version=version,
                    artifacts={"app": APP, "dmg": DMG},
                    appcast_digest=artifact_digest(APPCAST),
                    replace=getattr(arguments, "replace_candidate_gates", False),
                )
                os.replace(staged_manifest, PACKAGE_MANIFEST)
            except Exception as error:
                binding_failure = error
                if isinstance(error, OSError):
                    raise ManifestError(
                        f"cannot stage the release manifest: {error}"
                    ) from error
                raise
        finally:
            try:
                staged_manifest.unlink(missing_ok=True)
            except OSError as error:
                if binding_failure is None:
                    raise ManifestError(
                        f"cannot clean the staged release manifest: {error}"
                    ) from error
        sync_directory(PACKAGE_MANIFEST.parent)
        preflight_release(
            PACKAGE_MANIFEST,
            root=ROOT,
            tag=arguments.tag,
            version=version,
            artifacts={"app": APP, "dmg": DMG},
            dependencies=dependencies,
            downloads=DOWNLOADS,
            appcast=APPCAST,
            release_url=RELEASES,
            capture=capture,
            require_appcast=True,
            require_candidate_gates=True,
        )
    except ManifestError as error:
        raise PackageError(str(error)) from error
    commit = capture(["git", "-C", ROOT, "rev-parse", "HEAD"]).strip()
    if capture(["git", "-C", ROOT, "branch", "-r", "--contains", commit]).strip() == "":
        raise PackageError("Push the commit the app was built from first")
    notes = "\n".join(
        [
            f"lapis {version} for Apple silicon Macs with macOS 14 or later.",
            "",
            "Open lapis-macos-arm64.dmg and drag lapis to Applications.",
            f"SHA-256: {sha256(DMG)}",
            "",
            "The Qt archives are the exact sources of the Qt frameworks inside the",
            "app, which it uses under the LGPL-3.0. Notices are in",
            "lapis.app/Contents/Resources/Notices.",
        ]
    )
    sources = [
        DOWNLOADS / f"{name}-everywhere-src-{QT_VERSION}.tar.xz" for name in QT_MODULES
    ]
    run(
        ["gh", "release", "create", arguments.tag, "--target", commit]
        + ["--title", f"lapis {version}", "--notes", notes]
        + (["--draft"] if arguments.draft else [])
        + [DMG, APPCAST, *sources]
    )


def update_signature(path):
    """Sparkle's EdDSA signature for a file. The key stays in the login
    keychain; generate_keys (which made it) exports it for this one call to a
    private temporary file, since sign_update itself would need a prompt."""
    with tempfile.TemporaryDirectory() as folder:
        key = Path(folder) / "key"
        run([SPARKLE / "bin" / "generate_keys", "-x", key], stdout=subprocess.DEVNULL)
        output = capture([SPARKLE / "bin" / "sign_update", "--ed-key-file", key, path])
    found = re.search(r'sparkle:edSignature="([^"]+)" length="(\d+)"', output)
    if not found:
        raise PackageError("sign_update did not sign the DMG")
    return found.group(1), found.group(2)


def write_appcast(tag, version):
    """Write the stable update feed whose exact bytes candidate gates bind.

    A wall-clock ``pubDate`` would change the digest each second and invalidate
    receipts collected against an earlier rendering.  Sparkle can sort this
    single-item feed without it; GitHub retains the actual release date.
    """
    signature, length = update_signature(DMG)
    APPCAST.write_text(
        f"""<?xml version="1.0" encoding="utf-8"?>
<rss version="2.0" xmlns:sparkle="http://www.andymatuschak.org/xml-namespaces/sparkle">
  <channel>
    <title>lapis</title>
    <item>
      <title>lapis {version}</title>
      <link>{RELEASES}/tag/{tag}</link>
      <sparkle:version>{version}</sparkle:version>
      <sparkle:shortVersionString>{version}</sparkle:shortVersionString>
      <sparkle:minimumSystemVersion>{MACOS_TARGET}</sparkle:minimumSystemVersion>
      <enclosure url="{RELEASES}/download/{tag}/{DMG.name}" type="application/octet-stream"
                 sparkle:edSignature="{signature}" length="{length}"/>
    </item>
  </channel>
</rss>
"""
    )


def command_appcast(arguments):
    """Write the deterministic feed whose exact bytes gates must bind."""
    try:
        version = project_version(ROOT)
        if arguments.tag != f"v{version}":
            raise PackageError(
                f"tag {arguments.tag} does not match project version {version}"
            )
        write_appcast(arguments.tag, version)
    except (ManifestError, OSError) as error:
        raise PackageError(f"cannot write the release appcast: {error}") from error
    print(f"Wrote {APPCAST}", flush=True)


def command_all(arguments):
    command_qt(arguments)
    command_app(arguments)
    command_notarize(arguments)
    arguments.notarized = True
    command_verify(arguments)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("qt", help="Build Qt with Vulkan from pinned source")
    commands.add_parser(
        "icon", help="Generate Mac, iPhone and site icons from assets/lapis.svg"
    )
    commands.add_parser("notices", help="Regenerate the Qt and MoltenVK notices")
    commands.add_parser("app", help="Build, bundle and sign lapis.app")
    commands.add_parser("dmg", help="Put the signed app in a signed DMG")
    for name, text in (
        ("notarize", "Notarize and staple the app, then the DMG"),
        ("all", "Every step, then verify"),
    ):
        step = commands.add_parser(name, help=text)
        step.add_argument(
            "--profile", required=True, help="notarytool keychain profile"
        )
    release = commands.add_parser("release", help="Publish a GitHub release")
    release.add_argument("--tag", required=True, help="for example v0.1.0")
    release.add_argument("--draft", action="store_true", help="Leave it as a draft")
    release.add_argument(
        "--candidate-gate-map",
        type=Path,
        default=CANDIDATE_GATE_MAP,
        help="versioned digest-bound candidate acceptance gate map",
    )
    release.add_argument(
        "--replace-candidate-gates",
        action="store_true",
        help="replace approved gates while retaining them as superseded evidence",
    )
    appcast = commands.add_parser(
        "appcast", help="Write the deterministic update feed for gate binding"
    )
    appcast.add_argument("--tag", required=True, help="for example v0.1.0")
    verify = commands.add_parser("verify", help="Check the bundle before release")
    verify.add_argument(
        "--notarized", action="store_true", help="Also check Gatekeeper"
    )
    arguments = parser.parse_args()
    handlers = {
        "qt": command_qt,
        "icon": command_icon,
        "notices": command_notices,
        "app": command_app,
        "dmg": command_dmg,
        "notarize": command_notarize,
        "verify": command_verify,
        "release": command_release,
        "appcast": command_appcast,
        "all": command_all,
    }
    try:
        handlers[arguments.command](arguments)
    except (PackageError, subprocess.CalledProcessError) as error:
        print(f"package: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
