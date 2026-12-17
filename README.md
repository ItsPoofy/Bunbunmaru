# Bunbunmaru

Bunbunmaru is an in-game update library for Touhou ports on Nintendo 3DS.
It checks GitHub for the latest stable release and downloads only the files
that have changed. It supports both 3DSX and CIA installations.

Players can check for updates from the Options menu and resume interrupted
downloads. Bunbunmaru verifies each download against its SHA-256 checksum
before installation.

## Setup

Bunbunmaru uses devkitARM, citro3d and zlib. You'll need CMake 3.20
or later and Python 3 with Pillow and certifi. CMake downloads Mbed TLS
during configuration.

Add the submodule from your port's root directory.

```sh
git submodule add https://github.com/ItsPoofy/Bunbunmaru.git external/Bunbunmaru
```

Create `updates.json` alongside the top-level `CMakeLists.txt`. See
[TH06's configuration](https://github.com/ItsPoofy/th06-3ds/blob/main/updates.json)
for an example. Set `title` to `"0"` for a 3DSX-only port. List UI files
relative to the assets directory.

Add the following lines after defining your game target in `CMakeLists.txt`.
Replace `th06` with your target name.

```cmake
add_subdirectory(external/Bunbunmaru)
target_link_libraries(th06 PRIVATE bunbunmaru)
```

For builds with embedded assets, set `BUNBUNMARU_EMBEDDED` to `ON` before
adding the subdirectory.

## Integration

Include `<bunbunmaru.hpp>` and initialize the updater from the game's SD
directory before loading assets. Pass the screen batch type your game uses
for menu drawing. For example, a Prismriver port can use the following code.

```cpp
auto menu = Bunbunmaru::MenuRenderer::ForScreen<ScreenBatch>();
if (!Bunbunmaru::Initialize(argv[0], menu))
    return false;
```

For other renderers, set the `image` and `fill` callbacks directly. Draw
images during the callback or copy their texture coordinates before returning.
Set `updateLabel` and `version` to draw the Options entry and title screen
version with the game's lettering. Each defaults to the built-in artwork.

Call `Bunbunmaru::Check()` when the player selects the update option.
While `Bunbunmaru::Active()` returns true, route input to `Bunbunmaru::Input()`
and call `Bunbunmaru::Draw()` on the lower screen.

Exit the main loop when `Bunbunmaru::ExitRequested()` returns true.
Call `Bunbunmaru::Shutdown()` before shutting down citro3d.

See how TH06 integrates the updater into its
[main loop](https://github.com/ItsPoofy/th06-3ds/blob/main/src/platform/3ds/system/Runtime.cpp)
and [Options menu](https://github.com/ItsPoofy/th06-3ds/blob/main/src/platform/3ds/menu/OptionsMenu.cpp).

## Packaging updates

Set the release version in `updates.json` before building. Keep the UI paths
compatible with earlier releases. Each installed copy accepts only the paths
listed when it was built. Changing the asset format requires players to run
the converter again.

Put the public 3DSX build without RomFS in `build/`. Include the CIA if
you set a title ID. With the converted files in `assets/`, run the packaging
script from the port root.

```sh
python external/Bunbunmaru/package.py updates.json build assets output
```

Use a new or empty directory for `output`. Upload its contents to a stable
GitHub release tagged with the version from `updates.json`, such as `v1.2.0`.

## License and credits

Bunbunmaru uses the [MIT license](LICENSE). Mbed TLS is available under
Apache-2.0 or GPL-2.0-or-later. The build uses Mozilla trust anchors
distributed by certifi under MPL-2.0.
