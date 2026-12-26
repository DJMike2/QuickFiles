#include "title_bar.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QWindow>

namespace {
const int RESIZE_MARGIN = 5;
// Segoe MDL2 glyphs match the native Windows caption buttons; other systems use text.
#ifdef Q_OS_WIN
const QString MINIMIZE = QChar(0xE921), MAXIMIZE = QChar(0xE922), RESTORE = QChar(0xE923), CLOSE = QChar(0xE8BB);
#else
const QString MINIMIZE = "—", MAXIMIZE = "□", RESTORE = "❐", CLOSE = "✕";
#endif
}  // namespace

TitleBar::TitleBar(QMainWindow *window) : QFrame(window), window(window) {
    setObjectName("titleBar");
    setFixedHeight(26);
    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(12, 0, 0, 0);
    row->setSpacing(0);
    auto *title = new QLabel(window->windowTitle());
    title->setObjectName("titleText");
    row->addWidget(title);
    row->addStretch();
    auto *minimize = button(MINIMIZE);
    connect(minimize, &QPushButton::clicked, window, &QWidget::showMinimized);
    maximize = button(MAXIMIZE);
    connect(maximize, &QPushButton::clicked, this, &TitleBar::toggleMaximized);
    closeButton = button(CLOSE);
    connect(closeButton, &QPushButton::clicked, window, &QWidget::close);
    closeButton->setObjectName("titleCloseBtn");
    for (QPushButton *item : {minimize, maximize, closeButton})
        row->addWidget(item);
    connect(window, &QWidget::windowTitleChanged, title, &QLabel::setText);
    window->installEventFilter(this);
}

QPushButton *TitleBar::button(const QString &glyph) {
    auto *item = new QPushButton(glyph);
    item->setObjectName("titleBtn");
    item->setFixedSize(46, 26);
    item->setFocusPolicy(Qt::NoFocus);
#ifdef Q_OS_WIN
    item->setStyleSheet("font-family: 'Segoe MDL2 Assets'; font-size: 10px;");
#endif
    return item;
}

void TitleBar::toggleMaximized() {
    if (window->isMaximized())
        window->showNormal();
    else
        window->showMaximized();
}

bool TitleBar::eventFilter(QObject *watched, QEvent *event) {
    if (watched == window && event->type() == QEvent::WindowStateChange)
        maximize->setText(window->isMaximized() ? RESTORE : MAXIMIZE);
    return false;
}

void TitleBar::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        window->windowHandle()->startSystemMove();
        event->accept();
    }
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        toggleMaximized();
        event->accept();
    }
}

EdgeResizer::EdgeResizer(QMainWindow *window) : QObject(window), window(window) {
    window->windowHandle()->installEventFilter(this);
}

Qt::Edges EdgeResizer::edges(const QPoint &pos) const {
    Qt::Edges found;
    if (window->isMaximized() || window->isFullScreen())
        return found;
    if (pos.x() < RESIZE_MARGIN)
        found |= Qt::LeftEdge;
    else if (pos.x() >= window->width() - RESIZE_MARGIN)
        found |= Qt::RightEdge;
    if (pos.y() < RESIZE_MARGIN)
        found |= Qt::TopEdge;
    else if (pos.y() >= window->height() - RESIZE_MARGIN)
        found |= Qt::BottomEdge;
    return found;
}

void EdgeResizer::setCursor(Qt::Edges found) {
    Qt::CursorShape shape = Qt::ArrowCursor;
    bool known = true;
    if (found == (Qt::LeftEdge | Qt::TopEdge) || found == (Qt::RightEdge | Qt::BottomEdge))
        shape = Qt::SizeFDiagCursor;
    else if (found == (Qt::RightEdge | Qt::TopEdge) || found == (Qt::LeftEdge | Qt::BottomEdge))
        shape = Qt::SizeBDiagCursor;
    else if (found == Qt::LeftEdge || found == Qt::RightEdge)
        shape = Qt::SizeHorCursor;
    else if (found == Qt::TopEdge || found == Qt::BottomEdge)
        shape = Qt::SizeVerCursor;
    else
        known = false;
    if (known) {
        if (cursor)
            QApplication::changeOverrideCursor(shape);
        else {
            QApplication::setOverrideCursor(shape);
            cursor = true;
        }
    } else if (cursor) {
        QApplication::restoreOverrideCursor();
        cursor = false;
    }
}

bool EdgeResizer::eventFilter(QObject *watched, QEvent *event) {
    const QEvent::Type kind = event->type();
    if (kind == QEvent::MouseMove && !static_cast<QMouseEvent *>(event)->buttons()) {
        setCursor(edges(static_cast<QMouseEvent *>(event)->position().toPoint()));
    } else if (kind == QEvent::MouseButtonPress && static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
        const Qt::Edges found = edges(static_cast<QMouseEvent *>(event)->position().toPoint());
        if (found) {
            setCursor({});
            static_cast<QWindow *>(watched)->startSystemResize(found);
            return true;
        }
    } else if (kind == QEvent::Leave) {
        setCursor({});
    }
    return false;
}
