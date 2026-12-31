#!/usr/bin/env python
"""Describes the properties of Atom's material types for the inspector of AtomMaterial.

Only needed after a change to a material type of Atom. Writes modules/atom/atom_material_types.h.
Usage: python modules/atom/tools/describe_materials.py <folder of O3DE>
"""

import json
import os
import re
import sys

# The names in the inspector, and the files of Atom.
TYPES = [
    ("Standard", "StandardPBR"),
    ("Enhanced", "EnhancedPBR"),
    ("Multilayer", "StandardMultilayerPBR"),
    ("Skin", "Skin"),
    ("Eye", "Eye"),
]
# Samplers cannot be chosen here, and the light grid that "irradiance" is for is replaced by PXTGI.
SKIPPED_KINDS = {"samplerstate"}
SKIPPED_GROUPS = {"irradiance"}
# In the order of BaseMaterial3D::TextureChannel.
CHANNELS = ["Red", "Green", "Blue", "Alpha", "Gray"]
KINDS = {
    "bool": "BOOL",
    "int": "INT",
    "uint": "INT",
    "float": "FLOAT",
    "vector2": "VECTOR2",
    "vector3": "VECTOR3",
    "vector4": "VECTOR4",
    "color": "COLOR",
    "image": "IMAGE",
    "enum": "ENUM",
}


def load(path):
    """The files contain comments and commas after the last value, which JSON does not have."""
    with open(path, encoding="utf-8") as file:
        text = file.read()
    tokens = re.compile(r'"(?:\\.|[^"\\])*"|//[^\n]*|/\*.*?\*/', re.DOTALL)
    text = tokens.sub(lambda match: match[0] if match[0].startswith('"') else "", text)
    text = re.sub(r",(\s*[}\]])", r"\1", text)
    return json.loads(text)


def is_single_value(path):
    """Whether Atom only uses the red of a texture. These names are all that it has for other textures."""
    name = path.split(".")[-1].lower()
    is_color = "baseColor." in path or "emissive." in path or name.startswith("basecolor")
    is_normal = "normal." in path or name.startswith("normal")
    is_mask_of_layers = path == "blend.textureMap"
    return not (is_color or is_normal or is_mask_of_layers)


def number(value):
    return repr(float(value)) + "f"


def text(value):
    return json.dumps(value, ensure_ascii=True)


def range_hint(source, is_whole):
    low = source.get("min", source.get("softMin"))
    high = source.get("max", source.get("softMax"))
    if low is None and high is None:
        return ""
    if low is None:
        low = 0 if high > 0 else -high
    if high is None:
        high = max(abs(low) * 2, 1)
    step = source.get("step", 1 if is_whole else 0.001)
    hint = f"{low},{high},{step}"
    if "min" not in source:
        hint += ",or_less"
    if "max" not in source:
        hint += ",or_greater"
    return hint


def add_properties(folder, groups, prefix, uv_names, rows):
    for group in groups:
        group_folder = folder
        while "$import" in group:
            source = group["$import"]
            file = os.path.join(group_folder, source["filename"] if isinstance(source, dict) else source)
            group_folder = os.path.dirname(file)
            group = {**load(file), **(source.get("patch", {}) if isinstance(source, dict) else {})}
        if group["name"] in SKIPPED_GROUPS:
            continue
        path = prefix + group["name"] + "."
        for source in group.get("properties", []):
            if "$import" in source:
                sys.exit(f"{path}: importing single properties is not supported")
            kind = source["type"].lower()
            if kind in SKIPPED_KINDS:
                continue
            value = source.get("defaultValue")
            numbers = [0.0] * 4
            choice = hint = ""
            if kind == "enum":
                names = uv_names if source.get("enumIsUv") else source["enumValues"]
                choice = value if value is not None else names[0]
                if choice not in names:
                    sys.exit(f"{path}{source['name']}: unknown default {choice}")
                hint = ",".join(names)
            elif kind == "image":
                pass  # A default texture stays in Atom.
            elif isinstance(value, list):
                numbers[: len(value)] = value
                if kind == "color" and len(value) == 3:
                    numbers[3] = 1.0
            else:
                numbers[0] = float(value or 0)
            if kind in ("float", "int", "uint"):
                hint = range_hint(source, kind != "float")
            rows.append(
                f"\t{{ {text(path + source['name'])}, AtomMaterialProperty::{KINDS[kind]}, {{ {', '.join(map(number, numbers))} }}, "
                f"{text(choice)}, {text(hint)} }},"
            )
            if kind == "image" and is_single_value(path + source["name"]):
                # Not from Atom: which part of the texture it gets.
                rows.append(
                    f"\t{{ {text(path + source['name'] + 'Channel')}, AtomMaterialProperty::CHANNEL, {{ 0.0f, 0.0f, 0.0f, 0.0f }}, "
                    f"{text(CHANNELS[0])}, {text(','.join(CHANNELS))} }},"
                )
        add_properties(group_folder, group.get("propertyGroups", []), path, uv_names, rows)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    folder = os.path.join(sys.argv[1], "Gems", "Atom", "Feature", "Common", "Assets", "Materials", "Types")
    target = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "atom_material_types.h")
    lines = [
        "/* THIS FILE IS GENERATED BY modules/atom/tools/describe_materials.py. DO NOT EDIT. */",
        "/* From the material types of O3DE. Copyright (c) Contributors to the Open 3D Engine Project. Apache-2.0 OR MIT. */",
        "",
        "#pragma once",
        "",
        '#include "atom_material_property.h"',
        "",
    ]
    table = []
    for name, file in TYPES:
        source = load(os.path.join(folder, file + ".materialtype"))
        rows = []
        uv_names = [source["uvNameMap"][key] for key in sorted(source["uvNameMap"])]
        add_properties(folder, source["propertyLayout"]["propertyGroups"], "", uv_names, rows)
        lines += [f"static const AtomMaterialProperty {name.upper()}_PROPERTIES[] = {{", *rows, "};", ""]
        table.append(f"\t{{ {text(name)}, {text(file)}, {name.upper()}_PROPERTIES, {len(rows)} }},")
        print(f"{name}: {len(rows)} properties")
    lines += ["static const AtomMaterialType ATOM_MATERIAL_TYPES[] = {", *table, "};", ""]
    with open(target, "w", encoding="utf-8", newline="\n") as output:
        output.write("\n".join(lines))


main()
