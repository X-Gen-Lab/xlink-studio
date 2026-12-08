#pragma once
#include "studio/application/session_catalog.hpp"
#include <QAbstractTableModel>
#include <QWidget>
class QComboBox;
class QLabel;
class QFormLayout;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableView;
namespace ui {
class TransactionTableModel final : public QAbstractTableModel {
    std::vector<studio::Json> rows_;

  public:
    using QAbstractTableModel::QAbstractTableModel;
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex&, int role) const override;
    QVariant headerData(int, Qt::Orientation, int role) const override;
    void replace(const std::vector<studio::TransactionSnapshot>&);
    const studio::Json* row(int) const;
};
class TransactionPresenter {
    std::shared_ptr<studio::SessionCatalog> sessions_;
    std::optional<studio::SessionId> session_;
    uint64_t cursor_{};
    uint32_t permitted_service_{};
    std::future<std::vector<studio::TransactionSnapshot>> closing_;

  public:
    explicit TransactionPresenter(std::shared_ptr<studio::SessionCatalog> sessions)
        : sessions_(std::move(sessions)) {}
    bool connected() const {
        return session_.has_value();
    }
    void open(const studio::Deployment&, uint32_t, const std::string&, const std::string&,
              const studio::Path&);
    void stop();
    bool closing() const {
        return closing_.valid();
    }
    std::optional<std::vector<studio::TransactionSnapshot>> closed();
    studio::OperationId submit(const studio::Deployment&, uint32_t, const studio::Json&, uint32_t,
                               std::string);
    void cancel(studio::OperationId);
    void forget(studio::OperationId);
    std::optional<std::vector<studio::TransactionSnapshot>> updates();
};
class TransactionWorkspace final : public QWidget {
    TransactionPresenter presenter_;
    const studio::Deployment& deployment_;
    TransactionTableModel model_;
    studio::Path store_;
    QComboBox* services_;
    QLineEdit *port_, *reference_, *key_;
    QComboBox* units_;
    QFormLayout* requestForm_;
    QLabel* preview_;
    std::vector<QLineEdit*> inputs_;
    bool discard_closed_{};
    studio::Json requestFields() const;
    bool preview();
    QPushButton *toggle_, *submit_, *cancel_, *forget_;
    QSpinBox* timeout_;
    QTableView* table_;
    QPlainTextEdit* details_;
    QLabel *status_, *identity_;
    void describe();
    void refresh();
    void selection();
    void controls();

  public:
    explicit TransactionWorkspace(const studio::Deployment&,
                                  std::shared_ptr<studio::SessionCatalog>, studio::Path store = {});
    void projectChanged();
    bool quiesce() {
        presenter_.stop();
        return !presenter_.closing();
    }
};
} // namespace ui
