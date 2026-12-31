// Copyright (C) 2024-2026 Jelte Kruisberg
// SPDX-License-Identifier: GPL-3.0-or-later

#include "pagebrowser.h"
#include "mupdf.h"
#include "config.h"

#include <QPainter>
#include <QKeyEvent>
#include <QDir>
#include <QFileInfo>
#include <QScrollBar>

extern "C" {
#include <mupdf/fitz.h>
#include <mupdf/pdf.h>
}

#include <algorithm>
#include <cstring>

namespace shelf {

static constexpr int kLabelHeight = 22;
static constexpr int kPad = 10;

// RenderWorker
RenderWorker::RenderWorker(QString path, int width, QString cacheDir)
    : m_path(std::move(path))
    , m_width(width)
    , m_cacheDir(std::move(cacheDir))
{
}

void RenderWorker::request(int page)
{
    QMutexLocker lock(&m_mutex);
    if (m_wanted.count(page))
        return;
    m_wanted.insert(page);
    m_stack.push_back(page);
    m_cond.wakeOne();
}

void RenderWorker::setVisible(const std::set<int> &visible)
{
    QMutexLocker lock(&m_mutex);

    std::vector<int> keep;
    for (int p : m_stack) {
        if (visible.count(p))
            keep.push_back(p);
    }
    m_stack.swap(keep);

    std::set<int> wanted;
    for (int p : m_wanted) {
        if (visible.count(p) || p == m_inflight)
            wanted.insert(p);
    }
    m_wanted.swap(wanted);
}

void RenderWorker::stop()
{
    QMutexLocker lock(&m_mutex);
    m_stop = true;
    m_cond.wakeOne();
}

void RenderWorker::run()
{
    const QByteArray utf8 = m_path.toUtf8();

    fz_context *ctx = fz_new_context(nullptr, nullptr, SIOYEK_SHELF_RENDER_STORE);
    if (!ctx)
        return;
    installDocumentOpenGuard(ctx);
    if (!preflightDocument(ctx, m_path)) {
        fz_drop_context(ctx);
        return;
    }
    fz_document *volatile doc = nullptr;
    fz_stream *volatile stream = nullptr;

    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        stream = fz_open_file(ctx, utf8.constData());
        doc = fz_open_document_with_stream(ctx, utf8.constData(), stream);
        // Avoid MuPDF's crash-prone lazy repair path (see src/mupdf.cpp).
        if (pdf_document *pdf = pdf_specifics(ctx, doc))
            pdf->repair_attempted = 1;
    }
    fz_catch(ctx) {
        doc = nullptr;
        fz_ignore_error(ctx);
    }

    if (!doc) {
        fz_drop_stream(ctx, stream);
        fz_drop_context(ctx);
        return;
    }

    QDir().mkpath(m_cacheDir);

    for (;;) {
        int page;
        {
            QMutexLocker lock(&m_mutex);
            while (m_stack.empty() && !m_stop)
                m_cond.wait(&m_mutex);
            if (m_stop)
                break;
            page = m_stack.back();
            m_stack.pop_back();
            m_inflight = page;
        }

        QImage img;
        const QString file = QStringLiteral("%1/%2_%3.png")
                                 .arg(m_cacheDir)
                                 .arg(page)
                                 .arg(m_width);

        if (QFileInfo::exists(file) && img.load(file)) {
            ++diskHits;
        } else {
            img = QImage();
            if (renderPage(ctx, doc, page, m_width, img)) {
                ++rendered;
                img.save(file, "PNG", 80);
            }
        }

        {
            QMutexLocker lock(&m_mutex);
            m_inflight = -1;
            m_wanted.erase(page);
        }

        emit ready(page, img);
    }

    fz_drop_document(ctx, doc);
    fz_drop_stream(ctx, stream);
    fz_drop_context(ctx);
}

// ThumbModel
ThumbModel::ThumbModel(int pages, RenderWorker *worker, qint64 maxBytes)
    : m_pages(pages)
    , m_worker(worker)
    , m_maxBytes(maxBytes)
{
    connect(worker, &RenderWorker::ready,
            this, &ThumbModel::onReady, Qt::QueuedConnection);
}

int ThumbModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_pages;
}

QVariant ThumbModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};

    const int page = index.row();

    if (role == Qt::DecorationRole) {
        auto it = m_cache.find(page);
        if (it != m_cache.end()) {
            touch(page);
            return it->second;
        }
        if (!m_failed.count(page))
            m_worker->request(page);
    }
    return {};
}

bool ThumbModel::has(int page) const
{
    return m_cache.count(page) > 0;
}

RenderWorker *ThumbModel::worker() const
{
    return m_worker;
}

int ThumbModel::cached() const
{
    return static_cast<int>(m_cache.size());
}

void ThumbModel::onReady(int page, QImage image)
{
    if (image.isNull()) {
        m_failed.insert(page);
        return;
    }

    QPixmap pixmap = QPixmap::fromImage(image);
    const qint64 bytes = qint64(pixmap.width()) * pixmap.height() * 4;

    auto existing = m_cache.find(page);
    if (existing != m_cache.end()) {
        m_cacheBytes -=
            qint64(existing->second.width()) * existing->second.height() * 4;
        existing->second = pixmap;
    } else {
        m_cache.emplace(page, pixmap);
    }
    m_cacheBytes += bytes;
    touch(page);

    while (m_cacheBytes > m_maxBytes && m_lru.size() > 1) {
        const int old = m_lru.front();
        m_lru.pop_front();
        auto it = m_cache.find(old);
        if (it != m_cache.end()) {
            m_cacheBytes -=
                qint64(it->second.width()) * it->second.height() * 4;
            m_cache.erase(it);
        }
    }

    emit dataChanged(index(page), index(page), {Qt::DecorationRole});
}

void ThumbModel::touch(int page) const
{
    m_lru.remove(page);
    m_lru.push_back(page);
}

// ThumbDelegate
ThumbDelegate::ThumbDelegate(QListView *view, int currentPage)
    : QStyledItemDelegate(view)
    , m_view(view)
    , m_currentPage(currentPage)
{
}

QSize ThumbDelegate::sizeHint(const QStyleOptionViewItem &,
                              const QModelIndex &) const
{
    return m_view->gridSize();
}

void ThumbDelegate::paint(QPainter *painter,
                          const QStyleOptionViewItem &option,
                          const QModelIndex &index) const
{
	// NOTE: hard-coded colors. maybe replace with a configurable palette later
    painter->save();
    painter->setRenderHint(QPainter::SmoothPixmapTransform);

    const QRect rect = option.rect.adjusted(kPad / 2, kPad / 2,
                                            -kPad / 2, -kPad / 2);
    const bool selected = option.state & QStyle::State_Selected;
    const bool isCurrent = index.row() == m_currentPage;

    if (selected)
        painter->fillRect(option.rect, QColor(70, 120, 220, 90));

    const QRect area = rect.adjusted(0, 0, 0, -kLabelHeight);
    const QPixmap pixmap = index.data(Qt::DecorationRole).value<QPixmap>();
    QRect box;

    if (!pixmap.isNull()) {
        const qreal dpr = painter->device()->devicePixelRatioF();
        QPixmap scaled = pixmap.scaled(
            area.size() * dpr,
            Qt::KeepAspectRatio, Qt::SmoothTransformation);
        scaled.setDevicePixelRatio(dpr);
        const QSize logical = scaled.size() / scaled.devicePixelRatio();
        box = QRect(area.x() + (area.width() - logical.width()) / 2,
                    area.y() + (area.height() - logical.height()) / 2,
                    logical.width(), logical.height());
        painter->drawPixmap(box, scaled);
    } else {
        box = area.adjusted(8, 4, -8, -4);
        painter->fillRect(box, QColor(235, 235, 235, 40));
    }

    painter->setPen(QPen(isCurrent ? QColor(255, 170, 0)
                                   : QColor(120, 120, 120, 160),
                         isCurrent ? 3 : 1));
    painter->drawRect(box.adjusted(0, 0, -1, -1));

    QFont font = option.font;
    font.setBold(isCurrent);
    painter->setFont(font);
    painter->setPen(isCurrent ? QColor(255, 170, 0) : QColor(220, 220, 220));
    painter->drawText(QRect(rect.x(), rect.bottom() - kLabelHeight,
                            rect.width(), kLabelHeight),
                      Qt::AlignCenter, QString::number(index.row() + 1));

    painter->restore();
}

// ThumbView
ThumbView::ThumbView(QWidget *parent, int pages, int currentPage,
                     int tileWidth, double aspect)
    : QListView(parent)
    , m_pages(pages)
{
    setViewMode(IconMode);
    setResizeMode(Adjust);
    setMovement(Static);
    setUniformItemSizes(true);
    setSelectionMode(SingleSelection);
    setVerticalScrollMode(ScrollPerPixel);
    setSpacing(0);
    setFrameShape(NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setStyleSheet("QListView{background:#000000;color:#ddd;}");
    setGridSize(QSize(tileWidth + kPad * 2,
                      static_cast<int>(tileWidth * aspect) + kLabelHeight + kPad * 2));

    m_debounce.setSingleShot(true);
    m_debounce.setInterval(40);

    connect(&m_debounce, &QTimer::timeout, this, &ThumbView::notifyVisible);
    connect(this, &QListView::doubleClicked, this,
            [this](const QModelIndex &index) { emit jump(index.row() + 1); });

    m_current = currentPage;
}

void ThumbView::selectRow(int row)
{
    const QModelIndex index = model()->index(row, 0);
    setCurrentIndex(index);
    scrollTo(index, PositionAtCenter);
}

std::set<int> ThumbView::visiblePages() const
{
    std::set<int> result;
    const QSize grid = gridSize();
    if (grid.width() <= 0)
        return result;

    const int cols = std::max(1, viewport()->width() / grid.width());
    const int top = std::max(0, verticalOffset() / grid.height() - 1);
    const int bottom = (verticalOffset() + viewport()->height()) / grid.height() + 1;

    for (int p = top * cols;
         p <= std::min(m_pages - 1, (bottom + 1) * cols - 1); ++p) {
        result.insert(p);
    }
    return result;
}

int ThumbView::columns() const
{
    return std::max(1, viewport()->width() / gridSize().width());
}

void ThumbView::kick()
{
    m_debounce.start();
}

void ThumbView::scrollContentsBy(int dx, int dy)
{
    QListView::scrollContentsBy(dx, dy);
    m_debounce.start();
}

void ThumbView::resizeEvent(QResizeEvent *event)
{
    QListView::resizeEvent(event);
    m_debounce.start();
}

void ThumbView::keyReleaseEvent(QKeyEvent *event)
{
    event->accept();
}

void ThumbView::keyPressEvent(QKeyEvent *event)
{
    const int key = event->key();
    const int current = currentIndex().row();
    const int cols = columns();

    auto move = [&](int delta) {
        selectRow(std::max(0, std::min(m_pages - 1, current + delta)));
    };

    switch (key) {
    case Qt::Key_Left:
    case Qt::Key_H:
        move(-1);
        break;
    case Qt::Key_Right:
    case Qt::Key_L:
        move(1);
        break;
    case Qt::Key_Up:
    case Qt::Key_K:
        move(-cols);
        break;
    case Qt::Key_Down:
    case Qt::Key_J:
        move(cols);
        break;
    case Qt::Key_PageUp:
        move(-cols * 3);
        break;
    case Qt::Key_PageDown:
        move(cols * 3);
        break;
    case Qt::Key_Home:
        selectRow(0);
        break;
    case Qt::Key_End:
        selectRow(m_pages - 1);
        break;
    case Qt::Key_G:
        selectRow((event->modifiers() & Qt::ShiftModifier) ? m_pages - 1 : 0);
        break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
        emit jump(current + 1);
        break;
    case Qt::Key_Escape:
    case Qt::Key_Q:
        emit closeRequested();
        break;
    default:
        event->accept();
        break;
    }
}

void ThumbView::notifyVisible()
{
    auto *model = qobject_cast<ThumbModel *>(this->model());
    if (!model)
        return;

    const auto visible = visiblePages();
    model->worker()->setVisible(visible);

    for (int page : visible) {
        if (!model->has(page))
            model->worker()->request(page);
    }
}

} // namespace shelf
