// Copyright (C) 2024-2026 Jelte Kruisberg
// SPDX-License-Identifier: GPL-3.0-or-later

#include "librarybrowser.h"
#include "mupdf.h"
#include "config.h"

#include <QPainter>
#include <QKeyEvent>
#include <QKeySequence>
#include <QDir>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QCollator>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QScrollBar>
#include <QLoggingCategory>

extern "C" {
#include <mupdf/fitz.h>
}

#include <algorithm>

Q_LOGGING_CATEGORY(lcShelfLib, "sioyekshelf.library")

namespace shelf {

static constexpr int kPad = 10;
static constexpr int kLibLabelHeight = 40;
static const QStringList kBookExtensions = {
    "pdf", "epub", "mobi", "fb2", "cbz", "xps", "oxps"
};

static qint64 pixmapBytes(const QPixmap &pixmap)
{
    return qint64(pixmap.width()) * pixmap.height() * 4;
}

// CoverWorker
CoverWorker::CoverWorker(int width, QString cacheDir)
    : m_width(width)
    , m_cacheDir(std::move(cacheDir))
{
}

void CoverWorker::request(int id, const QString &path)
{
    QMutexLocker lock(&m_mutex);
    if (m_wanted.count(id))
        return;
    m_wanted.insert(id);
    m_paths[id] = path;
    m_stack.push_back(id);
    m_cond.wakeOne();
}

void CoverWorker::setVisible(const std::set<int> &visible)
{
    QMutexLocker lock(&m_mutex);

    std::vector<int> keep;
    for (int id : m_stack) {
        if (visible.count(id))
            keep.push_back(id);
    }
    m_stack.swap(keep);

    std::set<int> wanted;
    std::map<int, QString> paths;
    for (int id : m_wanted) {
        if (visible.count(id) || id == m_inflight) {
            wanted.insert(id);
            auto it = m_paths.find(id);
            if (it != m_paths.end())
                paths.emplace(it->first, it->second);
        }
    }
    m_wanted.swap(wanted);
    m_paths.swap(paths);
}

void CoverWorker::stop()
{
    QMutexLocker lock(&m_mutex);
    m_stop = true;
    m_cond.wakeOne();
}

void CoverWorker::run()
{
    fz_context *ctx = fz_new_context(nullptr, nullptr, SIOYEK_SHELF_RENDER_STORE);
    if (!ctx)
        return;
    installDocumentOpenGuard(ctx);

    int registered = 0;
    fz_try(ctx) {
        fz_register_document_handlers(ctx);
        registered = 1;
    }
    fz_catch(ctx) {
        registered = 0;
    }

    QDir().mkpath(m_cacheDir);

    while (registered) {
        int id;
        QString path;
        {
            QMutexLocker lock(&m_mutex);
            while (m_stack.empty() && !m_stop)
                m_cond.wait(&m_mutex);
            if (m_stop)
                break;
            id = m_stack.back();
            m_stack.pop_back();
            m_inflight = id;
            path = m_paths[id];
        }

        const QFileInfo fi(path);
        const QString key = QCryptographicHash::hash(
            (fi.absoluteFilePath() + '|'
             + QString::number(fi.size()) + '|'
             + QString::number(fi.lastModified().toMSecsSinceEpoch()) + '|'
             + QString::number(m_width)).toUtf8(),
            QCryptographicHash::Sha1).toHex().left(20);

        const QString pngPath = m_cacheDir + '/' + key + ".png";
        const QString failPath = m_cacheDir + '/' + key + ".fail";

        QImage img;
        bool ok = false;

        if (QFileInfo::exists(failPath)) {
            ok = false;
            ++diskHits;
        } else if (QFileInfo::exists(pngPath) && img.load(pngPath)) {
            ok = true;
            ++diskHits;
        } else if (extractCover(ctx, path, m_width, img)) {
            ok = true;
            ++extracted;
            img.save(pngPath, "PNG", 80);
        } else {
            QFile file(failPath);
            if (file.open(QIODevice::WriteOnly))
                file.close();
            ++failed;
        }

        {
            QMutexLocker lock(&m_mutex);
            m_inflight = -1;
            m_wanted.erase(id);
            m_paths.erase(id);
        }

        emit ready(id, ok ? img : QImage(), ok);
    }

    fz_drop_context(ctx);
}

// LibraryModel
LibraryModel::LibraryModel(const QString &dir, CoverWorker *worker, bool sortByDate)
    : m_dir(dir)
    , m_worker(worker)
    , m_sortByDate(sortByDate)
{
    QDir d(dir);
    d.setFilter(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot | QDir::Readable);

    for (const QFileInfo &fi : d.entryInfoList()) {
        if (fi.fileName().startsWith('.'))
            continue;
        if (!fi.isDir() && !kBookExtensions.contains(fi.suffix().toLower()))
            continue;
        m_all.push_back({fi.absoluteFilePath(), fi.fileName(),
                         fi.isDir(), fi.size(), fi.lastModified()});
    }

    QCollator collator;
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);

    std::stable_sort(m_all.begin(), m_all.end(),
                     [&](const LibraryEntry &a, const LibraryEntry &b) {
        if (a.isDir != b.isDir)
            return a.isDir;
        if (m_sortByDate && !a.isDir)
            return a.mtime > b.mtime;
        return collator.compare(a.name, b.name) < 0;
    });

    rebuild();

    connect(worker, &CoverWorker::ready,
            this, &LibraryModel::onReady, Qt::QueuedConnection);
}

int LibraryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_shown.size());
}

QVariant LibraryModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};

    const int id = m_shown[index.row()];
    const LibraryEntry &entry = m_all[id];

    switch (role) {
    case Qt::DisplayRole:
        return entry.isDir ? entry.name
                           : QFileInfo(entry.name).completeBaseName();
    case IsDirRole:
        return entry.isDir;
    case PathRole:
        return entry.path;
    case ExtRole:
        return QFileInfo(entry.name).suffix().toUpper();
    case FailedRole:
        return m_failed.count(id) > 0;
    case Qt::DecorationRole: {
        if (entry.isDir)
            return {};
        auto it = m_cache.find(id);
        if (it != m_cache.end()) {
            touch(id);
            return it->second;
        }
        if (!m_failed.count(id))
            m_worker->request(id, entry.path);
        return {};
    }
    }
    return {};
}

void LibraryModel::setFilter(const QString &filter)
{
    beginResetModel();
    m_filter = filter.trimmed();
    rebuild();
    endResetModel();
}

int LibraryModel::idAt(int row) const
{
    return m_shown[row];
}

const LibraryEntry &LibraryModel::entryAt(int row) const
{
    return m_all[m_shown[row]];
}

int LibraryModel::rowOfName(const QString &name) const
{
    for (int r = 0; r < static_cast<int>(m_shown.size()); ++r) {
        if (m_all[m_shown[r]].name == name)
            return r;
    }
    return -1;
}

CoverWorker *LibraryModel::worker() const
{
    return m_worker;
}

int LibraryModel::dirCount() const
{
    int count = 0;
    for (const auto &entry : m_all)
        count += entry.isDir;
    return count;
}

int LibraryModel::fileCount() const
{
    return static_cast<int>(m_all.size()) - dirCount();
}

const QString &LibraryModel::dir() const
{
    return m_dir;
}

const QString &LibraryModel::filter() const
{
    return m_filter;
}

int LibraryModel::shownCount() const
{
    return static_cast<int>(m_shown.size());
}

void LibraryModel::onReady(int id, QImage image, bool ok)
{
    if (ok && !image.isNull()) {
        QPixmap pixmap = QPixmap::fromImage(image);
        auto existing = m_cache.find(id);
        if (existing != m_cache.end()) {
            m_cacheBytes -= pixmapBytes(existing->second);
            existing->second = pixmap;
        } else {
            m_cache.emplace(id, pixmap);
        }
        m_cacheBytes += pixmapBytes(pixmap);
        touch(id);
    } else {
        m_failed.insert(id);
    }

    while (m_cacheBytes > SIOYEK_SHELF_COVER_CACHE_BYTES && m_lru.size() > 1) {
        const int old = m_lru.front();
        m_lru.pop_front();
        auto it = m_cache.find(old);
        if (it != m_cache.end()) {
            m_cacheBytes -= pixmapBytes(it->second);
            m_cache.erase(it);
        }
    }

    for (int r = 0; r < static_cast<int>(m_shown.size()); ++r) {
        if (m_shown[r] == id) {
            emit dataChanged(index(r), index(r));
            break;
        }
    }
}

void LibraryModel::rebuild()
{
    m_shown.clear();
    const QStringList words = m_filter.toLower().split(' ', Qt::SkipEmptyParts);

    for (int i = 0; i < static_cast<int>(m_all.size()); ++i) {
        bool matchAll = true;
        const QString lower = m_all[i].name.toLower();
        for (const QString &word : words) {
            if (!lower.contains(word)) {
                matchAll = false;
                break;
            }
        }
        if (matchAll)
            m_shown.push_back(i);
    }
}

void LibraryModel::touch(int id) const
{
    m_lru.remove(id);
    m_lru.push_back(id);
}

// LibraryDelegate
LibraryDelegate::LibraryDelegate(QListView *view, int tile, QString currentDoc)
    : QStyledItemDelegate(view)
    , m_view(view)
    , m_tile(tile)
    , m_currentDoc(std::move(currentDoc))
{
}

QSize LibraryDelegate::sizeHint(const QStyleOptionViewItem &,
                                const QModelIndex &) const
{
    return m_view->gridSize();
}

void LibraryDelegate::paint(QPainter *painter,
                            const QStyleOptionViewItem &option,
                            const QModelIndex &index) const
{
	// NOTE: hard-coded colors. maybe replace with a configurable palette later
    painter->save();
    painter->setRenderHint(QPainter::SmoothPixmapTransform);
    painter->setRenderHint(QPainter::Antialiasing);

    const QRect rect = option.rect.adjusted(kPad / 2, kPad / 2,
                                            -kPad / 2, -kPad / 2);
    const bool selected = option.state & QStyle::State_Selected;

    if (selected)
        painter->fillRect(option.rect, QColor(70, 120, 220, 90));

    const QRect area(rect.x(), rect.y(), rect.width(),
                     rect.height() - kLibLabelHeight);
    const bool isDir = index.data(LibraryModel::IsDirRole).toBool();
    const QString path = index.data(LibraryModel::PathRole).toString();
    const bool isCurrent = !isDir && path == m_currentDoc;

    QRect box = area.adjusted(6, 4, -6, -2);

    if (isDir) {
        const QRect folder = box.adjusted(8, box.height() / 5,
                                          -8, -box.height() / 5);
        painter->setPen(Qt::NoPen);
        painter->setBrush(QColor(200, 150, 60));
        painter->drawRoundedRect(QRect(folder.x(), folder.y() - 10,
                                       folder.width() / 2, 16), 4, 4);
        painter->setBrush(QColor(230, 180, 80));
        painter->drawRoundedRect(folder, 6, 6);
    } else {
        const QPixmap pixmap = index.data(Qt::DecorationRole).value<QPixmap>();

        if (!pixmap.isNull()) {
            const qreal dpr = painter->device()->devicePixelRatioF();
            QPixmap scaled = pixmap.scaled(
                box.size() * dpr,
                Qt::KeepAspectRatio, Qt::SmoothTransformation);
            scaled.setDevicePixelRatio(dpr);
            const QSize logical = scaled.size() / scaled.devicePixelRatio();
            box = QRect(box.x() + (box.width() - logical.width()) / 2,
                        box.bottom() - logical.height() + 1,
                        logical.width(), logical.height());
            painter->drawPixmap(box, scaled);
        } else if (index.data(LibraryModel::FailedRole).toBool()) {
            const QString ext = index.data(LibraryModel::ExtRole).toString();
            const int hue = qHash(ext) % 360;
            painter->fillRect(box.adjusted(10, 0, -10, 0),
                              QColor::fromHsv(hue, 110, 120));
            QFont font = option.font;
            font.setBold(true);
            font.setPointSizeF(font.pointSizeF() * 1.6);
            painter->setFont(font);
            painter->setPen(QColor(255, 255, 255, 220));
            painter->drawText(box, Qt::AlignCenter, ext);
            box = box.adjusted(10, 0, -10, 0);
        } else {
            box = box.adjusted(10, 0, -10, 0);
            painter->fillRect(box, QColor(235, 235, 235, 35));
        }

        painter->setPen(QPen(isCurrent ? QColor(255, 170, 0)
                                       : QColor(120, 120, 120, 170),
                             isCurrent ? 3 : 1));
        painter->setBrush(Qt::NoBrush);
        painter->drawRect(box.adjusted(0, 0, -1, -1));
    }

    painter->setPen(isCurrent ? QColor(255, 170, 0) : QColor(225, 225, 225));
    QFont font = option.font;
    font.setBold(isCurrent);
    font.setPointSizeF(std::max(7.0, font.pointSizeF() * 0.9));
    painter->setFont(font);

    const QRect label(rect.x() + 2, rect.bottom() - kLibLabelHeight + 4,
                      rect.width() - 4, kLibLabelHeight - 4);
    painter->drawText(label,
                      Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap,
                      QFontMetrics(font).elidedText(
                          index.data(Qt::DisplayRole).toString(),
                          Qt::ElideMiddle, label.width() * 2 - 14));

    painter->restore();
}

// LibraryView
LibraryView::LibraryView(QWidget *parent, int tile, QString upKey)
    : QListView(parent)
{
    const QKeySequence seq(upKey);
    if (!seq.isEmpty())
        m_upKeyCode = seq[0].key();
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
    setGridSize(QSize(tile + kPad * 2,
                      static_cast<int>(tile * 1.5) + kLibLabelHeight + kPad * 2));

    m_debounce.setSingleShot(true);
    m_debounce.setInterval(40);

    connect(&m_debounce, &QTimer::timeout, this, &LibraryView::notifyVisible);
    connect(this, &QListView::doubleClicked, this,
            [this](const QModelIndex &index) { emit activated(index.row(), false); });
}

void LibraryView::selectRow(int row)
{
    if (row < 0 || !model() || row >= model()->rowCount())
        return;
    const QModelIndex index = model()->index(row, 0);
    setCurrentIndex(index);
    scrollTo(index, PositionAtCenter);
}

void LibraryView::kick()
{
    m_debounce.start();
}

int LibraryView::columns() const
{
    return std::max(1, viewport()->width() / gridSize().width());
}

void LibraryView::scrollContentsBy(int dx, int dy)
{
    QListView::scrollContentsBy(dx, dy);
    m_debounce.start();
}

void LibraryView::resizeEvent(QResizeEvent *event)
{
    QListView::resizeEvent(event);
    m_debounce.start();
}

void LibraryView::keyReleaseEvent(QKeyEvent *event)
{
    event->accept();
}

void LibraryView::keyPressEvent(QKeyEvent *event)
{
    const int count = model() ? model()->rowCount() : 0;
    const int current = currentIndex().row();
    const int cols = columns();

    auto move = [&](int delta) {
        if (count)
            selectRow(std::max(0, std::min(count - 1,
                                           (current < 0 ? 0 : current) + delta)));
    };

    if (!(event->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier))
        && event->key() == m_upKeyCode) {
        emit upRequested();
        event->accept();
        return;
    }

    switch (event->key()) {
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
        selectRow(count - 1);
        break;
    case Qt::Key_G:
        selectRow((event->modifiers() & Qt::ShiftModifier) ? count - 1 : 0);
        break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (current >= 0)
            emit activated(current, event->modifiers() & Qt::ShiftModifier);
        break;
    case Qt::Key_Slash:
        emit searchRequested();
        break;
    case Qt::Key_S:
        emit sortToggled();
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

void LibraryView::notifyVisible()
{
    auto *model = qobject_cast<LibraryModel *>(this->model());
    if (!model)
        return;

    const QSize grid = gridSize();
    const int cols = columns();
    const int rows = model->rowCount();
    const int top = std::max(0, verticalOffset() / grid.height() - 1);
    const int bottom = (verticalOffset() + viewport()->height()) / grid.height() + 1;

    std::set<int> ids;
    for (int r = top * cols;
         r <= std::min(rows - 1, (bottom + 1) * cols - 1); ++r) {
        ids.insert(model->idAt(r));
    }

    model->worker()->setVisible(ids);
    viewport()->update();
}

// LibraryOverlay
LibraryOverlay::LibraryOverlay(QWidget *host, int tile, QString currentDoc,
                               QString startDir, QString cacheDir, QString upKey)
    : QWidget(host)
    , m_tile(tile)
    , m_currentDoc(std::move(currentDoc))
    , m_cacheDir(std::move(cacheDir))
{
    setStyleSheet("background:#202124;");

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *bar = new QWidget(this);
    auto *hbox = new QHBoxLayout(bar);
    hbox->setContentsMargins(14, 8, 14, 8);

    m_pathLabel = new QLabel(bar);
    m_pathLabel->setStyleSheet("color:#e8e8e8;font-weight:bold;");

    m_hintLabel = new QLabel(bar);
    m_hintLabel->setStyleSheet("color:#8a8f98;");
    m_hintLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

    hbox->addWidget(m_pathLabel, 1);
    hbox->addWidget(m_hintLabel, 0);

    m_search = new QLineEdit(this);
    m_search->setPlaceholderText("search this folder [Enter keeps filter, Esc clears]");
    m_search->setStyleSheet(
        "background:#2d2f33;color:#eee;border:1px solid #555;"
        "padding:4px;margin:0 14px 6px 14px;");
    m_search->hide();

    m_view = new LibraryView(this, tile, std::move(upKey));
    m_delegate = new LibraryDelegate(m_view, m_tile, m_currentDoc);
    m_view->setItemDelegate(m_delegate);

    layout->addWidget(bar);
    layout->addWidget(m_search);
    layout->addWidget(m_view, 1);

    connect(m_view, &LibraryView::activated,
            this, &LibraryOverlay::onActivated);
    connect(m_view, &LibraryView::upRequested,
            this, [this] { goUp(); });
    connect(m_view, &LibraryView::closeRequested, this, [this] {
        if (m_model && !m_model->filter().isEmpty()) {
            m_search->clear();
            m_view->kick();
            return;
        }
        emit closeRequested();
    });
    connect(m_view, &LibraryView::searchRequested, this, [this] {
        m_search->show();
        m_search->setFocus();
        m_search->selectAll();
    });
    connect(m_view, &LibraryView::sortToggled, this, [this] {
        m_sortByDate = !m_sortByDate;
        showDir(m_model->dir(), QString(), true);
    });
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString &text) {
        if (m_model) {
            m_model->setFilter(text);
            updateHeader();
            m_view->selectRow(0);
            m_view->kick();
        }
    });
    connect(m_search, &QLineEdit::returnPressed, this, [this] {
        m_search->hide();
        m_view->setFocus();
    });

    m_search->installEventFilter(this);

    showDir(startDir,
            m_currentDoc.isEmpty() ? QString() : QFileInfo(m_currentDoc).fileName());
}

LibraryOverlay::~LibraryOverlay()
{
    m_view->setModel(nullptr);

    delete m_model;
    m_model = nullptr;

    releaseWorker();
    m_delegate = nullptr;
}

void LibraryOverlay::releaseWorker()
{
    if (!m_worker)
        return;

    CoverWorker *worker = m_worker;
    m_worker = nullptr;
    worker->stop();
    if (worker->wait(250)) {
        delete worker;
        return;
    }
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    if (worker->isFinished())
        worker->deleteLater();
}

void LibraryOverlay::focusView()
{
    m_view->setFocus();
}

void LibraryOverlay::keyPressEvent(QKeyEvent *event)
{
    event->accept();
}

void LibraryOverlay::keyReleaseEvent(QKeyEvent *event)
{
    event->accept();
}

bool LibraryOverlay::eventFilter(QObject *obj, QEvent *event)
{
    if (obj == m_search && event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->key() == Qt::Key_Escape) {
            m_search->clear();
            m_search->hide();
            m_view->setFocus();
            return true;
        }
    }
    return QWidget::eventFilter(obj, event);
}

void LibraryOverlay::showDir(QString dir, QString selectName, bool keepFilter)
{
    const QString keptFilter = keepFilter ? m_search->text() : QString();

    m_view->setModel(nullptr);

    delete m_model;
    m_model = nullptr;

    if (m_worker) {
        qCDebug(lcShelfLib) << "leaving folder: covers extracted"
                             << m_worker->extracted.load()
                             << "disk hits" << m_worker->diskHits.load()
                             << "failed" << m_worker->failed.load();
    }
    releaseWorker();

    m_worker = new CoverWorker(static_cast<int>(m_tile * devicePixelRatioF()),
                               m_cacheDir);
    m_model = new LibraryModel(dir, m_worker, m_sortByDate);

    if (!keptFilter.isEmpty())
        m_model->setFilter(keptFilter);

    m_view->setModel(m_model);
    m_worker->start();

    m_search->blockSignals(true);
    m_search->setText(keptFilter);
    m_search->blockSignals(false);
    m_search->hide();

    updateHeader();

    int row = selectName.isEmpty() ? -1 : m_model->rowOfName(selectName);
    m_view->selectRow(row >= 0 ? row : 0);
    m_view->setFocus();
    m_view->kick();

    qCDebug(lcShelfLib)<< m_model->dirCount() << "folders" << m_model->fileCount() << "files";
}

void LibraryOverlay::updateHeader()
{
    m_pathLabel->setText(
        m_model->dir()
        + (m_model->filter().isEmpty()
               ? QStringLiteral("    %1 folders, %2 files")
                     .arg(m_model->dirCount())
                     .arg(m_model->fileCount())
               : QStringLiteral("    filter \"%1\": %2 shown (Esc clears)")
                     .arg(m_model->filter())
                     .arg(m_model->shownCount())));

    m_hintLabel->setText(
        QStringLiteral("/ search   s sort: %1   Backspace up   "
                       "Enter open   Shift+Enter new window   Esc close")
            .arg(m_sortByDate ? "newest" : "name"));
}

void LibraryOverlay::goUp()
{
    const QString current = m_model->dir();
    QDir dir(current);
    if (!dir.cdUp())
        return;
    showDir(dir.absolutePath(), QFileInfo(current).fileName());
}

void LibraryOverlay::onActivated(int row, bool newWindow)
{
    if (row < 0 || row >= m_model->rowCount())
        return;

    const LibraryEntry &entry = m_model->entryAt(row);
    if (entry.isDir)
        showDir(entry.path, QString());
    else
        emit openFile(entry.path, newWindow);
}

} // namespace shelf
