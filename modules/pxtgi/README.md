# PXTGI

Real-time global illumination without baking: light from the sun, lamps and glowing surfaces bounces off what is on screen, and
off the collision shapes of what is not. Add a `PXTGI3D` node to a scene to use it. It works with the Forward+ and Atom
rendering methods and with every physics engine.

Made by uno1982 as part of the PhysX module of https://github.com/uno1982/godot (branch `feature/physx5-module`, commit
`b17686d6e3`), under the MIT license in `LICENSE`. Changes here:

- It is a module of its own, without PhysX. Bodies that can move are checked in every frame.
- The Atom rendering method gets the light directly, without SDFGI. See `AtomLightProvider` in
  `servers/rendering/renderer_rd/atom/atom_light.h`.
