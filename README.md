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

## Cooking

`find_package(Rocket)` provides `rocket_compile_assets()`, which cooks a source folder into a
cooked folder as part of the build with `<prefix>/bin/RocketAssetCompilationTool`, so an
installed Rocket cooks with nothing else installed. Run a cook by hand with
`RocketAssetCompilationTool --mount Game=<dir> --output <dir> --cache <dir>`; `--help` lists
the rest.

## License
This project is licensed under the Creative Commons Attribution-NonCommercial 4.0 International License. See the LICENSE file for details.
