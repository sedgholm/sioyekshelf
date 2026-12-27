// Copyright (C) 2024-2026 Jelte Kruisberg
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>
#include <QImage>

struct fz_context;
struct fz_document;

namespace shelf {

struct DocInfo
{
    bool ok = false;
    int pages = 0;
    double aspect = 1.414;
    QString error;
};

DocInfo probeDocument(const QString &path);

// Refuse MuPDF's crash-prone PDF xref repair path HINT:MuPDF 1.28.7 can
// double-free its root list on malformed documents. Call once per context
// before opening documents.
void installDocumentOpenGuard(fz_context *ctx);

// Reject structurally invalid EPUBs before handing them to MuPDF 1.28.7,
// whose EPUB open-error path corrupts the process heap. Non-EPUB paths
// pass through unchanged.
bool preflightDocument(fz_context *ctx, const QString &path);

bool renderPage(fz_context *ctx, fz_document *doc, int pageIndex, int width, QImage &out);

bool extractCover(fz_context *ctx, const QString &path, int width, QImage &out);

} // namespace shelf
