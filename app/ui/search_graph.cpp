#include "search_graph.h"

#include <QFontMetrics>
#include <QGraphicsSceneMouseEvent>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QRadialGradient>
#include <QSet>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QtMath>
#include <algorithm>

GraphConnection::GraphConnection(GraphNode *first, GraphNode *second) : first(first), second(second) {
    setZValue(-1);
    setHighlighted(false);
    first->connections.append(this);
    second->connections.append(this);
    refresh();
}

void GraphConnection::setHighlighted(bool hovered) {
    setPen(QPen(QColor(hovered ? "#9fdaff" : "#3a597a"), hovered ? 3 : 2));
}

void GraphConnection::refresh() { setLine(QLineF(first->pos(), second->pos())); }

GraphNode::GraphNode(const QString &title, const QString &detail, const QString &kind, std::function<void()> onClick,
                     const QString &color, std::function<void(bool)> onHover)
    : title(title), detail(detail), kind(kind), onClick(std::move(onClick)), onHover(std::move(onHover)), color(color) {
    if (kind == "search") {
        // The query node labels the graph and does not accept interaction.
        setFlags(ItemSendsGeometryChanges);
        setAcceptedMouseButtons(Qt::NoButton);
        setAcceptHoverEvents(false);
        setCursor(Qt::ArrowCursor);
    } else {
        setFlags(ItemIsMovable | ItemIsSelectable | ItemSendsGeometryChanges);
        setAcceptHoverEvents(true);
        setCursor(Qt::PointingHandCursor);
    }
    setZValue(2);
}

QRectF GraphNode::boundingRect() const {
    if (kind == "history_center")
        return QRectF(-142, -142, 284, 284);
    if (kind == "search")
        return QRectF(-110, -110, 220, 220);
    if (kind == "history")
        return QRectF(-80, -80, 160, 160);
    return QRectF(-76, -76, 152, 152);
}

void GraphNode::paint(QPainter *painter, const QStyleOptionGraphicsItem *, QWidget *) {
    painter->setRenderHint(QPainter::Antialiasing);
    const QRectF rect = boundingRect();
    const double radius = rect.width() / 2;
    const bool isCenter = kind == "search" || kind == "history_center";
    const QString mainFill = kind == "search" ? "#2563eb" : kind == "history_center" ? "#6d28d9" : kind == "history" ? "#574324" : "#1a2a40";
    const QString edgeFill = kind == "search" ? "#152a5e" : kind == "history_center" ? "#2e2257" : kind == "history" ? "#262439" : "#101e31";

    // The double ring distinguishes the query/history centers from files.
    if (isCenter) {
        painter->setPen(QPen(QColor(color.red(), color.green(), color.blue(), 88), 3));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(rect.adjusted(3, 3, -3, -3));
    }
    if (hovered) {
        QColor halo(color);
        halo.setAlpha(115);
        painter->setPen(QPen(halo, 5));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(rect.adjusted(4, 4, -4, -4));
    }

    QRadialGradient gradient(QPointF(-radius * .3, -radius * .35), radius * 1.7);
    gradient.setColorAt(0, QColor(mainFill).lighter(hovered ? 115 : 100));
    gradient.setColorAt(1, QColor(edgeFill));
    painter->setBrush(QBrush(gradient));
    const QColor border = hovered || isSelected() ? QColor("#f8fafc") : color;
    painter->setPen(QPen(border, hovered || isCenter ? 3 : 2));
    painter->drawEllipse(rect.adjusted(9, 9, -9, -9));

    // Vector icons work without an installed emoji font.
    if (kind == "file")
        paintDocumentIcon(painter);
    else
        paintSearchIcon(painter, kind != "search");

    QFont font("Sans Serif", isCenter ? 12 : 9);
    font.setBold(true);
    painter->setFont(font);
    painter->setPen(QColor("#f8fafc"));
    const int width = int(rect.width() - (isCenter ? 48 : 36));
    const QString shownTitle = QFontMetrics(font).elidedText(title, Qt::ElideMiddle, width);
    const int titleY = isCenter ? -17 : (kind == "history" ? -10 : -4);
    painter->drawText(QRectF(-width / 2.0, titleY, width, 23), Qt::AlignCenter, shownTitle);

    font.setBold(false);
    font.setPointSize(isCenter ? 9 : 8);
    painter->setFont(font);
    painter->setPen(QColor(isCenter ? "#dbeafe" : "#a9bfd8"));
    const QString shownDetail = QFontMetrics(font).elidedText(detail, Qt::ElideRight, width);
    const int detailY = titleY + (kind == "history" ? 19 : 25);
    painter->drawText(QRectF(-width / 2.0, detailY, width, 20), Qt::AlignCenter, shownDetail);
}

void GraphNode::paintDocumentIcon(QPainter *painter) {
    painter->setBrush(QColor("#243750"));
    painter->setPen(QPen(color, 1.8));
    painter->drawRoundedRect(QRectF(-15, -50, 30, 32), 4, 4);
    painter->drawLine(QPointF(5, -50), QPointF(5, -41));
    painter->drawLine(QPointF(5, -41), QPointF(15, -41));
    QFont font("Sans Serif", 7);
    font.setBold(true);
    painter->setFont(font);
    painter->setPen(QColor("#f8fafc"));
    painter->drawText(QRectF(-14, -39, 28, 19), Qt::AlignCenter, detail.left(4).toUpper());
}

void GraphNode::paintSearchIcon(QPainter *painter, bool history) {
    painter->setBrush(Qt::NoBrush);
    painter->setPen(QPen(color, 2.5, Qt::SolidLine, Qt::RoundCap));
    if (history) {
        painter->drawEllipse(QRectF(-10, -53, 20, 20));
        painter->drawLine(QPointF(0, -43), QPointF(0, -49));
        painter->drawLine(QPointF(0, -43), QPointF(6, -39));
    } else {
        painter->drawEllipse(QRectF(-12, -55, 20, 20));
        painter->drawLine(QPointF(5, -38), QPointF(15, -29));
    }
}

void GraphNode::hoverEnterEvent(QGraphicsSceneHoverEvent *event) {
    hovered = true;
    setZValue(5);
    setScale(1.055);
    for (GraphConnection *connection : connections)
        connection->setHighlighted(true);
    update();
    if (onHover)
        onHover(true);
    QGraphicsObject::hoverEnterEvent(event);
}

void GraphNode::hoverLeaveEvent(QGraphicsSceneHoverEvent *event) {
    hovered = false;
    setZValue(2);
    setScale(1.0);
    for (GraphConnection *connection : connections)
        connection->setHighlighted(false);
    update();
    if (onHover)
        onHover(false);
    QGraphicsObject::hoverLeaveEvent(event);
}

QVariant GraphNode::itemChange(GraphicsItemChange change, const QVariant &value) {
    if (change == ItemPositionHasChanged) {
        for (GraphConnection *connection : connections)
            connection->refresh();
    }
    return QGraphicsObject::itemChange(change, value);
}

void GraphNode::mousePressEvent(QGraphicsSceneMouseEvent *event) {
    if (event->button() == Qt::LeftButton) {
        pressPos = event->scenePos();
        pressed = true;
    }
    QGraphicsObject::mousePressEvent(event);
}

void GraphNode::mouseReleaseEvent(QGraphicsSceneMouseEvent *event) {
    const bool wasPressed = pressed;
    pressed = false;
    // Distinguish a click from dragging a node around the canvas.
    const bool wasClick = wasPressed && event->button() == Qt::LeftButton
                          && (pressPos - event->scenePos()).manhattanLength() < 7;
    QGraphicsObject::mouseReleaseEvent(event);
    if (wasClick)
        onClick();
}

GraphCanvas::GraphCanvas(QGraphicsScene *scene, QWidget *parent) : QGraphicsView(scene, parent) {
    setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
    setDragMode(ScrollHandDrag);
    setTransformationAnchor(AnchorUnderMouse);
    setBackgroundBrush(QColor("#0b1220"));
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setViewportUpdateMode(BoundingRectViewportUpdate);
}

void GraphCanvas::wheelEvent(QWheelEvent *event) {
    const int delta = event->angleDelta().y();
    if (delta)
        zoom(delta > 0 ? 1.15 : 1 / 1.15);
    event->accept();
}

std::pair<double, double> GraphCanvas::zoomLimits() const {
    // Closest zoom keeps all nodes visible; farthest is 60% of the fit view.
    const QRect view = viewport()->rect();
    const QRectF nodes = scene()->itemsBoundingRect().adjusted(-12, -12, 12, 12);
    const QRectF frame = sceneRect();
    if (nodes.isEmpty() || frame.isEmpty() || view.isEmpty())
        return {0.1, 4.0};
    const double closest = qMin(view.width() / nodes.width(), view.height() / nodes.height());
    const double fit = qMin(view.width() / frame.width(), view.height() / frame.height());
    return {qMin(fit, closest) * 0.6, closest};
}

void GraphCanvas::zoom(double factor) {
    // Limit zoom so every node stays visible.
    const double current = transform().m11();
    const auto [farthest, closest] = zoomLimits();
    const double target = qMax(farthest, qMin(closest, current * factor));
    if (qAbs(target - current) > 1e-4) {
        autoFit = false;
        scale(target / current, target / current);
    }
}

void GraphCanvas::fitGraph() {
    autoFit = true;
    resetTransform();
    if (!sceneRect().isEmpty())
        fitInView(sceneRect(), Qt::KeepAspectRatio);
}

void GraphCanvas::resizeEvent(QResizeEvent *event) {
    QGraphicsView::resizeEvent(event);
    if (autoFit && !sceneRect().isEmpty())
        fitInView(sceneRect(), Qt::KeepAspectRatio);
    else if (!autoFit)
        zoom(1.0);
}

void GraphCanvas::mousePressEvent(QMouseEvent *event) {
    // A background drag is a deliberate pan. Preserve it on future resizes
    // until Fit is pressed, rather than automatically re-centering it.
    if (event->button() == Qt::LeftButton && !itemAt(event->pos()))
        autoFit = false;
    QGraphicsView::mousePressEvent(event);
}

SearchGraphWidget::SearchGraphWidget(QWidget *parent, int maxResults) : QWidget(parent), maxResults(qMax(1, maxResults)) {
    scene = new QGraphicsScene(this);
    canvas = new GraphCanvas(scene, this);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Visible controls complement wheel zoom and background-drag panning.
    toolbar = new QWidget(this);
    toolbar->setObjectName("graphToolbar");
    auto *toolsRow = new QHBoxLayout(toolbar);
    toolsRow->setContentsMargins(12, 7, 12, 7);
    auto *hint = new QLabel("Scroll to zoom · Drag empty space to pan");
    hint->setObjectName("graphHint");
    toolsRow->addWidget(hint);
    toolsRow->addStretch();
    struct Tool {
        QString label, tip;
        std::function<void()> action;
    };
    const QVector<Tool> tools = {{"−", "Zoom out", [this] { canvas->zoom(1 / 1.2); }},
                                 {"+", "Zoom in", [this] { canvas->zoom(1.2); }},
                                 {"Fit", "Reset zoom and center graph", [this] { canvas->fitGraph(); }}};
    for (const Tool &tool : tools) {
        auto *button = new QPushButton(tool.label);
        button->setToolTip(tool.tip);
        button->setFixedHeight(28);
        button->setMinimumWidth(tool.label != "Fit" ? 34 : 45);
        connect(button, &QPushButton::clicked, this, tool.action);
        toolsRow->addWidget(button);
    }
    layout->addWidget(toolbar);
    layout->addWidget(canvas);
    setDark(true);
    draw(QJsonObject{{"query", "Your search"}, {"results", QJsonArray()}});
}

void SearchGraphWidget::setDark(bool dark) {
    const QStringList c = dark ? QStringList{"#0b1220", "#9bb2d1", "#dce9fa", "#23364e", "#40597c", "#345478"}
                               : QStringList{"#dde2e9", "#5a6372", "#1a1a1a", "#ffffff", "#c4cad3", "#e4e8ee"};
    canvas->setBackgroundBrush(QColor(c[0]));
    toolbar->setStyleSheet(QString("QWidget#graphToolbar { background:%1; }"
                                   "QLabel#graphHint { color:%2; font-size:11px; background:transparent; }"
                                   "QPushButton { color:%3; background:%4; border:1px solid %5;"
                                   " border-radius:6px; padding:2px 7px; }"
                                   "QPushButton:hover { background:%6; }")
                               .arg(c[0], c[1], c[2], c[3], c[4], c[5]));
}

void SearchGraphWidget::cancelTransition() {
    // New results supersede any unfinished transition.
    if (activeAnimation) {
        activeAnimation->stop();
        activeAnimation->deleteLater();
        activeAnimation = nullptr;
    }
    transitioning = false;
    canvas->setInteractive(true);
}

void SearchGraphWidget::animateSwitch(std::function<void()> render, std::function<void()> notify) {
    // Fade out, rebuild the scene, then fade in.
    if (transitioning)
        return;
    transitioning = true;
    canvas->setInteractive(false);
    emit fileHovered({}, false);
    const QList<QGraphicsItem *> oldItems = scene->items();

    auto *fadeOut = new QVariantAnimation(this);
    fadeOut->setDuration(145);
    fadeOut->setStartValue(0.0);
    fadeOut->setEndValue(1.0);
    fadeOut->setEasingCurve(QEasingCurve::InCubic);
    connect(fadeOut, &QVariantAnimation::valueChanged, this, [oldItems](const QVariant &value) {
        const double progress = value.toDouble();
        for (QGraphicsItem *item : oldItems) {
            item->setOpacity(1.0 - progress);
            if (dynamic_cast<GraphNode *>(item))
                item->setScale(1.0 - 0.12 * progress);
        }
    });
    connect(fadeOut, &QVariantAnimation::finished, this, [this, fadeOut, render, notify] {
        fadeOut->deleteLater();
        render();
        const QList<QGraphicsItem *> freshItems = scene->items();
        for (QGraphicsItem *item : freshItems) {
            item->setOpacity(0.0);
            if (dynamic_cast<GraphNode *>(item))
                item->setScale(0.88);
        }
        auto *fadeIn = new QVariantAnimation(this);
        fadeIn->setDuration(190);
        fadeIn->setStartValue(0.0);
        fadeIn->setEndValue(1.0);
        fadeIn->setEasingCurve(QEasingCurve::OutCubic);
        connect(fadeIn, &QVariantAnimation::valueChanged, this, [freshItems](const QVariant &value) {
            const double progress = value.toDouble();
            for (QGraphicsItem *item : freshItems) {
                item->setOpacity(progress);
                if (dynamic_cast<GraphNode *>(item))
                    item->setScale(0.88 + 0.12 * progress);
            }
        });
        connect(fadeIn, &QVariantAnimation::finished, this, [this, fadeIn, notify] {
            fadeIn->deleteLater();
            activeAnimation = nullptr;
            transitioning = false;
            canvas->setInteractive(true);
            notify();
        });
        activeAnimation = fadeIn;
        fadeIn->start();
    });
    activeAnimation = fadeOut;
    fadeOut->start();
}

void SearchGraphWidget::showSearchResults(const QJsonObject &data) {
    // New searches add history; showing an older entry does not.
    cancelTransition();
    emit fileHovered({}, false);
    // Snapshot so another component can't mutate entries in history.
    const QJsonObject payload = QJsonDocument::fromJson(QJsonDocument(data).toJson(QJsonDocument::Compact)).object();
    history.append(payload);
    currentIndex = history.size() - 1;
    showingHistory = false;
    draw(payload);
    emit resultsDisplayed(payload);
    emit historyViewChanged(false);
}

void SearchGraphWidget::showHistoryItem(int index) {
    // Restore the search without adding a history entry.
    if (index < 0 || index >= history.size())
        return;
    const bool wasShowingHistory = showingHistory;
    cancelTransition();
    emit fileHovered({}, false);
    currentIndex = index;
    const QJsonObject payload = history[index];
    showingHistory = false;
    auto notify = [this, payload] {
        emit resultsDisplayed(payload);
        emit historyViewChanged(false);
    };
    // Animate when returning from history; otherwise render immediately.
    if (!scene->items().isEmpty() && wasShowingHistory) {
        animateSwitch([this, payload] { draw(payload); }, notify);
    } else {
        draw(payload);
        notify();
    }
}

void SearchGraphWidget::showHistoryGraph() {
    if (transitioning || showingHistory)
        return;
    showingHistory = true;
    animateSwitch([this] { drawHistory(); }, [this] { emit historyViewChanged(true); });
}

void SearchGraphWidget::drawHistory() {
    // Rebuild midway through the fade transition.
    scene->clear();
    // History keeps all searches from this session, but renders only the latest ten.
    QVector<int> recent;
    for (int index = history.size() - 1; index >= qMax(0, int(history.size()) - 10); --index)
        recent.append(index);  // newest first
    auto *center = new GraphNode("Search History", QString("Last %1 searches").arg(recent.size()), "history_center",
                                 [this] { returnToResults(); }, "#c4b5fd");
    center->setToolTip("Click to return to the selected search results");
    scene->addItem(center);
    center->setPos(0, 0);
    // Every outer node represents one previous search, not one file.
    for (int order = 0; order < recent.size(); ++order) {
        const int historyIndex = recent[order];
        const QJsonObject record = history[historyIndex];
        auto *node = new GraphNode(record["query"].toString(), QString("%1 files").arg(record["results"].toArray().size()),
                                   "history_entry", [this, historyIndex] { showHistoryItem(historyIndex); }, "#c4b5fd");
        scene->addItem(node);
        const double angle = recent.size() == 1 ? M_PI / 2 : 2 * M_PI * order / recent.size() - M_PI / 2;
        const double radius = 350;
        node->setPos(radius * qCos(angle), radius * qSin(angle));
        scene->addItem(new GraphConnection(center, node));
    }
    fitScene(true);
}

void SearchGraphWidget::returnToResults() {
    if (currentIndex >= 0) {
        showHistoryItem(currentIndex);
    } else {
        if (transitioning)
            return;
        showingHistory = false;
        animateSwitch([this] { draw(QJsonObject{{"query", "Your search"}, {"results", QJsonArray()}}); },
                      [this] { emit historyViewChanged(false); });
    }
}

QString SearchGraphWidget::typeColor(const QString &fileType) {
    QString extension = fileType.toLower();
    while (extension.startsWith('.'))
        extension.remove(0, 1);
    static const QVector<std::pair<QSet<QString>, QString>> colors = {
        {{"pdf"}, "#fb7185"},
        {{"doc", "docx", "odt", "txt", "rtf"}, "#60a5fa"},
        {{"png", "jpg", "jpeg", "gif", "webp"}, "#c4b5fd"},
        {{"py", "js", "jsx", "cpp", "c", "h", "hpp", "java", "ts", "tsx", "rs"}, "#4ade80"},
        {{"xls", "xlsx", "csv", "ods"}, "#34d399"},
        {{"ppt", "pptx", "key"}, "#fb923c"},
        {{"zip", "rar", "7z", "tar"}, "#facc15"},
        {{"mp4", "mov", "webm", "avi"}, "#22d3ee"},
        {{"mp3", "wav", "flac", "m4a"}, "#f0abfc"}};
    for (const auto &entry : colors)
        if (entry.first.contains(extension))
            return entry.second;
    return "#fcd34d";
}

void SearchGraphWidget::draw(const QJsonObject &payload) {
    // Switch back to the standard query-in-center / files-around-it view.
    scene->clear();
    // Highest score first.
    QVector<QJsonObject> ranked;
    for (const QJsonValue &value : payload["results"].toArray())
        ranked.append(value.toObject());
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const QJsonObject &a, const QJsonObject &b) { return a["score"].toDouble() > b["score"].toDouble(); });
    const QVector<QJsonObject> results = ranked.mid(0, maxResults);
    const int total = ranked.size();

    auto *center = new GraphNode(payload["query"].toString(), QString("%1 matching files").arg(total), "search", [] {}, "#93c5fd");
    scene->addItem(center);
    center->setPos(0, 0);

    // The dedicated History node is above the query; it replaces this entire graph when clicked.
    auto *historyNode = new GraphNode("◷  History", "Browse previous search", "history", [this] { showHistoryGraph(); }, "#fbbf24");
    scene->addItem(historyNode);
    historyNode->setPos(0, -315);
    scene->addItem(new GraphConnection(center, historyNode));

    // File circles use equal angular spacing over the lower 250 degrees.
    double resultRadius = 395;
    if (results.size() > 1) {
        const double angularStep = qDegreesToRadians(250.0 / (results.size() - 1));
        resultRadius = qMax(395.0, 194 / (2 * qSin(angularStep / 2)));
    }
    for (int index = 0; index < results.size(); ++index) {
        const QJsonObject item = results[index];
        const QString path = item["path"].toString();
        QString fileType = item["type"].toString();
        if (fileType.isEmpty())
            fileType = "FILE";  // Empty for files without an extension.
        auto *node = new GraphNode(item["name"].toString(), fileType.toUpper(), "file", [this, path] { emit fileClicked(path); },
                                   typeColor(fileType), [this, item](bool hovering) {
                                       if (hovering)
                                           emit fileHovered(item, true);
                                   });
        node->setToolTip(path);
        scene->addItem(node);
        const double angle = results.size() == 1 ? qDegreesToRadians(90.0)
                                                 : qDegreesToRadians(-35 + index * 250.0 / (results.size() - 1));
        node->setPos(resultRadius * qCos(angle), resultRadius * qSin(angle));
        scene->addItem(new GraphConnection(center, node));
    }
    fitScene();
}

void SearchGraphWidget::fitScene(bool keepResultsFrame) {
    QRectF frame = scene->itemsBoundingRect().adjusted(-80, -70, 80, 70);
    // History reuses the results framing, so its circles appear at the same scale.
    if (keepResultsFrame && hasResultsFrame) {
        frame = frame.united(resultsFrame);
        const double halfWidth = qMax(-frame.left(), frame.right());
        const double halfHeight = qMax(-frame.top(), frame.bottom());
        frame = QRectF(-halfWidth, -halfHeight, 2 * halfWidth, 2 * halfHeight);
    } else {
        resultsFrame = frame;
        hasResultsFrame = true;
    }
    scene->setSceneRect(frame);
    canvas->fitGraph();
}
