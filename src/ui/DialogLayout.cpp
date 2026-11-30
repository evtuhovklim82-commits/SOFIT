#include "DialogLayout.h"

#include <QDialog>
#include <QLayout>
#include <QScreen>
#include <QScrollArea>
#include <QVBoxLayout>

int execFittedDialog(QDialog& dialog) {
    const auto* display = dialog.screen();
    auto* layout = dialog.layout();
    if (!display || !layout)
        return dialog.exec();

    dialog.ensurePolished();
    layout->activate();
    const auto screen = (display->availableGeometry().size() - QSize(32, 64)).expandedTo(QSize(240, 180));
    const auto preferred = dialog.size().expandedTo(dialog.sizeHint());
    const auto required = layout->minimumSize();
    if (required.width() > screen.width() || required.height() > screen.height()) {
        auto* content = new QWidget;
        content->setLayout(layout);
        content->setMinimumSize(required);
        dialog.setMinimumSize(0, 0);
        auto* scroll = new QScrollArea(&dialog);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(content);
        auto* outer = new QVBoxLayout(&dialog);
        outer->setContentsMargins(0, 0, 0, 0);
        outer->addWidget(scroll);
    }
    if (preferred.width() > screen.width() || preferred.height() > screen.height())
        dialog.resize(preferred.boundedTo(screen));
    return dialog.exec();
}
