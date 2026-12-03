// Build both preview trees without touching the filesystem.
#pragma once
#include <QSet>
#include <memory>
#include <optional>

#include "plan.h"

// The order of each folder's children after a manual move: {folder path: child paths}.
using Order = QHash<QString, QStringList>;

void buildTrees(const Inventory &inventory, const Plan &plan, const std::optional<Order> &order,
                const QSet<QString> &displaced, std::shared_ptr<TreeNode> &before, std::shared_ptr<TreeNode> &after);
QString parentOf(const QString &relPath);
