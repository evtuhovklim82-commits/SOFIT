#pragma once
#include <QGraphicsScene>
#include <QAction>
#include <QSet>
#include <QPointer>
#include "../core/PieceGeometry.h"
#include <QMainWindow>
#include <QUndoStack>
#include <QTimer>
#include <QFileSystemWatcher>
#include "ProjectRecovery.h"
#include "../core/PatternDocument.h"

namespace opc { enum class ContourOperation; }

class PatternView;
class QComboBox;
class QGraphicsView;
class QTreeWidget;
class QDockWidget;
class QLabel;
class QPushButton;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow();
    ~MainWindow() override;
    bool openProject(const QString& path, QString* error);
    void offerProjectRecovery();

protected:
    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private:
    struct TextBinding {
        QPointer<QObject> object;
        QByteArray property;
        QByteArray source;
    };
    QVector<TextBinding> interfaceText_;
    bool interfaceReady_ = false;
    void retranslateInterface();
    void recoverProject();
    void autosaveProject();
    void syncLibraryDependencies();
    void clearRecovery();
    void newDocument();
    void openDocument();
    bool saveDocument();
    bool saveDocumentAs();
    bool saveProject(const QString& path);
    void refreshSelectionProperties();
    bool canEditGeometry(qsizetype index) const;
    bool confirmDiscard();
    void replaceDocument(opc::PatternDocument document, const QString& path);
    void addEntity(const opc::Entity& entity);
    void deleteSelection();
    void exactInput();
    void editSelectedGeometry();
    void geometryDialog(qsizetype index);
    void splitSelectedEdge();
    void joinSelectedEdges();
    void alignSelectedCurve();
    void shapeSilhouette(bool repeat = false, const opc::ModelingStep* step = nullptr);
    std::optional<opc::PanelSilhouette> lastSilhouette_;
    void rotateConstruction(bool repeat = false, const opc::ModelingStep* step = nullptr);
    void repeatModelingStep(qsizetype index);
    void editDraftCurvature();
    void addFastenerStrips();
    void showModelingHistory();
    void editSeamLink(qsizetype index);
    void editModelingStep(qsizetype index);
    void refreshModelingHistory();
    void refreshConstructionPreview();
    void setModelingError(const QString& error);
    void diagnoseGradedPieces(const QVector<QAction*>& productionActions = {});
    void drapePiece();
    void automaticDrape();
    void modelPiece(opc::ContourOperation operation, const QString& title);
    bool canModelEdge(const opc::Entity& edge);
    void refreshObjects();
    void refreshPieceDisplay();
    opc::PatternDocument exportPattern(const QString& size, QVector<bool>& visibility,
                                       QVector<opc::PieceGeometry>& geometry) const;
    void moveEntity(qsizetype index, const QPointF& offset);
    void exportSvg();
    void exportPdf();
    void exportPlot(bool queued = false);
    void showPlotQueue();
    void importDxf();
    enum class DxfExport { Standard, Astm, Aama };
    void exportDxf(DxfExport format = DxfExport::Standard);
    void inspectGradeRules();
    void importDxfWithRules();
    void exportDxfWithRules();
    void createPiece();
    void assignPiece();
    void managePiece();
    bool preparePieceForCutting(qsizetype piece, QWidget* parent);
    void managePieceAt(qsizetype piece, QWidget* parent);
    void measureSelection();
    void matchSeams(const QVector<qsizetype>& indices, bool reverseSecond = false);
    void editEdgeAllowance(const QVector<qsizetype>& indices, QWidget* parent);
    void clearEdgeNotches();
    void setSelectedLayer(opc::Layer layer);
    QVector<qsizetype> selectedObjects() const;
    qsizetype choosePiece(const QString& title);
    void applyPatternEdit(opc::PatternDocument document, const QString& text, bool redraw = false);

    opc::PatternDocument doc_;
    QGraphicsScene scene_;
    PatternView* view_;
    QUndoStack undo_;
    QTreeWidget* objects_;
    QLabel* selectionProperties_;
    QDockWidget* modelingDock_ = nullptr;
    QComboBox* modelingSize_ = nullptr;
    QGraphicsView* modelingPreview_ = nullptr;
    QTreeWidget* modelingTree_ = nullptr;
    QLabel* modelingError_ = nullptr;
    QPushButton* removeModelingStep_ = nullptr;
    QString currentPath_;
    std::unique_ptr<opc::ProjectRecovery> recovery_;
    QTimer autosaveTimer_;
    QFileSystemWatcher libraryWatcher_;
    QTimer librarySyncTimer_;
    QAction* autoSyncLibrary_ = nullptr;
    bool recovered_ = false;
    bool autosavePending_ = false;
    std::array<QAction*, 3> layerActions_{};
    QVector<opc::PieceGeometry> pieces_;
    QSet<QString> overlaySizes_;
    bool overlayLocked_ = false;
};
