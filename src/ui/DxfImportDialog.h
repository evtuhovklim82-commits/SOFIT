#pragma once

#include "DxfImport.h"
#include <QDialog>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGraphicsView;
class QLabel;
class QListWidget;
class QPushButton;

class DxfImportDialog final : public QDialog {
    Q_OBJECT
public:
    explicit DxfImportDialog(const opc::DxfDrawing& drawing, QWidget* parent = nullptr, bool paired = false);
    QSet<QString> selectedLayers() const;
    double millimetersPerUnit() const;
    QString selectedSize() const;
    bool restoreAllowances() const;

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void updatePreview();
    const opc::DxfDrawing& drawing_;
    QListWidget* layers_;
    QDoubleSpinBox* units_;
    QDoubleSpinBox* scale_;
    QGraphicsView* preview_ = nullptr;
    QLabel* summary_;
    QComboBox* sizes_ = nullptr;
    QCheckBox* allowances_ = nullptr;
    QCheckBox* confirmUnits_ = nullptr;
    QPushButton* import_;
};
