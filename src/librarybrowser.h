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
#include <QLabel>
#include <QLineEdit>
#include <QDateTime>

#include <atomic>
#include <list>
#include <map>
#include <set>
#include <vector>

struct fz_context;

namespace shelf {

// CoverWorker: one thread, newest request first, disk cache
class CoverWorker : public QThread
{
    Q_OBJECT

public:
    CoverWorker(int width, QString cacheDir);

    std::atomic<int> extracted{0};
    std::atomic<int> diskHits{0};
    std::atomic<int> failed{0};

    void request(int id, const QString &path);
    void setVisible(const std::set<int> &visible);
    void stop();

signals:
    void ready(int id, QImage image, bool ok);

protected:
    void run() override;

private:
    int m_width;
    QString m_cacheDir;

    QMutex m_mutex;
    QWaitCondition m_cond;
    std::vector<int> m_stack;
    std::set<int> m_wanted;
    std::map<int, QString> m_paths;
    int m_inflight = -1;
    bool m_stop = false;
};

// LibraryModel: directory listing and cover cache
struct LibraryEntry
{
    QString path;
    QString name;
    bool isDir = false;
    qint64 size = 0;
    QDateTime mtime;
};

class LibraryModel : public QAbstractListModel
{
    Q_OBJECT

public:
    enum Roles {
        IsDirRole = Qt::UserRole,
        FailedRole,
        PathRole,
        ExtRole
    };

    LibraryModel(const QString &dir, CoverWorker *worker, bool sortByDate);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;

    void setFilter(const QString &filter);
    int idAt(int row) const;
    const LibraryEntry &entryAt(int row) const;
    int rowOfName(const QString &name) const;
    CoverWorker *worker() const;
    int dirCount() const;
    int fileCount() const;
    const QString &dir() const;
    const QString &filter() const;
    int shownCount() const;

private slots:
    void onReady(int id, QImage image, bool ok);

private:
    void rebuild();
    void touch(int id) const;

    QString m_dir;
    QString m_filter;
    CoverWorker *m_worker;
    bool m_sortByDate;

    std::vector<LibraryEntry> m_all;
    std::vector<int> m_shown;

    mutable std::map<int, QPixmap> m_cache;
    mutable std::list<int> m_lru;
    qint64 m_cacheBytes = 0;
    std::set<int> m_failed;
};

// LibraryDelegate: draws folder icons and book covers
class LibraryDelegate : public QStyledItemDelegate
{
public:
    LibraryDelegate(QListView *view, int tile, QString currentDoc);

    QSize sizeHint(const QStyleOptionViewItem &option,
                   const QModelIndex &index) const override;
    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;

private:
    QListView *m_view;
    int m_tile;
    QString m_currentDoc;
};

// LibraryView: grid with keyboard navigation
class LibraryView : public QListView
{
    Q_OBJECT

public:
    explicit LibraryView(QWidget *parent, int tile, QString upKey);

    void selectRow(int row);
    void kick();
    int columns() const;

signals:
    void activated(int row, bool newWindow);
    void upRequested();
    void searchRequested();
    void sortToggled();
    void closeRequested();

protected:
    void scrollContentsBy(int dx, int dy) override;
    void resizeEvent(QResizeEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private slots:
    void notifyVisible();

private:
    QTimer m_debounce;
    int m_upKeyCode = Qt::Key_Backspace;
};

// LibraryOverlay: full widget with header, search, and view
class LibraryOverlay : public QWidget
{
    Q_OBJECT

public:
    LibraryOverlay(QWidget *host, int tile, QString currentDoc,
                   QString startDir, QString cacheDir, QString upKey);
    ~LibraryOverlay() override;

    void focusView();

signals:
    void openFile(QString path, bool newWindow);
    void closeRequested();

protected:
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;
    bool eventFilter(QObject *obj, QEvent *event) override;

private:
    void showDir(QString dir, QString selectName, bool keepFilter = false);
    void releaseWorker();
    void updateHeader();
    void goUp();
    void onActivated(int row, bool newWindow);

    int m_tile;
    QString m_currentDoc;
    QString m_cacheDir;
    bool m_sortByDate = false;

    QLabel *m_pathLabel;
    QLabel *m_hintLabel;
    QLineEdit *m_search;
    LibraryView *m_view;

    LibraryModel *m_model = nullptr;
    CoverWorker *m_worker = nullptr;
    LibraryDelegate *m_delegate = nullptr;
};

} // namespace shelf
