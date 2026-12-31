// Copyright (C) 2024-2026 Jelte Kruisberg
// SPDX-License-Identifier: GPL-3.0-or-later

#include "mupdf.h"
#include "config.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QXmlStreamReader>
#include <QUrl>
#include <QCryptographicHash>

extern "C" {
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
}

#include <cstring>
#include <algorithm>
#include <cmath>

namespace shelf {

// MuPDF 1.28.7 can double-free its root list if a malformed PDF enters
// xref repair. The public warning callback runs synchronously just before
// repair starts, so throw there to reject the document cleanly instead.
static void guardedWarningCallback(void *user, const char *message)
{
    if (message
        && (std::strcmp(message, "trying to repair broken xref") == 0
            || std::strcmp(message, "repairing PDF document") == 0)) {
        fz_context *ctx = static_cast<fz_context *>(user);
        fz_throw(ctx, FZ_ERROR_FORMAT, "PDF repair is disabled");
    }
    fz_default_warning_callback(nullptr, message);
}

void installDocumentOpenGuard(fz_context *ctx)
{
    if (ctx)
        fz_set_warning_callback(ctx, guardedWarningCallback, ctx);
}

static bool readArchiveEntry(fz_context *ctx, fz_archive *arc,
                             const char *name, QByteArray &out);

struct OpfItem
{
    QString id;
    QString href;
    QString props;
    bool hasHref = false;
};

static bool parseContainerXml(const QByteArray &data, QString &opfPath)
{
    QXmlStreamReader xml(data);
    int depth = 0;
    bool sawContainer = false;
    bool sawRootfiles = false;

    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.hasError())
            return false;
        if (xml.isStartElement()) {
            ++depth;
            const QString name = xml.name().toString();
            if (depth == 1 && name == QLatin1String("container"))
                sawContainer = true;
            else if (sawContainer && depth == 2 && name == QLatin1String("rootfiles"))
                sawRootfiles = true;
            else if (sawRootfiles && depth == 3 && name == QLatin1String("rootfile")
                     && opfPath.isEmpty()) {
                opfPath = xml.attributes().value(QLatin1String("full-path")).toString();
            }
        } else if (xml.isEndElement()) {
            --depth;
        }
    }

    return !xml.hasError() && sawContainer && sawRootfiles && !opfPath.isEmpty();
}

static bool parseOpfXml(const QByteArray &data, QList<OpfItem> &items,
                        QString &spineToc)
{
    QXmlStreamReader xml(data);
    int depth = 0;
    bool inPackage = false;
    bool sawPackage = false;
    bool inManifest = false;

    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.hasError())
            return false;
        if (xml.isStartElement()) {
            ++depth;
            const QString name = xml.name().toString();
            if (depth == 1 && name == QLatin1String("package")) {
                inPackage = true;
                sawPackage = true;
            } else if (inPackage && depth == 2 && name == QLatin1String("manifest")) {
                inManifest = true;
            } else if (inPackage && depth == 2 && name == QLatin1String("spine")) {
                spineToc = xml.attributes().value(QLatin1String("toc")).toString();
            } else if (inManifest && depth == 3 && name == QLatin1String("item")) {
                const QXmlStreamAttributes attrs = xml.attributes();
                items.append({
                    attrs.value(QLatin1String("id")).toString(),
                    attrs.value(QLatin1String("href")).toString(),
                    attrs.value(QLatin1String("properties")).toString(),
                    attrs.hasAttribute(QLatin1String("href"))
                });
            }
        } else if (xml.isEndElement()) {
            const QString name = xml.name().toString();
            if (depth == 2 && name == QLatin1String("manifest"))
                inManifest = false;
            else if (depth == 1 && name == QLatin1String("package"))
                inPackage = false;
            --depth;
        }
    }

    return !xml.hasError() && sawPackage;
}

// Run MuPDF's own XML parser outside epub_init() so any syntax, nesting, or
// size limit it would throw on is rejected before the document is opened.
static bool mupdfXmlParses(fz_context *ctx, const QByteArray &data)
{
    fz_buffer *volatile buf = nullptr;
    fz_xml *volatile xml = nullptr;
    volatile int ok = 0;

    fz_try(ctx) {
        buf = fz_new_buffer_from_copied_data(
            ctx, reinterpret_cast<const unsigned char *>(data.constData()),
            static_cast<size_t>(data.size()));
        xml = fz_parse_xml(ctx, buf, 0);
        ok = xml != nullptr;
    }
    fz_always(ctx) {
        fz_drop_xml(ctx, xml);
        fz_drop_buffer(ctx, buf);
    }
    fz_catch(ctx) {
        ok = 0;
        fz_ignore_error(ctx);
    }
    return ok != 0;
}

// Validate an archive XML entry before MuPDF parses the EPUB header. A throw
// anywhere inside MuPDF's epub_init() can double-drop its archive under
// longjmp register restoration, so reject malformed headers up front.
// tocKind: 0 = generic XML, 1 = NCX navPoint nesting, 2 = EPUB3 nav ol nesting.
static bool validateXmlEntry(fz_context *ctx, fz_archive *arc,
                             const QSet<QByteArray> &entries,
                             const QString &entryPath, int tocKind)
{
    const QByteArray pathUtf8 = entryPath.toUtf8();
    if (!entries.contains(pathUtf8))
        return false;

    QByteArray data;
    if (!readArchiveEntry(ctx, arc, pathUtf8.constData(), data))
        return false;
    if (!mupdfXmlParses(ctx, data))
        return false;

    QXmlStreamReader xml(data);
    int tocDepth = 0;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.hasError())
            return false;
        if (xml.isStartElement()) {
            const QString name = xml.name().toString();
            if (tocKind == 1 && name == QLatin1String("navPoint")) {
                if (++tocDepth >= 100)
                    return false;
            } else if (tocKind == 2 && name == QLatin1String("ol")) {
                if (++tocDepth >= 100)
                    return false;
            }
        } else if (xml.isEndElement()) {
            const QString name = xml.name().toString();
            if (tocKind == 1 && name == QLatin1String("navPoint"))
                --tocDepth;
            else if (tocKind == 2 && name == QLatin1String("ol"))
                --tocDepth;
        }
    }
    return !xml.hasError();
}

static QString resolveArchiveHref(const QString &baseDir, const QString &href)
{
    const QString decoded = QUrl::fromPercentEncoding(href.toUtf8());
    QString combined;
    if (baseDir.isEmpty())
        combined = decoded;
    else if (decoded.startsWith(QLatin1Char('/')))
        combined = decoded;
    else
        combined = baseDir + QLatin1Char('/') + decoded;
    return QDir::cleanPath(combined);
}

bool preflightDocument(fz_context *ctx, const QString &path)
{
    if (!ctx)
        return false;

    const QString suffix = QFileInfo(path).suffix();
    if (suffix.compare(QLatin1String("epub"), Qt::CaseInsensitive) != 0)
        return true;

    const QByteArray utf8 = path.toUtf8();
    fz_archive *volatile arc = nullptr;
    volatile int opened = 0;
    fz_try(ctx) {
        arc = fz_open_archive(ctx, utf8.constData());
        opened = arc != nullptr;
    }
    fz_catch(ctx) {
        opened = 0;
        fz_ignore_error(ctx);
    }
    if (!opened || !arc) {
        if (arc)
            fz_drop_archive(ctx, arc);
        return false;
    }

    QList<QByteArray> entryList;
    volatile int listed = 0;
    fz_try(ctx) {
        const int n = fz_count_archive_entries(ctx, arc);
        for (int i = 0; i < n; ++i) {
            const char *p = fz_list_archive_entry(ctx, arc, i);
            if (p)
                entryList.append(QByteArray(p));
        }
        listed = 1;
    }
    fz_catch(ctx) {
        listed = 0;
        fz_ignore_error(ctx);
    }

    bool ok = false;
    if (listed) {
        QSet<QByteArray> entries;
        for (const QByteArray &entry : entryList)
            entries.insert(entry);

        const QByteArray mimeType("mimetype");
        QByteArray mimeData;
        const bool hasMime = entries.contains(mimeType)
            && readArchiveEntry(ctx, arc, "mimetype", mimeData)
            && mimeData.trimmed() == "application/epub+zip";

        static const QByteArray containerSuffix("META-INF/container.xml");
        QByteArray containerEntry;
        QByteArray prefix;
        if (entries.contains(containerSuffix)) {
            containerEntry = containerSuffix;
        } else {
            for (const QByteArray &entry : entryList) {
                if (!entry.endsWith(containerSuffix))
                    continue;
                const int prefixLen = entry.size() - containerSuffix.size();
                // MuPDF keeps the prefix inside a 2048-byte base_uri buffer
                // and appends META-INF/encryption.xml to it.
                if (prefixLen + 23 >= 2048)
                    continue;
                containerEntry = entry;
                prefix = entry.left(prefixLen);
                break;
            }
        }

        if (hasMime && !containerEntry.isEmpty()) {
            QByteArray containerData;
            if (readArchiveEntry(ctx, arc, containerEntry.constData(), containerData)
                && mupdfXmlParses(ctx, containerData)) {
                QString opfPath;
                if (parseContainerXml(containerData, opfPath)) {
                    const QByteArray opfEntry = prefix + opfPath.toUtf8();
                    QByteArray opfData;
                    if (entries.contains(opfEntry)
                        && readArchiveEntry(ctx, arc, opfEntry.constData(), opfData)
                        && mupdfXmlParses(ctx, opfData)) {
                        QList<OpfItem> items;
                        QString spineToc;
                        if (parseOpfXml(opfData, items, spineToc)) {
                            ok = true;

                            const QString opfArchivePath = QString::fromUtf8(opfEntry);
                            const int slash = opfArchivePath.lastIndexOf(QLatin1Char('/'));
                            const QString baseDir =
                                slash < 0 ? QString() : opfArchivePath.left(slash);

                            auto findItem = [&](const QString &id) -> const OpfItem * {
                                for (const OpfItem &item : items) {
                                    if (item.id == id)
                                        return &item;
                                }
                                return nullptr;
                            };

                            QString tocPath;
                            int tocKind = 0;
                            bool hasToc = false;
                            if (!spineToc.isEmpty()) {
                                if (const OpfItem *ncx = findItem(spineToc);
                                    ncx && ncx->hasHref) {
                                    tocPath = resolveArchiveHref(baseDir, ncx->href);
                                    tocKind = 1;
                                    hasToc = true;
                                }
                            }
                            if (!hasToc) {
                                for (const OpfItem &item : items) {
                                    if (item.props == QLatin1String("nav")
                                        && item.hasHref) {
                                        tocPath = resolveArchiveHref(baseDir, item.href);
                                        tocKind = 2;
                                        hasToc = true;
                                        break;
                                    }
                                }
                            }

                            if (ok && hasToc) {
                                ok = validateXmlEntry(ctx, arc, entries, tocPath, tocKind);
                            }

                            if (ok
                                && entries.contains(prefix
                                                    + "META-INF/encryption.xml")) {
                                ok = validateXmlEntry(
                                    ctx, arc, entries,
                                    QString::fromUtf8(prefix
                                                      + "META-INF/encryption.xml"),
                                    0);
                            }
                        }
                    }
                }
            }
        }
    }

    fz_drop_archive(ctx, arc);
    return ok;
}

// probeDocument: open just enough to get page count and aspect ratio
DocInfo probeDocument(const QString &path)
{
    DocInfo info;
    const QByteArray utf8 = path.toUtf8();

    fz_context *ctx = fz_new_context(nullptr, nullptr, SIOYEK_SHELF_PROBE_STORE);
    if (!ctx) {
        info.error = QStringLiteral("no mupdf context");
        return info;
    }
    installDocumentOpenGuard(ctx);
    if (!preflightDocument(ctx, path)) {
        fz_drop_context(ctx);
        info.error = QStringLiteral("invalid EPUB");
        return info;
    }

    fz_document *volatile doc = nullptr;
    fz_stream *volatile stream = nullptr;
    fz_page *volatile page = nullptr;
    volatile int pages = 0, reflowable = 0, failed = 0;
    volatile float w = 1.0f, h = 1.0f;

    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        // Open through an owned stream instead of fz_open_document: MuPDF leaks
        // the stream when a handler rejects the file during open.
        stream = fz_open_file(ctx, utf8.constData());
        doc = fz_open_document_with_stream(ctx, utf8.constData(), stream);
        // MuPDF 1.28.7 double-frees its repair root list if a lazy repair
        // fails while loading an object. Refuse further repair attempts on
        // documents that opened cleanly, malformed objects then report an
        // error instead of crashing the host.
        if (pdf_document *pdf = pdf_specifics(ctx, doc))
            pdf->repair_attempted = 1;
        reflowable = fz_is_document_reflowable(ctx, doc);
        if (!reflowable) {
            pages = fz_count_pages(ctx, doc);
            page = fz_load_page(ctx, doc, 0);
            fz_rect bounds = fz_bound_page(ctx, page);
            w = bounds.x1 - bounds.x0;
            h = bounds.y1 - bounds.y0;
        }
    }
    fz_always(ctx) {
        fz_drop_page(ctx, page);
        fz_drop_document(ctx, doc);
        fz_drop_stream(ctx, stream);
    }
    fz_catch(ctx) {
        failed = 1;
        fz_report_error(ctx);
    }

    fz_drop_context(ctx);

    if (failed)
        info.error = QStringLiteral("MuPDF could not open the document");
    else if (reflowable)
        info.error = QStringLiteral("reflowable document: page layout is sioyek-specific");
    else if (pages <= 0)
        info.error = QStringLiteral("no pages");
    else {
        info.ok = true;
        info.pages = pages;
        const double rawAspect = h / (w > 1.0f ? w : 1.0f);
        info.aspect = std::isfinite(rawAspect)
                          ? std::clamp(rawAspect, 0.25, 4.0)
                          : 1.414;
    }
    return info;
}

// renderPage: render one page into a QImage
bool renderPage(fz_context *ctx, fz_document *doc,
                int pageIndex, int width, QImage &out)
{
    fz_page *volatile page = nullptr;
    fz_pixmap *volatile pix = nullptr;
    fz_device *volatile dev = nullptr;
    volatile int rendered = 0;

    // Create and own the draw device ourselves. fz_new_pixmap_from_page()
    // creates the device internally and leaks it if rendering throws part way
    // through a malformed page, with no handle for the caller to drop.
    fz_try(ctx) {
        page = fz_load_page(ctx, doc, pageIndex);
        const fz_rect bounds = fz_bound_page(ctx, page);
        const float bw = bounds.x1 - bounds.x0;
        const float zoom = static_cast<float>(width) / (bw > 1.0f ? bw : 1.0f);
        const fz_matrix ctm = fz_scale(zoom, zoom);
        const fz_irect bbox = fz_round_rect(fz_transform_rect(bounds, ctm));
        pix = fz_new_pixmap_with_bbox(ctx, fz_device_rgb(ctx), bbox, nullptr, 0);
        fz_clear_pixmap_with_value(ctx, pix, 255);
        dev = fz_new_draw_device(ctx, ctm, pix);
        fz_run_page(ctx, page, dev, fz_identity, nullptr);
        fz_close_device(ctx, dev);
        rendered = 1;
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_page(ctx, page);
    }
    fz_catch(ctx) {
        rendered = 0;
        fz_report_error(ctx);
    }

    if (!rendered) {
        if (pix)
            fz_drop_pixmap(ctx, pix);
        return false;
    }

    const int pw = fz_pixmap_width(ctx, pix);
    const int ph = fz_pixmap_height(ctx, pix);
    const int stride = fz_pixmap_stride(ctx, pix);

    QImage img(pw, ph, QImage::Format_RGB888);
    for (int y = 0; y < ph; ++y) {
        std::memcpy(img.scanLine(y),
                    fz_pixmap_samples(ctx, pix) + static_cast<size_t>(y) * stride,
                    static_cast<size_t>(pw) * 3);
    }

    fz_drop_pixmap(ctx, pix);
    out = img;
    return true;
}

// Internal helpers for cover extraction
static bool readArchiveEntry(fz_context *ctx, fz_archive *arc,
                             const char *name, QByteArray &out)
{
    fz_buffer *volatile buf = nullptr;
    volatile int ok = 0;

    fz_try(ctx) {
        if (fz_has_archive_entry(ctx, arc, name)) {
            buf = fz_read_archive_entry(ctx, arc, name);
            ok = 1;
        }
    }
    fz_catch(ctx) {
        ok = 0;
        fz_ignore_error(ctx);
    }

    if (ok && buf) {
        unsigned char *data = nullptr;
        const size_t size = fz_buffer_storage(ctx, buf, &data);
        out = QByteArray(reinterpret_cast<const char *>(data),
                         static_cast<int>(size));
    }

    fz_drop_buffer(ctx, buf);
    return ok != 0;
}

static bool decodeImageBytes(fz_context *ctx, const QByteArray &bytes,
                             int width, QImage &out)
{
    fz_buffer *volatile buf = nullptr;
    fz_image *volatile img = nullptr;
    fz_pixmap *volatile pix = nullptr;
    fz_device *volatile dev = nullptr;
    volatile int W = 0, H = 0, ok = 0;

    fz_try(ctx) {
        buf = fz_new_buffer_from_copied_data(
            ctx, reinterpret_cast<const unsigned char *>(bytes.constData()),
            static_cast<size_t>(bytes.size()));
        img = fz_new_image_from_buffer(ctx, buf);

        const int iw = img->w;
        const int ih = img->h;
        W = width;
        H = static_cast<int>(static_cast<float>(ih) * width
                             / static_cast<float>(iw > 0 ? iw : 1) + 0.5f);
        if (H < 1) H = 1;
        if (H > width * 4) H = width * 4;

        pix = fz_new_pixmap(ctx, fz_device_rgb(ctx), W, H, nullptr, 0);
        fz_clear_pixmap_with_value(ctx, pix, 255);
        dev = fz_new_draw_device(ctx, fz_identity, pix);
        fz_fill_image(ctx, dev, img,
                      fz_make_matrix(static_cast<float>(W), 0, 0,
                                     static_cast<float>(H), 0, 0),
                      1.0f, fz_default_color_params);
        fz_close_device(ctx, dev);
        ok = 1;
    }
    fz_always(ctx) {
        fz_drop_device(ctx, dev);
        fz_drop_image(ctx, img);
        fz_drop_buffer(ctx, buf);
    }
    fz_catch(ctx) {
        ok = 0;
        fz_ignore_error(ctx);
    }

    if (!ok) {
        if (pix) fz_drop_pixmap(ctx, pix);
        return false;
    }

    const int stride = fz_pixmap_stride(ctx, pix);
    QImage im(W, H, QImage::Format_RGB888);
    for (int y = 0; y < H; ++y) {
        std::memcpy(im.scanLine(y),
                    fz_pixmap_samples(ctx, pix) + static_cast<size_t>(y) * stride,
                    static_cast<size_t>(W) * 3);
    }

    fz_drop_pixmap(ctx, pix);
    out = im;
    return true;
}

static bool epubCover(fz_context *ctx, const QString &path,
                      int width, QImage &out)
{
    const QByteArray utf8 = path.toUtf8();
    fz_archive *volatile arc = nullptr;
    int ok = 0;

    fz_try(ctx) {
        arc = fz_open_archive(ctx, utf8.constData());
        ok = 1;
    }
    fz_catch(ctx) {
        ok = 0;
        fz_ignore_error(ctx);
    }

    if (!ok)
        return false;

    bool result = false;
    QByteArray containerData, opfData, imgBytes;

    if (readArchiveEntry(ctx, arc, "META-INF/container.xml", containerData)) {
        QString opfPath;
        {
            QXmlStreamReader xml(containerData);
            while (!xml.atEnd()) {
                xml.readNext();
                if (xml.isStartElement() && xml.name() == QLatin1String("rootfile")) {
                    opfPath = xml.attributes().value("full-path").toString();
                    break;
                }
            }
        }

        if (!opfPath.isEmpty()
            && readArchiveEntry(ctx, arc, opfPath.toUtf8().constData(), opfData)) {

            struct Item { QString id, href, type, props; };
            QList<Item> items;
            QString metaCover;

            QXmlStreamReader xml(opfData);
            while (!xml.atEnd()) {
                xml.readNext();
                if (!xml.isStartElement())
                    continue;

                if (xml.name() == QLatin1String("item")) {
                    items.push_back({
                        xml.attributes().value("id").toString(),
                        xml.attributes().value("href").toString(),
                        xml.attributes().value("media-type").toString(),
                        xml.attributes().value("properties").toString()
                    });
                } else if (xml.name() == QLatin1String("meta")
                           && xml.attributes().value("name") == QLatin1String("cover")) {
                    metaCover = xml.attributes().value("content").toString();
                }
            }

            QString href;

            // EPUB3: properties="cover-image"
            for (const Item &item : items) {
                if (item.props.split(' ').contains("cover-image")) {
                    href = item.href;
                    break;
                }
            }

            // EPUB2: <meta name="cover" content="id"/>
            if (href.isEmpty() && !metaCover.isEmpty()) {
                for (const Item &item : items) {
                    if (item.id == metaCover && item.type.startsWith("image/")) {
                        href = item.href;
                        break;
                    }
                }
            }

            // Fallback: any image with "cover" in id or href
            if (href.isEmpty()) {
                for (const Item &item : items) {
                    if (item.type.startsWith("image/")
                        && (item.id.contains("cover", Qt::CaseInsensitive)
                            || item.href.contains("cover", Qt::CaseInsensitive))) {
                        href = item.href;
                        break;
                    }
                }
            }

            if (!href.isEmpty()) {
                const QString dir = QFileInfo(opfPath).path();
                const QString full = QDir::cleanPath(
                    (dir == "." ? QString() : dir + '/')
                    + QUrl::fromPercentEncoding(href.toUtf8()));

                if (readArchiveEntry(ctx, arc, full.toUtf8().constData(), imgBytes))
                    result = decodeImageBytes(ctx, imgBytes, width, out);
            }
        }
    }

    fz_drop_archive(ctx, arc);
    return result;
}

static bool mostlyBlank(const QImage &img)
{
    int dark = 0;
    const int step = std::max(1, img.width() / 40);
    for (int y = 0; y < img.height(); y += step) {
        for (int x = 0; x < img.width(); x += step) {
            const QRgb c = img.pixel(x, y);
            if (qRed(c) < 245 || qGreen(c) < 245 || qBlue(c) < 245)
                ++dark;
        }
    }
    return dark < 3;
}

// extractCover: best cover for any file MuPDF can open
bool extractCover(fz_context *ctx, const QString &path,
                  int width, QImage &out)
{
    installDocumentOpenGuard(ctx);
    if (!preflightDocument(ctx, path))
        return false;

    const QString suffix = QFileInfo(path).suffix();
    // EPUB: try real cover image first
    if (suffix.compare("epub", Qt::CaseInsensitive) == 0
        && epubCover(ctx, path, width, out)) {
        return true;
    }
    const bool comicArchive = suffix.compare("cbz", Qt::CaseInsensitive) == 0;

    const QByteArray utf8 = path.toUtf8();
    fz_document *volatile doc = nullptr;
    fz_stream *volatile stream = nullptr;
    volatile int reflowable = 0, pageCount = 0, ok = 0;

    fz_try(ctx) {
        stream = fz_open_file(ctx, utf8.constData());
        doc = fz_open_document_with_stream(ctx, utf8.constData(), stream);
        if (pdf_document *pdf = pdf_specifics(ctx, doc))
            pdf->repair_attempted = 1;
        reflowable = fz_is_document_reflowable(ctx, doc);
        if (reflowable)
            fz_layout_document(ctx, doc, 450, 600, 12);
        pageCount = fz_count_pages(ctx, doc);
        ok = 1;
    }
    fz_catch(ctx) {
        ok = 0;
        fz_ignore_error(ctx);
    }

    const bool opened = ok != 0;
    const bool isReflowable = reflowable != 0;
    const int pages = pageCount;
    bool result = false;
    if (opened && pages > 0) {
        const int tries = (isReflowable || comicArchive) ? std::min(pages, 4) : 1;
        for (int i = 0; i < tries && !result; ++i) {
            QImage img;
            if (renderPage(ctx, doc, i, width, img)
                && (!isReflowable || !mostlyBlank(img))
                && (!comicArchive || !mostlyBlank(img))) {
                out = img;
                result = true;
            }
        }
    }

    fz_drop_document(ctx, doc);
    fz_drop_stream(ctx, stream);
    return result;
}

} // namespace shelf
