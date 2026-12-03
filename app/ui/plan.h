// The scan result as the window holds it: the inventory, the plan and the nodes of the preview trees.
#pragma once
#include <QHash>
#include <QLocale>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <memory>

// A count as the window shows it: 1234567 is "1,234,567", whatever the system's language.
inline QString grouped(qlonglong count) { return QLocale(QLocale::English, QLocale::UnitedStates).toString(count); }

struct PlanAction {
    QString type, src, dst, category, reason;
    // The source file's identity when it was scanned; empty for an action added in the preview.
    QVector<qint64> identity;
};

struct Inventory {
    QString root;
    QStringList entries;  // relative file paths
    QStringList directories;
    QStringList protectedDirs;
    QHash<QString, QString> notes;  // the survey's short description of each judged folder
    int totalFiles = 0;
    int skippedCount = 0;
    int errorCount = 0;
    bool authorized = false;  // the scan recorded the folder snapshots that an apply needs
};

struct Plan {
    QString root;
    QVector<PlanAction> actions;
    QStringList warnings;
    int excludedCount = 0;
};

struct TreeNode {
    QString name;
    bool isDir = false;
    QString relPath;
    QVector<TreeNode *> children;
    TreeNode *parent = nullptr;
    QString diffState = QStringLiteral("unchanged");
    bool hasAction = false;
    PlanAction action;
    ~TreeNode() { qDeleteAll(children); }
};
Q_DECLARE_METATYPE(TreeNode *)
Q_DECLARE_METATYPE(std::shared_ptr<Inventory>)
Q_DECLARE_METATYPE(std::shared_ptr<Plan>)
