# Perfect Aim for GTA VI

**Every bullet lands on the dot.** Perfect Aim takes the random spread out of your guns, whether you're aiming
down the sights or firing from the hip, just like in Max Payne 3. It also swaps the game's 3-line crosshair
for a clean dot.

- 🎯 **No spread.** Every shot you fire goes exactly where you aim: hip fire, ADS, single shots and full auto,
  even with the M350 heavy machine gun.
- 🏃 **On the move too.** Walking, running or just starting to sprint, your shots stay accurate.
- ⚫ **A clean dot crosshair.** The game's own reticle turns into a single dot, and the game's hit and kill
  markers still show on it.
- 🤖 **Only for you.** Enemies and other characters keep their normal accuracy.
- ⌨️ **Easy to switch.** Toggle perfect aim and the dot separately in game. Your choices are saved.

## Install

1. Install [VISE](https://github.com/letilav0/VISE) 0.5.0 or newer, with its Luau scripting plugin.
2. Download the latest zip from [Releases](https://github.com/garuspl/gta6-perfect-aim/releases) and extract
   it into VISE's folder (the one with `vise_core.dll`), so that `PerfectAim.asi` ends up in `plugins` and
   `perfect_aim.luau` in `scripts`.
3. Start the game. Perfect aim and the dot crosshair are both on.

Requires **GTA VI build 1.0.2.1**. Other game versions aren't supported: on another version the mod changes
nothing, and `vise.log` says why.

## Controls

| Key | What it does |
| --- | --- |
| **F11** | Turns perfect aim on and off |
| **Ctrl+F11** | Turns the dot crosshair on and off (off gives you the game's normal crosshair) |
| **Alt+F11** | Shows or hides the small status badge |

## How it works

`PerfectAim.asi` does the work and `perfect_aim.luau` switches it on and off. The plugin:

- hooks the function that rolls a weapon's accuracy for each shot and gives the player a perfect roll,
- skips the extra miss chance the game adds right after you start moving,
- changes the reticle type sent to the crosshair movie. The game's 3-line crosshair is one type, and a type
  the movie doesn't know draws a plain dot.

The plugin checks the game build and the bytes it patches before changing anything, and undoes everything
when it is unloaded. The source (`src/perfectaim.cpp`) documents the addresses.

Recoil (the view kicking up while you fire) is not changed.

## Building from source

You need Visual Studio 2022 or newer (or its Build Tools) with the C++ workload, and CMake 3.21 or newer:
```
cmake -S . -B build -A x64
cmake --build build --config Release
```
The plugin is written to `build\Release\PerfectAim.asi`. Everything else it needs is in `sdk/`.

### Releases

Every push to `main` is built by GitHub Actions, and the result is kept as a workflow artifact. To publish a
release, push an annotated tag whose message is the changelog:
```
git tag -a v1.1.0 -m "- Added ...
- Fixed ..."
git push origin v1.1.0
```
The workflow builds the plugin, stamps the version into it, and publishes a GitHub release with the zip and
the tag message as its notes. If the tag has no message, the notes list the commits since the previous tag.

## Troubleshooting

- Nothing changes? Each load writes a line with the plugin's version to `vise.log`. Look there for lines
  starting with `PerfectAim` and `perfect_aim`.
- The badge says what is on. If it doesn't show, press **Alt+F11**, or check that the Luau script loaded.

## Credits

- [VISE](https://github.com/letilav0/VISE) by letilav0 (MIT), whose C ABI header is in `sdk/vise.h`. The
  licence is in `sdk/LICENSE-VISE`.

This is a fan-made mod, not affiliated with Rockstar Games.
