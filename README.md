## Prerequisites

- **CMake 3.25 or newer** and **Ninja** on `PATH`.
- **A compiler** on `PATH`: MinGW, Clang or GCC, on both Linux and Windows.

## Building

Targeting C++20.

Configure and build one configuration, `debug-workflow`, `release-workflow` or `dist-workflow`:

```
cmake --workflow --preset debug-workflow
```

Every configuration builds inside `Build`.

## Creating a project

Rocket is used where it is checked out; there is no install step. Build
`ProjectCreationTool` and run it to create a game from one of the `Templates`:

```
ProjectCreationTool --template EmptyProject_2D --name MyGame --output <folder>
```

The game's presets set `ROCKET_ROOT` to this checkout, and its `CMakeLists.txt` adds Rocket
with `add_subdirectory(${ROCKET_ROOT} Rocket)`, so Rocket builds with the game, in the same
configuration. Point a game at another checkout with `-DROCKET_ROOT=<path>`.

## Cooking

Adding Rocket provides `rocket_compile_assets()`, which cooks a source folder into a cooked
folder as part of the build with `RocketAssetCompilationTool`, built with the game. Run a cook
by hand with `RocketAssetCompilationTool --mount Game=<dir> --output <dir> --cache <dir>`;
`--help` lists the rest.

## License
This project is licensed under the Creative Commons Attribution-NonCommercial 4.0 International License. See the LICENSE file for details.
