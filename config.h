// Copyright (C) 2024-2026 Jelte Kruisberg
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// Key bindings
#ifndef SIOYEK_SHELF_PAGE_KEY
#define SIOYEK_SHELF_PAGE_KEY "&"
#endif

#ifndef SIOYEK_SHELF_LIBRARY_KEY
#define SIOYEK_SHELF_LIBRARY_KEY "B"
#endif

#ifndef SIOYEK_SHELF_UP_KEY
#define SIOYEK_SHELF_UP_KEY "Backspace"
#endif

// Tile sizes in logical pixels
#ifndef SIOYEK_SHELF_PAGE_TILE
#define SIOYEK_SHELF_PAGE_TILE 180
#endif

#ifndef SIOYEK_SHELF_LIBRARY_TILE
#define SIOYEK_SHELF_LIBRARY_TILE 150
#endif

// In-memory pixmap cache budgets in bytes
#ifndef SIOYEK_SHELF_PAGE_CACHE_BYTES
#define SIOYEK_SHELF_PAGE_CACHE_BYTES (48 * 1024 * 1024)
#endif

#ifndef SIOYEK_SHELF_COVER_CACHE_BYTES
#define SIOYEK_SHELF_COVER_CACHE_BYTES (32 * 1024 * 1024)
#endif

// MuPDF store sizes in bytes
#ifndef SIOYEK_SHELF_PROBE_STORE
#define SIOYEK_SHELF_PROBE_STORE (8 * 1024 * 1024)
#endif

#ifndef SIOYEK_SHELF_RENDER_STORE
#define SIOYEK_SHELF_RENDER_STORE (64 * 1024 * 1024)
#endif

// Plugin key
#ifndef SIOYEK_SHELF_PLUGIN_KEY
#define SIOYEK_SHELF_PLUGIN_KEY "sioyekshelf"
#endif
