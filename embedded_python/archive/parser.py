from __future__ import annotations

import configparser
import hashlib
import json
import math
from pathlib import Path
from typing import Any

from .errors import ArchiveParseError
from .mediums import empty_media, validate_media


MAX_SNAPSHOT_ITEMS = 100_000


def _float3(value: str, fallback: tuple[float, float, float]) -> list[float]:
    try:
        parts = [float(item.strip()) for item in value.split(",")]
    except (TypeError, ValueError):
        parts = []
    if len(parts) != 3 or not all(math.isfinite(item) for item in parts):
        raise ArchiveParseError(
            "INVALID_VECTOR", f"Expected three finite numbers, got: {value}"
        )
    return parts


def _is_relative_to(path: Path, root: Path) -> bool:
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def _actor_fields(section: configparser.SectionProxy) -> dict[str, dict[str, str]]:
    fields: dict[str, dict[str, str]] = {}
    for name, value in section.items():
        key, separator, _ = name.partition(".")
        if separator:
            fields.setdefault(key, {})[name] = value
    return fields


def _read_ini(path: Path) -> configparser.ConfigParser:
    if not path.is_file():
        raise ArchiveParseError(
            "ARCHIVE_FILE_NOT_FOUND", f"Archive file does not exist: {path}", path=str(path)
        )
    config = configparser.ConfigParser()
    try:
        with path.open("r", encoding="utf-8-sig") as stream:
            config.read_file(stream)
    except (OSError, configparser.Error) as exc:
        raise ArchiveParseError(
            "ARCHIVE_PARSE_FAILED", f"Unable to parse archive file: {exc}", path=str(path)
        ) from exc
    return config


def _resolve_source(source: Path) -> tuple[Path, configparser.ConfigParser]:
    selected = source / "scene.ini" if source.is_dir() else source
    if selected.name != "scene.ini":
        raise ArchiveParseError(
            "UNSUPPORTED_ARCHIVE_TYPE", "Expected a scene directory or scene.ini", path=str(selected)
        )
    config = _read_ini(selected)
    if (config.get("format", "type", fallback="") != "corona_scene_folder"
            or config.getint("format", "version", fallback=0) != 1):
        raise ArchiveParseError(
            "UNSUPPORTED_ARCHIVE_VERSION", "Expected corona_scene_folder version 1", path=str(selected)
        )
    # Old external Vision documents are not Corona scenes. Reject the marker
    # before reading actors so proxy geometry is never mistaken for the scene.
    if any(config.has_section(section) for section in (
        "vision", "vision_document", "vision_bindings", "vision_unsupported_shapes"
    )):
        raise ArchiveParseError(
            "UNSUPPORTED_VISION_ARCHIVE", "External Vision archives are no longer supported",
            path=str(selected),
        )
    return selected, config


def _legacy_material(section: configparser.SectionProxy, key: str) -> dict[str, Any] | None:
    """Collapse the retired per-actor optics keys into one whole-material override."""
    override: dict[str, Any] = {"name": "*"}
    diffuse = section.get(f"{key}.optics.diffuse", fallback="").strip()
    if diffuse:
        override["base_color"] = [*_float3(diffuse, (0.8, 0.8, 0.8)), 1.0]
    emission = section.get(f"{key}.optics.emission", fallback="").strip()
    if emission:
        override["emissive"] = _float3(emission, (0.0, 0.0, 0.0))
    for field in ("metallic", "roughness"):
        value = section.get(f"{key}.optics.{field}", fallback="").strip()
        if value:
            override[field] = _finite_number(value, f"{key}.optics.{field}")
    return override if len(override) > 1 else None


def _bool3(value: str, field: str) -> list[bool]:
    """Parse a three-axis lock mask stored as a JSON list or comma booleans."""
    text = value.strip()
    try:
        items = json.loads(text) if text.startswith("[") else [
            item.strip() for item in text.split(",")
        ]
    except (TypeError, ValueError) as exc:
        raise ArchiveParseError("INVALID_LOCK_MASK", f"Invalid {field}: {value}") from exc
    if not isinstance(items, list) or len(items) != 3 or any(
            not isinstance(item, (bool, int, str)) for item in items):
        raise ArchiveParseError("INVALID_LOCK_MASK", f"Invalid {field}: {value}")
    result = []
    for item in items:
        if isinstance(item, bool):
            result.append(item)
        elif isinstance(item, int):
            result.append(bool(item))
        else:
            lowered = item.strip().lower()
            if lowered not in {"true", "false", "1", "0", "yes", "no", "on", "off"}:
                raise ArchiveParseError("INVALID_LOCK_MASK", f"Invalid {field}: {value}")
            result.append(lowered in {"true", "1", "yes", "on"})
    return result


def _parse_actor(
    section: configparser.SectionProxy,
    key: str,
    project_root: Path,
) -> dict[str, Any]:
    route = section.get(f"{key}.route", "").strip().replace("\\", "/")
    asset_path = (project_root / route).resolve() if route else project_root.resolve()
    if route and not _is_relative_to(asset_path, project_root.resolve()):
        raise ArchiveParseError(
            "RESOURCE_PATH_OUTSIDE_PROJECT",
            f"Actor resource escapes the portable scene root: {route}",
            path=str(asset_path),
            details={"actor_name": section.get(f"{key}.name", key)},
        )
    if route and asset_path.suffix.lower() == ".actor" and asset_path.is_file():
        from .assets import actor_descriptor
        try:
            asset_path = Path(actor_descriptor(asset_path, project_root)["model"])
        except (OSError, ValueError, configparser.Error) as exc:
            raise ArchiveParseError("INVALID_ACTOR_DESCRIPTOR", str(exc), path=str(asset_path)) from exc
        if not asset_path.is_relative_to(project_root.resolve()):
            raise ArchiveParseError("RESOURCE_PATH_OUTSIDE_PROJECT", "Actor model escapes project", path=str(asset_path))
    body_type = section.get(f"{key}.mechanics.body_type", fallback=None)
    if body_type is None:
        # Retired switch: an old archive only carries the boolean. Same rule the actor cache
        # applies, so a project migrated there and here agrees.
        if f"{key}.mechanics.physics_enabled" in section:
            body_type = (
                "dynamic"
                if section.getboolean(f"{key}.mechanics.physics_enabled")
                else "static"
            )
    else:
        body_type = body_type.strip().lower()
        if body_type not in {"dynamic", "kinematic", "static", "phantom"}:
            raise ArchiveParseError(
                "INVALID_BODY_TYPE",
                f"Unsupported body type for {key}: {body_type}",
                details={"actor_name": section.get(f"{key}.name", key)},
            )
    try:
        overrides = json.loads(section.get(f"{key}.material.overrides", fallback="[]"))
        if not isinstance(overrides, list) or len(overrides) > 4096 or any(
            not isinstance(row, dict) for row in overrides
        ):
            raise ValueError("overrides must contain at most 4096 objects")
    except (ValueError, TypeError) as exc:
        raise ArchiveParseError(
            "INVALID_MATERIAL_CONFIG", f"Invalid material configuration for {key}: {exc}",
            details={"actor_name": section.get(f"{key}.name", key)},
        ) from exc
    if not overrides:
        legacy = _legacy_material(section, key)
        if legacy is not None:
            overrides = [legacy]
    material: dict[str, Any] = {"overrides": overrides}
    # `optics.texture` is the retired spelling of the same attachment.
    texture = (
        section.get(f"{key}.material.texture", fallback="").strip()
        or section.get(f"{key}.optics.texture", fallback="").strip()
    ).replace("\\", "/")
    if texture:
        material["texture"] = texture
        texture_asset_path = (project_root / texture).resolve()
        if not _is_relative_to(
            texture_asset_path, project_root.resolve()
        ):
            raise ArchiveParseError(
                "RESOURCE_PATH_OUTSIDE_PROJECT",
                f"Actor texture escapes the portable scene root: {texture}",
                path=str(texture_asset_path),
                details={"actor_name": section.get(f"{key}.name", key)},
            )
        material["texture_asset_path"] = str(texture_asset_path)
    visible = section.getboolean(f"{key}.visible", fallback=None)
    if visible is None:
        # `optics.visible` is the retired spelling of the same render switch.
        visible = section.getboolean(f"{key}.optics.visible", fallback=True)

    mechanics: dict[str, Any] = {}
    if body_type is not None:
        mechanics["body_type"] = body_type
    for field in ("mass", "restitution", "damping"):
        raw = section.get(f"{key}.mechanics.{field}", fallback="").strip()
        if not raw:
            continue
        value = _finite_number(raw, f"{key}.mechanics.{field}")
        if field == "mass" and value <= 0:
            raise ArchiveParseError(
                "INVALID_MECHANICS", f"Mass must be positive for {key}",
                details={"actor_name": section.get(f"{key}.name", key)},
            )
        if field == "restitution" and not 0 <= value <= 1:
            raise ArchiveParseError(
                "INVALID_MECHANICS", f"Restitution must be in [0, 1] for {key}",
                details={"actor_name": section.get(f"{key}.name", key)},
            )
        if field == "damping" and value < 0:
            raise ArchiveParseError(
                "INVALID_MECHANICS", f"Damping must be non-negative for {key}",
                details={"actor_name": section.get(f"{key}.name", key)},
            )
        mechanics[field] = value
    for field in ("lock_linear", "lock_angular"):
        raw = section.get(f"{key}.mechanics.{field}", fallback="").strip()
        if raw:
            mechanics[field] = _bool3(raw, f"{key}.mechanics.{field}")
    if mechanics and "body_type" not in mechanics:
        # Any authored mechanics field implies the actor has a body.
        mechanics["body_type"] = "dynamic"

    import_flags = 0
    raw_flags = section.get(f"{key}.geometry.import_flags", fallback="").strip()
    if raw_flags:
        try:
            import_flags = int(raw_flags)
        except ValueError as exc:
            raise ArchiveParseError(
                "INVALID_IMPORT_FLAGS", f"Invalid import flags for {key}: {raw_flags}",
                details={"actor_name": section.get(f"{key}.name", key)},
            ) from exc
        if import_flags < 0 or import_flags > 0xFFFF:
            raise ArchiveParseError("INVALID_IMPORT_FLAGS", f"Import flags out of range for {key}")

    import_scale = _finite_number(
        section.get(f"{key}.geometry.import_scale", fallback="1"),
        f"{key}.geometry.import_scale",
    )
    if import_scale <= 0:
        raise ArchiveParseError(
            "INVALID_IMPORT_SCALE", f"Import scale must be positive for {key}",
            details={"actor_name": section.get(f"{key}.name", key)},
        )

    return {
        "name": section.get(f"{key}.name", key),
        "actor_guid": section.get(f"{key}.actor_guid", ""),
        "route": route,
        "asset_path": str(asset_path),
        "import_flags": import_flags,
        "import_scale": import_scale,
        "transform": {
            "position": _float3(
                section.get(f"{key}.geometry.position", "0, 0, 0"), (0.0, 0.0, 0.0)
            ),
            "rotation": _float3(
                section.get(f"{key}.geometry.rotation", "0, 0, 0"), (0.0, 0.0, 0.0)
            ),
            "scale": _float3(
                section.get(f"{key}.geometry.scale", "1, 1, 1"), (1.0, 1.0, 1.0)
            ),
        },
        "visible": visible,
        "mechanics": mechanics,
        "material": material,
    }


def _parse_camera(
    section: configparser.SectionProxy | None, index: int, scene_route: str
) -> dict[str, Any]:
    prefix = f"camera{index}."
    get = (lambda name, fallback="": section.get(prefix + name, fallback)) if section else (
        lambda name, fallback="": fallback
    )
    has = (lambda name: section is not None and prefix + name in section)

    view: dict[str, Any] = {}
    if has("view_open"):
        view["open"] = section.getboolean(prefix + "view_open")
    for field in ("view_width", "view_height"):
        if has(field):
            value = section.getint(prefix + field)
            if value <= 0:
                raise ArchiveParseError("INVALID_CAMERA", f"{prefix}{field} must be positive")
            view[field.removeprefix("view_")] = value

    projection: dict[str, Any] = {}
    for field in ("near_plane", "far_plane"):
        if has(field):
            projection[field] = _finite_number(get(field), prefix + field)
    if "near_plane" in projection and "far_plane" in projection and not (
            0 < projection["near_plane"] < projection["far_plane"]):
        raise ArchiveParseError("INVALID_CAMERA", "Camera projection requires 0 < near < far")
    if has("projection_mirrored"):
        projection["mirrored"] = section.getboolean(prefix + "projection_mirrored")

    vision: dict[str, Any] = {}
    for field in ("vision_render_mode", "vision_denoiser"):
        if has(field):
            vision[field.removeprefix("vision_")] = get(field).strip()
    if has("vision_denoise"):
        vision["denoise"] = section.getboolean(prefix + "vision_denoise")

    return {
        "id": get("id", f"{scene_route}#camera{index}"),
        "position": _float3(get("position", "0, 0, -5"), (0.0, 0.0, -5.0)),
        "forward": _float3(get("forward", "0, 0, 1"), (0.0, 0.0, 1.0)),
        "world_up": _float3(get("world_up", "0, 1, 0"), (0.0, 1.0, 0.0)),
        "fov": _finite_number(get("fov", "45"), prefix + "fov"),
        "view": view,
        "projection": projection,
        "vision": vision,
    }


def _finite_number(value: str, field: str) -> float:
    number = float(value)
    if not math.isfinite(number):
        raise ArchiveParseError(
            "INVALID_NUMBER", f"Non-finite archive value: {field}", details={"field": field}
        )
    return number


def _parse_config(config: configparser.ConfigParser, root: Path, scene_file: Path,
                  scene_route: str = "scene.ini") -> dict[str, Any]:
    scene_section = config["scene"] if config.has_section("scene") else {}
    actors_section = config["actors"] if config.has_section("actors") else None
    actor_fields = _actor_fields(actors_section) if actors_section else {}
    actors = (
        [
            _parse_actor(actors_section, key, root)
            for key in sorted(actor_fields)
        ]
        if actors_section
        else []
    )
    if len(actors) > MAX_SNAPSHOT_ITEMS:
        raise ArchiveParseError("ARCHIVE_ITEM_LIMIT_EXCEEDED", "Archive has too many actors")
    for index, actor in enumerate(actors):
        if not actor["actor_guid"]:
            seed = f"{scene_route}|{actor['name']}|{index}".encode("utf-8")
            actor["actor_guid"] = "actor-" + hashlib.sha1(seed).hexdigest()[:16]
    camera_section = config["camera"] if config.has_section("camera") else None
    camera_count = camera_section.getint("count", fallback=1) if camera_section else 1
    if camera_count > MAX_SNAPSHOT_ITEMS:
        raise ArchiveParseError("ARCHIVE_ITEM_LIMIT_EXCEEDED", "Archive has too many cameras")
    cameras = [_parse_camera(camera_section, index, scene_route) for index in range(max(1, camera_count))]
    active_camera_id = (
        camera_section.get("active_id", cameras[0]["id"]) if camera_section else cameras[0]["id"]
    ) or cameras[0]["id"]
    actor_guids: set[str] = set()
    for actor in actors:
        guid = actor["actor_guid"]
        if guid and guid in actor_guids:
            raise ArchiveParseError(
                "DUPLICATE_ACTOR_GUID",
                f"Duplicate actor GUID: {guid}",
                path=str(scene_file),
                details={"actor_guid": guid, "actor_name": actor["name"]},
            )
        if guid:
            actor_guids.add(guid)
    camera_ids: set[str] = set()
    for camera in cameras:
        camera_id = camera["id"]
        if camera_id in camera_ids:
            raise ArchiveParseError(
                "DUPLICATE_CAMERA_ID",
                f"Duplicate camera ID: {camera_id}",
                path=str(scene_file),
                details={"camera_id": camera_id},
            )
        camera_ids.add(camera_id)
    if active_camera_id not in camera_ids:
        raise ArchiveParseError(
            "ACTIVE_CAMERA_NOT_FOUND",
            f"Active camera does not exist: {active_camera_id}",
            path=str(scene_file),
            details={"camera_id": active_camera_id},
        )
    diagnostics = []
    for actor in actors:
        if actor["route"] and not Path(actor["asset_path"]).is_file():
            diagnostics.append(
                {
                    "severity": "error",
                    "recoverable": True,
                    "stage": "archive_parse",
                    "code": "RESOURCE_NOT_FOUND",
                    "message": f"Actor resource does not exist: {actor['route']}",
                    "path": actor["asset_path"],
                    "actor_guid": actor["actor_guid"],
                    "actor_name": actor["name"],
                    "resource_path": actor["route"],
                }
            )
    project_name = scene_section.get("name", root.name)
    environment: dict[str, Any] = {}
    if config.has_section("environment"):
        section = config["environment"]
        environment["sun_direction"] = _float3(
            section.get("sun_direction", "1, 1, 1"), (1.0, 1.0, 1.0)
        )
        if "gravity" in section:
            environment["gravity"] = _float3(section["gravity"], (0.0, -9.8, 0.0))
        for field in ("sun_intensity", "sky_intensity", "floor_y",
                      "floor_restitution", "fixed_dt"):
            if field in section:
                environment[field] = _finite_number(section[field], f"environment.{field}")
        if ("fixed_dt" in environment and environment["fixed_dt"] <= 0
                or "floor_restitution" in environment
                and not 0 <= environment["floor_restitution"] <= 1):
            raise ArchiveParseError(
                "INVALID_ENVIRONMENT",
                "environment requires fixed_dt > 0 and restitution in [0, 1]",
            )
    return {
        "schema_version": 1,
        "archive_type": "portable_scene",
        "project_root": str(root.resolve()),
        "project": {"name": project_name},
        "scene": {
            "route": scene_route,
            "name": scene_section.get("name", scene_file.stem),
            "enabled": config.getboolean("scene", "enabled", fallback=True),
            "simulation": config.getboolean("scene", "simulation", fallback=False),
            "environment": environment,
            "actors": actors,
            "cameras": cameras,
            "active_camera_id": active_camera_id,
        },
        "extensions": {
            "ini_sections": {
                section_name: dict(config.items(section_name))
                for section_name in config.sections()
            }
        },
        "diagnostics": diagnostics,
    }


def _parse_archive_impl(input_path: str) -> dict[str, Any]:
    source = Path(input_path).expanduser().resolve()
    scene_file, config = _resolve_source(source)
    if (config.get("format", "type", fallback="") != "corona_scene_folder"
            or config.getint("format", "version", fallback=0) != 1):
        raise ArchiveParseError(
            "UNSUPPORTED_ARCHIVE_VERSION", "Expected corona_scene_folder version 1",
            path=str(scene_file),
        )
    return _parse_config(config, scene_file.parent, scene_file, "scene.ini")


def parse_archive(input_path: str) -> dict[str, Any]:
    """Parse an archive without creating engine or Python scene entities."""
    try:
        if Path(input_path).name.lower().endswith(".snapshot.json"):
            source = Path(input_path).expanduser().resolve()
            snapshot = json.loads(source.read_text(encoding="utf-8-sig"))
            if (not isinstance(snapshot, dict)
                    or type(snapshot.get("schema_version")) is not int
                    or snapshot["schema_version"] != 1
                    or snapshot.get("read_only") is not True
                    or not isinstance(snapshot.get("scene"), dict)):
                raise ValueError("Expected a read-only schema_version 1 scene snapshot")
            for collection in ("actors", "cameras"):
                items = snapshot["scene"].get(collection, [])
                if (not isinstance(items, list) or len(items) > MAX_SNAPSHOT_ITEMS
                        or any(not isinstance(item, dict) for item in items)):
                    raise ValueError(f"Invalid snapshot scene.{collection}")
            validate_media(snapshot["scene"].get("media", empty_media()), snapshot["scene"].get("actors", []))
            diagnostics = snapshot.get("diagnostics", [])
            if not isinstance(diagnostics, list) or any(not isinstance(item, dict) for item in diagnostics):
                raise ValueError("Invalid snapshot diagnostics")
            # Native scene preflight validates actor resources and material graphs.
            # These documents are external inputs, never writable project archives.
            snapshot.update(archive_type="read_only_snapshot", source_path=str(source),
                            project_root=str(source.parent), diagnostics=diagnostics)
            return snapshot
        if Path(input_path).suffix.lower() in {".xml", ".pbrt"}:
            import logging

            logging.getLogger(__name__).info("event=archive.external.begin path=%s", input_path)
            from .external_scene import parse_external_scene

            parsed_external = parse_external_scene(input_path)
            logging.getLogger(__name__).info("event=archive.external.done path=%s", input_path)
            return parsed_external
        from .project_v2 import parse_project

        parsed_project = parse_project(Path(input_path))
        if parsed_project is not None:
            return parsed_project
        return _parse_archive_impl(input_path)
    except ArchiveParseError:
        raise
    except (configparser.Error, OSError, TypeError, ValueError) as exc:
        raise ArchiveParseError(
            "INVALID_ARCHIVE_VALUE",
            f"Archive contains an invalid value: {exc}",
            path=str(input_path),
        ) from exc
