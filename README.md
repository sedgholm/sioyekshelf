# sioyekshelf

In-window page-thumbnail browser and library browser for
[sioyek](https://github.com/ahrm/sioyek), loaded as a Qt generic plugin.

Renders pages with MuPDF.

## Requirements

sioyek built against Qt 6.8 or newer, with the plugin built against the same Qt
major and minor version. Local `development` builds on Linux, Windows and macOS
are supported. The prebuilt `sioyek3-alpha0` (Qt 6.7.2) and `v2.0.0` (Qt 5.15)
packages are not.

## Keys

| Key | Action |
|-----|--------|
| `&` | Page thumbnail browser for the current document |
| `B` | Library browser, folders and book covers |

Inside the library browser, Backspace goes up one folder. Defaults live in
`config.h`.

## Build

    cmake -B out -DCMAKE_BUILD_TYPE=Release
    cmake --build out

To change a default without editing `config.h`, pass a real compiler define:

    cmake -B out -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_CXX_FLAGS='-DSIOYEK_SHELF_PAGE_KEY="T"'
    cmake --build out

## Install

    sudo cmake --install out

This installs into Qt's own generic plugin directory, so no `QT_PLUGIN_PATH` is
needed.

Other setups, including AppImage, Windows, macOS and custom install paths, are
covered in [INSTALL](INSTALL.md).

## Run

    sioyek -plugin sioyekshelf

or set the environment variable:

    QT_QPA_GENERIC_PLUGINS=sioyekshelf sioyek

## Notes

Rebuild the plugin whenever the MuPDF or Qt that sioyeks uses changes:

    cmake -B out --fresh
    cmake --build out

## License

GPL-3.0-or-later
