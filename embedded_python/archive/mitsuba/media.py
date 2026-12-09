"""Mitsuba homogeneous media, phase functions and shape interfaces."""

from ..errors import ArchiveParseError
from ..mediums import empty_media, validate_media, _number, _rgb


class MitsubaMedia:
    def __init__(self, appearance, nodes):
        self.appearance = appearance
        self.media = empty_media()
        self.ids = {}
        self.boundary_ids = set()
        reserved = set(appearance.refs)
        for root in nodes:
            for node in root.iter("medium"):
                key = appearance.value(node.get("id", ""))
                if not key:
                    index = len(self.ids) + 1
                    key = f"medium-{index}"
                    while key in reserved:
                        index += 1
                        key = f"medium-{index}"
                reserved.add(key)
                self.ids[id(node)] = key
                self.media["mediums"].append(self._medium(node, key))
        validate_media(self.media)

    def _medium(self, node, key):
        appearance = self.appearance
        kind = appearance.value(node.get("type", ""))
        if kind != "homogeneous":
            raise ArchiveParseError("MEDIUM_UNSUPPORTED", f"Unsupported Mitsuba medium type: {kind}")
        properties = {}
        phases = []
        for child in node:
            if child.tag == "phase":
                phases.append(child)
                continue
            name = child.get("name")
            if name not in {"sigma_a", "sigma_s", "sigma_t", "albedo", "scale"} or name in properties:
                raise ValueError(f"Unsupported/duplicate homogeneous medium parameter: {name}")
            if child.tag not in {"rgb", "spectrum", "float", "integer"}:
                raise ValueError(f"Medium {name} requires constant coefficients")
            values = appearance.numbers(child.get("value", ""))
            if name == "scale":
                if len(values) != 1:
                    raise ValueError("Medium scale requires one number")
                properties[name] = _number(values[0], name)
            else:
                properties[name] = _rgb(values * 3 if len(values) == 1 else values, name)
        if len(phases) > 1:
            raise ValueError("Only one medium phase function is supported")
        g = 0.
        if phases:
            phase = phases[0]
            phase_kind = appearance.value(phase.get("type", ""))
            if phase_kind not in {"isotropic", "hg"}:
                raise ArchiveParseError("MEDIUM_UNSUPPORTED", f"Unsupported medium phase function: {phase_kind}")
            children = list(phase)
            if children:
                if (phase_kind != "hg" or len(children) != 1 or children[0].tag != "float"
                        or children[0].get("name") != "g"):
                    raise ValueError("Unsupported medium phase parameters")
                g = float(appearance.value(children[0].get("value", "")))
        explicit_coefficients = {"sigma_a", "sigma_s"} & properties.keys()
        if explicit_coefficients and {"sigma_t", "albedo"} & properties.keys():
            raise ValueError("Specify either sigma_a/sigma_s or sigma_t/albedo")
        if not explicit_coefficients:
            extinction = properties.get("sigma_t", [1.] * 3)
            albedo = properties.get("albedo", [.75] * 3)
            if any(x > 1 for x in albedo):
                raise ValueError("Medium albedo must be in [0, 1]")
            sigma_s = [a * t for a, t in zip(albedo, extinction)]
            sigma_a = [(1 - a) * t for a, t in zip(albedo, extinction)]
        else:
            sigma_a, sigma_s = properties.get("sigma_a", [0.] * 3), properties.get("sigma_s", [1.] * 3)
        return dict(id=key, type="homogeneous", sigma_a=sigma_a, sigma_s=sigma_s,
                    scale=properties.get("scale", 1.), g=g)

    def interface(self, node):
        result = {"inside": None, "outside": None}
        seen = set()
        for child in node:
            is_medium = child.tag == "medium"
            is_reference = child.tag == "ref" and child.get("name") in {"interior", "exterior"}
            if child.tag == "ref" and child.get("id") in self.appearance.refs:
                is_medium = self.appearance.refs[child.get("id")].tag == "medium"
            if not is_medium and not is_reference:
                continue
            name = child.get("name")
            if name not in {"interior", "exterior"} or name in seen:
                raise ValueError(f"Invalid/duplicate shape medium interface: {name}")
            seen.add(name)
            target = self.appearance.resolve(child)
            if target.tag != "medium" or id(target) not in self.ids:
                raise ValueError(f"Unknown Mitsuba medium reference: {child.get('id')}")
            result["inside" if name == "interior" else "outside"] = self.ids[id(target)]
        return result if seen else None

    def boundary(self, kind, matrix, name, interface):
        if kind != "cube":
            raise ArchiveParseError("MEDIUM_UNSUPPORTED", f"Unsupported null medium boundary shape: {kind}")
        key = name or f"boundary-{len(self.media['boundaries']) + 1}"
        suffix = len(self.media["boundaries"]) + 1
        while key in self.boundary_ids:
            key = f"{name}#{suffix}"
            suffix += 1
        self.boundary_ids.add(key)
        self.media["boundaries"].append(dict(id=key,
            shape=kind, object_to_world=matrix, **(interface or {"inside": None, "outside": None})))
