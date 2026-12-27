# sioyekshelf platform notes

These are the extra install steps for platforms and setups where the default
`sudo cmake --install out` is not enough. Normal Linux installs on a Qt 6 plugin
path do not need any of this. The supported baseline is sioyek built against Qt
6.8 or newer; older prebuilt packages are not supported.

## Install somewhere else

    cmake -B out -DSIOYEK_SHELF_PLUGIN_DIR=/some/dir/generic
    cmake --install out

If that directory is not one Qt already searches, add its parent to
`QT_PLUGIN_PATH` when you start sioyek.

For staging, use `DESTDIR`. The `--prefix` option has no effect because the
destination is absolute:

    DESTDIR=/tmp/stage cmake --install out

## AppImage

The `v2.0.0` AppImage uses Qt 5.15 and cannot load this plugin. For a Qt 6.8+
build, extract it, copy the `.so` into `squashfs-root/usr/plugins/generic/`,
then start `squashfs-root/AppRun` with `QT_QPA_GENERIC_PLUGINS=sioyekshelf`.

## Windows

Untested. The supported path is a local sioyek `development` build against Qt
6.8 or newer. The `sioyek3-alpha0` zip uses Qt 6.7.2 and an older host API, and
`v2.0.0` uses Qt 5.15, neither is supported.

Install Qt 6.8+ for MSVC x64, Visual Studio Build Tools and CMake. MuPDF is not
included in the sioyek zip and its Windows build does not produce a pkg-config
file. Build `mupdf\platform\win32\mupdf.sln` in Release|x64 and zlib, then point
CMake at the results:

    cmake -B out -A x64 -DCMAKE_PREFIX_PATH=C:\Qt\6.8.0\msvc2022_64 ^
      -DMUPDF_INCLUDE_DIR=C:\sioyek\mupdf\include ^
      -DMUPDF_LIBRARY=C:\sioyek\mupdf\platform\win32\x64\Release\libmupdf.lib ^
      -DMUPDF_EXTRA_LIBRARIES=C:\sioyek\zlib\zlib.lib
    cmake --build out --config Release

Copy `sioyekshelf.dll` from `out\plugins\generic\Release\` into the `generic`
folder next to `sioyek.exe`, then run:

    sioyek.exe -plugin sioyekshelf

## macOS

Untested. The Homebrew cask is disabled. The `sioyek3-alpha0` zips use Qt 6.7.2
and an older host API, and `v2.0.0` uses Qt 5.15, none are supported.

Build sioyek `development` against Qt 6.8 or newer, then build the plugin with
the same Qt version and CPU architecture. Homebrew Qt works for both, Qt rejects
plugins built with a newer minor version than the host.

Homebrew's MuPDF formula does not install `mupdf.pc`, so either supply one or
pass `-DMUPDF_INCLUDE_DIR`, `-DMUPDF_LIBRARY` and, if needed,
`-DMUPDF_EXTRA_LIBRARIES`.

Copy `libsioyekshelf.dylib` into `sioyek.app/Contents/PlugIns/generic/`, then
ad-hoc sign the app:

    codesign --force --deep --sign - /Applications/sioyek.app

Start the executable directly so the option is passed (double-clicking the app
in Finder won't include it):

    /Applications/sioyek.app/Contents/MacOS/sioyek -plugin sioyekshelf

