// AI search graph, file details, and a single-turn chat sidebar.
#pragma once
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QWidget>
#include <functional>

#include "search_graph.h"

class SearchPanel : public QWidget {
    Q_OBJECT
public:
    explicit SearchPanel(QWidget *parent = nullptr);
    void setDark(bool dark);
    void setSearching(bool busy);
    void setExternalBusy(bool busy);
    void setStatus(const QString &message) { response->setText(message); }

    SearchGraphWidget *graph;
    QWidget *scopeBar;
    QLineEdit *folder, *query;
    QPushButton *browseButton, *searchButton, *cancelButton;
    QLabel *metaFileName, *metaType, *metaSize, *metaModified, *metaLocation, *metaAvailability;
    QLabel *latestPrompt, *response, *queryCount;
    void openFile(const QString &path);
    void requestSearch();
    // Replace opening a file with the desktop, and the warning box, in tests.
    std::function<bool(const QString &path)> openUrl;
    std::function<void(const QString &title, const QString &text)> warn;

signals:
    void searchRequested(const QString &query);
    void cancelRequested();

private:
    void buildScopeBar();
    QFrame *buildMetadataPanel();
    QFrame *buildChatPanel();
    void countQuery(const QString &text);
    void refreshControls();
    void updateResponse(const QJsonObject &payload);
    void updateFilePreview(const QJsonObject &record, bool valid);
    void historyViewChanged(bool showing);
    bool busy = false, externalBusy = false, dark = true;
};
