#include "../../workbench/window.hpp"
#include "../monitor/session_document.hpp"
#include "default.hpp"
#include <fstream>
namespace ui {
void MainWindow::buildSessions() {
    auto rep = page("replay", tr("Offline replay"));
    rep->addWidget(button(QObject::tr("Open session directory…"), [&] { open_replay(); }));
    rate_ = new QComboBox;
    rate_->addItems({"1×", "2×", "4×", "8×"});
    connect(rate_, &QComboBox::currentIndexChanged, this,
            [&](int i) { browser_.view().worker->speed = 1u << i; });
    rep->addWidget(rate_);
    rep->addWidget(button(QObject::tr("Pause / resume"), [&] {
        if (browser_.view().source == "replay")
            browser_.view().worker->paused = !browser_.view().worker->paused.load();
    }));
    rep->addWidget(button(QObject::tr("Single step"), [&] {
        if (browser_.view().source == "replay") {
            browser_.view().worker->paused = true;
            ++browser_.view().worker->steps;
        }
    }));
    seek_ = new QSpinBox;
    seek_->setRange(0, INT_MAX);
    seek_->setSuffix(" ms");
    rep->addWidget(seek_);
    rep->addWidget(button(QObject::tr("Rebuild and seek"), [&] {
        if (browser_.view().source == "replay") {
            Replay r(browser_.view().archive);
            launch("replay", r.deployment(), {}, uint64_t(seek_->value()) * 1000, {},
                   browser_.view().archive);
        }
    }));
    session_list_ =
        tree({tr("Session"), tr("Mode"), tr("Source"), tr("State"), tr("Received"), tr("Dropped")});
    session_list_->setObjectName("sessionCatalog");
    rep->addWidget(session_list_);
    auto* documents = new QHBoxLayout;
    for (auto type : {MonitorDocument::Traffic, MonitorDocument::Scope}) {
        auto title = type == MonitorDocument::Traffic ? tr("Traffic") : tr("Scope");
        documents->addWidget(button(tr("Open session %1").arg(title), [this, type, title] {
            auto* row = session_list_->currentItem();
            auto input = row ? sessions_->input(row->text(0).toStdString()) : std::nullopt;
            if (!input)
                throw std::invalid_argument(
                    "Select a retained Observer, Simulator or Replay session.");
            auto kind = type == MonitorDocument::Traffic ? "traffic" : "scope";
            auto key =
                QString("monitor/%1/%2/%3")
                    .arg(kind, qs(content_digest(input->deployment->document)), qs(input->id));
            workbench_.openScoped(key, title + " · " + qs(input->id), [this, input = *input, type] {
                auto* document = new SessionDocument(input, type);
                document->inspectRecord = [this](const Json& value) {
                    workbench_.inspect(InspectorKind::Record,
                                       tr("Record %1").arg(qs(value.at("record").dump())),
                                       tr("Observed"), value);
                };
                return document;
            });
        }));
    }
    rep->addLayout(documents);
    connect(session_list_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* row) {
        guard([&] {
            if (connected_ &&
                row->text(0) == qs("participant/" + std::to_string(participant_.id()))) {
                showParticipant();
                return;
            }
            auto view = sessions_->input(row->text(0).toStdString());
            if (!view) {
                status_->setText(tr("Select a running input session or open its recording."));
                return;
            }
            showInput(*view);
            workbench_.open("traffic");
        });
    });
    auto* events = new QTreeWidget;
    events->setHeaderLabels({tr("Time (µs)"), tr("Recorded event"), tr("Origin")});
    auto* review = new QPushButton(tr("Read historical events"));
    rep->addWidget(review);
    rep->addWidget(events);
    auto result = std::make_shared<std::future<Json>>();
    auto selected = std::make_shared<Path>();
    auto revision = std::make_shared<uint64_t>();
    auto offset = std::make_shared<std::streamoff>(0);
    auto complete = std::make_shared<bool>(false);
    connect(review, &QPushButton::clicked, this, [=, this] {
        if (browser_.view().source != "replay" || browser_.view().archive.empty()) {
            status_->setText(tr("Open a recorded session."));
            return;
        }
        if (*selected != browser_.view().archive || *revision != context_.revision() || *complete) {
            *selected = browser_.view().archive;
            *revision = context_.revision();
            *offset = 0;
            *complete = false;
        }
        review->setEnabled(false);
        auto dir = *selected;
        auto start = *offset;
        events->clear();
        *result = std::async(std::launch::async, [dir, start] {
            Replay replay(dir);
            std::ifstream input(dir / "events.xevt", std::ios::binary);
            if (!input)
                throw std::runtime_error("No recorded event journal in this capture");
            input.seekg(start);
            Json rows = Json::array();
            std::streamoff next = start;
            std::string line;
            for (size_t i = 0; i < 200 && input.peek() != EOF; ++i) {
                line.clear();
                char c;
                while (input.get(c) && c != '\n') {
                    if (line.size() >= 1024 * 1024)
                        throw std::runtime_error("Event exceeds archive profile");
                    line += c;
                }
                auto event = Json::parse(line);
                if (event.at("session") != replay.session_identity() ||
                    event.at("deployment_digest") != content_digest(replay.deployment().document))
                    throw std::runtime_error("Event belongs to another session or deployment");
                rows.push_back(std::move(event));
                next = input.tellg();
            }
            return Json{{"rows", std::move(rows)},
                        {"next", int64_t(next)},
                        {"complete", input.peek() == EOF}};
        });
    });
    auto* timer = new QTimer(events);
    connect(timer, &QTimer::timeout, this, [=, this] {
        if (!result->valid() ||
            result->wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        review->setEnabled(true);
        guard([&] {
            if (*revision != context_.revision()) {
                try {
                    result->get();
                } catch (const std::exception&) {
                }
                return;
            }
            auto page = result->get();
            if (*revision != context_.revision() || *selected != browser_.view().archive ||
                browser_.view().source != "replay")
                return;
            *offset = page.at("next").get<int64_t>();
            *complete = page.at("complete");
            for (const auto& e : page.at("rows")) {
                auto* item = new QTreeWidgetItem(
                    events,
                    {qs(e.value("host_monotonic_us", e.value("elapsed_us", Json(nullptr))).dump()),
                     qs(e.at("kind")), qs(e.at("origin"))});
                item->setData(0, Qt::UserRole, qs(e.dump()));
                item->setToolTip(1, qs(e.dump(2)));
            }
            review->setText(*complete ? tr("Read historical events") : tr("Next 200 events"));
        });
    });
    timer->start(100);
    connect(&context_, &WorkspaceContext::scopeChanged, events, &QTreeWidget::clear);
    connect(events, &QTreeWidget::itemActivated, this, [=, this](QTreeWidgetItem* item) {
        guard([&] {
            if (*revision != context_.revision() || *selected != browser_.view().archive ||
                browser_.view().source != "replay")
                return;
            auto e = Json::parse(item->data(0, Qt::UserRole).toString().toStdString());
            workbench_.inspect(qs(e.at("kind")), tr("Recorded event"), qs(e.dump(2)));
            auto d = e.value("evidence", Json::object());
            if (d.contains("feedback_record") && d.at("feedback_record").is_number_unsigned()) {
                workbench_.open("traffic");
                show_bytes(d.at("feedback_record").get<uint64_t>());
            }
            if (e.contains("host_monotonic_us"))
                context_.seek(e.at("host_monotonic_us").get<uint64_t>());
        });
    });
    rep->addWidget(button(tr("Annotate selected time…"), [this] {
        if (browser_.view().source != "replay" || browser_.view().archive.empty() ||
            !context_.time())
            throw std::runtime_error("Select a time in a recorded session first");
        bool ok = false;
        auto note = QInputDialog::getMultiLineText(this, tr("Annotation"), tr("Note"), {}, &ok);
        if (!ok || note.trimmed().isEmpty())
            return;
        if (note.size() > 4096)
            throw std::invalid_argument("Annotation exceeds 4096 characters");
        auto file = QFileInfo(QString::fromStdString(
                                  (browser_.view().archive / "annotations.json").string()))
                        .absoluteFilePath();
        QLockFile lock(file + ".lock");
        if (!lock.tryLock(0))
            throw std::runtime_error("Another editor is writing annotations");
        Replay replay(browser_.view().archive);
        Json doc = {
            {"format", 1}, {"session", replay.session_identity()}, {"notes", Json::array()}};
        if (QFileInfo::exists(file)) {
            if (QFileInfo(file).size() > 4 * 1024 * 1024)
                throw std::runtime_error("Annotation capacity reached");
            doc = read_json(path(file));
        }
        if (doc.at("session") != replay.session_identity() || !doc.at("notes").is_array() ||
            doc.at("notes").size() >= 2048)
            throw std::runtime_error("Invalid annotation archive or capacity exceeded");
        doc.at("notes").push_back({{"time_us", *context_.time()}, {"text", note.toStdString()}});
        QSaveFile output(file);
        auto bytes = QByteArray::fromStdString(doc.dump(2));
        if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() ||
            !output.commit())
            throw std::runtime_error("Annotation write failed");
        workbench_.inspect(tr("Annotation"), tr("User note"), note);
    }));
}

} // namespace ui
