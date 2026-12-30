## New Features

- Support for **square-pixel resolutions**, e.g. 1920x1080 instead of 1920x900
- Support for **aspect ratios below 4:3**, e.g. 5:4
- **_Voxel Mipmapping_** setting, for faster rendering of distant voxel models with minor fidelity loss,
  enabled by default
- **_Announce Multiple Exits_** setting, to announce if the current map's exits can take you to different maps
- **`IDDWT` cheat** to find a weapon in the automap
- **Screen-darkening effects now fade in**
- Setting of **chance for _Extra Gibbing_ to force gibbing**
- **Voxel models now support the DeHackEd `Scale` property**
- Developer cheats to disable rendering of certain elements

## Changes

- **Merged changes from Woof! post-16.0.0**
- **Improved accuracy of plane rendering**
- **Improved plane lighting in true-color modes**
- **Improved vertical sprite clipping** (thanks to @JNechaevsky and @pvictress)
- **Optimized _Bounded Voxel Rendering_**
- **Improved culling of distant sprite shadows**
- **Made rewind require confirmation when storing is stopped**
- **Made "slow key framing" warning be colored light red**
- **Pointed automap marks are now underlined**
- **Allowed `IDDF` and `IDDET` cheats during demos and netgames (except deathmatch)**
- **Improved low-resolution post-process**
- **Renamed _Hitbox-based Hitscan Collision_ to _Edge-based Hitscan Collision_** [^1]

## Bug Fixes

- **Crash when assigning brightmaps to states**
- **Crash when loading voxels for renamed sprites**
- **Freecam movement malfunctioning at low FPS**
- **Latest keyframe being restored twice when rewinding**
- **_Sprite Shadows_ being cast on sky floors**
- **Some translucency effects depending on the _Sprite Translucency_ setting** (e.g. _[Weapon] Flash Opacity_)
- **Chat messages being overwritten early by normal messages when taken out of the main message list**
- **_Message Fadeout_ not being accounted for in SBARDEF lists**
- **_Tag Finder_ cross marks changing size upon dynamic resolution changes**
- **Rock background and _Melt_ wipe being distorted when draw-to-texture were enabled**
- **Crash when taking screenshots with draw-to-texture enabled**
- **Diminishing lighting setting not affecting sprites with per-column lighting**
- **_Duplicate Monsters_ memory leak**

[^1]: This might affect existing config files.
