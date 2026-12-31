#!/usr/bin/env python
"""Copies the parts of O3DE that the Atom renderer needs into thirdparty/atom.

Only needed to take over a newer O3DE or a change to our O3DE; building Godot does not use it.
Usage: python modules/atom/tools/import_o3de.py <O3DE source> <O3DE build made with CMake for Visual Studio>

The compiled files come from the projects in the O3DE build. Of the headers, only those that these files include are copied.
"""

import os
import re
import shutil
import sys
import xml.etree.ElementTree as ElementTree

PROJECTS = [
    "AzCore",
    "AzFramework",
    "Atom_RHI.Reflect",
    "Atom_RHI.Public",
    "Atom_RHI.Private",
    "Atom_RHI.Private.Object",
    "Atom_RHI.Profiler",
    "Atom_RHI_DX12.Reflect",
    "Atom_RHI_DX12.Private.Static",
    "Atom_RHI_DX12.Private",
    "Atom_RPI.Public",
    "Atom_RPI.Private",
    "Atom_Utils.Static",
    "Atom_Feature_Common.Public",
    "Atom_Feature_Common.Private.Object",
    "Atom_Feature_Common",
    "OpenSSL_md5",
    "cityhash",
    "lua",
    "lz4",
    "mimalloc",
    "xxhash",
]
# Prepare shaders, passes and material types. Only in the editor.
BUILDER_PROJECTS = [
    "AssetBuilderSDK",
    "Atom_RHI.Edit",
    "Atom_RHI_DX12.Builders.Static",
    "Atom_RPI.Edit",
    "Atom_RPI.Builders.Private.Object",
    "AtomShader.Static",
    "Atom_Feature_Common.Editor",
    "mcpp",
]
# Only the renderer of this gem is used, and it is not a part of the O3DE build.
TERRAIN = "Gems/Terrain/Code/Source/TerrainRenderer"
TERRAIN_SOURCES = [
    "Aabb2i.cpp",
    "ClipmapBounds.cpp",
    "Passes/TerrainClipmapComputePass.cpp",
    "TerrainClipmapManager.cpp",
    "TerrainDetailMaterialManager.cpp",
    "TerrainFeatureProcessor.cpp",
    "TerrainMacroMaterialBus.cpp",
    "TerrainMacroMaterialManager.cpp",
    "TerrainMeshManager.cpp",
    "Vector2i.cpp",
]
TERRAIN_INCLUDES = ["Gems/Terrain/Code/Source", "Gems/SurfaceData/Code/Include"]
# The program that translates Atom's shading language to HLSL. Has its own include folders.
COMPILER_PROJECTS = ["Azslc", "ShaderCompiler", "ShaderCompiler.Grammar", "antlr4", "jsoncpp"]
# A copy of the headers of ANTLR that the O3DE build makes. The originals are used.
SKIPPED_DIRECTORY = r"\3rdParty\antlr4\Include"
# The source files of Atom's shaders, passes and material types, for `--atom-build-data`. Also in ../renderer/native/builder.
ASSET_FOLDERS = [
    "Gems/Atom/Feature/Common/Assets",
    "Gems/Atom/RPI/Assets",
    "Gems/Atom/RHI/Assets",
    "Gems/AtomLyIntegration/EditorModeFeedback/Assets",
    "Gems/AtomLyIntegration/AtomViewportDisplayIcons/Assets",
    "Gems/AtomLyIntegration/AtomBridge/Assets",
    "Gems/AtomLyIntegration/ImguiAtom/Assets",
    # Read by the shader builder itself.
    "Gems/Atom/Asset/Shader/Assets/Config",
    "Gems/Atom/Asset/Shader/Code/AZSL/Platform/Windows/DX12",
    "Gems/Terrain/Assets",
]
ASSET_EXTENSIONS = {
    ".attimage",
    ".azasset",
    ".azsl",
    ".azsli",
    ".h",
    ".hlsl",
    ".hlsli",
    ".json",
    ".lua",
    ".material",
    ".materialpipeline",
    ".materialtype",
    ".pass",
    ".settings",
    ".shader",
    ".shadervariantlist",
    ".srgi",
    ".template",
}
# Example content and files of O3DE's editors.
SKIPPED_ASSETS = {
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
SKIPPED_ASSET_FILES = {"terraindetailmaterial.materialtype"}
# Libraries that Godot already has, in the versions of Godot.
GODOT_LIBRARIES = ["zlib", "zstd", "meshoptimizer", "d3d12-memory-allocator", "directx-headers"]
# Not needed to draw: O3DE's own application, networking and script debugging.
SKIPPED = re.compile(r"\\AzFramework\\(Application\\Application|AzFrameworkModule|Script\\ScriptRemoteDebugging)")
# Meshes come from Godot, and the rest belongs to O3DE's editor.
SKIPPED_BUILDERS = re.compile(
    r"\\RPI\.Builders\\(BuilderComponent|Model\\)|\\RPI\.Edit\\Common\\ColorUtils"
    r"|\\Feature\\Common\\Code\\Source\\(Utils\\Editor|EditorCommon|CommonModule|Material\\MaterialConverter)"
)
# Not included when ATOM_WITHOUT_ASSET_PROCESSOR is defined.
SKIPPED_HEADERS = {"assetdatabaseconnection.h", "filedialog.h", "platformaddressedassetcatalog.h"}
# Atom's debug windows refer to it. O3DE builds it together with FreeType, which is not needed.
IMGUI = ["imgui.cpp", "imgui_draw.cpp", "imgui_tables.cpp", "imgui_widgets.cpp"]
MSBUILD = "{http://schemas.microsoft.com/developer/msbuild/2003}"
INCLUDE = re.compile(rb'^[ \t]*#[ \t]*include[ \t]*(["<])([^">]+)[">]', re.MULTILINE)


def find_projects(build):
    found = {}
    for root, _, files in os.walk(build):
        for file in files:
            if file.endswith(".vcxproj"):
                found.setdefault(file[: -len(".vcxproj")], os.path.join(root, file))
    return found


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    source, build = (os.path.normpath(path) for path in sys.argv[1:])
    target = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "thirdparty", "atom"))
    projects = find_projects(build)
    files = []
    groups = {}  # Files that O3DE compiles together, which is much faster.
    include_dirs = []
    compiler_include_dirs = []
    for name in PROJECTS + BUILDER_PROJECTS + COMPILER_PROJECTS:
        project_include_dirs = compiler_include_dirs if name in COMPILER_PROJECTS else include_dirs
        path = projects.get(name)
        if not path:
            sys.exit(f"The O3DE build has no project {name}.")
        tree = ElementTree.parse(path)
        skipped = SKIPPED_BUILDERS if name in BUILDER_PROJECTS else SKIPPED
        for item in tree.iter(MSBUILD + "ClCompile"):
            file = item.get("Include")
            if file and "\\Unity\\unity_" not in file and not file.endswith("cmake_pch.cxx") and not skipped.search(file):
                files.append((name, os.path.normpath(os.path.join(os.path.dirname(path), file))))
            elif file and "\\Unity\\unity_" in file:
                with open(file, encoding="utf-8") as unity:
                    members = [os.path.normpath(member) for member in re.findall(r'#include "([^"]+)"', unity.read())]
                number = re.search(r"unity_(\d+)_", file)[1]
                groups[f"{name}_{number}"] = (name, [member for member in members if not skipped.search(member)])
        for group in tree.iter(MSBUILD + "ItemDefinitionGroup"):
            if "release" not in group.get("Condition", ""):
                continue
            compile_options = group.find(MSBUILD + "ClCompile")
            directories = compile_options.findtext(MSBUILD + "AdditionalIncludeDirectories", "").split(";")
            directories += re.findall(
                r'/external:I "([^"]+)"', compile_options.findtext(MSBUILD + "AdditionalOptions", "")
            )
            for directory in directories:
                directory = os.path.normpath(directory)
                if directory.endswith(SKIPPED_DIRECTORY):
                    continue
                if os.path.isabs(directory) and "AzNetworking" not in directory and directory not in project_include_dirs:
                    project_include_dirs.append(directory)

    include_dirs += [os.path.normpath(os.path.join(source, directory)) for directory in TERRAIN_INCLUDES]
    files += [("Terrain", os.path.normpath(os.path.join(source, TERRAIN, name))) for name in TERRAIN_SOURCES]
    dependencies = next(file.split("\\mimalloc-src\\")[0] for name, file in files if name == "mimalloc")
    files += [("imgui", os.path.join(dependencies, "imgui-src", name)) for name in IMGUI]

    def is_shared(path):
        return any(f"\\{library}\\" in path or f"\\{library}-src\\" in path for library in GODOT_LIBRARIES)

    def target_path(path):
        """Where a file goes: O3DE's own files keep their place, the libraries go to `libraries`."""
        lower = path.lower()
        match = re.search(r"\\(?:_deps|[^\\]*deps)\\([^\\]+)-src\\(.+)$", path) or re.search(
            r"\\o3de\\Code\\3rdParty\\([^\\]+)\\(.+)$", path
        )
        if match:
            return os.path.join("libraries", match[1], match[2])
        for base, prefix in ((source, ""), (os.path.join(build, "o3de"), "generated"), (build, "generated")):
            if lower.startswith(base.lower() + "\\"):
                return os.path.join(prefix, path[len(base) + 1 :])
        return None

    copied = {}
    missing = {}
    pending = [file for _, file in files]
    # Is forced into every file by the compiler options.
    pending.append(
        os.path.join(source, r"Code\Framework\AzCore\Platform\Common\VisualStudio\AzCore\Compat\VSCompat.h")
    )
    while pending:
        path = os.path.normpath(pending.pop())
        if path.lower() in copied:
            continue
        relative = target_path(os.path.realpath(path))
        copied[path.lower()] = (path, relative)
        with open(path, "rb") as file:
            text = file.read()
        for quote, name in INCLUDE.findall(text):
            name = name.decode().replace("/", "\\")
            if os.path.basename(name).lower() in SKIPPED_HEADERS:
                continue
            candidates = [os.path.dirname(path)] if quote == b'"' else []
            for directory in candidates + include_dirs + compiler_include_dirs:
                candidate = os.path.normpath(os.path.join(directory, name))
                if os.path.isfile(candidate):
                    if not is_shared(candidate) and candidate.lower() not in copied:
                        pending.append(candidate)
                    break
            else:
                missing.setdefault(name, path)

    os.makedirs(target, exist_ok=True)
    for entry in os.scandir(target):
        if entry.is_dir():
            shutil.rmtree(entry.path)
        elif entry.name != "data.zip":  # From pack_data.py.
            os.remove(entry.path)
    size = 0
    for path, relative in copied.values():
        if relative is None:
            sys.exit(f"Do not know where to put {path}.")
        destination = os.path.join(target, relative)
        os.makedirs(os.path.dirname(destination), exist_ok=True)
        shutil.copyfile(path, destination)
        size += os.path.getsize(path)
    for folder in ASSET_FOLDERS:
        base = os.path.normpath(os.path.join(source, folder))
        for root, folders, names in os.walk(base):
            if root == base:
                folders[:] = [name for name in folders if name.lower() not in SKIPPED_ASSETS]
            for name in names:
                if os.path.splitext(name)[1].lower() in ASSET_EXTENSIONS and name.lower() not in SKIPPED_ASSET_FILES:
                    path = os.path.join(root, name)
                    destination = os.path.join(target, os.path.relpath(path, source))
                    os.makedirs(os.path.dirname(destination), exist_ok=True)
                    shutil.copyfile(path, destination)
                    size += os.path.getsize(path)
    for entry in os.scandir(os.path.join(target, "libraries")):
        shutil.copyfile(os.path.join(source, "Code", "3rdParty", entry.name, "LICENSE.txt"), os.path.join(entry.path, "LICENSE.txt"))
    for name in ("LICENSE.txt", "LICENSE_APACHE2.TXT", "LICENSE_MIT.TXT"):
        shutil.copyfile(os.path.join(source, name), os.path.join(target, name))
    with open(os.path.join(target, ".gitignore"), "w", newline="\n") as file:
        file.write("# Godot's list ignores folders such as `Debug`, which contain source files here.\n!*\n")
    grouped = set()
    sources = set()
    os.makedirs(os.path.join(target, "groups"))
    for group, (name, members) in groups.items():
        if members:
            with open(os.path.join(target, "groups", group + ".cpp"), "w", newline="\n") as file:
                for member in members:
                    grouped.add(member.lower())
                    file.write('#include "../' + copied[member.lower()][1].replace("\\", "/") + '"\n')
            sources.add((name, f"groups/{group}.cpp"))
    for name, file in files:
        if file.lower() not in grouped:
            sources.add((name, copied[file.lower()][1].replace("\\", "/")))
    sources = sorted(sources)
    with open(os.path.join(target, "sources.txt"), "w", newline="\n") as file:
        file.writelines(f"{name} {path}\n" for name, path in sources)
    used = {relative.replace("\\", "/") for _, relative in copied.values()}
    for list_name, directories in (("includes.txt", include_dirs), ("compiler_includes.txt", compiler_include_dirs)):
        with open(os.path.join(target, list_name), "w", newline="\n") as file:
            for directory in directories:
                relative = target_path(os.path.realpath(directory) + "\\x")
                relative = relative and os.path.normpath(relative[:-2]).replace("\\", "/")
                if relative and any(path.startswith(relative + "/") for path in used):
                    file.write(relative + "\n")
    print(f"{len(sources)} compiled files for {len(files)} source files, {len(copied)} files in total, {size / 1e6:.1f} MB")
    print("Not found (normal for system headers):")
    print(" ".join(sorted(name.replace("\\", "/") for name in missing)))


main()
