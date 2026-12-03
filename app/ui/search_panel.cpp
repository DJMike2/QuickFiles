#include "search_panel.h"

#include <QDateTime>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLocale>
#include <QMessageBox>
#include <QPalette>
#include <QScrollArea>
#include <QUrl>
#include <QVBoxLayout>

namespace {
const int QUERY_LIMIT = 80;
const int SIDEBAR_WIDTH = 340;

QHash<QString, QString> panelColors(bool dark) {
    if (dark)
        return {{"panel", "#172236"}, {"border", "#344562"}, {"text", "#e6edf7"}, {"sub", "#a9bcd6"}, {"field", "#bbcce2"},
                {"faint", "#8fa8ca"}, {"warn", "#ffd060"}, {"input", "#27364e"}, {"input_text", "#ffffff"},
                {"input_border", "#607594"}, {"button", "#324762"}, {"button_text", "#f8fafc"},
                {"button_border", "#526b8a"}, {"button_hover", "#405c7e"}, {"disabled", "#8996a9"},
                {"disabled_input", "#1d293b"}, {"prompt", "#264b87"}, {"bubble", "#26354b"}, {"bubble_text", "#f1f5f9"}};
    return {{"panel", "#ffffff"}, {"border", "#d5dae1"}, {"text", "#1a1a1a"}, {"sub", "#5a6372"}, {"field", "#3d4654"},
            {"faint", "#7a828f"}, {"warn", "#b7791f"}, {"input", "#f7f8fa"}, {"input_text", "#1a1a1a"},
            {"input_border", "#b8c0cc"}, {"button", "#f0f2f5"}, {"button_text", "#1a1a1a"},
            {"button_border", "#c4cad3"}, {"button_hover", "#e4e8ee"}, {"disabled", "#a0a6b0"},
            {"disabled_input", "#eceff3"}, {"prompt", "#0066cc"}, {"bubble", "#eef1f5"}, {"bubble_text", "#1a1a1a"}};
}

// {name} stands for one of the panel colours.
const char *PANEL_STYLE = R"(
QFrame#fileMetadataPanel, QFrame#searchChatSidebar {
    background: {panel}; border: 1px solid {border}; border-radius: 12px;
}
QFrame#fileMetadataPanel QLabel, QFrame#searchChatSidebar QLabel { color: {text}; background: transparent; }
QScrollArea#panelScroll, QWidget#panelContent { background: {panel}; border: none; }
QFrame#searchChatSidebar QLineEdit {
    background: {input}; color: {input_text}; border: 1px solid {input_border};
    border-radius: 8px; padding: 8px;
}
QFrame#searchChatSidebar QLineEdit:disabled {
    background: {disabled_input}; color: {disabled}; border-color: {border};
}
QFrame#fileMetadataPanel QPushButton, QFrame#searchChatSidebar QPushButton {
    background: {button}; color: {button_text}; border: 1px solid {button_border};
    border-radius: 8px; padding: 7px 9px;
}
QFrame#fileMetadataPanel QPushButton:hover, QFrame#searchChatSidebar QPushButton:hover { background: {button_hover}; }
QFrame#fileMetadataPanel QPushButton:disabled, QFrame#searchChatSidebar QPushButton:disabled { color: {disabled}; }
QFrame#searchChatSidebar QPushButton#searchSendButton {
    background: #2563eb; color: white; border: none; font-weight: 600; padding: 8px 12px;
}
QFrame#searchChatSidebar QPushButton#searchSendButton:disabled {
    background: {disabled_input}; color: {disabled}; border: 1px solid {border};
}
QFrame QLabel#subText { color: {sub}; }
QFrame QLabel#fieldText { color: {field}; }
QFrame QLabel#faintText { color: {faint}; }
QFrame QLabel#promptBubble { background: {prompt}; color: #ffffff; border-radius: 10px; padding: 11px; }
QFrame QLabel#responseBubble { background: {bubble}; color: {bubble_text}; border-radius: 10px; padding: 11px; }
)";

QString panelStyle(bool dark) {
    QString style = QString::fromUtf8(PANEL_STYLE);
    const QHash<QString, QString> colors = panelColors(dark);
    for (auto it = colors.begin(); it != colors.end(); ++it)
        style.replace("{" + it.key() + "}", it.value());
    return style;
}

QString formatFileSize(double bytes) {
    if (bytes < 0)
        return "—";
    if (bytes < 1024)
        return QString::number(bytes, 'f', 0) + " B";
    const QStringList units = {"KB", "MB", "GB", "TB"};
    int unit = -1;
    do {
        bytes /= 1024;
        ++unit;
    } while (bytes >= 1024 && unit < units.size() - 1);
    return QString::number(bytes, 'f', 1) + " " + units[unit];
}

QString formatModified(double value) {
    return QLocale::c().toString(QDateTime::fromSecsSinceEpoch(qint64(value)), "MMM dd, yyyy · hh:mm AP");
}
}  // namespace

SearchPanel::SearchPanel(QWidget *parent) : QWidget(parent) {
    auto *outer = new QHBoxLayout(this);
    outer->setContentsMargins(5, 5, 5, 5);
    outer->setSpacing(6);
    graph = new SearchGraphWidget;
    connect(graph, &SearchGraphWidget::fileClicked, this, &SearchPanel::openFile);
    connect(graph, &SearchGraphWidget::resultsDisplayed, this, &SearchPanel::updateResponse);
    connect(graph, &SearchGraphWidget::historyViewChanged, this, &SearchPanel::historyViewChanged);
    connect(graph, &SearchGraphWidget::fileHovered, this, &SearchPanel::updateFilePreview);
    outer->addWidget(graph, 1);

    // Fixed-width column: file details on top, the one-turn search chat below.
    auto *right = new QWidget;
    right->setFixedWidth(SIDEBAR_WIDTH);
    auto *rightColumn = new QVBoxLayout(right);
    rightColumn->setContentsMargins(0, 0, 0, 0);
    rightColumn->setSpacing(6);
    outer->addWidget(right);
    buildScopeBar();
    rightColumn->addWidget(buildMetadataPanel());
    rightColumn->addWidget(buildChatPanel(), 1);
    setDark(true);
}

void SearchPanel::buildScopeBar() {
    scopeBar = new QWidget;
    scopeBar->setObjectName("scopeBar");
    auto *layout = new QHBoxLayout(scopeBar);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    auto *label = new QLabel("Search in:");
    label->setObjectName("toolbarLabel");
    layout->addWidget(label);
    folder = new QLineEdit;
    folder->setMinimumWidth(200);
    folder->setPlaceholderText("Folder to search…");
    folder->setToolTip("Everything inside this folder and its subfolders is searched");
    layout->addWidget(folder, 1);
    browseButton = new QPushButton("Browse…");
    browseButton->setFixedHeight(28);
    connect(browseButton, &QPushButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getExistingDirectory(this, "Choose a search folder", folder->text());
        if (!chosen.isEmpty())
            folder->setText(chosen);
    });
    layout->addWidget(browseButton);
}

QFrame *SearchPanel::buildMetadataPanel() {
    auto *metadata = new QFrame;
    metadata->setObjectName("fileMetadataPanel");
    metadata->setFixedHeight(245);
    auto *frameLayout = new QVBoxLayout(metadata);
    frameLayout->setContentsMargins(14, 13, 14, 13);
    frameLayout->setSpacing(7);
    auto *heading = new QLabel("File details");
    heading->setStyleSheet("font-size: 18px; font-weight:700;");
    frameLayout->addWidget(heading);
    auto *subheading = new QLabel("Hover over a result circle to inspect its file.");
    subheading->setObjectName("subText");
    subheading->setStyleSheet("font-size:11px;");
    subheading->setWordWrap(true);
    frameLayout->addWidget(subheading);

    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setObjectName("panelScroll");
    scroll->viewport()->setObjectName("panelContent");
    auto *content = new QWidget;
    content->setObjectName("panelContent");
    auto *rows = new QVBoxLayout(content);
    rows->setContentsMargins(2, 6, 2, 3);
    rows->setSpacing(8);
    metaFileName = new QLabel("No file selected");
    metaFileName->setTextFormat(Qt::PlainText);
    metaFileName->setWordWrap(true);
    metaFileName->setStyleSheet("font-weight:700; font-size:14px;");
    rows->addWidget(metaFileName);
    metaType = new QLabel("Type: —");
    metaSize = new QLabel("Size: —");
    metaModified = new QLabel("Last modified: —");
    metaLocation = new QLabel("Location: —");
    metaLocation->setWordWrap(true);
    metaLocation->setTextFormat(Qt::PlainText);
    metaLocation->setTextInteractionFlags(Qt::TextSelectableByMouse);
    for (QLabel *field : {metaType, metaSize, metaModified, metaLocation}) {
        field->setObjectName("fieldText");
        field->setStyleSheet("font-size:11px;");
        rows->addWidget(field);
    }
    metaAvailability = new QLabel("Select a file to see its details.");
    metaAvailability->setWordWrap(true);
    metaAvailability->setObjectName("faintText");
    metaAvailability->setStyleSheet("font-size:10px;");
    rows->addWidget(metaAvailability);
    rows->addStretch(1);
    scroll->setWidget(content);
    frameLayout->addWidget(scroll, 1);
    return metadata;
}

QFrame *SearchPanel::buildChatPanel() {
    auto *sidebar = new QFrame;
    sidebar->setObjectName("searchChatSidebar");
    auto *side = new QVBoxLayout(sidebar);
    side->setContentsMargins(14, 12, 14, 12);
    side->setSpacing(7);
    auto *heading = new QLabel("AI File Search");
    heading->setStyleSheet("font-size: 18px; font-weight: 700;");
    side->addWidget(heading);
    auto *tip = new QLabel("Describe what a file is about, or type part of its name.");
    tip->setWordWrap(true);
    tip->setObjectName("subText");
    tip->setStyleSheet("font-size:11px;");
    side->addWidget(tip);

    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setObjectName("panelScroll");
    scroll->viewport()->setObjectName("panelContent");
    auto *content = new QWidget;
    content->setObjectName("panelContent");
    auto *rows = new QVBoxLayout(content);
    rows->setContentsMargins(0, 4, 0, 3);
    rows->setSpacing(9);
    latestPrompt = new QLabel("Your latest search will appear here.");
    latestPrompt->setWordWrap(true);
    latestPrompt->setTextFormat(Qt::PlainText);
    latestPrompt->setObjectName("promptBubble");
    rows->addWidget(latestPrompt);
    response = new QLabel("Pick a folder in the top bar, then describe the file you want, by topic or by name.");
    response->setTextFormat(Qt::PlainText);
    response->setWordWrap(true);
    response->setObjectName("responseBubble");
    rows->addWidget(response);
    rows->addStretch(1);
    scroll->setWidget(content);
    side->addWidget(scroll, 1);

    auto *footer = new QWidget(sidebar);
    footer->setObjectName("searchFooter");
    footer->setStyleSheet("QWidget#searchFooter {background: transparent;}");
    footer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto *footerLayout = new QVBoxLayout(footer);
    footerLayout->setContentsMargins(0, 5, 0, 0);
    footerLayout->setSpacing(8);
    auto *inputRow = new QHBoxLayout;
    inputRow->setSpacing(7);
    query = new QLineEdit;
    query->setPlaceholderText("Ask about your files…");
    query->setMaxLength(QUERY_LIMIT);
    query->setMinimumHeight(38);
    connect(query, &QLineEdit::returnPressed, this, &SearchPanel::requestSearch);
    connect(query, &QLineEdit::textChanged, this, &SearchPanel::countQuery);
    inputRow->addWidget(query, 1);
    searchButton = new QPushButton("Send");
    searchButton->setObjectName("searchSendButton");
    searchButton->setMinimumWidth(65);
    searchButton->setMinimumHeight(38);
    connect(searchButton, &QPushButton::clicked, this, &SearchPanel::requestSearch);
    inputRow->addWidget(searchButton);
    cancelButton = new QPushButton("Stop");
    connect(cancelButton, &QPushButton::clicked, this, &SearchPanel::cancelRequested);
    cancelButton->hide();
    inputRow->addWidget(cancelButton);
    footerLayout->addLayout(inputRow);
    queryCount = new QLabel;
    queryCount->setAlignment(Qt::AlignRight);
    footerLayout->addWidget(queryCount);
    side->addWidget(footer);
    return sidebar;
}

void SearchPanel::setDark(bool value) {
    dark = value;
    setStyleSheet(panelStyle(dark));
    QPalette palette = query->palette();
    palette.setColor(QPalette::Disabled, QPalette::PlaceholderText, QColor(panelColors(dark)["disabled"]));
    query->setPalette(palette);
    graph->setDark(dark);
    countQuery(query->text());
}

void SearchPanel::countQuery(const QString &text) {
    const bool near = text.size() >= QUERY_LIMIT - 20;
    queryCount->setText(QString("%1/%2").arg(text.size()).arg(QUERY_LIMIT));
    queryCount->setStyleSheet(QString("color:%1; font-size:10px;").arg(panelColors(dark)[near ? "warn" : "faint"]));
}

void SearchPanel::setSearching(bool value) {
    busy = value;
    cancelButton->setVisible(value);
    cancelButton->setEnabled(value);
    refreshControls();
}

void SearchPanel::setExternalBusy(bool value) {
    externalBusy = value;
    refreshControls();
}

void SearchPanel::refreshControls() {
    const bool enabled = !busy && !externalBusy;
    for (QWidget *control : std::initializer_list<QWidget *>{query, searchButton, folder, browseButton})
        control->setEnabled(enabled);
}

void SearchPanel::requestSearch() {
    if (busy || externalBusy)
        return;
    const QString text = query->text().trimmed();
    if (text.isEmpty()) {
        query->setFocus();
        return;
    }
    latestPrompt->setText(text);
    response->setText("Preparing your search…");
    emit searchRequested(text);
}

void SearchPanel::updateResponse(const QJsonObject &payload) {
    response->setText(payload["answer"].toString());
    query->setText(payload["query"].toString());
    latestPrompt->setText(payload["query"].toString());
    folder->setText(payload["root"].toString());
}

void SearchPanel::updateFilePreview(const QJsonObject &record, bool valid) {
    if (!valid) {
        metaFileName->setText("No file selected");
        metaType->setText("Type: —");
        metaSize->setText("Size: —");
        metaModified->setText("Last modified: —");
        metaLocation->setText("Location: —");
        metaAvailability->setText("Hover over a result circle to see file information.");
        return;
    }
    const QString path = record["path"].toString();
    QString fileType = record["type"].toString();
    if (fileType.isEmpty())
        fileType = "File";
    double rawSize = record["size_bytes"].toDouble();
    double rawModified = record["modified"].toDouble();
    // Checking stat does not open or read file contents or load a model.
    const QFileInfo info(path);
    const bool available = info.isFile();
    if (available) {
        rawSize = info.size();
        rawModified = info.lastModified().toSecsSinceEpoch();
    }
    metaFileName->setText(record["name"].toString());
    metaType->setText("Type: " + fileType.toUpper());
    metaSize->setText("Size: " + formatFileSize(rawSize));
    metaModified->setText("Last modified: " + formatModified(rawModified));
    metaLocation->setText("Location: " + path);
    metaAvailability->setText(available ? "Click its circle to open it." : "File not accessible here (moved or deleted).");
}

void SearchPanel::historyViewChanged(bool showing) {
    if (showing) {
        updateFilePreview({}, false);
        latestPrompt->setText("Search History");
        response->setText("Click a search around the center to reopen its results. Click the center node to return.");
    }
}

void SearchPanel::openFile(const QString &path) {
    if (!QFileInfo(path).isFile()) {
        qWarning("Cannot open search result; file is unavailable: %s", qPrintable(path));
        warn ? warn("File unavailable", "File not found:\n" + path) : void(QMessageBox::warning(this, "File unavailable", "File not found:\n" + path));
        return;
    }
    if (!(openUrl ? openUrl(path) : QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).canonicalFilePath())))) {
        qWarning("Desktop service could not open file: %s", qPrintable(path));
        warn ? warn("Cannot open file", "Could not open:\n" + path) : void(QMessageBox::warning(this, "Cannot open file", "Could not open:\n" + path));
    }
}
