#include "DxfImportDialog.h"

#include <QDialogButtonBox>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QLabel>
#include <QInputDialog>
#include <QSettings>
#include <QListWidget>
#include <QPainterPath>
#include <QPushButton>
#include <QTextEdit>
#include <QVBoxLayout>
#include <cmath>

DxfImportDialog::DxfImportDialog(const opc::DxfDrawing& drawing, QWidget* parent, bool paired)
    : QDialog(parent), drawing_(drawing) {
    setObjectName(QStringLiteral("dxfImportDialog"));
    setWindowTitle(tr("Import DXF"));
    resize(790, 690);
    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    if (drawing.profile != opc::DxfDrawing::Profile::Planar) {
        form->addRow(tr("Detected format"), new QLabel(drawing.profile == opc::DxfDrawing::Profile::Astm
            ? tr("ASTM DXF") : tr("Apparel DXF"), this));
        if (!drawing.sizes().isEmpty()) {
            sizes_ = new QComboBox(this);
            sizes_->addItems(drawing.sizes());
            const int sample = sizes_->findText(drawing.sampleSize);
            if (sample >= 0)
                sizes_->setCurrentIndex(sample);
            form->addRow(tr("Size"), sizes_);
            connect(sizes_, &QComboBox::currentIndexChanged, this, &DxfImportDialog::updatePreview);
        }
    }
    units_ = new QDoubleSpinBox(this);
    units_->setObjectName(QStringLiteral("dxfUnits"));
    units_->setDecimals(9);
    units_->setRange(0.000000001, 1000000);
    const auto declaredUnits = opc::dxfUnitMillimeters(drawing.insertionUnits);
    units_->setValue(declaredUnits.value_or(1));
    form->addRow(tr("Millimeters per DXF unit"), units_);
    scale_ = new QDoubleSpinBox(this);
    scale_->setDecimals(6);
    scale_->setRange(0.000001, 10000);
    scale_->setValue(1);
    form->addRow(tr("Scale multiplier"), scale_);
    if (paired) {
        units_->setEnabled(false);
        scale_->setEnabled(false);
        if (sizes_)
            sizes_->setEnabled(false);
    } else if (drawing.profile != opc::DxfDrawing::Profile::Planar) {
        allowances_ = new QCheckBox(tr("Reconstruct a uniform seam allowance when the contours match"), this);
        allowances_->setChecked(true);
        layout->addWidget(allowances_);
    }
    if (!declaredUnits) {
        confirmUnits_ = new QCheckBox(tr("DXF units are missing or unsupported. Use the conversion above."), this);
        layout->addWidget(confirmUnits_);
        connect(confirmUnits_, &QCheckBox::toggled, this, &DxfImportDialog::updatePreview);
    }

    auto* row = new QHBoxLayout;
    layout->addLayout(row, 1);
    auto* layerColumn = new QVBoxLayout;
    auto* layerLabel = new QLabel(tr("DXF layers"), this);
    layers_ = new QListWidget(this);
    layers_->setObjectName(QStringLiteral("dxfLayers"));
    layers_->setMaximumWidth(230);
    layerLabel->setBuddy(layers_);
    layerColumn->addWidget(layerLabel);
    layerColumn->addWidget(layers_);
    row->addLayout(layerColumn);
    QMap<QString, qsizetype> counts;
    for (const auto& path : drawing.paths)
        ++counts[path.layer];
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        auto* item = new QListWidgetItem(tr("%1 (%2)").arg(it.key()).arg(it.value()), layers_);
        item->setData(Qt::UserRole, it.key());
        item->setCheckState(Qt::Checked);
        if (paired)
            item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
    }
    preview_ = new QGraphicsView(new QGraphicsScene(this), this);
    preview_->setRenderHint(QPainter::Antialiasing);
    preview_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    preview_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    row->addWidget(preview_, 1);
    summary_ = new QLabel(this);
    summary_->setWordWrap(true);
    layout->addWidget(summary_);

    QStringList diagnostics{tr("DXF imports geometry. Parametric history, AAMA/ASTM grade rules, "
                               "and marking semantics do not transfer. Source layer names are kept for DXF export. "
                               "CONSTRUCTION uses the SOFIT construction layer; other geometry uses the main layer."),
                            tr("Closed polylines and loops with exactly matching endpoints become pieces. "
                               "Inspect pieces for gaps, crossings and overlaps before grading.")};
    if (drawing.profile != opc::DxfDrawing::Profile::Planar)
        diagnostics = {tr("The cutting outline becomes an editable piece. Sewing outlines and marks remain separate unless a uniform allowance can be reconstructed."),
                       tr("Only the selected size is imported. Grade rules and parametric dependencies are not reconstructed.")};
    if (paired)
        diagnostics = {tr("The preview shows the sample size. Import applies the entire RUL size range to the DXF sample pieces.")};
    if (drawing.inferredNotches)
        diagnostics.append(tr("Notch directions inferred from a unique boundary normal: %1.").arg(drawing.inferredNotches));
    if (drawing.graphicNotches)
        diagnostics.append(tr("Shaped notches imported as editable strokes: %1.").arg(drawing.graphicNotches));
    if (drawing.approximated)
        diagnostics.append(tr("Entities with circular arcs approximated by editable curves: %1.").arg(drawing.approximated));
    for (auto it = drawing.skipped.cbegin(); it != drawing.skipped.cend(); ++it)
        diagnostics.append(tr("Skipped %1: %2 (unsupported or invalid geometry).").arg(it.key()).arg(it.value()));
    auto* details = new QTextEdit(this);
    details->setReadOnly(true);
    details->setPlainText(diagnostics.join(QLatin1Char('\n')));
    details->setMaximumHeight(125);
    layout->addWidget(details);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    import_ = buttons->button(QDialogButtonBox::Ok);
    import_->setText(tr("Import"));
    import_->setObjectName(QStringLiteral("confirmDxfImport"));
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(layers_, &QListWidget::itemChanged, this, &DxfImportDialog::updatePreview);
    connect(units_, &QDoubleSpinBox::valueChanged, this, &DxfImportDialog::updatePreview);
    connect(scale_, &QDoubleSpinBox::valueChanged, this, &DxfImportDialog::updatePreview);
    if (!paired) {
        const auto key = QStringLiteral("exchange/dxfImport/%1").arg(static_cast<int>(drawing.profile));
        auto* profileRow = new QHBoxLayout;
        auto* profiles = new QComboBox(this);
        auto* load = new QPushButton(tr("Apply profile"), this);
        auto* save = new QPushButton(tr("Save profile…"), this);
        profileRow->addWidget(profiles, 1);
        profileRow->addWidget(load);
        profileRow->addWidget(save);
        form->addRow(tr("Import profile"), profileRow);
        const auto refreshProfiles = [profiles, load, key] {
            auto values = QSettings().value(key).toMap();
            profiles->clear();
            profiles->addItems(values.keys());
            load->setEnabled(!values.isEmpty());
        };
        refreshProfiles();
        connect(save, &QPushButton::clicked, this, [this, key, profiles, refreshProfiles] {
            bool accepted = false;
            const auto name = QInputDialog::getText(this, tr("Save profile…"), tr("Import profile"),
                                                    QLineEdit::Normal, profiles->currentText(), &accepted).trimmed();
            if (!accepted || name.isEmpty())
                return;
            QStringList savedLayers;
            QStringList knownLayers;
            for (int i = 0; i < layers_->count(); ++i) {
                const auto* item = layers_->item(i);
                const auto layer = item->data(Qt::UserRole).toString();
                knownLayers.append(layer);
                if (item->checkState() == Qt::Checked)
                    savedLayers.append(layer);
            }
            QSettings settings;
            auto values = settings.value(key).toMap();
            values.insert(name, QVariantMap{{"known", knownLayers}, {"layers", savedLayers},
                {"units", units_->value()}, {"scale", scale_->value()},
                {"size", selectedSize()}, {"allowances", restoreAllowances()}});
            settings.setValue(key, values);
            refreshProfiles();
            profiles->setCurrentText(name);
        });
        connect(load, &QPushButton::clicked, this, [this, key, profiles] {
            const auto profile = QSettings().value(key).toMap().value(profiles->currentText()).toMap();
            if (profile.isEmpty())
                return;
            {
                const QSignalBlocker blockLayers(layers_);
                const QSignalBlocker blockUnits(units_);
                const QSignalBlocker blockScale(scale_);
                const QSignalBlocker blockSize(sizes_);
                const QSignalBlocker blockConfirm(confirmUnits_);
                const auto savedLayers = profile.value("layers").toStringList();
                const auto knownLayers = profile.value("known").toStringList();
                for (int i = 0; i < layers_->count(); ++i) {
                    auto* item = layers_->item(i);
                    const auto layer = item->data(Qt::UserRole).toString();
                    if (knownLayers.contains(layer))
                        item->setCheckState(savedLayers.contains(layer) ? Qt::Checked : Qt::Unchecked);
                }
                // Coordinates with declared units take precedence over a saved conversion.
                if (!opc::dxfUnitMillimeters(drawing_.insertionUnits))
                    units_->setValue(profile.value("units", 1.0).toDouble());
                scale_->setValue(profile.value("scale", 1.0).toDouble());
                if (confirmUnits_)
                    confirmUnits_->setChecked(false);
                if (allowances_)
                    allowances_->setChecked(profile.value("allowances").toBool());
                const auto size = profile.value("size").toString();
                if (sizes_ && sizes_->findText(size) >= 0)
                    sizes_->setCurrentText(size);
            }
            updatePreview();
        });
    }
    updatePreview();
}

QSet<QString> DxfImportDialog::selectedLayers() const {
    QSet<QString> result;
    for (int i = 0; i < layers_->count(); ++i) {
        const auto* item = layers_->item(i);
        if (item->checkState() == Qt::Checked)
            result.insert(item->data(Qt::UserRole).toString());
    }
    return result;
}

double DxfImportDialog::millimetersPerUnit() const {
    return units_->value() * scale_->value();
}

bool DxfImportDialog::restoreAllowances() const {
    return allowances_ && allowances_->isChecked();
}

QString DxfImportDialog::selectedSize() const {
    return sizes_ ? sizes_->currentText() : QString{};
}

void DxfImportDialog::updatePreview() {
    const auto selected = selectedLayers();
    qsizetype open = 0;
    qsizetype count = 0;
    QPainterPath closedPaths, openPaths;
    QPainterPath points;
    const auto size = selectedSize();
    const bool apparel = drawing_.profile != opc::DxfDrawing::Profile::Planar;
    for (const auto& path : drawing_.paths) {
        if (!selected.contains(path.layer) || (apparel && !selected.contains(QStringLiteral("1")))
            || (!size.isEmpty() && drawing_.pieceMetadata.value(path.contour).size != size))
            continue;
        count += path.entities.size();
        const bool isOpen = path.contour < 0 && !path.closed &&
                            path.entities.front().shape != opc::Shape::Point;
        open += isOpen;
        auto& geometry = isOpen ? openPaths : closedPaths;
        for (const auto& entity : path.entities) {
            const auto a = QPointF(entity.a.x(), -entity.a.y());
            const auto b = QPointF(entity.b.x(), -entity.b.y());
            if (entity.shape == opc::Shape::Circle) {
                geometry.addEllipse(a, b.x() - a.x(), b.x() - a.x());
            } else if (entity.shape == opc::Shape::Point) {
                points.moveTo(a);
                points.lineTo(a + QPointF(1e-5, 0));
            } else {
                geometry.moveTo(a);
                if (entity.shape == opc::Shape::Curve)
                    geometry.quadTo(QPointF(entity.control.x(), -entity.control.y()), b);
                else
                    geometry.lineTo(b);
            }
        }
    }
    auto* scene = preview_->scene();
    scene->clear();
    QPen pen(palette().color(QPalette::Text));
    pen.setCosmetic(true);
    scene->addPath(closedPaths, pen);
    pen.setColor(QColor(QStringLiteral("#c4782a")));
    scene->addPath(openPaths, pen);
    pen.setColor(palette().color(QPalette::Text));
    pen.setWidth(4);
    scene->addPath(points, pen);
    auto frame = scene->itemsBoundingRect();
    const double margin = qMax(qMax(frame.width(), frame.height()) * 0.04, 1e-9);
    scene->setSceneRect(frame.adjusted(-margin, -margin, margin, margin));
    preview_->fitInView(scene->sceneRect(), Qt::KeepAspectRatio);
    QRectF bounds;
    bool hasBounds = false;
    const auto include = [&](QRectF rect) {
        if (!hasBounds)
            bounds = rect;
        else
            bounds.setCoords(qMin(bounds.left(), rect.left()), qMin(bounds.top(), rect.top()),
                             qMax(bounds.right(), rect.right()), qMax(bounds.bottom(), rect.bottom()));
        hasBounds = true;
    };
    for (const auto* geometry : {&closedPaths, &openPaths, &points}) {
        if (!geometry->isEmpty())
            include(geometry->boundingRect());
    }
    const double factor = millimetersPerUnit();
    const bool safeScale = qMax(qMax(std::abs(bounds.left()), std::abs(bounds.right())),
                               qMax(std::abs(bounds.top()), std::abs(bounds.bottom()))) * factor <= 1e9;
    import_->setEnabled(count > 0 && safeScale && (!confirmUnits_ || confirmUnits_->isChecked()));
    summary_->setText(tr("%1 editable objects · %2 open paths in orange · %3 × %4 mm")
        .arg(count).arg(open).arg(bounds.width() * factor, 0, 'g', 8).arg(bounds.height() * factor, 0, 'g', 8) +
        (safeScale ? QString{} : tr("\nScaled coordinates exceed the import limit.")));
}

void DxfImportDialog::resizeEvent(QResizeEvent* event) {
    QDialog::resizeEvent(event);
    if (preview_)
        preview_->fitInView(preview_->sceneRect(), Qt::KeepAspectRatio);
}
