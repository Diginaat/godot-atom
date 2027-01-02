# Godot with the O3DE Atom renderer

This fork of Godot 4.8 has an extra rendering method, `atom`. Scenes, nodes, materials and scripts are ordinary Godot; O3DE's Atom
draws the 3D scene, in games and in the 3D editor. Projects that use another rendering method do not change.

Atom is a module of Godot, `modules/atom`, and part of the program. O3DE does not have to be installed or downloaded.

It is an early version. See [what does not work yet](#what-does-not-work-yet).

## Building

Atom needs Windows, Visual Studio and a graphics card that supports Direct3D 12. Build Godot in the
[usual way](https://docs.godotengine.org/en/latest/engine_details/development/compiling/compiling_for_windows.html), with Direct3D 12:

```powershell
python misc\scripts\install_d3d12_sdk_windows.py
scons platform=windows target=editor d3d12=yes
```

The first build takes about half an hour on a processor with 6 cores (Ryzen 5 3600) and needs about 10 GB of disk space with the
Git history. Messages about AccessKit and ANGLE can be ignored; those are optional parts of Godot.

Add `module_mono_enabled=yes` for C#, and follow Godot's instructions for it. The build puts Atom's shaders in `bin\atom`. That
folder belongs next to the program.

Builds for other platforms, with MinGW, without `d3d12=yes` or with `module_atom_enabled=no` do not have Atom. A project that uses it is then
drawn by Forward+, with a warning in the output.

## Using it

Choose **Atom** when you make a project, or in the renderer menu at the top right of the editor. The output of Godot shows
`Atom renderer started`. If Atom cannot start, the reason is printed and Forward+ draws the scene.

An exported game gets the `atom` folder next to it.

**Light from the surroundings:** add a `PXTGI3D` node, or switch on SDFGI in the Environment. Atom has no SDFGI, so PXTGI replaces
it. It traces what is on screen and the collision shapes of what is not. Objects without collision shapes only count while they
are visible, except glowing meshes. Glass and other transparent objects get the light of the surface behind them.

**The look:** the picture has Atom's own colors, glow and ambient occlusion, so it has more contrast than Forward+. The project
setting `rendering/atom/look` can use Godot's tonemappers and glow instead. With Atom's look, the tonemapper of the Environment has
no effect, and of the glow only on/off, intensity, strength and threshold do. Exposure, brightness, contrast, saturation and color
correction work with both. `tonemap_exposure_stops` of the Environment makes the image up to 2 stops brighter or darker.

**The tonemapper** of Atom's look is a piecewise curve that follows ACES, with a toe and a shoulder that can be adjusted:
`rendering/atom/piecewise_toe_strength` and `_toe_length` for the shadows, and `_shoulder_strength` (in stops), `_shoulder_length` and
`_shoulder_angle` for the highlights. `rendering/atom/tonemapper` can use Atom's original ACES instead. Changes are visible at once.

**The atmosphere:** a sky with a `PhysicalSkyMaterial` and a `DirectionalLight3D` gets a simulated atmosphere, with haze over objects far
away. A sky shader can use it too: `ATMOSPHERE_ENABLED`, `ATMOSPHERE_COLOR` (the sky in this direction) and `ATMOSPHERE_SUN_COLOR`
(sunlight after its way through the air). Put them inside `#ifdef ATMOSPHERE_AVAILABLE` for other versions of Godot. The shader's uniforms
control it when they have these names: `rayleigh`, `rayleigh_color`, `mie`, `mie_color`, `mie_eccentricity`, `turbidity`,
`ground_color`, `exposure`, and for the haze `aerial_perspective` and `aerial_distance_scale`.

**Custom shaders:** a `ShaderMaterial` with a spatial shader works, and is lit by Atom. The first time, it is gray for a moment while
it compiles in the background; after that it comes from the shader cache of the project.
Transparent materials can read the screen, depth and normals, which refraction and proximity fade of standard materials use too. Custom shaders can have their own `light()` function, write `DEPTH`, and use instance uniforms, texture arrays, 3D textures and cubemaps.

**Glass** is a standard material with alpha, without a texture or vertex colors. It keeps its reflections, and colors what is behind it with
the hue of its albedo, more so when it is less transparent. White, gray and black glass only darken, as in Forward+.

**glTF files**: clear coat, anisotropy, transmission, index of refraction and the strength of specular are imported into standard materials, for
every renderer. A texture for transmission and the normal map of a clear coat are not supported.

**Clear coat, anisotropy, subsurface scattering, transmittance and backlight** work in standard materials and custom shaders, with Atom's
own lighting. A standard material is shown without them until its shader is compiled. The distance of subsurface scattering is a real one in
Atom, about 4 mm with the default project settings, while in Forward+ it is mostly a part of the screen.

**Atom's own materials:** an `AtomMaterial` is one of Atom's material types with all its properties in the inspector: `Standard`, `Enhanced`
(anisotropy, subsurface scattering, transmission, detail maps), `Multilayer` (three layers, blended with a texture, vertex colors or their height),
`Skin` (with wrinkles) and `Eye`. Textures for a single value, such as roughness, are read from red. Other rendering methods show a simple version.

**Material files of O3DE** (`.material`) open as an `AtomMaterial`, with their parent materials and textures, when they use StandardPBR, BasePBR,
EnhancedPBR, StandardMultilayerPBR, Skin or Eye. Copy the folder of a project or gem as a whole, as the files refer to each other. Changes
are saved in O3DE's format. New files with that extension get Godot's format, and textures have to be of a kind that Godot can import (not `.tif`).

**Decals** work with all their textures, fades, layers and the sorting offset. When the contents of a texture change, the decal changes with it.

**Contact shadows:** the project setting `rendering/atom/contact_shadows` adds the small shadows that the shadow map of the sun misses: of
grass, stones, and where an object touches the ground. It is off by default and costs 0.3 to 0.9 ms in 1920x1080 on an RTX 3060. The sun
needs a shadow for it. `contact_shadow_length` is the longest shadow in pixels. `contact_shadow_thickness` is how thick objects are taken
to be: higher fills holes in the shadows of large objects, but makes those of thin ones too wide. They only come from what is on the
screen. Changes are visible at once. Lamps and orthogonal cameras do not have them yet.

**Speed:** Atom prepares its frame on a thread of its own, while Godot does the rest of its work. `rendering/atom/render_thread` can switch
that off, to find out whether a problem has to do with it. Views with a `CompositorEffect` do not use the thread.
Atom uses Godot's D3D12 device, so that the GPU can work for both at the same time. The indirect light (PXTGI) runs on a compute
queue beside Atom's next frame. `rendering/atom/indirect_light_on_compute_queue` can switch that off. It is always off with
reflections of probes, debug views, or the profiler of the GPU, and with drivers that have no enhanced barriers.

Textures are used where Godot has them in video memory, without copies. Only a few kinds still need a copy of their own: a metallic texture
together with a metallic value between 0 and 1, a colored texture of which the average is used for roughness or metallic, and color
textures in shades of gray (`L8`, `LA8`).

### Big worlds

Terrain and plants are **experimental**: the terrain and its plants can still change in ways that break saved terrains and scripts.

**Terrain (experimental).** Add an `AtomTerrain` node with a new `AtomTerrainData`. Choose the region size and the spacing first, as they cannot change once there are regions. Put
materials in `layers`, then add regions, shape and paint them with the tools above the 3D view, or call `import_heights()` and `import_layer()` with images from another
program. For a big world, set `region_folder`: every region gets its own file, and a game only keeps those within `streaming_distance` in memory. Call `finish_loading()` behind a loading screen or after moving the camera far away: it waits until all ground and plants around the camera are there, so nothing appears while the player looks. An export then needs
"Export all resources", as the files are found by name.

**Plants (experimental).** Make an `AtomVegetation` a child of the terrain, with an `AtomPlant` for each kind: a mesh, how many per square meter, and on which layers, slopes and heights
it grows. They are placed around the camera while the game runs, can move in the wind, and can have collision near the camera. With the tools *Add Plants* and
*Remove Plants* of the terrain you paint more or fewer of one kind than its rules give, also where the rules allow none; *Plants by Their Rules* takes that back. With
`only_painted`, a kind only grows where you painted it. In scripts: `AtomTerrainData.paint_plants()`.
For trees in the distance, set `AtomPlant.picture_distance` to about 30 times the height of the plant: from there on it is drawn as a picture of itself, made while
the game loads. `ground_light` gives grass the soft light of the ground below it instead of that of each blade.

**Levels of detail.** Leaves, grass and other cut out surfaces (*Alpha Scissor*) fade from one level of detail to the next, also in shadows. Other surfaces switch at
once. With *MSAA 3D*, the edges of cut out surfaces are as smooth as those of other triangles.

**Scenes.** Put scenes below an `AtomSceneStreamer` and choose "Load As Placeholder" in the context menu of each. The game loads them in the background when the camera
comes within `distance`, and removes them when it leaves. Changes to a scene are lost then, unless the game keeps them with the signals `scene_loaded` and
`scene_unloading`.

## What does not work yet

- PXTGI does not see plants. Atom draws the terrain of one 3D world at a time.
- The first start on a computer: the graphics driver compiles the shaders then, with freezes of about two seconds together.
- Particle trails: particle systems that use them are not drawn. `MultiMesh` with indirect rendering.
- Textures always repeat, which can show as a thin line at the edges of a `Sprite3D`.
- Custom shaders with arrays of cubemaps, textures of whole numbers (`isampler`, `usampler`) or arrays of texture uniforms. These stay gray, and the output says why.
- Rim of materials has no effect. A material with both transmittance and backlight only gets transmittance.
- In a `light()` function: area lights are lit by Atom itself, and writing `ALPHA` has no effect.
- Known problem: once in about a hundred starts of a test, the graphics driver stopped answering and Atom did not draw any more. The cause is not known yet.
- Known problem: once in many test runs, a mesh that was unused for a while did not come back when an object used it again. There was no error message, and the cause is not known yet.
- SSIL.
- `CompositorEffect`: the types Post Opaque, Post Sky, Pre Transparent and Post Transparent run, the first two after sky and fog. Pre Opaque
  does not run, and there are no motion vectors. In a view with an effect, every moment with effects costs about 0.5 ms extra.
- In volumetric fog: fog shaders, the density texture of `FogMaterial`, and light from SDFGI or PXTGI.
- At most four 3D worlds at a time, each with at most four different environments. Debug views and thumbnails are drawn by Forward+.
- Orthogonal cameras have no ambient occlusion, screen-space reflections or PXTGI light. Forward+ does have the first two.
- Cameras with a frustum offset have no volumetric fog.
- `CAMERA_VISIBLE_LAYERS` in a shader has all layers.

## Working on Atom itself

| Path | Contents |
|---|---|
| `*.cpp`, `editor/` | Nodes and resources: `AtomMaterial`, terrain, plants and the streaming of scenes |
| `renderer/` | The rendering method in Godot |
| `renderer/shaders/` | Godot shaders of the rendering method |
| `renderer/native/` | Starts Atom and gives it Godot's scene |
| `renderer/native/builder/` | Prepares Atom's shaders, passes and material types, in the editor |
| `../../thirdparty/atom/` | Atom, and the parts of O3DE that it uses, with the source files of its shaders |
| `../../thirdparty/atom/data.zip` | Atom's prepared shaders, passes and materials |
| `tools/import_o3de.py` | Takes over another version of O3DE |
| `tools/pack_data.py` | Makes `data.zip` |
| `tools/describe_materials.py` | Lists the properties of Atom's material types for the module |
| `tools/o3de.patch` | Our changes to O3DE, for commit `c72d584e1bf0124cbaa91a8604c72a88fcfdd2fa` |
| `tools/o3de-project/` | O3DE project for the build that `import_o3de.py` reads |

The module adds its rendering method with `ModuleRenderingMethod` in `../../servers/rendering/`, which any module can use. Godot's own code
does not name Atom, but a module alone is not enough: the rendering server and the D3D12 driver have extra functions for renderers that
keep their own copy of the scene, so this folder does not work in an unchanged Godot.

C++ changes only need a new build of Godot. After a change to Atom's own shaders, passes or material types in
`../../thirdparty/atom/Gems`, the editor prepares them, without O3DE:

```powershell
bin\godot.windows.editor.x86_64.console.exe --headless --atom-build-data thirdparty\atom <work folder>
python modules\atom\tools\pack_data.py <work folder>
scons platform=windows target=editor d3d12=yes
```

The first time takes about 40 seconds (Ryzen 5 3600), after that only what changed is made again: about 3 seconds for one shader. The result is in `Cache\pc` in the
work folder, and is the same every time. This uses O3DE's own code for it, so the files are those that O3DE's Asset Processor makes,
without the parts for Vulkan. Images and lookup tables that Atom needs are not made here; they are taken from the `atom` folder
next to the program. `bin\atom_tools` holds O3DE's shader compiler, which only this step needs.

Godot is under the MIT license. O3DE is under Apache-2.0 or MIT; the libraries in `thirdparty/atom/libraries` have their own
licenses.
