// One search, or the session's search history, as an interactive graph.
// Click and hover signals pass file records to the enclosing panel.
#pragma once
#include <QGraphicsLineItem>
#include <QGraphicsObject>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QJsonArray>
#include <QJsonObject>
#include <QVariantAnimation>
#include <QWidget>
#include <functional>

class GraphNode;

class GraphConnection : public QGraphicsLineItem {
public:
    GraphConnection(GraphNode *first, GraphNode *second);
    void setHighlighted(bool hovered);
    void refresh();

private:
    GraphNode *first, *second;
};

class GraphNode : public QGraphicsObject {
    Q_OBJECT
public:
    GraphNode(const QString &title, const QString &detail, const QString &kind, std::function<void()> onClick,
              const QString &color = "#7dd3fc", std::function<void(bool)> onHover = nullptr);
    QRectF boundingRect() const override;
    void paint(QPainter *painter, const QStyleOptionGraphicsItem *option, QWidget *widget = nullptr) override;
    QVector<GraphConnection *> connections;

protected:
    void hoverEnterEvent(QGraphicsSceneHoverEvent *event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent *event) override;
    QVariant itemChange(GraphicsItemChange change, const QVariant &value) override;
    void mousePressEvent(QGraphicsSceneMouseEvent *event) override;
    void mouseReleaseEvent(QGraphicsSceneMouseEvent *event) override;

private:
    void setHovered(bool value);
    void paintDocumentIcon(QPainter *painter);
    void paintSearchIcon(QPainter *painter, bool history);
    QString title, detail, kind;
    std::function<void()> onClick;
    std::function<void(bool)> onHover;
    QColor color;
    QPointF pressPos;
    bool pressed = false, hovered = false;
};

class GraphCanvas : public QGraphicsView {
    Q_OBJECT
public:
    GraphCanvas(QGraphicsScene *scene, QWidget *parent);
    void zoom(double factor);
    void fitGraph();

protected:
    void wheelEvent(QWheelEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;

private:
    std::pair<double, double> zoomLimits() const;
    bool autoFit = true;
};

class SearchGraphWidget : public QWidget {
    Q_OBJECT
public:
    explicit SearchGraphWidget(QWidget *parent = nullptr);
    void setDark(bool dark);
    void showSearchResults(const QJsonObject &payload);
    void showHistoryItem(int index);
    void showHistoryGraph();
    void returnToResults();
    GraphCanvas *canvas;
    QGraphicsScene *scene;
    bool transitioning = false;
    int historySize() const { return history.size(); }

signals:
    void fileClicked(const QString &path);
    void resultsDisplayed(const QJsonObject &payload);
    void historyViewChanged(bool showing);
    void fileHovered(const QJsonObject &record, bool valid);

private:
    void cancelTransition();
    void animateSwitch(std::function<void()> render, std::function<void()> notify);
    void draw(const QJsonObject &payload);
    void drawHistory();
    void fitScene(bool keepResultsFrame = false);
    static QString typeColor(const QString &fileType);

    static constexpr int maxResults = 10;
    QVector<QJsonObject> history;
    int currentIndex = -1;
    bool showingHistory = false;
    QVariantAnimation *activeAnimation = nullptr;
    QRectF resultsFrame;
    QWidget *toolbar;
};
