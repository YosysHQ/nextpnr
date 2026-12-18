/*
 *  nextpnr -- Next Generation Place and Route
 *
 *  Copyright (C) 2018  Miodrag Milanovic <micko@yosyshq.com>
 *
 *  Permission to use, copy, modify, and/or distribute this software for any
 *  purpose with or without fee is hereby granted, provided that the above
 *  copyright notice and this permission notice appear in all copies.
 *
 *  THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 *  WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 *  MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 *  ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 *  WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 *  ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 *  OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 *
 */

#include "mainwindow.h"
#include "command.h"
#include "log.h"
#include "worker.h"

#include <algorithm>

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

static void initMainResource() { Q_INIT_RESOURCE(nextpnr); }

NEXTPNR_NAMESPACE_BEGIN

MainWindow::MainWindow(std::unique_ptr<Context> context, CommandHandler *handler, QWidget *parent)
        : BaseMainWindow(std::move(context), handler, parent)
{
    initMainResource();

    connect(this, &BaseMainWindow::contextChanged, this, &MainWindow::newContext);
    connect(task, &TaskManager::route_finished, this, [this](bool status) {
        routed = status;
        actionSaveBitstream->setEnabled(routed);
    });

    createMenu();
}

MainWindow::~MainWindow() {}

void MainWindow::newContext(Context *ctx)
{
    routed = false;
    std::string title = "nextpnr-himbächel - " + ctx->args.device;
    std::string chip = ctx->chip_info->name.get();
    if (chip != ctx->args.device)
        title += " [" + chip + "]";
    setWindowTitle(title.c_str());
}

void MainWindow::createMenu()
{
    actionLoadConstraints = new QAction("Open Constraints", this);
    actionLoadConstraints->setIcon(QIcon(":/icons/resources/open_constraints.png"));
    actionLoadConstraints->setStatusTip("Open constraints file");
    actionLoadConstraints->setEnabled(false);
    connect(actionLoadConstraints, &QAction::triggered, this, &MainWindow::open_constraints);

    actionSaveBitstream = new QAction("Save Bitstream", this);
    actionSaveBitstream->setIcon(QIcon(":/icons/resources/save_bitstream.png"));
    actionSaveBitstream->setStatusTip("Save bitstream file");
    actionSaveBitstream->setEnabled(false);
    connect(actionSaveBitstream, &QAction::triggered, this, &MainWindow::save_bitstream);

    mainActionBar->addSeparator();
    mainActionBar->addAction(actionLoadConstraints);
    mainActionBar->addAction(actionSaveBitstream);

    menuDesign->addSeparator();
    menuDesign->addAction(actionLoadConstraints);
    menuDesign->addAction(actionSaveBitstream);
}

void MainWindow::open_constraints()
{
    QString filter = QString::fromStdString(ctx->uarch->getConstraintsFilter());
    if (filter.isEmpty()) {
        QMessageBox::information(
                this, "Open Constraints",
                QString::fromStdString("Loading constraints is not implemented."));
        return;
    }
    QString fileName = QFileDialog::getOpenFileName(this, QString("Open Constraints"), QString(), filter);
    if (fileName.isEmpty())
        return;
    try {
        ctx->uarch->loadConstraints(fileName.toStdString());
        log("Loading constraints successful.\n");
    } catch (const log_execution_error_exception &ex) {
        log("Loading constraints failed.\n");
    }
}

void MainWindow::save_bitstream()
{
    QString filter = QString::fromStdString(ctx->uarch->getBitstreamFilter());
    if (filter.isEmpty()) {
        QMessageBox::information(this, "Save Bitstream",
                                 QString::fromStdString("Bitstream writing is not implemented."));
        return;
    }
    QString fileName = QFileDialog::getSaveFileName(this, QString("Save Bitstream"), QString(), filter);
    if (fileName.isEmpty())
        return;
    try {
        ctx->uarch->writeBitstream(fileName.toStdString());
        log("Saving bitstream successful.\n");
    } catch (const log_execution_error_exception &ex) {
        log("Saving bitstream failed.\n");
    }
}

void MainWindow::onDisableActions()
{
    actionLoadConstraints->setEnabled(false);
    actionSaveBitstream->setEnabled(false);
}

void MainWindow::onUpdateActions()
{
    bool packed = ctx->settings.find(ctx->id("pack")) != ctx->settings.end();
    actionLoadConstraints->setEnabled(!packed);
    actionSaveBitstream->setEnabled(routed);
}

bool MainWindow::selectDevice(std::string &uarch_name, std::string &device)
{
    QDialog dialog(this);
    dialog.setWindowTitle("Select new device");
    dialog.resize(400, 500);

    QComboBox *uarch = new QComboBox(&dialog);
    for (auto arch = HimbaechelArch::list_head; arch; arch = arch->list_next) {
        QStringList devices;
        for (const auto &device : arch->getDevices())
            devices.append(QString::fromStdString(device));
        uarch->addItem(QString::fromStdString(arch->name), devices);
    }
    uarch->model()->sort(0);
    QLineEdit *filter = new QLineEdit(&dialog);
    filter->setPlaceholderText("Filter devices");
    filter->setClearButtonEnabled(true);
    QListWidget *list = new QListWidget(&dialog);
    list->setSortingEnabled(true);
    QDialogButtonBox *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);

    QVBoxLayout *layout = new QVBoxLayout(&dialog);
    QFormLayout *form = new QFormLayout();
    form->addRow("Architecture:", uarch);
    form->addRow("Device:", filter);
    layout->addLayout(form);
    layout->addWidget(list);
    layout->addWidget(buttons);

    // Only a visible device can be accepted
    auto updateOk = [=]() {
        QListWidgetItem *item = list->currentItem();
        buttons->button(QDialogButtonBox::Ok)->setEnabled(item != nullptr && !item->isHidden());
    };
    connect(filter, &QLineEdit::textChanged, &dialog, [=](const QString &text) {
        QListWidgetItem *first = nullptr;
        for (int i = 0; i < list->count(); i++) {
            QListWidgetItem *item = list->item(i);
            item->setHidden(!item->text().contains(text, Qt::CaseInsensitive));
            if (first == nullptr && !item->isHidden())
                first = item;
        }
        if (first != nullptr && (list->currentItem() == nullptr || list->currentItem()->isHidden()))
            list->setCurrentItem(first);
        updateOk();
    });
    connect(list, &QListWidget::currentItemChanged, &dialog, updateOk);
    connect(list, &QListWidget::itemDoubleClicked, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto updateDevices = [=](int index) {
        filter->clear();
        list->clear();
        if (index < 0)
            return;
        list->addItems(uarch->itemData(index).toStringList());
        // Start from the device currently in use
        auto current = list->findItems(QString::fromStdString(ctx->args.device), Qt::MatchExactly);
        list->setCurrentItem(current.isEmpty() ? list->item(0) : current.first());
        updateOk();
    };
    connect(uarch, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, updateDevices);
    uarch->setCurrentIndex(std::max(0, uarch->findText(QString::fromStdString(ctx->args.uarch))));
    updateDevices(uarch->currentIndex());

    if (dialog.exec() != QDialog::Accepted || list->currentItem() == nullptr)
        return false;
    uarch_name = uarch->currentText().toStdString();
    device = list->currentItem()->text().toStdString();
    return true;
}

bool MainWindow::selectChipdb(const std::string &uarch, const std::string &device, std::string &chipdb)
{
    std::map<std::string, std::string> found = find_partnumber(uarch, device);
    if (found.size() < 2) {
        chipdb.clear();
        return true;
    }
    // Gowin part numbers are available in more than one chipdb
    QStringList chips;
    std::vector<std::string> paths;
    int current = 0;
    for (const auto &f : found) {
        if (ctx->args.uarch == uarch && f.second == ctx->chip_info->name.get())
            current = chips.size();
        chips.append(QString::fromStdString(f.second));
        paths.push_back(f.first);
    }
    bool ok = false;
    QString chip = QInputDialog::getItem(
            this, "Select chipdb",
            QString::fromStdString("Part number '" + device + "' is available for multiple chipsdb:"), chips, current,
            false, &ok);
    if (!ok)
        return false;
    chipdb = proc_share_dirname() + "himbaechel/" + paths.at(chips.indexOf(chip));
    return true;
}

void MainWindow::new_proj()
{
    std::string uarch, device, chipdb;
    if (!selectDevice(uarch, device) || !selectChipdb(uarch, device, chipdb))
        return;

    ArchArgs chipArgs;
    chipArgs.device = device;
    chipArgs.chipdb_override = chipdb;
    std::unique_ptr<Context> new_ctx = createContext(chipArgs);

    handler->clear();
    disableActions();

    Q_EMIT contextChanged(new_ctx.get());
    ctx = std::move(new_ctx);
}

NEXTPNR_NAMESPACE_END
