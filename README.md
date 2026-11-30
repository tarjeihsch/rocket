## Prerequisites

- **Python 3.12 or newer**: Installs CMake and Ninja, and cooks the assets.
- **A compiler** on `PATH`: MinGW, Clang or GCC, on both Linux and Windows.

## Building

Targeting C++20.

Install CMake, Ninja and the cooking tools into a virtual environment, which puts them on `PATH` while it is active:

```
python -m venv .venv
.venv\Scripts\Activate.ps1      # Windows (PowerShell)
source .venv/bin/activate       # Linux
python -m pip install -r Source/Tools/requirements.txt
```

Activate the environment again in every new terminal before building.

Then configure and build one configuration, `debug-workflow`, `release-workflow` or `dist-workflow`:

```
cmake --workflow --preset debug-workflow
```

Every configuration builds inside `Build`.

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