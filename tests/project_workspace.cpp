#include "../ui/workspaces/project/editor.hpp"
#include <QtWidgets>
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    auto deployment = studio::Deployment::example();
    ui::ProjectEditor editor;
    editor.load(deployment);
    auto* table = editor.findChild<QTableView*>("schemaFields");
    auto* source = editor.source();
    if (!table || table->model()->rowCount() < 1)
        return 1;
    auto* fields = table->model();
    auto name = fields->index(0, 0);
    if (!fields->setData(name, "edited_field"))
        return 2;
    auto doc = studio::Json::parse(source->toPlainText().toStdString());
    if (doc["schemas"][0]["fields"][0]["name"] != "edited_field" || deployment.document == doc)
        return 3;
    source->setPlainText("{");
    if (fields->rowCount())
        return 4;
    source->setPlainText(QString::fromStdString(deployment.document.dump()));
    return fields->rowCount() == int(deployment.schemas[0].fields.size()) ? 0 : 5;
}
