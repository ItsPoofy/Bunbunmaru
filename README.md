# Bunbunmaru

Bunbunmaru checks GitHub releases from a Nintendo 3DS game. It compares SHA-256 hashes and downloads only changed files. Each port lists its replaceable UI files in `updates.json`. The original game archives, audio, saved games, settings and replays stay outside that list.

## Integrate a port

Add Bunbunmaru as a submodule and link the `bunbunmaru` CMake target. Install Pillow and certifi for the build interpreter. CMake fetches a pinned Mbed TLS archive. For offline builds, set `BUNBUNMARU_TLS_ARCHIVE` to the verified local tarball.

Call `Initialize(argv[0])` after entering the port's SD directory and before opening assets. Call `Check()` from Options, route input to `Input()` while `Active()`, and call `Draw()` on the lower screen. Check `ExitRequested()` in the main loop and call `Shutdown()` before releasing citro2d. Use `DrawLabel` and `DrawVersion` for the menu entry and title version. Set `BUNBUNMARU_EMBEDDED` for integrated test builds to prevent updates.

## Package an update

Run `python package.py updates.json build assets output` with an empty output directory. The port configuration supplies the release number, repository, compatible asset format, CIA title ID or zero, and UI paths. Publish the output together under the matching `vX.Y.Z` tag. Only public 3DSX packages without RomFS are accepted. A port with a title ID also needs its CIA. Keep the asset list compatible with existing clients.

The client requests `bunbunmaru.txt` from the latest stable release over verified HTTPS. Each file is retrieved from the pinned release tag. A changed asset format requires the port's converter. Interrupted transfers resume on retry. Verified files are staged on SD, and a recovery journal protects the old files through installation. CIA installation uses the system Application Manager and checks the title ID. On Rosalina, restart uses the [Homebrew Launcher protocol](https://github.com/devkitPro/3ds-hbmenu/blob/master/source/loaders/rosalina.c).

## Tests

Compile `test_update.cpp` and `transaction.cpp` together with a host build of Mbed TLS 3.6 and link mbedcrypto. Pass the package directory, previous 3DSX, source assets directory and a new scratch directory. The test applies real files with a local download adapter and checks recovery, path rejection, preserved data and a second update check.

## Dependencies

Mbed TLS is available under Apache-2.0 or GPL-2.0-or-later. The build uses Mozilla trust anchors distributed by certifi under MPL-2.0. Menu artwork uses the TH06 label renderer. The updater code is MIT licensed.
