## Prerequisites

- **CMake**: Cross-platform build system. [Download CMake](https://cmake.org/download/)

## Building

Targeting C++20.
Compilers: MinGW, Clang and GCC on both Linux and Windows.

## Cooking

Assets are cooked by Python tools and need Python 3.12 or newer:

```
python -m pip install -r <prefix>/python/requirements.txt
```

`find_package(Rocket)` provides `rocket_compile_assets()`, which cooks a source folder into a
cooked folder as part of the build. Run a cook by hand with
`python -m rocket AssetCompilationTool --source <dir> --output <dir> --cache <dir>` and
`PYTHONPATH=<prefix>/python`.

## License
This project is licensed under the Creative Commons Attribution-NonCommercial 4.0 International License. See the LICENSE file for details.