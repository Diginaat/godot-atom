# Godot with the O3DE Atom renderer

This fork of Godot 4.8 has an extra rendering method, `atom`. Scenes, nodes, materials and scripts are ordinary Godot; O3DE's Atom
draws the 3D scene, in games and in the 3D editor. Projects that use another rendering method do not change.

It is an early version. See [what does not work yet](#what-does-not-work-yet).

## Building

Windows only, with a graphics card that supports Direct3D 12. Install:

- [Visual Studio](https://visualstudio.microsoft.com/) 2022 or 2026 with **Desktop development with C++**
- [Git](https://git-scm.com/) with Git LFS (part of Git for Windows)
- [CMake](https://cmake.org/download/) 3.25 or newer; Visual Studio 2026 needs 4.2 or newer
- [Python](https://www.python.org/downloads/) 3.9 or newer
- [.NET SDK](https://dotnet.microsoft.com/download) 8 or newer, only for C#

Then run in PowerShell, from the root of this repository:

```powershell
powershell -ExecutionPolicy Bypass -File atom\build.ps1            # GDScript only
powershell -ExecutionPolicy Bypass -File atom\build.ps1 -CSharp    # also C#
```

This downloads O3DE to `..\godot-atom-o3de`, applies `o3de.patch`, builds the parts that Godot needs, prepares Atom's shaders and
builds the editor. Expect it to take hours and tens of gigabytes of disk space; on a Ryzen 5 3600 the tool that prepares the
shaders took 77 minutes and Godot 20 minutes. If it stops, run it again: finished steps are fast. Do not delete
`godot-atom-o3de` afterwards, because the renderer uses it.

The script has not been tested on a clean PC yet. Please open an issue if a step fails.

Building Godot in the usual way, without this script, gives a normal Godot in which `atom` falls back to Forward+.

## Using it

At the end the script prints the lines for the `[rendering]` section of your `project.godot`. The output of Godot shows
`Atom renderer started`. If Atom cannot start, the reason is printed and Forward+ draws the scene.

## What does not work yet

- Particles are not drawn.
- Custom shaders (`ShaderMaterial`) are gray.
- Glowing objects, SDFGI and SSIL do not light their surroundings.
- `CompositorEffect`, volumetric fog and triplanar textures.
- Exported games have not been tested. The paths in the project settings only work on the PC that built the engine.
- One 3D world with one environment at a time. Orthogonal views, debug views, thumbnails and viewports with a transparent
  background are drawn by Forward+.

## Contents

| Path | Contents |
|---|---|
| `build.ps1` | Builds everything |
| `o3de.patch` | Our changes to O3DE, for commit `c72d584e1bf0124cbaa91a8604c72a88fcfdd2fa` |
| `o3de-project/` | Minimal O3DE project with only the gems that are needed |
| `producer/` | Library that runs Atom and shares its frames with Godot |
| `../servers/rendering/renderer_rd/atom/` | The rendering method in Godot |

Godot is under the MIT license. O3DE, and so `o3de.patch`, is under Apache-2.0 or MIT; its packages have their own licenses.
