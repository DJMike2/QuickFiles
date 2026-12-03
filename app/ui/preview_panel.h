// Before/After trees, editable destinations, and selected-file details.
#pragma once
#include <QAbstractItemModel>
#include <QLabel>
#include <QStyledItemDelegate>
#include <QTreeView>
#include <QVBoxLayout>
#include <QWidget>
#include <functional>
#include <memory>
#include <optional>

#include "plan.h"
#include "preview_tree.h"

class DiffItemDelegate : public QStyledItemDelegate {
    Q_OBJECT
public:
    explicit DiffItemDelegate(QObject *parent = nullptr) : QStyledItemDelegate(parent) {}
    bool dark = false;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    QWidget *createEditor(QWidget *parent, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
    void setEditorData(QWidget *editor, const QModelIndex &index) const override;
    void updateEditorGeometry(QWidget *editor, const QStyleOptionViewItem &option, const QModelIndex &index) const override;
};

class DiffTreeModel : public QAbstractItemModel {
    Q_OBJECT
public:
    explicit DiffTreeModel(bool editable, QObject *parent = nullptr) : QAbstractItemModel(parent), editable(editable) {}
    std::shared_ptr<TreeNode> root;
    bool editable;
    std::function<bool(TreeNode *, const QString &)> rename;
    std::function<bool(TreeNode *, const QString &, std::optional<int>)> moveTo;
    std::function<bool(const QString &)> validFilename;

    void setRoot(std::shared_ptr<TreeNode> node);
    QModelIndex index(int row, int column, const QModelIndex &parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex &index) const override;
    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    int columnCount(const QModelIndex & = QModelIndex()) const override { return 1; }
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    Qt::DropActions supportedDropActions() const override { return Qt::MoveAction; }
    QStringList mimeTypes() const override;
    QMimeData *mimeData(const QModelIndexList &indexes) const override;
    bool dropMimeData(const QMimeData *data, Qt::DropAction action, int row, int column, const QModelIndex &parent) override;
    bool setData(const QModelIndex &index, const QVariant &value, int role = Qt::EditRole) override;
    QModelIndex indexOf(TreeNode *node) const;
    TreeNode *findNode(const QString &relPath) const;
};

class FolderTree : public QTreeView {
    Q_OBJECT
public:
    using QTreeView::QTreeView;
    std::function<QMenu *(const QModelIndex &)> fileMenu;
    // Replaces opening the menu in tests.
    std::function<void(QMenu *, const QPoint &)> showMenu;

    void contextMenuEvent(QContextMenuEvent *event) override;

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    QModelIndex marginFolder(QMouseEvent *event) const;
};

class PreviewPanel : public QWidget {
    Q_OBJECT
public:
    explicit PreviewPanel(QWidget *parent = nullptr);
    void setPlan(std::shared_ptr<Inventory> inventory, std::shared_ptr<Plan> plan);
    void clear();
    void setDark(bool dark);
    bool moveToNewFolder(TreeNode *node, const QString &name);

    // What the panel asks of the backend: a file's type as people read it, whether a name can be
    // used, and whether an edited plan may stand (the checked actions, or why not).
    std::function<QString(const QString &name, bool isDir, bool executable)> typeLabel;
    std::function<bool(const QString &name)> validFilename;
    std::function<bool(const QVector<PlanAction> &actions, QVector<PlanAction> &checked, QString &reason)> checkEdit;
    // Replaces the "New folder for…" question in tests: fills the name and returns whether it was accepted.
    std::function<bool(const QString &fileName, QString &folderName)> askFolderName;

    std::shared_ptr<Inventory> inventory;
    std::shared_ptr<Plan> plan;
    QVector<DiffTreeModel *> models;
    QVector<FolderTree *> trees;
    QVector<DiffItemDelegate *> delegates;
    QLabel *badge = nullptr;
    QLabel *legend = nullptr;
    QVBoxLayout *details = nullptr;

    // Public for the window's tests.
    QMenu *menuFor(const QModelIndex &index);
    void askNewFolder(TreeNode *node);
    void showDetails(TreeNode *node);
    void setBadge(int count);
    bool commit(QVector<PlanAction> actions, std::optional<Order> order = std::nullopt,
                std::optional<QSet<QString>> displaced = std::nullopt);

signals:
    void planChanged();
    void editRejected(const QString &reason);

private:
    void buildTree(const QString &title, bool editable, class QSplitter *splitter);
    void refreshLegend();
    void row(const QString &label, const QString &value, const QString &color = QString());
    QString typeOf(TreeNode *node) const;
    bool renameNode(TreeNode *node, const QString &name);
    bool moveNode(TreeNode *node, const QString &newRel, std::optional<int> index = std::nullopt);
    void reveal(const QString &relPath);
    bool retargetFile(TreeNode *node, const QString &newRel, QVector<PlanAction> &actions);
    void retargetFolder(TreeNode *node, const QString &newRel, QVector<PlanAction> &actions, QSet<QString> &moved);
    void settleFolders(QVector<PlanAction> &actions, QSet<QString> &moved);
    std::optional<Order> placedOrder(TreeNode *node, const QString &newRel, std::optional<int> index);

    bool pendingEdit = false;
    std::optional<Order> order;
    QSet<QString> displaced;
    bool dark = false;
};
