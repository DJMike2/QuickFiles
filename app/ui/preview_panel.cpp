#include "preview_panel.h"

#include <QApplication>
#include <QContextMenuEvent>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QSplitter>
#include <QTimer>
#include <algorithm>

namespace {
struct State {
    QString key, label, light, darkColor;
};
// state: (label, light colour, dark colour). Struck-through states show where things left.
const QVector<State> STATES = {
    {"new", "Moved here", "#0077bb", "#55bbff"},
    {"created_dir", "New folder", "#1a7a1a", "#55e055"},
    {"removed", "Removed", "#cc1111", "#ff5555"},
    {"trashed", "Duplicate, to Trash", "#cc1111", "#ff5555"},
};
const QString PATH_MIME = QStringLiteral("application/x-quickfiles-path");

const State *stateOf(const QString &key) {
    for (const State &state : STATES)
        if (state.key == key)
            return &state;
    return nullptr;
}

bool struck(const QString &key) { return key == "removed" || key == "trashed"; }

QString displayReason(const PlanAction &action) {
    return action.reason.isEmpty() ? QStringLiteral("Grouped with related files.") : action.reason;
}

QString tooltip(const TreeNode *node, bool after) {
    if (node->hasAction && node->action.type == "trash")
        return QStringList{"🔴 Exact duplicate", "  Same contents as:  " + node->action.dst,
                           "  Goes to the Trash when you apply; Undo copies it back."}.join('\n');
    if (node->hasAction && !node->isDir) {
        QStringList lines = {"🔵 Moved here", "  From:  " + node->action.src, "  To:    " + node->action.dst};
        if (!node->action.reason.isEmpty())
            lines.append("  Reason: " + displayReason(node->action));
        if (after)
            lines << "" << "✏  Double-click to rename, drag to move," << "    or right-click to move it into a new folder";
        return lines.join('\n');
    }
    if (node->diffState == "created_dir") {
        int files = 0;
        for (const TreeNode *child : node->children)
            files += !child->isDir;
        return "🟢 New folder" + (files ? QString("\n  Contains: %1 file%2 being moved here").arg(files).arg(files != 1 ? "s" : "") : QString());
    }
    if (node->diffState == "removed")
        return QStringLiteral("🔴 Removed\n  This folder no longer exists after the plan.");
    return QString("%1  %2\n  Path: %3").arg(node->isDir ? "📁 Folder" : "📄 File", node->name, node->relPath.isEmpty() ? "/" : node->relPath);
}
}  // namespace

// ---- delegate

void DiffItemDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    auto *node = index.data(Qt::UserRole).value<TreeNode *>();
    if (!node) {
        QStyledItemDelegate::paint(painter, option, index);
        return;
    }
    QStyleOptionViewItem item(option);
    initStyleOption(&item, index);
    item.text.clear();
    QStyle *style = item.widget ? item.widget->style() : QApplication::style();
    style->drawControl(QStyle::CE_ItemViewItem, &item, painter, item.widget);
    const State *state = stateOf(node->diffState);
    const bool selected = option.state & QStyle::State_Selected;
    QColor color;
    if (selected)
        color = option.palette.highlightedText().color();
    else if (state)
        color = QColor(dark ? state->darkColor : state->light);
    else
        color = option.palette.text().color();
    const QString name = (node->isDir ? QStringLiteral("📁 ") : QStringLiteral("   ")) + node->name;
    const QString suffix = state ? "  [" + state->label + "]" : QString();
    QRect rect = item.rect.adjusted(4, 0, -4, 0);
    if (!item.icon.isNull())
        rect = rect.adjusted(item.decorationSize.width() + 4, 0, 0, 0);
    QFont font(option.font);
    font.setBold(node->diffState == "new" || node->diffState == "created_dir");
    painter->save();
    painter->setFont(font);
    painter->setPen(QPen(color));
    painter->drawText(rect, Qt::AlignVCenter | Qt::AlignLeft, name);
    const int width = qMin(QFontMetrics(font).horizontalAdvance(name), rect.width());
    if (struck(node->diffState)) {
        const int middle = rect.top() + rect.height() / 2;
        painter->setPen(QPen(color, 1.5));
        painter->drawLine(rect.left(), middle, rect.left() + width, middle);
    }
    if (!suffix.isEmpty()) {
        QFont labelFont(option.font);
        labelFont.setItalic(true);
        labelFont.setPointSize(qMax(labelFont.pointSize() - 1, 8));
        QColor dim(color);
        dim.setAlpha(selected ? 200 : 160);
        painter->setFont(labelFont);
        painter->setPen(QPen(dim));
        painter->drawText(QRect(rect.left() + width, rect.top(), rect.width() - width, rect.height()),
                          Qt::AlignVCenter | Qt::AlignLeft, suffix);
    }
    painter->restore();
}

QSize DiffItemDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const {
    const QSize hint = QStyledItemDelegate::sizeHint(option, index);
    return QSize(hint.width() + 90, qMax(hint.height(), 22));
}

QWidget *DiffItemDelegate::createEditor(QWidget *parent, const QStyleOptionViewItem &, const QModelIndex &) const {
    auto *editor = new QLineEdit(parent);
    editor->setFrame(false);
    editor->setStyleSheet(QStringLiteral("QLineEdit { padding:0 4px; margin:0; border:1.5px solid #4d9fff; border-radius:3px; ")
                          + (dark ? "background:#28305a; color:#e2e4f0; }" : "background:#ffffff; color:#1a1a1a; }"));
    return editor;
}

void DiffItemDelegate::setEditorData(QWidget *widget, const QModelIndex &index) const {
    auto *editor = static_cast<QLineEdit *>(widget);
    const QString name = index.data(Qt::EditRole).toString();
    editor->setText(name);
    auto *node = index.data(Qt::UserRole).value<TreeNode *>();
    // Files select only the name before the extension; the extension stays editable.
    const int stem = node && !node->isDir ? name.lastIndexOf('.') : -1;
    editor->selectAll();
    if (stem > 0)
        QTimer::singleShot(0, editor, [editor, stem] { editor->setSelection(0, stem); });
}

void DiffItemDelegate::updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option, const QModelIndex &) const {
    QRect rect = option.rect.adjusted(2, 0, 0, 0);
    rect.setHeight(qMax(rect.height(), editor->fontMetrics().height() + 6));
    editor->setGeometry(rect);
}

// ---- model

void DiffTreeModel::setRoot(std::shared_ptr<TreeNode> node) {
    beginResetModel();
    root = std::move(node);
    endResetModel();
}

QModelIndex DiffTreeModel::index(int row, int column, const QModelIndex &parent) const {
    if (!hasIndex(row, column, parent))
        return {};
    TreeNode *node = parent.isValid() ? static_cast<TreeNode *>(parent.internalPointer()) : root.get();
    return createIndex(row, column, node->children[row]);
}

QModelIndex DiffTreeModel::parent(const QModelIndex &index) const {
    if (!index.isValid())
        return {};
    TreeNode *parent = static_cast<TreeNode *>(index.internalPointer())->parent;
    if (!parent || parent == root.get() || !parent->parent)
        return {};
    return createIndex(parent->parent->children.indexOf(parent), 0, parent);
}

int DiffTreeModel::rowCount(const QModelIndex &parent) const {
    if (parent.isValid() && parent.column() != 0)
        return 0;
    TreeNode *node = parent.isValid() ? static_cast<TreeNode *>(parent.internalPointer()) : root.get();
    return node ? node->children.size() : 0;
}

QVariant DiffTreeModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid())
        return {};
    auto *node = static_cast<TreeNode *>(index.internalPointer());
    if (role == Qt::UserRole)
        return QVariant::fromValue(node);
    if (role == Qt::EditRole)
        return node->name;
    if (role == Qt::DisplayRole) {
        const State *state = stateOf(node->diffState);
        return (node->isDir ? QStringLiteral("📁 ") : QString()) + node->name + (state ? "  [" + state->label + "]" : QString());
    }
    if (role == Qt::ToolTipRole)
        return "<qt>" + tooltip(node, editable).toHtmlEscaped().replace('\n', "<br>") + "</qt>";
    return {};
}

Qt::ItemFlags DiffTreeModel::flags(const QModelIndex &index) const {
    if (!index.isValid())
        return editable ? Qt::ItemIsDropEnabled : Qt::NoItemFlags;
    Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    if (editable)
        flags |= Qt::ItemIsDropEnabled | Qt::ItemIsDragEnabled | Qt::ItemIsEditable;
    return flags;
}

QStringList DiffTreeModel::mimeTypes() const { return {PATH_MIME}; }

QMimeData *DiffTreeModel::mimeData(const QModelIndexList &indexes) const {
    auto *data = new QMimeData;
    if (indexes.size() == 1 && indexes[0].isValid())
        data->setData(PATH_MIME, static_cast<TreeNode *>(indexes[0].internalPointer())->relPath.toUtf8());
    return data;
}

bool DiffTreeModel::dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int, const QModelIndex &parent) {
    if (!editable || !moveTo || action != Qt::MoveAction || !data->hasFormat(PATH_MIME))
        return false;
    TreeNode *node = findNode(QString::fromUtf8(data->data(PATH_MIME)));
    if (!node)
        return false;
    QString folder;
    std::optional<int> index;
    if (row >= 0) {
        folder = parent.isValid() ? static_cast<TreeNode *>(parent.internalPointer())->relPath : QString();
        index = row;
    } else if (parent.isValid()) {
        auto *target = static_cast<TreeNode *>(parent.internalPointer());
        folder = target->isDir ? target->relPath : (target->parent ? target->parent->relPath : QString());
    }
    if (node->isDir && (folder == node->relPath || folder.startsWith(node->relPath + "/")))
        return false;
    return moveTo(node, folder.isEmpty() ? node->name : folder + "/" + node->name, index);
}

QModelIndex DiffTreeModel::indexOf(TreeNode *node) const {
    if (!node || !node->parent)
        return {};
    return createIndex(node->parent->children.indexOf(node), 0, node);
}

TreeNode *DiffTreeModel::findNode(const QString &relPath) const {
    QVector<TreeNode *> pending;
    if (root)
        pending.append(root.get());
    while (!pending.isEmpty()) {
        TreeNode *node = pending.takeLast();
        if (node != root.get() && node->relPath == relPath)
            return node;
        pending += node->children;
    }
    return nullptr;
}

bool DiffTreeModel::setData(const QModelIndex &index, const QVariant &value, int role) {
    if (!index.isValid() || role != Qt::EditRole || !(flags(index) & Qt::ItemIsEditable))
        return false;
    const QString name = value.toString();
    auto *node = static_cast<TreeNode *>(index.internalPointer());
    if (!validFilename || !validFilename(name) || name == node->name || !rename)
        return false;
    return rename(node, name);
}

// ---- tree view

void FolderTree::contextMenuEvent(QContextMenuEvent *event) {
    const bool keyboard = event->reason() == QContextMenuEvent::Keyboard;
    const QModelIndex index = keyboard ? currentIndex() : indexAt(event->pos());
    QMenu *menu = fileMenu && index.isValid() ? fileMenu(index) : nullptr;
    if (!menu) {
        QTreeView::contextMenuEvent(event);
        return;
    }
    // The menu key opens it under the selected row instead of wherever the pointer is.
    const QPoint where = keyboard ? viewport()->mapToGlobal(visualRect(index).bottomLeft()) : event->globalPos();
    showMenu ? showMenu(menu, where) : void(menu->exec(where));
    menu->deleteLater();
}

QModelIndex FolderTree::marginFolder(QMouseEvent *event) const {
    const QModelIndex index = indexAt(event->position().toPoint());
    if (event->button() == Qt::LeftButton && index.isValid() && model()->hasChildren(index)
            && event->position().x() < visualRect(index).left())
        return index;
    return {};
}

void FolderTree::mousePressEvent(QMouseEvent *event) {
    const QModelIndex index = marginFolder(event);
    if (!index.isValid())
        QTreeView::mousePressEvent(event);
    else
        setExpanded(index, !isExpanded(index));
}

void FolderTree::mouseDoubleClickEvent(QMouseEvent *event) {
    // Qt already delivered a press for this click; swallow the double-click so it neither
    // toggles back nor starts renaming.
    if (!marginFolder(event).isValid())
        QTreeView::mouseDoubleClickEvent(event);
}

// ---- panel

PreviewPanel::PreviewPanel(QWidget *parent) : QWidget(parent) {
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *splitter = new QSplitter(Qt::Horizontal);
    layout->addWidget(splitter);
    auto *treesSplitter = new QSplitter(Qt::Horizontal);
    splitter->addWidget(treesSplitter);
    buildTree("Before", false, treesSplitter);
    buildTree("After", true, treesSplitter);
    treesSplitter->setSizes({500, 500});
    auto *detailsWidget = new QWidget;
    detailsWidget->setMinimumWidth(190);
    detailsWidget->setMaximumWidth(280);
    detailsWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    auto *outer = new QVBoxLayout(detailsWidget);
    outer->setContentsMargins(8, 8, 8, 8);
    auto *title = new QLabel("Details");
    title->setStyleSheet("font-weight:600; font-size:13px;");
    outer->addWidget(title);
    auto *scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);
    auto *content = new QWidget;
    details = new QVBoxLayout(content);
    details->setAlignment(Qt::AlignTop);
    details->setSpacing(6);
    scroll->setWidget(content);
    splitter->addWidget(detailsWidget);
    splitter->setSizes({860, 200});
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 0);
    refreshLegend();
    showDetails(nullptr);
}

void PreviewPanel::buildTree(const QString &title, bool editable, QSplitter *splitter) {
    auto *panel = new QWidget;
    auto *column = new QVBoxLayout(panel);
    column->setContentsMargins(4, 4, 4, 2);
    column->setSpacing(2);
    auto *headerRow = new QWidget;
    headerRow->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto *header = new QHBoxLayout(headerRow);
    header->setContentsMargins(0, 0, 0, 0);
    header->setSpacing(6);
    auto *label = new QLabel(title);
    label->setStyleSheet("font-weight:600; font-size:13px;");
    header->addWidget(label);
    if (editable) {
        badge = new QLabel;
        badge->hide();
        header->addWidget(badge);
        auto *separator = new QLabel("│");
        separator->setStyleSheet("color:#888; font-size:11px;");
        header->addWidget(separator);
        legend = new QLabel;
        legend->setTextFormat(Qt::RichText);
        legend->setStyleSheet("font-size:10px;");
        legend->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        header->addWidget(legend);
        // The hint absorbs any shortage of width so the legend is never covered.
        auto *hint = new QLabel("✏ Double-click: rename · Drag: move · Right-click: new folder");
        hint->setStyleSheet("font-size:10px; color:#888; font-style:italic; margin-left:6px;");
        hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        header->addWidget(hint, 1);
    } else {
        header->addStretch();
    }
    column->addWidget(headerRow);
    auto *tree = new FolderTree;
    tree->setHeaderHidden(true);
    tree->setAnimated(true);
    tree->setUniformRowHeights(true);
    tree->setAlternatingRowColors(true);
    tree->setMouseTracking(true);
    // Folders open from the arrow only; double-click is reserved for renaming.
    tree->setExpandsOnDoubleClick(false);
    auto *delegate = new DiffItemDelegate(tree);
    tree->setItemDelegate(delegate);
    delegates.append(delegate);
    tree->setEditTriggers(editable ? QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed
                                   : QAbstractItemView::EditTriggers(QAbstractItemView::NoEditTriggers));
    auto *model = new DiffTreeModel(editable, tree);
    model->rename = [this](TreeNode *node, const QString &name) { return renameNode(node, name); };
    model->validFilename = [this](const QString &name) { return validFilename && validFilename(name); };
    tree->setModel(model);
    if (editable) {
        model->moveTo = [this](TreeNode *node, const QString &rel, std::optional<int> index) { return moveNode(node, rel, index); };
        tree->fileMenu = [this](const QModelIndex &index) { return menuFor(index); };
        tree->setDragEnabled(true);
        tree->setAcceptDrops(true);
        tree->setDropIndicatorShown(true);
        tree->setDragDropMode(QAbstractItemView::DragDrop);
        tree->setDefaultDropAction(Qt::MoveAction);
    }
    connect(tree->selectionModel(), &QItemSelectionModel::currentChanged, this,
            [this](const QModelIndex &current, const QModelIndex &) {
                if (current.isValid())
                    showDetails(current.data(Qt::UserRole).value<TreeNode *>());
            });
    column->addWidget(tree);
    splitter->addWidget(panel);
    models.append(model);
    trees.append(tree);
}

void PreviewPanel::clear() {
    inventory.reset();
    plan.reset();
    order.reset();
    displaced.clear();
    for (DiffTreeModel *model : models)
        model->setRoot(nullptr);
    badge->hide();
    showDetails(nullptr);
}

void PreviewPanel::refreshLegend() {
    QStringList entries;
    for (const State &state : STATES)
        entries.append(QString("<span style='color:%1'>%2&nbsp;%3</span>")
                           .arg(dark ? state.darkColor : state.light, struck(state.key) ? "✕" : "●", state.label));
    legend->setText(entries.join("&nbsp;&nbsp;"));
}

void PreviewPanel::setBadge(int count) {
    const QString color = count ? (dark ? "#2a9a2a" : "#1a7a1a") : (dark ? "#555577" : "#9090a0");
    const QString text = count ? "#ffffff" : "#ccccdd";
    badge->setStyleSheet(QString("font-size:11px; font-weight:700; padding:1px 7px; border-radius:9px; background:%1; color:%2;").arg(color, text));
    badge->setText(QString("%1 changes").arg(grouped(count)));
    badge->show();
}

void PreviewPanel::showDetails(TreeNode *node) {
    while (details->count()) {
        QLayoutItem *item = details->takeAt(0);
        if (item->widget()) {
            item->widget()->hide();
            item->widget()->deleteLater();
        }
        delete item;
    }
    if (!node) {
        auto *placeholder = new QLabel("Select a file in the preview\nto see details.");
        placeholder->setAlignment(Qt::AlignCenter);
        placeholder->setStyleSheet("color:#888; font-size:12px;");
        details->addWidget(placeholder);
        return;
    }
    row("Name", node->name);
    row("Path", node->relPath.isEmpty() ? "/" : node->relPath);
    row("Type", typeOf(node));
    const State *state = stateOf(node->diffState);
    row("Status", state ? state->label : "Unchanged", state ? (dark ? state->darkColor : state->light) : "#888");
    if (inventory && inventory->protectedDirs.contains(node->relPath)) {
        QString note = inventory->notes.value(node->relPath);
        while (note.endsWith('.'))
            note.chop(1);
        row("Protected", (note.isEmpty() ? QString() : note + ". ") + "Folder kept unchanged. Contents are excluded from this scan.", "#888");
    }
    if (node->hasAction) {
        auto *line = new QFrame;
        line->setFrameShape(QFrame::HLine);
        line->setStyleSheet("color:#ddd;");
        details->addWidget(line);
        if (node->action.type == "trash") {
            row("Same contents as", node->action.dst);
            row("On apply", "Goes to the Trash. Undo copies it back.");
        } else {
            row("From", node->action.src);
            row("To", node->action.dst);
        }
        row("Reason", displayReason(node->action));
    }
    details->addStretch();
}

QString PreviewPanel::typeOf(TreeNode *node) const {
    if (!typeLabel)
        return {};
    const QString label = typeLabel(node->name, node->isDir, false);
#ifdef Q_OS_WIN
    return label;
#else
    if (node->isDir || !inventory || typeLabel(node->name, false, true) == label)
        return label;
    // A name with no extension: its permission tells a program apart.
    const QString source = node->hasAction ? node->action.src : node->relPath;
    const QFileInfo info(QDir(inventory->root).filePath(source));
    if (!info.exists())
        return label;
    return typeLabel(node->name, false, info.permissions() & (QFile::ExeOwner | QFile::ExeGroup | QFile::ExeOther));
#endif
}

void PreviewPanel::row(const QString &label, const QString &value, const QString &color) {
    auto *rowWidget = new QWidget;
    auto *column = new QVBoxLayout(rowWidget);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(1);
    auto *name = new QLabel(label);
    name->setStyleSheet("color:#888; font-size:11px;");
    auto *text = new QLabel(value);
    text->setTextFormat(Qt::PlainText);
    text->setWordWrap(true);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    text->setStyleSheet(color.isEmpty() ? QStringLiteral("font-size:12px;") : QString("color:%1; font-size:12px;").arg(color));
    column->addWidget(name);
    column->addWidget(text);
    details->addWidget(rowWidget);
}

void PreviewPanel::setPlan(std::shared_ptr<Inventory> newInventory, std::shared_ptr<Plan> newPlan) {
    if (newInventory != inventory) {
        order.reset();
        displaced.clear();
    }
    inventory = std::move(newInventory);
    plan = std::move(newPlan);
    std::shared_ptr<TreeNode> before, after;
    buildTrees(*inventory, *plan, order, displaced, before, after);
    QVector<TreeNode *> pending = {before.get()};
    while (!pending.isEmpty()) {
        TreeNode *node = pending.takeLast();
        if (node->isDir && displaced.contains(node->relPath))
            node->diffState = "removed";
        pending += node->children;
    }
    setBadge(plan->actions.size());
    const std::shared_ptr<TreeNode> roots[] = {before, after};
    for (int i = 0; i < 2; ++i) {
        models[i]->setRoot(roots[i]);
        if (inventory->totalFiles < 40)
            trees[i]->expandAll();
        else
            trees[i]->expandToDepth(0);
    }
    showDetails(nullptr);
}

void PreviewPanel::setDark(bool value) {
    dark = value;
    for (DiffItemDelegate *delegate : delegates)
        delegate->dark = value;
    for (FolderTree *tree : trees)
        tree->viewport()->update();
    refreshLegend();
    if (badge->isVisible() && plan)
        setBadge(plan->actions.size());
}

bool PreviewPanel::renameNode(TreeNode *node, const QString &name) {
    if (!plan || pendingEdit)
        return false;
    const QString old = node->relPath;
    const QString parent = parentOf(old);
    const QString renamed = parent.isEmpty() ? name : parent + "/" + name;
    if (node->isDir && node->diffState != "created_dir")
        return moveNode(node, renamed);
    QVector<PlanAction> actions = plan->actions;
    bool changed = false;
    for (PlanAction &action : actions) {
        if (action.type == "trash")
            continue;  // its dst names the copy that stays, not a destination
        if (action.dst == old || (node->isDir && action.dst.startsWith(old + "/"))) {
            action.dst = renamed + action.dst.mid(old.size());
            action.reason = "Destination edited in preview";
            changed = true;
        }
    }
    if (!changed && !node->isDir) {
        actions.append({"rename", old, renamed, QString(), "Renamed in preview", {}});
        changed = true;
    }
    return changed && commit(actions);
}

QMenu *PreviewPanel::menuFor(const QModelIndex &index) {
    auto *node = index.data(Qt::UserRole).value<TreeNode *>();
    if (!plan || !node || node->isDir)
        return nullptr;
    auto *menu = new QMenu(this);
    menu->addAction("Move to new folder…", this, [this, node] { askNewFolder(node); });
    return menu;
}

void PreviewPanel::askNewFolder(TreeNode *node) {
    bool accepted = false;
    QString name;
    if (askFolderName)
        accepted = askFolderName(node->name, name);
    else
        name = QInputDialog::getText(this, "Move to new folder", QString("New folder for %1:").arg(node->name),
                                     QLineEdit::Normal, QString(), &accepted);
    if (accepted && !name.trimmed().isEmpty())
        moveToNewFolder(node, name.trimmed());
}

bool PreviewPanel::moveToNewFolder(TreeNode *node, const QString &name) {
    if (!validFilename || !validFilename(name)) {
        emit editRejected(QString("\"%1\" can't be used as a folder name").arg(name));
        return false;
    }
    if (node->parent) {
        for (TreeNode *child : node->parent->children) {
            if (child != node && child->name.toCaseFolded() == name.toCaseFolded()) {
                emit editRejected(QString("something named \"%1\" is already in this folder").arg(name));
                return false;
            }
        }
    }
    const QString parent = node->parent ? node->parent->relPath : QString();
    const QString target = parent.isEmpty() ? name + "/" + node->name : parent + "/" + name + "/" + node->name;
    if (!moveNode(node, target))
        return false;
    QTimer::singleShot(0, this, [this, target] { reveal(target); });
    return true;
}

void PreviewPanel::reveal(const QString &relPath) {
    TreeNode *node = models[1]->findNode(relPath);
    if (!node)
        return;
    const QModelIndex index = models[1]->indexOf(node);
    for (QModelIndex parent = index.parent(); parent.isValid(); parent = parent.parent())
        trees[1]->expand(parent);
    trees[1]->setCurrentIndex(index);
    trees[1]->scrollTo(index);
}

bool PreviewPanel::moveNode(TreeNode *node, const QString &newRel, std::optional<int> index) {
    if (!plan || pendingEdit)
        return false;
    const bool nested = node->isDir && newRel.startsWith(node->relPath + "/");
    if (nested || (newRel == node->relPath && !index))
        return false;
    QVector<PlanAction> actions = plan->actions;
    QSet<QString> moved = displaced;
    if (newRel != node->relPath && node->isDir)
        retargetFolder(node, newRel, actions, moved);
    else if (newRel != node->relPath && !retargetFile(node, newRel, actions))
        return false;
    return commit(actions, placedOrder(node, newRel, index), moved);
}

bool PreviewPanel::retargetFile(TreeNode *node, const QString &newRel, QVector<PlanAction> &actions) {
    const QString source = node->hasAction ? node->action.src : node->relPath;
    // Moving a duplicate in the preview means keeping it: it no longer goes to the Trash.
    actions.erase(std::remove_if(actions.begin(), actions.end(),
                                 [&](const PlanAction &action) { return action.type == "trash" && action.src == source; }),
                  actions.end());
    if (newRel == source) {
        const qsizetype before = actions.size();
        actions.erase(std::remove_if(actions.begin(), actions.end(),
                                     [&](const PlanAction &action) { return action.type != "trash" && action.dst == node->relPath; }),
                      actions.end());
        return actions.size() != before;
    }
    bool changed = false;
    for (PlanAction &action : actions) {
        if (action.type != "trash" && action.dst == node->relPath) {
            action.dst = newRel;
            action.type = "move";
            action.reason = "Moved in preview";
            changed = true;
        }
    }
    if (!changed)
        actions.append({"move", source, newRel, QString(), "Moved in preview", {}});
    return true;
}

static QVector<TreeNode *> filesUnder(TreeNode *node) {
    QVector<TreeNode *> pending = node->children, files;
    while (!pending.isEmpty()) {
        TreeNode *current = pending.takeLast();
        if (current->isDir)
            pending += current->children;
        else
            files.append(current);
    }
    return files;
}

void PreviewPanel::retargetFolder(TreeNode *node, const QString &newRel, QVector<PlanAction> &actions, QSet<QString> &moved) {
    const QString prefix = node->relPath + "/";
    for (PlanAction &action : actions) {
        if (action.type != "trash" && (action.dst == node->relPath || action.dst.startsWith(prefix))) {
            action.dst = newRel + action.dst.mid(node->relPath.size());
            if (action.type != "mkdir")
                action.type = "move";
            action.reason = "Moved in preview";
        }
    }
    QSet<QString> known;
    for (const PlanAction &action : actions)
        if (action.type != "mkdir")
            known.insert(action.src);
    for (TreeNode *file : filesUnder(node)) {
        const QString suffix = file->relPath.mid(prefix.size());
        const QString destination = suffix.isEmpty() ? newRel : newRel + "/" + suffix;
        const QString source = file->hasAction ? file->action.src : file->relPath;
        if (known.contains(source) || destination == source)
            continue;
        actions.append({"move", source, destination, QString(), "Moved in preview", {}});
        known.insert(source);
    }
    for (const QString &directory : inventory->directories) {
        if (directory != node->relPath && !directory.startsWith(prefix))
            continue;
        const QString destination = newRel + directory.mid(node->relPath.size());
        if (destination == directory) {
            moved.remove(directory);
            continue;
        }
        moved.insert(directory);
        const bool covered = std::any_of(actions.begin(), actions.end(), [&](const PlanAction &action) {
            return action.dst.startsWith(destination + "/") || action.dst == destination;
        });
        if (!covered && !QFileInfo(QDir(plan->root).filePath(destination)).isDir())
            actions.append({"mkdir", directory, destination, QString(), "Moved in preview", {}});
    }
    settleFolders(actions, moved);
}

void PreviewPanel::settleFolders(QVector<PlanAction> &actions, QSet<QString> &moved) {
    QVector<PlanAction> kept;
    for (const PlanAction &action : actions) {
        const bool samePlace = action.src == action.dst;
        const bool restored = action.type == "mkdir" && QFileInfo(QDir(plan->root).filePath(action.dst)).isDir();
        if (!samePlace && !restored)
            kept.append(action);
    }
    for (const QString &directory : QSet<QString>(moved)) {
        bool away = false;
        for (const PlanAction &action : kept) {
            const bool sourced = action.src == directory || action.src.startsWith(directory + "/");
            const bool placed = action.dst == directory || action.dst.startsWith(directory + "/");
            if (action.type == "mkdir" && action.src == directory && action.dst != directory)
                away = true;
            if ((action.type == "move" || action.type == "rename") && sourced && !placed)
                away = true;
        }
        if (!away)
            moved.remove(directory);
    }
    actions = kept;
}

static void capture(TreeNode *root, Order &order) {
    QVector<TreeNode *> pending = {root};
    while (!pending.isEmpty()) {
        TreeNode *current = pending.takeLast();
        QStringList children;
        for (TreeNode *child : current->children) {
            children.append(child->relPath);
            if (child->isDir)
                pending.append(child);
        }
        order.insert(current->relPath, children);
    }
}

static Order renamePaths(const Order &order, const QString &old, const QString &renamed) {
    Order updated;
    auto moved = [&](const QString &path) {
        return path == old || path.startsWith(old + "/") ? renamed + path.mid(old.size()) : path;
    };
    for (auto it = order.begin(); it != order.end(); ++it) {
        QStringList children;
        for (const QString &child : it.value())
            children.append(moved(child));
        updated.insert(moved(it.key()), children);
    }
    return updated;
}

std::optional<Order> PreviewPanel::placedOrder(TreeNode *node, const QString &newRel, std::optional<int> index) {
    TreeNode *root = models[1]->root.get();
    if (!root || (!index && !order))
        return order;
    Order placed;
    if (order)
        placed = *order;
    else
        capture(root, placed);
    const QString oldParent = node->parent ? node->parent->relPath : QString();
    QStringList &siblings = placed[oldParent];
    const int oldIndex = siblings.indexOf(node->relPath);
    if (oldIndex >= 0)
        siblings.removeAt(oldIndex);
    const QString newParent = parentOf(newRel);
    QStringList &destination = placed[newParent];
    int position = index ? *index : destination.size();
    if (index && oldParent == newParent && oldIndex >= 0 && oldIndex < position)
        --position;
    if (!destination.contains(newRel))
        destination.insert(qBound(0, position, int(destination.size())), newRel);
    if (node->isDir && node->relPath != newRel)
        placed = renamePaths(placed, node->relPath, newRel);
    return placed;
}

bool PreviewPanel::commit(QVector<PlanAction> actions, std::optional<Order> newOrder, std::optional<QSet<QString>> newDisplaced) {
    if (!plan || pendingEdit)
        return false;
    QVector<PlanAction> checked;
    QString reason;
    if (!checkEdit || !checkEdit(actions, checked, reason)) {
        emit editRejected(reason);
        return false;
    }
    auto candidate = std::make_shared<Plan>();
    candidate->root = plan->root;
    candidate->warnings = plan->warnings;
    candidate->actions = checked;
    QSet<QString> sources;
    for (const PlanAction &action : checked)
        sources.insert(action.src);
    for (const QString &path : inventory->entries)
        if (!sources.contains(path) && !sources.contains(path.section('/', 0, 0)))
            ++candidate->excludedCount;
    // Qt must close the editor before the model resets. The preview can change in the meantime.
    pendingEdit = true;
    QTimer::singleShot(0, this, [this, original = plan, candidate, newOrder, newDisplaced] {
        pendingEdit = false;
        if (plan != original)
            return;
        if (newOrder)
            order = newOrder;
        if (newDisplaced)
            displaced = *newDisplaced;
        setPlan(inventory, candidate);
        emit planChanged();
    });
    return true;
}
