// Custom title bar for the frameless main window, with native move, resize and snap.
#pragma once
#include <QFrame>
#include <QLabel>
#include <QMainWindow>
#include <QPushButton>

class TitleBar : public QFrame {
    Q_OBJECT
public:
    explicit TitleBar(QMainWindow *window);
    QPushButton *closeButton;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    QPushButton *button(const QString &glyph);
    void toggleMaximized();
    QMainWindow *window;
    QLabel *title;
    QPushButton *minimize, *maximize;
};

class EdgeResizer : public QObject {
    Q_OBJECT
public:
    explicit EdgeResizer(QMainWindow *window);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    Qt::Edges edges(const QPoint &pos) const;
    void setCursor(Qt::Edges edges);
    QMainWindow *window;
    bool cursor = false;
};
