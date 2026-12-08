#include "workbench.hpp"
#include "../theme/theme.hpp"
#include "icons.hpp"
#include <QJsonDocument>
namespace ui {
namespace {
struct Entry {
    const char* id;
    const char* title;
    const char* area;
};
constexpr Entry entries[] = {{"schema", "Deployment & schema", "Project"},
                             {"network", "Topology & paths", "Network"},
                             {"overview", "Overview", "Monitor"},
                             {"traffic", "Traffic", "Monitor"},
                             {"scope", "Scope", "Monitor"},
                             {"devices", "Device signals", "Monitor"},
                             {"console", "Frame console", "Operate"},
                             {"transactions", "Transactions", "Operate"},
                             {"streams", "Object transfers", "Operate"},
                             {"publisher", "SAMPLE publisher", "Operate"},
                             {"operations", "Operations", "Operate"},
                             {"lab", "Simulation", "Lab"},
                             {"replay", "Records & replay", "Sessions"}};
constexpr const char* areas[] = {"Project", "Network", "Monitor", "Operate", "Lab", "Sessions"};
const Entry* entry(const QString& key) {
    for (auto& e : entries)
        if (key == e.id)
            return &e;
    return nullptr;
}
QString label(const char* s) {
    return QCoreApplication::translate("Workbench", s);
}
} // namespace
QDockWidget* Workbench::dock(QString key, QString title, Qt::DockWidgetArea area, QWidget* w) {
    auto* pane = new QDockWidget(title, &window_);
    pane->setObjectName(key);
    pane->setWidget(w);
    window_.addDockWidget(area, pane);
    return pane;
}
Workbench::Workbench(QMainWindow& w, WorkspaceContext& context)
    : window_(w), context_(context), settings_("X-Gen-Lab", "XLink Studio"), commands(&w) {
    applyTheme(settings_.value("appearance/dark", true).toBool());
    docs_ = new Documents(&w);
    w.setCentralWidget(docs_);
    file_ = w.menuBar()->addMenu(label("File"));
    view_ = w.menuBar()->addMenu(label("View"));
    auto* tools = w.menuBar()->addMenu(label("Tools"));
    auto* help = w.menuBar()->addMenu(label("Help"));
    help->addAction(label("About XLink Studio"), &w, [&w] {
        QMessageBox::about(&w, "XLink Studio", QCoreApplication::applicationVersion());
    });
    activity_ = new QToolBar(label("Workspaces"), &w);
    activity_->setObjectName("activity");
    activity_->setMovable(false);
    activity_->setAllowedAreas(Qt::LeftToolBarArea);
    activity_->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    w.addToolBar(Qt::LeftToolBarArea, activity_);
    areas_ = new QActionGroup(&w);
    activity_->setIconSize(QSize(22, 22));
    for (int i = 0; i < 6; ++i) {
        QString area = areas[i];
        auto* a = activity_->addAction(QIcon(new WorkspaceIcon(static_cast<ToolIcon>(i))),
                                       label(areas[i]));
        a->setData(area);
        a->setCheckable(true);
        areas_->addAction(a);
        QObject::connect(a, &QAction::triggered, &w, [this, area] { activate(area, true); });
    }
    auto* spacer = new QWidget;
    spacer->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    activity_->addWidget(spacer);
    auto* settings =
        activity_->addAction(QIcon(new WorkspaceIcon(ToolIcon::Settings)), label("Settings"));
    auto* container = new QWidget;
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(4, 4, 4, 4);
    search_ = new QLineEdit;
    search_->setPlaceholderText(label("Find object or document"));
    layout->addWidget(search_);
    tree_ = new QTreeView;
    tree_->setHeaderHidden(true);
    tree_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    objects_ = new QStandardItemModel(tree_);
    filtered_ = new QSortFilterProxyModel(tree_);
    filtered_->setSourceModel(objects_);
    filtered_->setFilterCaseSensitivity(Qt::CaseInsensitive);
    filtered_->setRecursiveFilteringEnabled(true);
    tree_->setModel(filtered_);
    layout->addWidget(tree_);
    explorer_ = dock("explorer", label("Explorer"), Qt::LeftDockWidgetArea, container);
    details_ = new QPlainTextEdit;
    details_->setReadOnly(true);
    details_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    auto* inspection = new QTabWidget;
    properties_ = new QTreeWidget;
    properties_->setHeaderLabels({label("Property"), label("Value")});
    properties_->setRootIsDecorated(true);
    inspection->addTab(properties_, label("Properties"));
    inspection->addTab(details_, label("Details"));
    inspector_ = dock("inspector", label("Inspector"), Qt::RightDockWidgetArea, inspection);
    log_ = new QListWidget;
    auto* bottom = bottom_tabs_ = new QTabWidget;
    problems_ = new QListWidget;
    bottom->addTab(log_, label("Activity log"));
    bottom->addTab(problems_, label("Problems"));
    bottom_ = dock("events", label("Activity"), Qt::BottomDockWidgetArea, bottom);
    QObject::connect(search_, &QLineEdit::textChanged, &w, [this](const QString& s) {
        filtered_->setFilterFixedString(s);
        tree_->expandAll();
    });
    QObject::connect(tree_, &QTreeView::activated, &w,
                     [this](QModelIndex i) { open(i.data(Qt::UserRole + 1).toString()); });
    QObject::connect(
        tree_->selectionModel(), &QItemSelectionModel::currentChanged, &w, [this](auto i, auto) {
            auto detail = i.data(Qt::UserRole + 2).toString();
            auto node = i.data(Qt::UserRole + 4).toList();
            auto path = i.data(Qt::UserRole + 3).toString();
            if (!path.isEmpty()) {
                std::optional<studio::NodeIdentity> id;
                if (node.size() == 3)
                    id = studio::NodeIdentity{uint16_t(node[0].toUInt()),
                                              uint16_t(node[1].toUInt()), node[2].toULongLong()};
                context_.select(id ? "node" : "project", path, id);
            }

            if (!detail.isEmpty())
                inspect(i.data().toString(), label("Declared"), detail);
        });
    QObject::connect(&context_, &WorkspaceContext::selectionChanged, &w, [this] { locate(); });
    docs_->selected = [this](QString id) {
        if (id.startsWith("monitor/") && !restoring_ && active_ != "Monitor")
            activate("Monitor", false);
        else if (auto e = entry(id); e && !restoring_ && active_ != e->area)
            activate(e->area, false);
    };
    auto add = [&](QMenu* m, QString name, QKeySequence key, auto fn) {
        auto* a = commands.add(name, key, fn);
        m->addAction(a);
        return a;
    };
    add(tools, label("Command palette"), QKeySequence("Ctrl+Shift+P"),
        [this] { commands.palette(); });
    auto search = [this] {
        explorer_->show();
        search_->setFocus();
        search_->selectAll();
    };
    add(view_, label("Find object or document"), QKeySequence("Ctrl+P"), search);
    add(view_, label("Find in project"), QKeySequence("Ctrl+Shift+F"), [this, search] {
        activate("Project", false);
        search();
    });
    add(view_, label("Find in document"), QKeySequence::Find, [this, search] {
        auto* field = window_.centralWidget()->findChild<QLineEdit*>("documentSearch");
        if (field && field->isVisible()) {
            field->setFocus();
            field->selectAll();
        } else
            search();
    });
    add(view_, label("Toggle explorer"), QKeySequence("Ctrl+B"),
        [this] { explorer_->setVisible(!explorer_->isVisible()); });
    add(view_, label("Toggle activity log"), QKeySequence("Ctrl+J"),
        [this] { bottom_->setVisible(!bottom_->isVisible()); });
    view_->addAction(inspector_->toggleViewAction());
    add(view_, label("Split horizontally"), {}, [this] { docs_->split(Qt::Horizontal); });
    add(view_, label("Split vertically"), {}, [this] { docs_->split(Qt::Vertical); });
    add(view_, label("Next document"), QKeySequence("Ctrl+Tab"), [this] { docs_->next(); });
    const char* presets[] = {"Project design", "Online debugging", "Network diagnosis",
                             "Offline analysis"};
    auto* layouts = view_->addMenu(label("Layouts"));
    for (int i = 0; i < 4; ++i)
        add(layouts, label(presets[i]), {}, [this, i] { preset(i); });
    add(layouts, label("Save layout"), {}, [this] { save(); });
    auto* theme = add(tools, label("Dark theme"), {}, [this] {
        bool dark = !settings_.value("appearance/dark", true).toBool();
        settings_.setValue("appearance/dark", dark);
        applyTheme(dark);
    });
    auto* languages = tools->addMenu(label("Language"));
    for (auto pair : {std::pair{QStringLiteral("English"), QStringLiteral("en")},
                      std::pair{QStringLiteral("简体中文"), QStringLiteral("zh_CN")}})
        add(languages, pair.first, {}, [this, code = pair.second] {
            settings_.setValue("appearance/language", code);
            notify(label("Language changes take effect on restart."));
        });
    theme->setCheckable(true);
    theme->setChecked(settings_.value("appearance/dark", true).toBool());
    QObject::connect(settings, &QAction::triggered, &w, [this, tools] {
        tools->popup(activity_->mapToGlobal(QPoint(activity_->width(), activity_->height() - 50)));
    });
}
void Workbench::add(QString id, QWidget* widget) {
    if (auto e = entry(id))
        docs_->add(id, label(e->title), widget);
}
void Workbench::open(QString id) {
    if (entry(id))
        docs_->open(id);
}
void Workbench::activate(const QString& area, bool openDefault) {
    active_ = area;
    for (auto* a : areas_->actions())
        a->setChecked(a->data() == area);
    explorer_->setWindowTitle(label("Explorer") + " · " + label(area.toLatin1().constData()));
    search_->clear();
    populate();
    if (openDefault)
        for (auto& e : entries)
            if (area == e.area) {
                docs_->open(e.id);
                break;
            }
}
void Workbench::populate() {
    objects_->clear();
    for (auto& e : entries)
        if (active_ == e.area) {
            auto* item = new QStandardItem(label(e.title));
            item->setData(e.id, Qt::UserRole + 1);
            objects_->appendRow(item);
        }
    if (active_ != "Project" && active_ != "Network")
        return;
    for (const char* field : {"devices", "interfaces", "links", "schemas", "flows", "services",
                              "bindings", "network"}) {
        if (!project_.contains(field))
            continue;
        auto* group = new QStandardItem(label(field));
        objects_->appendRow(group);
        const auto& data = project_.at(field);
        std::function<void(QStandardItem*, const studio::Json&, QString)> append =
            [&](auto* parent, const auto& value, QString path) {
                QString name = path.section('/', -1);
                if (value.is_object())
                    for (auto key : {"name", "uid", "id"})
                        if (value.contains(key)) {
                            auto& x = value.at(key);
                            name = x.is_string()
                                       ? QString::fromStdString(x.template get<std::string>())
                                       : QString::fromStdString(x.dump());
                            break;
                        }
                auto* row = new QStandardItem(name);
                parent->appendRow(row);
                row->setData(path, Qt::UserRole + 3);
                if (value.is_object() && value.contains("domain") && value.contains("generation") &&
                    value.contains("id")) {
                    row->setData(
                        QVariantList{value.at("domain").template get<unsigned>(),
                                     value.at("id").template get<unsigned>(),
                                     QVariant::fromValue(qulonglong(
                                         value.at("generation").template get<uint64_t>()))},
                        Qt::UserRole + 4);
                }

                row->setData(active_ == "Project" ? "schema" : "network", Qt::UserRole + 1);
                row->setData(revision_ + "  " + path + "\n\n" +
                                 QString::fromStdString(value.dump(2)),
                             Qt::UserRole + 2);
                if (value.is_object())
                    for (auto key : {"runtimes", "nodes", "endpoints"})
                        if (value.contains(key))
                            for (size_t j = 0; j < value.at(key).size(); ++j)
                                append(row, value.at(key)[j],
                                       path + "/" + key + "/" + QString::number(j));
            };
        for (auto it = data.begin(); it != data.end(); ++it) {
            auto key = data.is_array() ? QString::number(it - data.begin())
                                       : QString::fromStdString(it.key());
            append(group, *it, "/" + QString(field) + "/" + key);
        }
    }
    tree_->expandToDepth(0);
}
Workbench::~Workbench() {
    docs_->selected = {};
}
void Workbench::locate() {
    auto& ref = context_.selection();
    if (!ref || !ref->node)
        return;
    auto node = *ref->node;
    auto values = QVariantList{uint(node.domain), uint(node.node),
                               QVariant::fromValue(qulonglong(node.generation))};
    auto matches = filtered_->match(filtered_->index(0, 0), Qt::UserRole + 4, values, 1,
                                    Qt::MatchExactly | Qt::MatchRecursive);
    if (!matches.isEmpty()) {
        QSignalBlocker guard(tree_->selectionModel());
        tree_->setCurrentIndex(matches.front());
        tree_->scrollTo(matches.front());
    }
}
void Workbench::project(const studio::Deployment& d) {
    project_ = d.document;
    revision_ = QString::fromStdString(d.revision);
    inspect(revision_, label("Declared"),
            label("Devices") + "     " + QString::number(d.devices.size()) + "\n" +
                label("Interfaces") + "     " + QString::number(d.interfaces.size()) + "\n" +
                label("Flows") + "     " + QString::number(d.flows.size()) + "\n" +
                label("Schemas") + "     " + QString::number(d.schemas.size()) + "\n\n" +
                label("Deployment fingerprint") + "\n" +
                QString::fromStdString(studio::content_digest(d.document)));
    populate();
}
void Workbench::inspect(QString subject, QString evidence, QString detail) {
    details_->setPlainText(subject + "\n" + evidence + "\n\n" + detail);
    properties_->clear();
    new QTreeWidgetItem(properties_, {label("Subject"), subject});
    new QTreeWidgetItem(properties_, {label("Evidence"), evidence});
    auto value = studio::Json::parse(detail.toStdString(), nullptr, false);
    if (value.is_discarded() && detail.contains("\n\n"))
        value = studio::Json::parse(detail.section("\n\n", 1).toStdString(), nullptr, false);
    if (!value.is_object()) {
        new QTreeWidgetItem(properties_, {label("Details"), detail.section('\n', 0, 0)});
        return;
    }
    int remaining = 256;
    std::function<void(QTreeWidgetItem*, const studio::Json&, int)> append =
        [&](QTreeWidgetItem* parent, const studio::Json& object, int depth) {
            for (auto it = object.begin(); it != object.end() && remaining > 0; ++it) {
                --remaining;
                auto key = object.is_array() ? QString::number(it - object.begin())
                                             : QString::fromStdString(it.key());
                auto& field = it.value();
                auto text = field.is_structured()
                                ? QString::number(field.size())
                                : QString::fromStdString(
                                      field.is_string() ? field.get<std::string>() : field.dump());
                auto* row = new QTreeWidgetItem(parent, {key, text});
                if (field.is_structured() && depth < 4)
                    append(row, field, depth + 1);
            }
        };
    append(properties_->invisibleRootItem(), value, 0);
}
void Workbench::operationPanel(QWidget* view) {
    bottom_tabs_->addTab(view, label("Operations"));
}
void Workbench::problem(QString message) {
    if (problems_->count() >= 512)
        delete problems_->takeItem(0);
    problems_->addItem(message);
    notify(std::move(message));
}
void Workbench::notify(QString msg) {
    if (msg.isEmpty())
        return;
    if (log_->count() >= 512)
        delete log_->takeItem(0);
    log_->addItem(QTime::currentTime().toString("HH:mm:ss") + "   " + msg);
    log_->scrollToBottom();
}
void Workbench::freezeHandler(std::function<void()> fn) {
    freeze_ = commands.add(label("Freeze or resume scope"), QKeySequence("F6"), std::move(fn));
    view_->addAction(freeze_);
}
void Workbench::preset(int i) {
    explorer_->show();
    inspector_->setVisible(i != 1);
    bottom_->setVisible(i == 1 || i == 3);
    QJsonArray left, right;
    QString first;
    switch (i) {
    case 0:
        left = {"schema", "network"};
        first = "schema";
        break;
    case 1:
        left = {"traffic", "transactions", "streams"};
        right = {"scope"};
        first = "traffic";
        break;
    case 2:
        left = {"network", "traffic"};
        first = "network";
        break;
    default:
        left = {"replay", "traffic"};
        right = {"scope"};
        first = "replay";
    }
    docs_->restore({{"panes", QJsonArray{QJsonObject{{"ids", left}, {"index", 0}},
                                         QJsonObject{{"ids", right}, {"index", 0}}}},
                    {"sizes", QJsonArray{3, 2}}});
    open(first);
    window_.resizeDocks({explorer_, inspector_}, {230, 260}, Qt::Horizontal);
}
void Workbench::finish() {
    preset(2);
    if (settings_.contains("workbench/v1/state")) {
        window_.restoreGeometry(settings_.value("workbench/v1/geometry").toByteArray());
        window_.restoreState(settings_.value("workbench/v1/state").toByteArray(), 1);
        auto obj = QJsonDocument::fromJson(settings_.value("workbench/v1/documents").toByteArray())
                       .object();
        docs_->restore(obj);
    }
    if (auto e = entry(docs_->current()))
        activate(e->area, false);
    else
        activate("Project", false);
}
void Workbench::save() {
    settings_.setValue("workbench/v1/geometry", window_.saveGeometry());
    settings_.setValue("workbench/v1/state", window_.saveState(1));
    settings_.setValue("workbench/v1/documents",
                       QJsonDocument(docs_->layoutState()).toJson(QJsonDocument::Compact));
}
bool Workbench::exercise() {
    for (auto* a : areas_->actions()) {
        auto pixels = a->icon().pixmap(QSize(22, 22)).toImage();
        if (pixels.isNull() || pixels.pixelColor(0, 0).alpha() != 0)
            return false;
        a->trigger();
        auto* e = entry(docs_->current());
        if (!e || a->data().toString() != e->area)
            return false;
    }
    open("traffic");
    open("scope");
    docs_->split(Qt::Vertical);
    auto state = docs_->layoutState();
    docs_->restore(state);
    if (docs_->current() != "scope" || docs_->orientation() != Qt::Vertical)
        return false;
    auto* p = window_.findChild<QTabWidget*>("documents1");
    if (!p || !p->count())
        return false;
    auto* w = p->currentWidget();
    p->tabCloseRequested(p->currentIndex());
    docs_->open("scope");
    return docs_->current() == "scope" && w && areas_->actions().size() == 6;
}
} // namespace ui
