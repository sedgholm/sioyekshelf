// SioyekShelfPlugin
//
// Copyright (C) 2024-2026 Jelte Kruisberg
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Reference: https://github.com/ahrm/sioyek

#include "config.h"
#include "mupdf.h"
#include "pagebrowser.h"
#include "librarybrowser.h"

#include <QGenericPlugin>
#include <QApplication>
#include <QJsonObject>
#include <QMetaObject>
#include <QProcess>
#include <QDir>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QStandardPaths>
#include <QLineEdit>
#include <QTextEdit>
#include <QPlainTextEdit>
#include <QAbstractSpinBox>
#include <QComboBox>
#include <QKeyEvent>
#include <QPointer>
#include <QTimer>
#include <QLabel>
#include <QToolTip>
#include <QLoggingCategory>

Q_LOGGING_CATEGORY(lcShelf, "sioyekshelf")

using namespace shelf;

// Injector: app-level key filter and overlay lifecycle
class Injector : public QObject
{
    Q_OBJECT

public:
    Injector()
    {
        m_pageKey = SIOYEK_SHELF_PAGE_KEY;
        m_libraryKey = SIOYEK_SHELF_LIBRARY_KEY;
        m_upKey = SIOYEK_SHELF_UP_KEY;

        qCDebug(lcShelf) << "loaded, page key" << m_pageKey
                         << "library key" << m_libraryKey
                         << "up key" << m_upKey;

        qApp->installEventFilter(this);

        connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
            closePageOverlay();
            closeLibrary();
        });
    }

    ~Injector() override
    {
        closePageOverlay();
        closeLibrary();
    }

    bool eventFilter(QObject *obj, QEvent *event) override
    {
        if (event->type() == QEvent::Resize && obj == m_host) {
            if (m_pageView)
                m_pageView->setGeometry(m_host->rect());
            if (m_library)
                m_library->setGeometry(m_host->rect());
            return false;
        }

        if (event->type() != QEvent::KeyPress || m_pageView || m_library)
            return false;

        auto *keyEvent = static_cast<QKeyEvent *>(event);
        if (keyEvent->isAutoRepeat())
            return false;
        if (keyEvent->modifiers()
            & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) {
            return false;
        }

        const bool wantPages = keyEvent->text() == m_pageKey;
        const bool wantLibrary = keyEvent->text() == m_libraryKey;

        if (!wantPages && !wantLibrary)
            return false;

        // Do not hijack typing in sioyek's command/search boxes or dialogs
        QWidget *focused = QApplication::focusWidget();
        if (isEditableWidget(focused))
            return false;
        QWidget *window = focused ? focused->window()
                                  : QApplication::activeWindow();
        if (!isHostWidget(window))
            return false;

        return wantPages ? openPageOverlay() : openLibrary();
    }

private:
    static bool isEditableWidget(QWidget *widget)
    {
        if (!widget)
            return false;
        if (qobject_cast<QLineEdit *>(widget)
            || qobject_cast<QTextEdit *>(widget)
            || qobject_cast<QPlainTextEdit *>(widget)
            || qobject_cast<QAbstractSpinBox *>(widget)) {
            return true;
        }
        auto *combo = qobject_cast<QComboBox *>(widget);
        return combo && combo->isEditable();
    }

    static bool isHostWidget(QWidget *widget)
    {
        if (!widget)
            return false;
        if (QLatin1String(widget->metaObject()->className())
            == QLatin1String("MainWidget")) {
            return true;
        }
        return widget->metaObject()->indexOfMethod("get_json_state()") != -1;
    }

    // Short message over the sioyek window, gone after a few seconds
    void showNotice(const QString &text)
    {
        auto *label = new QLabel(text, m_host);
        label->setPalette(QToolTip::palette());
        label->setAutoFillBackground(true);
        label->setMargin(8);
        label->adjustSize();
        label->move(12, 12);
        label->show();
        label->raise();
        QTimer::singleShot(4000, label, &QObject::deleteLater);
    }

    static QString macroArg(QString value)
    {
        value.replace('\\', "\\\\");
        value.replace('\'', "\\'");
        return value;
    }

    // Invokes a macro command on the host. Returns whether the host API call
    // itself was available//invoked not whether the command had an effect.
    static bool runMacro(QWidget *host, const QString &macro)
    {
        if (!host
            || host->metaObject()->indexOfMethod(
                   "execute_macro_sync(QString)") < 0) {
            return false;
        }
				qCDebug(lcShelf).noquote() << macro;
        QString result;
        return QMetaObject::invokeMethod(
            host, "execute_macro_sync", Qt::DirectConnection,
            Q_RETURN_ARG(QString, result), Q_ARG(QString, macro));
    }

    QWidget *findHost()
    {
        if (isHostWidget(QApplication::activeWindow()))
            return QApplication::activeWindow();
        if (QWidget *focused = QApplication::focusWidget()) {
            if (isHostWidget(focused->window()))
                return focused->window();
        }
        for (QWidget *widget : QApplication::topLevelWidgets()) {
            if (isHostWidget(widget))
                return widget;
        }
        return nullptr;
    }

    QString cacheRoot()
    {
        return QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation)
               + "/sioyekshelf";
    }

    QStringList instanceArgs()
    {
        QStringList args;
        const QStringList appArgs = QCoreApplication::arguments();
        for (int i = 0; i < appArgs.size(); ++i) {
            if (appArgs[i] == "--instance-name") {
                if (i + 1 < appArgs.size())
                    args << appArgs[i] << appArgs[i + 1];
                break;
            }
            if (appArgs[i].startsWith("--instance-name=")) {
                args << appArgs[i];
                break;
            }
        }
        return args;
    }

    // ---- library ----
    bool openLibrary()
    {
        m_host = findHost();
        if (!m_host)
            return false;

        QJsonObject state;
        const bool haveState = QMetaObject::invokeMethod(
            m_host, "get_json_state", Qt::DirectConnection,
            Q_RETURN_ARG(QJsonObject, state));

        const QString doc =
            haveState ? state["document_path"].toString() : QString();
        m_windowId = haveState ? state.value("window_id").toInt(-1) : -1;
        QString startDir = doc.isEmpty() ? QDir::homePath()
                                         : QFileInfo(doc).absolutePath();

        m_library = new LibraryOverlay(m_host, m_libraryTile, doc,
                                       startDir, cacheRoot() + "/covers",
                                       m_upKey);

        connect(m_library, &LibraryOverlay::openFile, this,
                [this](const QString &path, bool newWindow) {
                    if (m_library)
                        m_library->hide();
                    openFile(path, newWindow);
                    closeLibrarySoon();
                });
        connect(m_library, &LibraryOverlay::closeRequested, this,
                [this] { closeLibrarySoon(); });

        m_prevFocus = QApplication::focusWidget();
        m_host->installEventFilter(this);
        m_library->setGeometry(m_host->rect());
        m_library->show();
        m_library->raise();
        m_library->focusView();
        return true;
    }

    void closeLibrarySoon()
    {
        QTimer::singleShot(0, this, [this] { closeLibrary(); });
    }

    void closeLibrary()
    {
        if (!m_library)
            return;

        qCDebug(lcShelf) << "closing library";

        if (m_host)
            m_host->removeEventFilter(this);

        m_library->hide();
        delete m_library.data();
        m_library = nullptr;

        if (m_prevFocus)
            m_prevFocus->setFocus();
        else if (m_host)
            m_host->setFocus();
    }

    void openFile(const QString &path, bool newWindow)
    {
        if (!newWindow && m_host
            && runMacro(m_host,
                        QStringLiteral("open_document('%1')")
                            .arg(macroArg(path)))) {
            return;
        }

        QStringList args = instanceArgs();
        if (newWindow) {
            args << "--new-window";
        } else {
            if (m_windowId >= 0)
                args << "--window-id" << QString::number(m_windowId);
            args << "--reuse-window";
        }
        args << "--" << path;

        qCDebug(lcShelf) << "open" << args;
        if (!QProcess::startDetached(QCoreApplication::applicationFilePath(), args))
            qCWarning(lcShelf) << "could not launch sioyek";
    }

    // ---- page thumbnails ----
    bool openPageOverlay()
    {
        m_host = findHost();
        if (!m_host)
            return false;

        QJsonObject state;
        if (!QMetaObject::invokeMethod(m_host, "get_json_state",
                                       Qt::DirectConnection,
                                       Q_RETURN_ARG(QJsonObject, state))) {
            return false;
        }

        const QString path = state["document_path"].toString();
        if (path.isEmpty())
            return false;

        const int currentPage = state["page_number"].toInt();
        m_windowId = state.value("window_id").toInt(-1);
        const DocInfo info = probeDocument(path);

        if (!info.ok) {
            qCDebug(lcShelf) << "not showing thumbnails:" << info.error;
            showNotice(QStringLiteral("No thumbnails: ") + info.error);
            return false;
        }

        const int renderWidth =
            static_cast<int>(m_pageTile * m_host->devicePixelRatioF());

        const QFileInfo fi(path);
        const QString key = QCryptographicHash::hash(
            (fi.absoluteFilePath() + '|'
             + QString::number(fi.size()) + '|'
             + QString::number(fi.lastModified().toMSecsSinceEpoch())).toUtf8(),
            QCryptographicHash::Sha1).toHex().left(16);

        m_renderWorker = new RenderWorker(path, renderWidth,
                                          QDir::cleanPath(cacheRoot() + "/" + key));
        m_thumbModel = new ThumbModel(info.pages, m_renderWorker,
                                      SIOYEK_SHELF_PAGE_CACHE_BYTES);
        m_pageView = new ThumbView(m_host, info.pages, currentPage,
                                   m_pageTile, info.aspect);
        m_pageView->setItemDelegate(new ThumbDelegate(m_pageView, currentPage));
        m_pageView->setModel(m_thumbModel);

        connect(m_pageView, &ThumbView::jump, this, [this](int page) {
            if (m_pageView)
                m_pageView->hide();
            jumpToPage(page);
            closePageOverlaySoon();
        });
        connect(m_pageView, &ThumbView::closeRequested, this,
                [this] { closePageOverlaySoon(); });

        m_prevFocus = QApplication::focusWidget();
        m_host->installEventFilter(this);
        m_renderWorker->start();

        m_pageView->setGeometry(m_host->rect());
        m_pageView->show();
        m_pageView->raise();
        m_pageView->setFocus();
        m_pageView->selectRow(std::max(0, std::min(info.pages - 1, currentPage)));
        m_pageView->kick();

        qCDebug(lcShelf) << "opened" << path << info.pages
                         << "pages, current" << currentPage + 1;
        return true;
    }

    void closePageOverlaySoon()
    {
        QTimer::singleShot(0, this, [this] { closePageOverlay(); });
    }

    void closePageOverlay()
    {
        if (!m_pageView && !m_renderWorker && !m_thumbModel)
            return;

        if (m_renderWorker && m_thumbModel) {
            qCDebug(lcShelf) << "closing, rendered"
                             << m_renderWorker->rendered.load()
                             << "disk hits" << m_renderWorker->diskHits.load()
                             << "cached" << m_thumbModel->cached();
        }

        if (m_host)
            m_host->removeEventFilter(this);

        if (m_pageView) {
            m_pageView->hide();
            delete m_pageView.data();
            m_pageView = nullptr;
        }

        delete m_thumbModel;
        m_thumbModel = nullptr;

        if (m_renderWorker) {
            RenderWorker *worker = m_renderWorker;
            m_renderWorker = nullptr;
            worker->stop();
            if (worker->wait(250)) {
                delete worker;
            } else {
                connect(worker, &QThread::finished, worker,
                        &QObject::deleteLater);
                if (worker->isFinished())
                    worker->deleteLater();
            }
        }

        if (m_prevFocus)
            m_prevFocus->setFocus();
        else if (m_host)
            m_host->setFocus();
    }

    void jumpToPage(int pageOneBased)
    {
        if (runMacro(m_host,
                     QStringLiteral("goto_page_with_page_number(%1)")
                         .arg(pageOneBased))) {
            return;
        }

        QStringList args = instanceArgs();
        if (m_windowId >= 0)
            args << "--window-id" << QString::number(m_windowId);
        args << "--execute-command" << "goto_page_with_page_number"
             << "--execute-command-data" << QString::number(pageOneBased);

        qCDebug(lcShelf) << "jump" << args;
        if (!QProcess::startDetached(QCoreApplication::applicationFilePath(), args))
            qCWarning(lcShelf) << "could not launch sioyek";
    }

    QString m_pageKey;
    QString m_libraryKey;
    QString m_upKey;
    int m_pageTile = SIOYEK_SHELF_PAGE_TILE;
    int m_libraryTile = SIOYEK_SHELF_LIBRARY_TILE;

    QPointer<QWidget> m_host;
    QPointer<QWidget> m_prevFocus;
    int m_windowId = -1;

    QPointer<ThumbView> m_pageView;
    ThumbModel *m_thumbModel = nullptr;
    RenderWorker *m_renderWorker = nullptr;

    QPointer<LibraryOverlay> m_library;
};

// Plugin entry point
class ShelfPlugin : public QGenericPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID QGenericPluginFactoryInterface_iid FILE "../shelf.json")

public:
    QObject *create(const QString &key, const QString &) override
    {
        if (key == QLatin1String(SIOYEK_SHELF_PLUGIN_KEY))
            return new Injector;
        return nullptr;
    }
};

#include "plugin.moc"
