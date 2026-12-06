"""Translate launcher-owned paths in the two JUCE settings files."""
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
import xml.etree.ElementTree as ET


def configured_paths(file):
    if file.is_file():
        return [
            line.strip("\r")
            for line in file.read_text().splitlines()
            if line.strip() and not line.startswith("#")
        ]
    return []


def alias_name(path):
    digest = hashlib.sha256(path.encode()).hexdigest()[:12]
    return f"{Path(path).name[:48]}-{digest}"


def publish(data, target):
    with tempfile.NamedTemporaryFile(dir=target.parent, prefix=".desktop-", suffix=".tmp",
                                     delete=False) as staged:
        try:
            staged.write(data)
            staged.flush()
            os.fsync(staged.fileno())
            os.replace(staged.name, target)
            sync_directory(target.parent)
        finally:
            Path(staged.name).unlink(missing_ok=True)


def sync_directory(path):
    fd = os.open(path, os.O_RDONLY | os.O_DIRECTORY)
    try:
        os.fsync(fd)
    finally:
        os.close(fd)


def migrate(profile, config, name, backup):
    bridges = profile / "desktop-bridges"
    settings = profile / "data/Settings"
    routes = {"/profile/data": settings.parent, "/profile/home": profile / "home"}
    legacy = config / "profiles" / name
    sounds = configured_paths(config / "sounds")
    if os.environ.get("COTOSTUDIO_EXP_SOUNDS"):
        sounds.insert(0, os.environ["COTOSTUDIO_EXP_SOUNDS"])
    if sounds and Path(sounds[0]).is_dir():
        routes["/sounds"] = Path(sounds[0])

    for role, base in (("vst2", "/profile/home/.vst/External"),
                       ("vst3", "/profile/home/.vst3/External"),
                       ("windows", "/windows-plugins"), ("libraries", "/libraries")):
        for directory in configured_paths(legacy / role):
            routes[f"{base}/{alias_name(directory)}"] = Path(directory)

    scan_paths = {}
    for fmt, extension, role in (("VST", ".vst", "vst2"), ("VST3", ".vst3", "vst3")):
        previous = profile / "home" / extension
        desktop = bridges / extension
        native = desktop / "LegacyNative"
        native.mkdir(parents=True, exist_ok=True)
        for plugin in sorted(previous.glob("*")):
            if plugin.name in {"yabridge", "External"} or plugin.suffix.lower() not in {".vst3", ".vst", ".so"}:
                continue
            if plugin.exists():
                (native / plugin.name).symlink_to(plugin)
        routes[f"/profile/home/{extension}/yabridge"] = desktop / "yabridge"
        for plugin in native.iterdir():
            routes[f"/profile/home/{extension}/{plugin.name}"] = plugin
        scan_paths[fmt] = [str(desktop), *configured_paths(legacy / role)]

    aliases = sorted(routes, key=len, reverse=True)

    def translate(path):
        for alias in aliases:
            if path == alias or path.startswith(alias + "/"):
                suffix = path[len(alias):].removeprefix("/")
                return str(routes[alias] / suffix)
        return path

    def map_list(value, separator):
        return separator.join(dict.fromkeys(translate(path) for path in value.split(separator)))

    originals = [file for file in (settings / "COTOSTUDIO.settings", settings / "Settings.xml")
                 if file.is_file()]
    backup_settings = backup / "Settings"
    backup_settings.mkdir()
    changes = {}
    for file in originals:
        publish(file.read_bytes(), backup_settings / file.name)
    publish("".join(f"{key}\t{routes[key]}\n" for key in aliases).encode(), backup / "paths.tsv")

    for file in originals:
        tree = ET.parse(file)
        root = tree.getroot()
        if file.name == "COTOSTUDIO.settings":
            for value in root.findall("VALUE"):
                key = value.get("name")
                current = value.get("val")
                if key in {"soundFolders", "recentSongs"} and current is not None:
                    value.set("val", map_list(current, "\n"))
                elif key == "soundsState":
                    for entry in value.iter("OPEN"):
                        if "id" in entry.attrib:
                            entry.set("id", translate(entry.attrib["id"]))
                elif key and key.startswith("lastPluginScanPath_") and current is not None:
                    fmt = key.removeprefix("lastPluginScanPath_")
                    if fmt in scan_paths:
                        virtual = "/profile/home/.vst3" if fmt == "VST3" else "/profile/home/.vst"
                        roots = [translate(path) for path in current.split(";") if path and path != virtual]
                        value.set("val", ";".join(dict.fromkeys([*scan_paths[fmt], *roots])))
        else:
            for container in root.findall("./VALUE[@name='knownPluginList64']"):
                for entry in container.iter():
                    if "file" in entry.attrib:
                        entry.set("file", translate(entry.attrib["file"]))
            for entry in root.findall("./VALUE[@name='projectList']//PROJECT"):
                if "file" in entry.attrib:
                    entry.set("file", translate(entry.attrib["file"]))
        changes[file] = ET.tostring(root, encoding="utf-8", xml_declaration=True)

    def translate_recovery(report):
        project = report.get("project")
        if isinstance(project, dict):
            for key in ("original", "backups", "checkpoints", "recordings"):
                if isinstance(project.get(key), str):
                    project[key] = translate(project[key])
        if isinstance(report.get("opening"), str):
            report["opening"] = translate(report["opening"])
        for key in ("operation", "lastOperation"):
            if isinstance(report.get(key), dict):
                translate_recovery(report[key])

    recovery = settings.parent / "Recovery"
    recovery_backup = backup / "Recovery"
    for file in sorted(recovery.glob("*.json")) + sorted(recovery.glob("*.stall")):
        original = file.read_bytes()
        try:
            report = json.loads(original)
        except ValueError:
            continue
        if isinstance(report, dict):
            translate_recovery(report)
            if report != json.loads(original):
                recovery_backup.mkdir(exist_ok=True)
                publish(original, recovery_backup / file.name)
                changes[file] = json.dumps(report, ensure_ascii=False).encode("utf-8")

    sync_directory(backup)
    publish(os.fsencode(backup), bridges / ".backup")
    published = []
    try:
        for file, data in changes.items():
            publish(data, file)
            published.append(file)
        publish(b"desktop\n", bridges / ".ready")
    except BaseException:
        for file in reversed(published):
            publish((backup / file.parent.name / file.name).read_bytes(), file)
        raise


def rollback(profile, backup):
    bridges = profile / "desktop-bridges"
    marker = bridges / ".backup"
    if marker.is_file() and Path(os.fsdecode(marker.read_bytes())) != backup:
        raise SystemExit("El respaldo indicado pertenece a otra migración.")
    if bridges.joinpath(".ready").is_file() and not marker.is_file():
        raise SystemExit("No se puede identificar el respaldo de esta migración.")
    if not bridges.is_dir():
        raise SystemExit("No hay una migración que revertir.")

    # Keep current preferences alongside the rollback, and never resurrect a
    # recovery warning already handled under the desktop launcher.
    archive = Path(tempfile.mkdtemp(prefix="desktop-before-rollback-", dir=profile))
    for section in ("Settings", "Recovery"):
        sources = backup / section
        if not marker.is_file() or not sources.is_dir():
            continue
        (archive / section).mkdir()
        for source in sources.iterdir():
            target = profile / "data" / section / source.name
            if target.is_file():
                publish(target.read_bytes(), archive / section / source.name)
            if target.is_file() or section == "Settings":
                publish(source.read_bytes(), target)
    bridges.rename(archive / bridges.name)
    sync_directory(archive)
    sync_directory(profile)
    print(f"Configuración musical de escritorio archivada en {archive}")


if __name__ == "__main__":
    mode, profile_dir, *arguments = sys.argv[1:]
    if mode == "migrate":
        config_dir, profile_name, backup_dir = arguments
        migrate(Path(profile_dir), Path(config_dir), profile_name, Path(backup_dir))
    elif mode == "rollback":
        rollback(Path(profile_dir), Path(arguments[0]).resolve(strict=True))
