#include "editor.hpp"
namespace ui {
using namespace studio;
namespace {
constexpr const char* keys[] = {"name", "type", "offset", "unit", "scale"};
int fieldWidth(const std::string& type) {
    return type == "u8"                     ? 1
           : type == "u16" || type == "i16" ? 2
           : type == "u32" || type == "i32" ? 4
                                            : 0;
}
using Edges = std::multimap<QString, QString>;
Edges references(const Json& project) {
    Edges edges;
    std::map<std::pair<uint16_t, uint16_t>, QString> schemas, nodes;
    std::map<uint32_t, QString> links, interfaces, flows, channels, calls;
    auto each = [&](QString path, auto fn) {
        auto ptr = Json::json_pointer(path.toStdString());
        if (!project.contains(ptr))
            return;
        const auto& items = project.at(ptr);
        for (size_t i = 0; i < items.size(); ++i)
            fn(path + "/" + QString::number(i), items.at(i));
    };
    auto registerIds = [&](QString path, auto& ids) {
        each(path, [&](QString p, const Json& j) { ids.emplace(j.at("id").get<uint32_t>(), p); });
    };
    auto edge = [&](const QString& from, const auto& ids, const auto& key) {
        auto target = ids.find(key);
        if (target != ids.end())
            edges.emplace(from, target->second);
    };
    each("/schemas", [&](QString p, const Json& v) { schemas[{v.at("id"), v.at("version")}] = p; });
    registerIds("/links", links);
    registerIds("/interfaces", interfaces);
    registerIds("/flows", flows);
    registerIds("/network/channels", channels);
    registerIds("/network/rpc", calls);
    each("/interfaces",
         [&](QString p, const Json& v) { edge(p, links, v.at("link").get<uint32_t>()); });
    each("/devices", [&](QString device, const Json&) {
        each(device + "/runtimes", [&](QString runtime, const Json& r) {
            for (const auto& id : r.value("interfaces", Json::array()))
                edge(runtime, interfaces, id.get<uint32_t>());
            each(runtime + "/nodes",
                 [&](QString p, const Json& n) { nodes[{n.at("domain"), n.at("id")}] = p; });
        });
    });
    auto node = [&](QString from, const Json& address) {
        if (address.is_array() && address.size() >= 2)
            edge(from, nodes,
                 std::pair{address.at(0).get<uint16_t>(), address.at(1).get<uint16_t>()});
    };
    auto service = [&](QString p, const Json& v) {
        for (auto key : {"request_schema", "response_schema"})
            if (v.contains(key) && v.at(key).is_array())
                edge(p, schemas, v.at(key).get<std::pair<uint16_t, uint16_t>>());
        for (auto key : {"source", "target"})
            if (v.contains(key))
                node(p, v.at(key));
        if (v.contains("interface"))
            edge(p, interfaces, v.at("interface").get<uint32_t>());
    };
    each("/flows", [&](QString p, const Json& v) {
        edge(p, schemas,
             std::pair{v.at("schema").get<uint16_t>(), v.at("version").get<uint16_t>()});
        if (project.at("format") == 2) {
            node(p, v.at("source"));
            node(p, v.at("destination"));
        }
    });
    each("/services", service);
    each("/bindings", [&](QString p, const Json& v) {
        edge(p, flows, v.at("flow").get<uint32_t>());
        edge(p, interfaces, v.at("interface").get<uint32_t>());
    });
    each("/network/channels", [&](QString p, const Json& v) {
        edge(p, interfaces, v.at("interface").get<uint32_t>());
        node(p, v.at("a"));
        node(p, v.at("b"));
    });
    each("/network/rpc", [&](QString p, const Json& v) {
        service(p, v);
        for (auto key : {"forward", "feedback"})
            for (auto& c : v.at(key))
                edge(p, channels, c.get<uint32_t>());
    });
    each("/network/groups", [&](QString p, const Json& v) {
        node(p, v.at("source"));
        for (auto& n : v.at("subscribers"))
            node(p, n);
        for (auto& c : v.at("tree"))
            edge(p, channels, c.get<uint32_t>());
    });
    each("/network/gateways", [&](QString p, const Json& v) {
        for (auto key : {"upstream", "downstream"})
            edge(p, calls, v.at(key).get<uint32_t>());
    });
    return edges;
}
} // namespace
ProjectEditor::ProjectEditor(QWidget* parent) : QWidget(parent) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* bar = new QHBoxLayout;
    schemas_ = new QComboBox;
    schemas_->setObjectName("schemaPicker");
    bar->addWidget(schemas_, 1);
    auto* add = add_field_ = new QPushButton(tr("Add field"));
    auto* del = remove_field_ = new QPushButton(tr("Remove field"));
    bar->addWidget(add);
    bar->addWidget(del);
    outer->addLayout(bar);
    auto* tabs = new QTabWidget;
    resources_ = new QTreeView;
    resources_->setObjectName("draftResources");
    objects_ = new QStandardItemModel(resources_);
    resources_->setModel(objects_);
    resources_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    resources_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(resources_, &QTreeView::customContextMenuRequested, this, [this](QPoint pos) {
        editResource(resources_->indexAt(pos), resources_->viewport()->mapToGlobal(pos));
    });
    tabs->addTab(resources_, tr("Resources"));
    auto* table = new QTableView;
    fields_ = new QStandardItemModel(table);
    table->setObjectName("schemaFields");
    table->setModel(fields_);
    table->horizontalHeader()->setStretchLastSection(true);
    tabs->addTab(table, tr("Fields"));
    layout_ = new QPlainTextEdit;
    layout_->setReadOnly(true);
    tabs->addTab(layout_, tr("Byte layout"));
    source_ = new QPlainTextEdit;
    source_->setObjectName("projectSource");
    source_->setLineWrapMode(QPlainTextEdit::NoWrap);
    tabs->addTab(source_, tr("Source"));
    changes_ = new QPlainTextEdit;
    changes_->setReadOnly(true);
    tabs->addTab(changes_, tr("Deployment diff"));
    sdk_report_ = new QPlainTextEdit;
    sdk_report_->setReadOnly(true);
    tabs->addTab(sdk_report_, tr("SDK deployment"));
    outer->addWidget(tabs);
    status_ = new QLabel;
    status_->setWordWrap(true);
    outer->addWidget(status_);
    connect(schemas_, &QComboBox::currentIndexChanged, this, [this] {
        if (!syncing_)
            refresh(schemas_->currentIndex());
    });
    connect(source_, &QPlainTextEdit::textChanged, this, [this] {
        if (syncing_)
            return;
        try {
            auto candidate = Json::parse(source_->toPlainText().toStdString());
            if (!candidate.contains("schemas") || !candidate.at("schemas").is_array())
                throw std::invalid_argument("Expected schemas array");
            draft_ = std::move(candidate);
            refresh(schemas_->currentIndex());
        } catch (const std::exception& e) {
            draft_ = nullptr;
            refresh();
            status_->setText(tr("Draft · %1").arg(QString::fromUtf8(e.what())));
        }
    });
    connect(fields_, &QStandardItemModel::itemChanged, this, [this](QStandardItem* item) {
        if (syncing_ || !draft_.is_object() || schemas_->currentIndex() < 0)
            return;
        try {
            auto& f =
                draft_.at("schemas").at(schemas_->currentIndex()).at("fields").at(item->row());
            auto col = item->column();
            auto text = item->text().toStdString();
            Json v = text;
            if (col == 2 || col == 4) {
                v = Json::parse(text);
                if (col == 2 ? !v.is_number_unsigned() : !v.is_number())
                    throw std::invalid_argument("Invalid numeric field");
            }
            f[keys[col]] = v;
            writeSource();
            reflect();
        } catch (const std::exception& e) {
            refresh(schemas_->currentIndex());
            status_->setText(tr("Edit refused · %1").arg(QString::fromUtf8(e.what())));
        }
    });
    connect(add, &QPushButton::clicked, this, [this] {
        if (schemas_->currentIndex() < 0)
            return;
        bool ok = false;
        auto name = QInputDialog::getText(this, tr("New field"), tr("Field name"),
                                          QLineEdit::Normal, {}, &ok);
        if (!ok || name.isEmpty())
            return;
        try {
            auto& s = draft_.at("schemas").at(schemas_->currentIndex());
            int next = 0;
            for (auto& f : s.at("fields")) {
                if (f.at("name") == name.toStdString())
                    throw std::invalid_argument("Duplicate field");
                next = std::max(next, f.at("offset").get<int>() + fieldWidth(f.at("type")));
            }
            if (next >= 4096)
                throw std::invalid_argument("Schema capacity exceeded");
            s.at("fields").push_back(
                {{"name", name.toStdString()}, {"offset", next}, {"type", "u8"}, {"unit", ""}});
            s["size"] = std::max(s.at("size").get<int>(), next + 1);
            writeSource();
            refresh(schemas_->currentIndex());
        } catch (const std::exception& e) {
            status_->setText(QString::fromUtf8(e.what()));
        }
    });
    connect(del, &QPushButton::clicked, this, [this, table] {
        int row = table->currentIndex().row();
        if (row < 0 || schemas_->currentIndex() < 0)
            return;
        auto& fields = draft_["schemas"][schemas_->currentIndex()]["fields"];
        if (QMessageBox::question(
                this, tr("Remove field from draft"),
                tr("Review the deployment diff and validate dependent flows before saving.")) !=
            QMessageBox::Yes)
            return;
        fields.erase(row);
        writeSource();
        refresh(schemas_->currentIndex());
    });
}
void ProjectEditor::rebuildResources() {
    objects_->clear();
    objects_->setHorizontalHeaderLabels({tr("Object"), tr("Draft path")});
    if (!draft_.is_object())
        return;
    auto append = [&](auto&& self, QStandardItem* parent, const Json& data, QString path,
                      int depth) -> void {
        if (depth > 6)
            return;
        if (data.is_array()) {
            for (size_t i = 0; i < data.size(); ++i)
                self(self, parent, data[i], path + "/" + QString::number(i), depth + 1);
            return;
        }
        QString name = path.section('/', -1);
        if (data.is_object()) {
            for (auto key : {"name", "uid", "id", "flow", "upstream"})
                if (data.contains(key)) {
                    auto& v = data.at(key);
                    name = QString::fromStdString(v.is_string() ? v.template get<std::string>()
                                                                : v.dump());
                    break;
                }
        } else
            name = QString::fromStdString(data.dump());
        auto* obj = new QStandardItem(name);
        obj->setData(path, Qt::UserRole);
        parent->appendRow({obj, new QStandardItem(path)});
        if (data.is_object())
            for (auto key : {"runtimes", "nodes", "endpoints", "fields"}) {
                if (!data.contains(key) || !data.at(key).is_array())
                    continue;
                auto nested = path + "/" + key;
                auto* group = new QStandardItem(key);
                group->setData(nested, Qt::UserRole);
                obj->appendRow({group, new QStandardItem(nested)});
                self(self, group, data.at(key), nested, depth + 1);
            }
    };
    auto group = [&](QString path, const Json& value) {
        auto* item = new QStandardItem(path.section('/', -1));
        item->setData(path, Qt::UserRole);
        objects_->appendRow({item, new QStandardItem(path)});
        append(append, item, value, path, 0);
    };
    for (auto& [key, value] : draft_.items()) {
        if (value.is_array())
            group("/" + QString::fromStdString(key), value);
        if (key == "network" && value.is_object())
            for (auto& [k, v] : value.items())
                if (v.is_array())
                    group("/network/" + QString::fromStdString(k), v);
    }
    resources_->expandToDepth(0);
    resources_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
}
void ProjectEditor::editResource(const QModelIndex& index, const QPoint& pos) {
    if (!index.isValid() || !draft_.is_object())
        return;
    auto path = index.siblingAtColumn(0).data(Qt::UserRole).toString();
    auto pointer = Json::json_pointer(path.toStdString());
    if (!draft_.contains(pointer))
        return;
    auto& object = draft_.at(pointer);
    QMenu menu;
    auto* findRefs = menu.addAction(tr("Find references"));
    auto* go = menu.addAction(tr("Go to referenced definition"));
    auto* create = menu.addAction(tr("Create object…"));
    create->setEnabled(!source_->isReadOnly() && object.is_array());
    auto* edit = menu.addAction(tr("Edit definition…"));
    edit->setEnabled(!source_->isReadOnly() && !object.is_array());
    auto* copy = menu.addAction(tr("Duplicate…"));
    copy->setEnabled(!source_->isReadOnly() && !object.is_array());
    auto* rename = menu.addAction(tr("Rename…"));
    rename->setEnabled(!source_->isReadOnly() && object.contains("name"));
    auto* impact = menu.addAction(tr("Check removal impact"));
    impact->setEnabled(!object.is_array());
    auto* remove = menu.addAction(tr("Remove…"));
    remove->setEnabled(!source_->isReadOnly() && !object.is_array());
    auto* chosen = menu.exec(pos);
    if (!chosen)
        return;
    try {
        if (chosen == findRefs || chosen == go) {
            auto graph = references(draft_);
            QStringList matches;
            for (const auto& [from, to] : graph) {
                if (chosen == go && from == path)
                    matches << to;
                else if (chosen == findRefs && to == path)
                    matches << from;
            }
            matches.removeDuplicates();
            if (matches.isEmpty()) {
                status_->setText(tr("No modelled references for %1").arg(path));
                return;
            }
            bool selected = false;
            auto dest =
                QInputDialog::getItem(this, tr("References"), path, matches, 0, false, &selected);
            if (!selected)
                return;
            auto mapped = objects_->match(objects_->index(0, 0), Qt::UserRole, dest, 1,
                                          Qt::MatchExactly | Qt::MatchRecursive);
            if (!mapped.isEmpty()) {
                resources_->setCurrentIndex(mapped.front());
                resources_->scrollTo(mapped.front());
            }
            return;
        }
        Json candidate = draft_;
        auto& value = candidate.at(pointer);
        bool ok = false;
        if (chosen == create || chosen == edit || chosen == copy) {
            auto input = QInputDialog::getMultiLineText(
                this, tr("Object definition"), path,
                chosen == create ? "{}" : QString::fromStdString(value.dump(2)), &ok);
            if (!ok)
                return;
            auto next = Json::parse(input.toStdString());
            if (chosen == create)
                value.push_back(std::move(next));
            else if (chosen == edit)
                value = std::move(next);
            else
                candidate.at(pointer.parent_pointer()).push_back(std::move(next));
        } else if (chosen == rename) {
            auto name = QInputDialog::getText(
                this, tr("Rename"), path, QLineEdit::Normal,
                QString::fromStdString(value.at("name").get<std::string>()), &ok);
            if (!ok || name.trimmed().isEmpty())
                return;
            value["name"] = name.toStdString();
        } else {
            auto row = std::stoull(pointer.back());
            candidate.at(pointer.parent_pointer()).erase(size_t(row));
            try {
                auto checked = Deployment::parse(candidate);
                Engine verify(checked);
            } catch (const std::exception& e) {
                QMessageBox::information(this, tr("Removal blocked"),
                                         path + "\n" + QString::fromUtf8(e.what()));
                return;
            }
            QStringList uses;
            for (const auto& [from, to] : references(draft_))
                if (to == path)
                    uses << from;
            if (!uses.isEmpty()) {
                uses.removeDuplicates();
                QMessageBox::information(this, tr("References"), uses.join("\n"));
                return;
            }
            if (chosen == impact) {
                QMessageBox::information(
                    this, tr("Removal impact"),
                    tr("Host validation passed after removing %1 from a draft copy.").arg(path));
                return;
            }
            if (QMessageBox::question(this, tr("Remove object"),
                                      tr("Remove %1 from the draft?").arg(path),
                                      QMessageBox::Yes | QMessageBox::Cancel,
                                      QMessageBox::Cancel) != QMessageBox::Yes)
                return;
        }
        auto checked = Deployment::parse(candidate);
        Engine verify(checked);
        draft_ = std::move(candidate);
        writeSource();
        refresh(schemas_->currentIndex());
    } catch (const std::exception& e) {
        QMessageBox::information(this, tr("Draft validation"), QString::fromUtf8(e.what()));
    }
}
void ProjectEditor::load(const Deployment& d) {
    base_ = draft_ = d.document;
    const bool generated = d.document.contains("sdk_deployment");
    source_->setReadOnly(generated);
    add_field_->setEnabled(!generated);
    remove_field_->setEnabled(!generated);
    sdk_report_->setPlainText(generated
                                  ? QString::fromStdString(d.document.at("sdk_deployment").dump(2))
                                  : tr("Open an SDK-generated manifest.json to inspect declared "
                                       "flows and resource budgets."));
    writeSource();
    refresh();
}
void ProjectEditor::writeSource() {
    QScopedValueRollback<bool> block(syncing_, true);
    source_->setPlainText(QString::fromStdString(draft_.dump(2)));
}
void ProjectEditor::refresh(int preferred) {
    QScopedValueRollback<bool> block(syncing_, true);
    schemas_->clear();
    fields_->clear();
    layout_->clear();
    changes_->clear();
    fields_->setHorizontalHeaderLabels(
        {tr("Field"), tr("Type"), tr("Offset"), tr("Unit"), tr("Scale")});
    rebuildResources();
    if (!draft_.is_object())
        return;
    try {
        for (auto& s : draft_.at("schemas"))
            schemas_->addItem(QString::fromStdString(s.at("name").get<std::string>()) +
                              QString(" · v%1").arg(s.at("version").get<unsigned>()));
        int i = std::clamp(preferred, 0, std::max(0, schemas_->count() - 1));
        if (schemas_->count())
            schemas_->setCurrentIndex(i);
        if (schemas_->count())
            for (auto& f : draft_.at("schemas").at(i).at("fields")) {
                QList<QStandardItem*> row;
                for (int c = 0; c < 5; ++c) {
                    Json v = f.value(keys[c], c == 4 ? Json(1) : Json(""));
                    auto* field = new QStandardItem(
                        QString::fromStdString(v.is_string() ? v.get<std::string>() : v.dump()));
                    field->setEditable(!source_->isReadOnly());
                    row << field;
                }
                fields_->appendRow(row);
            }
        reflect();
    } catch (const std::exception& e) {
        fields_->clear();
        schemas_->clear();
        status_->setText(tr("Draft · %1").arg(QString::fromUtf8(e.what())));
    }
}
void ProjectEditor::reflect() {
    try {
        changes_->setPlainText(QString::fromStdString(Json::diff(base_, draft_).dump(2)));
        auto d = Deployment::parse(draft_);
        Engine verify(d);
        QStringList bytes;
        int i = schemas_->currentIndex();
        if (i >= 0) {
            auto& s = d.schemas.at(i);
            for (auto& f : s.fields)
                bytes << QString("%1 … %2    %3    %4")
                             .arg(f.offset)
                             .arg(f.offset + fieldWidth(f.type) - 1)
                             .arg(QString::fromStdString(f.name), QString::fromStdString(f.type));
            bytes.prepend(tr("%1 bytes · little endian").arg(s.size));
        }
        layout_->setPlainText(bytes.join("\n"));
        status_->setText(
            source_->isReadOnly()
                ? tr("Generated from SDK deployment. Edit the upstream source and regenerate.")
                : tr("Validated · draft"));
    } catch (const std::exception& e) {
        layout_->clear();
        status_->setText(tr("Draft · %1").arg(QString::fromUtf8(e.what())));
    }
}
void addGeneratorAction(QWidget* parent, QVBoxLayout* tools) {
    auto* run = new QPushButton(QObject::tr("Generate SDK 3 deployment…"));
    auto* output = new QLabel;
    output->setWordWrap(true);
    auto* proc = new QProcess(parent);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    tools->addWidget(run);
    tools->addWidget(output);
    QObject::connect(run, &QPushButton::clicked, parent, [=] {
        QSettings prefs("X-Gen-Lab", "XLink Studio");
        auto root = QFileDialog::getExistingDirectory(
            parent, QObject::tr("Select trusted XLink SDK source"),
            prefs.value("sdk3/source").toString());
        if (root.isEmpty())
            return;
        const QDir appDir(QCoreApplication::applicationDirPath());
        QString script;
        for (const auto& folder : {"../share/xlink-studio", "share/xlink-studio"}) {
            auto candidate =
                appDir.filePath(QString::fromLatin1(folder) + "/tools/generate_deployment.py");
            if (QFileInfo::exists(candidate)) {
                script = candidate;
                break;
            }
        }
        if (script.isEmpty() ||
            !QFileInfo::exists(QDir(root).filePath("tools/config/xlink_config.py"))) {
            output->setText(QObject::tr("Deployment generator unavailable in this checkout"));
            return;
        }
        auto file = QFileDialog::getOpenFileName(parent, QObject::tr("Upstream deployment"), root,
                                                 "Deployment (*.yaml *.yml *.json)");
        if (file.isEmpty())
            return;
        auto dir = QFileDialog::getSaveFileName(parent, QObject::tr("New output directory"));
        if (dir.isEmpty())
            return;
        if (QFileInfo::exists(dir)) {
            output->setText(QObject::tr("Choose a new output directory"));
            return;
        }
        auto python = QStandardPaths::findExecutable("python3");
        if (python.isEmpty())
            python = QStandardPaths::findExecutable("python");
        if (python.isEmpty()) {
            output->setText(QObject::tr("Python is unavailable"));
            return;
        }
        prefs.setValue("sdk3/source", root);
        run->setEnabled(false);
        output->setText(QObject::tr("Generating…"));
        proc->setProperty("output", dir);
        proc->start(python, {script, file, "--sdk-source", root, "--output", dir});
    });
    QObject::connect(proc, &QProcess::readyRead, parent, [=] {
        auto message = QString::fromUtf8(proc->readAll()).right(4096);
        if (!message.isEmpty())
            output->setText(message);
    });
    QObject::connect(proc, &QProcess::errorOccurred, parent, [=] {
        output->setText(proc->errorString());
        run->setEnabled(true);
    });
    QObject::connect(proc, &QProcess::finished, parent, [=](int code, QProcess::ExitStatus status) {
        run->setEnabled(true);
        if (code == 0 && status == QProcess::NormalExit)
            output->setText(
                QObject::tr("Open the generated manifest at %1")
                    .arg(QDir(proc->property("output").toString()).filePath("manifest.json")));
    });
}
} // namespace ui
