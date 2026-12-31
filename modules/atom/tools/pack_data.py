#!/usr/bin/env python
"""Packs the prepared files that Atom reads while running into thirdparty/atom/data.zip.

Only needed after a change to Atom's shaders, passes or materials; building Godot unpacks the archive next to the program.
Usage: python modules/atom/tools/pack_data.py <work folder of `godot --headless --atom-build-data thirdparty/atom <work folder>`>
"""

import os
import re
import sys
import zipfile

# Text versions of the shaders, meshes and settings of O3DE's tools are not used while running.
EXTENSIONS = {
    ".attimage",
    ".azasset",
    ".azbuffer",
    ".azmaterial",
    ".azmaterialtype",
    ".azshader",
    ".azshadervariant",
    ".azshadervarianttree",
    ".imagemipchain",
    ".luac",
    ".pass",
    ".pool",
    ".resourcepool",
    ".streamingimage",
    ".streamingimagepool",
}
# Example content and files of O3DE's editors.
SKIPPED_FOLDERS = {
    "assets",
    "colorgrading",
    "editor",
    "envhdri",
    "icons",
    "levelassets",
    "lightingpresets",
    "materialcanvas",
    "materialeditor",
    "models",
    "objects",
    "passcanvas",
    "prefabs",
    "test",
    "ui",
}


# Compiles the shaders of a game while it runs: the compiler of O3DE, and the shaders that get the code of the game.
COMPILER = ["dxc.exe", "dxsc.exe", "dxcompiler.dll", "dxil.dll"]
HOST_SHADERS = re.compile(r"hostshader(enhanced)?_\w+_dx12\.hlsl$")

# Shaders for graphics interfaces that Atom does not use here.
SKIPPED_NAMES = re.compile(r"_(vulkan|null)_\d+\.azshadervariant$")


def without_folders(data):
    """Shaders contain the full path of their source. Replaces the folders of this computer; the formats need the same length."""
    for folder in (os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", ".."), "~"):
        folder = os.path.normpath(os.path.expanduser(folder)).replace("\\", "/").encode()
        pattern = rb"[/\\]+".join(re.escape(part) for part in folder.split(b"/"))
        data = re.sub(pattern, lambda match: b"C:/".ljust(len(match[0]), b"_"), data, flags=re.IGNORECASE)
    return data


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    source = os.path.normpath(os.path.join(sys.argv[1], "Cache", "pc"))
    target = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "thirdparty", "atom", "data.zip"))
    files = ["assetcatalog.xml"]
    for root, folders, names in os.walk(source):
        if root == source:
            folders[:] = [folder for folder in folders if folder.lower() not in SKIPPED_FOLDERS]
        folders.sort()
        if root != source:
            files += [
                os.path.relpath(os.path.join(root, name), source)
                for name in sorted(names)
                if os.path.splitext(name)[1].lower() in EXTENSIONS and not SKIPPED_NAMES.search(name)
            ]
    files = [(file, os.path.join(source, file)) for file in files]
    types = os.path.join(source, "materials", "types")
    files += [("hostshader/" + name, os.path.join(types, name)) for name in sorted(os.listdir(types)) if HOST_SHADERS.search(name)]
    files += [("compiler/" + name, os.path.join(source, "compiler", name)) for name in COMPILER]
    licenses = os.path.join(os.path.dirname(os.path.abspath(__file__)), "compiler_license")
    files += [("compiler/" + name, os.path.join(licenses, name)) for name in sorted(os.listdir(licenses))]
    size = 0
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for file, path in files:
            size += os.path.getsize(path)
            # A fixed date, so that the same files give the same archive.
            info = zipfile.ZipInfo(file.replace("\\", "/"), (2026, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            with open(path, "rb") as data:
                # A program is signed, so it has to stay as it is.
                content = data.read()
                archive.writestr(info, content if file.startswith("compiler/") else without_folders(content))
    print(f"{len(files)} files, {size / 1e6:.1f} MB, packed {os.path.getsize(target) / 1e6:.1f} MB")


main()
