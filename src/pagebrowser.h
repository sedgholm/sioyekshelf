// Copyright (C) 2024-2026 Jelte Kruisberg
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QAbstractListModel>
#include <QListView>
#include <QStyledItemDelegate>
#include <QThread>
#include <QMutex>
#include <QWaitCondition>
#include <QTimer>
#include <QPointer>
#include <QImage>
#include <QPixmap>

#include <atomic>
#include <list>
#include <map>
#include <set>
#include <vector>

struct fz_context;
struct fz_document;

namespace shelf {

// RenderWorker: one thread, one MuPDF context and document.
// Newest request first so fast scrolling skips stale pages.
class RenderWorker : public QThread
{
    Q_OBJECT

public:
    RenderWorker(QString path, int width, QString cacheDir);

    std::atomic<int> rendered{0};
    std::atomic<int> diskHits{0};

    void request(int page);
    void setVisible(const std::set<int> &visible);
    void stop();

signals:
    void ready(int page, QImage image);

protected:
    void run() override;

private:
    QString m_path;
    int m_width;
    QString m_cacheDir;

    QMutex m_mutex;
    QWaitCondition m_cond;
    std::vector<int> m_stack;
    std::set<int> m_wanted;
    int m_inflight = -1;
    bool m_stop = false;
};

// ThumbModel: lazy-loading page thumbnail cache
class ThumbModel : public QAbstractListModel
{
    Q_OBJECT

public:
    ThumbModel(int pages, RenderWorker *worker, qint64 maxBytes);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;

    bool has(int page) const;
    RenderWorker *worker() const;
    int cached() const;

private slots:
    void onReady(int page, QImage image);

private:
    void touch(int page) const;

    int m_pages;
    RenderWorker *m_worker;
    qint64 m_maxBytes;
    qint64 m_cacheBytes = 0;

    mutable std::map<int, QPixmap> m_cache;
    mutable std::list<int> m_lru;
    std::set<int> m_failed;
};

// ThumbDelegate: draws one page tile
class ThumbDelegate : public QStyledItemDelegate
{
public:
    ThumbDelegate(QListView *view, int currentPage);

    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;

private:
    QListView *m_view;
    int m_currentPage;
};

// ThumbView: grid of page thumbnails with keyboard navigation
class ThumbView : public QListView
{
    Q_OBJECT

public:
    ThumbView(QWidget *parent, int pages, int currentPage,
              int tileWidth, double aspect);

    void selectRow(int row);
    std::set<int> visiblePages() const;
    int columns() const;
    void kick();

signals:
    void jump(int pageOneBased);
    void closeRequested();

protected:
    void scrollContentsBy(int dx, int dy) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private slots:
    void notifyVisible();

private:
    int m_pages;
    int m_current = 0;
    QTimer m_debounce;
};

} // namespace shelf
