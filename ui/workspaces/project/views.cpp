#include "../../workbench/window.hpp"
#include "default.hpp"
namespace ui {
void MainWindow::buildProject() {
    auto sch = page("schema", tr("Deployment and schema"));
    editor_ = new ProjectEditor;
    schema_ = editor_->source();
    editor_->load(project_);
    sch->addWidget(editor_, 1);
    addGeneratorAction(this, sch);
    sch->addWidget(button("校验并另存工程…", [&] {
        if (schema_->isReadOnly())
            throw std::invalid_argument("Edit the upstream deployment and regenerate its artifacts.");
        auto d = Deployment::parse(Json::parse(schema_->toPlainText().toStdString()));
        Engine valid(d);
        auto file = QFileDialog::getSaveFileName(this, "另存部署清单", {}, "JSON (*.json)");
        if (file.isEmpty())
            return;
        QSaveFile out(file);
        auto content = QByteArray::fromStdString(d.document.dump(2));
        if (!out.open(QIODevice::WriteOnly) || out.write(content) != content.size() ||
            !out.commit())
            throw std::runtime_error("保存失败");
        status_->setText("部署已校验并保存");
    }));
    sch->addWidget(button("导出历史载荷 IDL…", [&] {
        auto d = Deployment::parse(Json::parse(schema_->toPlainText().toStdString()));
        QStringList flows;
        for (auto& f : d.flows)
            flows << QString::number(f.id);
        if (flows.isEmpty())
            throw std::invalid_argument("缺少 Flow");
        bool ok = false;
        auto id = QInputDialog::getItem(this, "导出历史载荷 IDL", "Flow", flows, 0, false, &ok);
        if (!ok)
            return;
        auto name = QInputDialog::getText(this, "导出历史载荷 IDL", "类型名称", QLineEdit::Normal,
                                          "Velocity", &ok);
        if (!ok)
            return;
        auto doc = upstream_idl(d, id.toUInt(), name.toStdString());
        auto file = QFileDialog::getSaveFileName(this, "保存 IDL", {}, "JSON (*.json)");
        if (file.isEmpty())
            return;
        QSaveFile out(file);
        auto bytes = QByteArray::fromStdString(doc.dump(2));
        if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit())
            throw std::runtime_error("写入 IDL 失败");
    }));
}

} // namespace ui
