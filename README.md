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

Rocket is used where it is checked out; there is no install step. A game sets `ROCKET_ROOT`
to this checkout, and its `CMakeLists.txt` adds Rocket with
`add_subdirectory(${ROCKET_ROOT} Rocket)`, so Rocket builds with the game, in the same
configuration. Point a game at another checkout with `-DROCKET_ROOT=<path>`.

## Cooking

Adding Rocket provides `rocket_compile_assets()`, which cooks a source folder into a cooked
folder as part of the build with `RocketAssetCompilationTool`, built with the game. Run a cook
by hand with `RocketAssetCompilationTool --mount Game=<dir> --output <dir> --cache <dir>`;
`--help` lists the rest.

## Configuration

A config is an asset: a `.config.json` under a mount cooks to a `.config` that sets
variables (`CVar`) by name when it loads.

```json
{
    "extends": "Base.config.json",
    "values": {
        "audio": { "master_volume": 0.8 },
        "graphics_copy_queue": true
    }
}
```

The names of nested objects join with `_`, so the file above sets `audio_master_volume`.
`extends` names a config, relative to the file, whose values this one overrides. Once the
cooked assets are mounted, the program calls `LoadConfig("Game/Config/Default.config")`
before the modules that read the variables. Editing the source while the game runs sets
the variables again.

The settings the user chooses, such as in an options menu, are a config of their own that
the program writes: `UserConfig::Load(GetUserDirectory("MyGame") / "User.config")` reads it and
sets what it holds over the cooked configs, `UserConfig::Set` sets a variable and records it,
and `UserConfig::Save` writes the file through the same `Serialize` the cooked configs are read
with. Scripts call `SetUserConfig`, `RemoveUserConfig` and `SaveUserConfig`.

The command line wins over every config: `-cvar "audio_master_volume 0.5"`. A main
calls `CVarBase::ApplyCommandLine()` once its modules are attached, so `-cvar` also sets the
variables read before any config loads.

## License
This project is licensed under the Creative Commons Attribution-NonCommercial 4.0 International License. See the LICENSE file for details.
