#include "preview_tree.h"

#include <QFileInfo>
#include <algorithm>
#include <functional>

QString parentOf(const QString &relPath) {
    const int slash = relPath.lastIndexOf('/');
    return slash < 0 ? QString() : relPath.left(slash);
}

namespace {
std::shared_ptr<TreeNode> tree(const Inventory &inventory, const Plan *plan, const std::optional<Order> &order,
                               const QSet<QString> &displaced) {
    auto root = std::make_shared<TreeNode>();
    root->name = QFileInfo(inventory.root).fileName();
    root->isDir = true;
    QHash<QString, TreeNode *> nodes;
    nodes.insert(QString(), root.get());

    auto insert = [&](const QString &relative, bool isDir, const PlanAction *action) {
        const QStringList parts = relative.split('/');
        QString current;
        for (int index = 0; index < parts.size(); ++index) {
            const QString parentPath = current;
            current = index ? current + "/" + parts[index] : parts[index];
            if (!nodes.contains(current)) {
                TreeNode *parent = nodes.value(parentPath);
                const bool directory = isDir || index < parts.size() - 1;
                auto *node = new TreeNode;
                node->name = parts[index];
                node->isDir = directory;
                node->relPath = current;
                node->parent = parent;
                if (action)
                    node->diffState = directory ? "created_dir" : "new";
                else if (!plan && directory && displaced.contains(current))
                    node->diffState = "removed";
                parent->children.append(node);
                nodes.insert(current, node);
            }
        }
        TreeNode *node = nodes.value(relative);
        if (action) {
            node->hasAction = true;
            node->action = *action;
        }
        return node;
    };

    // Displaced folders appear struck through in Before and are omitted from After.
    for (const QString &directory : inventory.directories) {
        if (!plan || !displaced.contains(directory))
            insert(directory, true, nullptr);
    }
    QSet<QString> moves;
    if (plan) {
        for (const PlanAction &action : plan->actions)
            if (action.type == "move" || action.type == "rename")
                moves.insert(action.src);
    }
    for (const QString &entry : inventory.entries) {
        if (!moves.contains(entry))
            insert(entry, false, nullptr);
    }
    if (plan) {
        for (const PlanAction &action : plan->actions) {
            if (action.type == "trash") {
                // A duplicate stays visible where it is, marked as leaving for the Trash.
                TreeNode *node = insert(action.src, false, nullptr);
                node->diffState = "trashed";
                node->hasAction = true;
                node->action = action;
            } else {
                insert(action.dst, action.type == "mkdir", &action);
            }
        }
    }

    std::function<void(TreeNode *)> sort = [&](TreeNode *node) {
        if (node->children.isEmpty())
            return;
        QHash<QString, int> ranks;
        if (order) {
            const QStringList listed = order->value(node->relPath);
            for (int index = 0; index < listed.size(); ++index)
                ranks.insert(listed[index], index);
        }
        struct Key {
            int group, rank;
            QString folded;
        };
        QVector<std::pair<Key, TreeNode *>> keyed;
        keyed.reserve(node->children.size());
        for (TreeNode *child : node->children) {
            const auto found = ranks.constFind(child->relPath);
            const Key key = found != ranks.constEnd() ? Key{0, found.value(), child->name.toCaseFolded()}
                                                      : Key{1, child->isDir ? 0 : 1, child->name.toCaseFolded()};
            keyed.append({key, child});
        }
        std::stable_sort(keyed.begin(), keyed.end(), [](const auto &a, const auto &b) {
            if (a.first.group != b.first.group)
                return a.first.group < b.first.group;
            if (a.first.rank != b.first.rank)
                return a.first.rank < b.first.rank;
            return a.first.folded < b.first.folded;
        });
        for (int index = 0; index < keyed.size(); ++index)
            node->children[index] = keyed[index].second;
        for (TreeNode *child : node->children)
            sort(child);
    };
    sort(root.get());
    return root;
}
}  // namespace

void buildTrees(const Inventory &inventory, const Plan &plan, const std::optional<Order> &order,
                const QSet<QString> &displaced, std::shared_ptr<TreeNode> &before, std::shared_ptr<TreeNode> &after) {
    before = tree(inventory, nullptr, std::nullopt, displaced);
    after = tree(inventory, &plan, order, displaced);
}
