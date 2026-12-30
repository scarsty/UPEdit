#include "warmapedit.h"
#include "fileio.h"
#include "grpdata.h"
#include "imzdata.h"
#include "iniconfig.h"
#include "mapdata.h"
#include <QBuffer>
#include <QCloseEvent>
#include <QDataStream>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QListWidget>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QSaveFile>
#include <QScrollBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>

// ============ IsoMapEditor 基类 ============

IsoMapEditor::IsoMapEditor(QWidget* parent) : QWidget(parent)
{
    auto* mainLayout = new QHBoxLayout(this);

    // 左侧面板
    auto* leftPanel = new QVBoxLayout;
    m_layerCombo = new QComboBox;
    m_tileSourceCombo = new QComboBox;
    m_tileSourceCombo->addItems({ tr("自动"), tr("GRP"), tr("PNG压缩包"), tr("PNG文件夹") });
    m_btnSelectTile = new QPushButton(tr("选贴图"));
    m_btnSave = new QPushButton(tr("保存"));

    leftPanel->addWidget(new QLabel(tr("操作层:")));
    leftPanel->addWidget(m_layerCombo);
    leftPanel->addWidget(m_tileSourceCombo);
    leftPanel->addWidget(m_btnSelectTile);
    leftPanel->addWidget(m_btnSave);
    leftPanel->addStretch();

    // 主地图区
    m_scroll = new QScrollArea;
    m_mapLabel = new QLabel;
    m_mapLabel->setMouseTracking(true);
    m_mapLabel->installEventFilter(this);
    m_scroll->viewport()->installEventFilter(this);
    m_scroll->setWidget(m_mapLabel);
    m_scroll->setWidgetResizable(false);
    m_canvasZoomTimer = new QTimer(this);
    m_canvasZoomTimer->setSingleShot(true);
    m_canvasZoomTimer->setInterval(120);
    connect(m_canvasZoomTimer, &QTimer::timeout, this, &IsoMapEditor::applyCanvasZoom);

    mainLayout->addLayout(leftPanel);
    mainLayout->addWidget(m_scroll, 1);

    m_statusBar = new QStatusBar;
    leftPanel->addWidget(m_statusBar);
    connect(m_btnSelectTile, &QPushButton::clicked, this, [this]
        {
            QDialog dialog(this);
            dialog.setWindowTitle(tr("选择贴图"));
            dialog.resize(640, 480);
            QVBoxLayout layout(&dialog);
            QListWidget list;
            list.setViewMode(QListView::IconMode);
            list.setIconSize(QSize(80, 80));
            list.setGridSize(QSize(96, 112));
            list.setResizeMode(QListView::Adjust);
            for (int index = 0; index < m_tileCache.size(); ++index)
            {
                if (m_tileCache[index].isNull())
                {
                    continue;
                }
                auto* item = new QListWidgetItem(QIcon(QPixmap::fromImage(m_tileCache[index])), QString::number(index), &list);
                item->setData(Qt::UserRole, index);
            }
            layout.addWidget(&list);
            QDialogButtonBox buttons(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            layout.addWidget(&buttons);
            connect(&buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            connect(&list, &QListWidget::itemDoubleClicked, &dialog, &QDialog::accept);
            if (dialog.exec() == QDialog::Accepted && list.currentItem())
            {
                selectTile(list.currentItem()->data(Qt::UserRole).toInt());
            }
        });
}

QPoint IsoMapEditor::isoToScreen(int ix, int iy) const
{
    int tw = tileW(), th = tileH();
    int sx = (ix - iy) * tw + m_renderCenterX;
    int sy = (ix + iy) * th + m_renderCenterY;
    return { sx, sy };
}

QPoint IsoMapEditor::screenToIso(int sx, int sy) const
{
    int tw = tileW(), th = tileH();
    double dx = sx - m_renderCenterX;
    double dy = sy - m_renderCenterY + th;
    double ix = (dx / tw + dy / th) / 2.0;
    double iy = (dy / th - dx / tw) / 2.0;
    return { qFloor(ix + 0.5), qFloor(iy + 0.5) };
}

QPoint IsoMapEditor::canvasPoint(const QPoint& viewPoint) const
{
    return QPoint(qRound(viewPoint.x() / m_displayZoom), qRound(viewPoint.y() / m_displayZoom));
}

void IsoMapEditor::updateCanvasDisplay()
{
    if (m_mapImage.isNull())
    {
        m_mapLabel->clear();
        return;
    }
    const QSize size(qMax(1, qRound(m_mapImage.width() * m_displayZoom)),
        qMax(1, qRound(m_mapImage.height() * m_displayZoom)));
    m_mapLabel->setPixmap(QPixmap::fromImage(m_mapImage));
    m_mapLabel->resize(size);
    m_mapLabel->update();
}

void IsoMapEditor::setCanvasZoom(double zoom, const QPoint& anchor)
{
    if (!m_scroll || !m_mapLabel || m_mapImage.isNull() || !std::isfinite(zoom))
    {
        return;
    }
    const double next = qBound(0.25, zoom, 4.0);
    if (qFuzzyCompare(next, m_canvasZoom))
    {
        return;
    }
    m_canvasZoom = next;
    m_canvasZoomPending = true;
    m_canvasZoomAnchor = anchor;
    m_canvasZoomTimer->start();
}

void IsoMapEditor::applyCanvasZoom()
{
    if (!m_canvasZoomPending || !m_scroll || !m_mapLabel)
    {
        return;
    }
    m_canvasZoomPending = false;
    const QPoint anchor = m_canvasZoomAnchor;
    const QPoint oldContent = m_mapLabel->mapFrom(m_scroll->viewport(), anchor);
    const double oldZoom = m_displayZoom;
    m_displayZoom = m_canvasZoom;
    updateCanvasDisplay();
    const double ratio = m_displayZoom / oldZoom;
    m_scroll->horizontalScrollBar()->setValue(qRound(oldContent.x() * ratio - anchor.x()));
    m_scroll->verticalScrollBar()->setValue(qRound(oldContent.y() * ratio - anchor.y()));
}

void IsoMapEditor::drawIsoTile(QPainter& p, int ix, int iy, const QImage& sprite, int xoff, int yoff)
{
    QPoint sp = isoToScreen(ix, iy);
    p.drawImage(sp.x() - xoff, sp.y() - yoff, sprite);
}

void IsoMapEditor::drawSelection(QPainter& p, int ix, int iy)
{
    QPoint sp = isoToScreen(ix, iy) - QPoint(0, tileH());
    int tw = tileW(), th = tileH();
    QPolygon diamond;
    diamond << QPoint(sp.x(), sp.y() - th)
            << QPoint(sp.x() + tw, sp.y())
            << QPoint(sp.x(), sp.y() + th)
            << QPoint(sp.x() - tw, sp.y());
    p.setPen(QPen(Qt::red, 2));
    p.drawPolygon(diamond);
}

void IsoMapEditor::drawRegion(QPainter& p, const QRect& bounds, const QColor& color)
{
    if (bounds.isEmpty())
    {
        return;
    }
    QPolygon outline;
    outline << isoToScreen(bounds.left(), bounds.top()) - QPoint(0, 2 * tileH())
            << isoToScreen(bounds.right(), bounds.top()) + QPoint(tileW(), -tileH())
            << isoToScreen(bounds.right(), bounds.bottom())
            << isoToScreen(bounds.left(), bounds.bottom()) - QPoint(tileW(), tileH());
    p.setPen(QPen(color, 2));
    p.setBrush(Qt::NoBrush);
    p.drawPolygon(outline);
}

QToolButton* IsoMapEditor::addSection(QVBoxLayout* left, const QString& key, const QString& title, QWidget* content, bool expanded)
{
    const QString path = IniConfig::instance().iniPath;
    expanded = loadMapSectionExpanded(path, key, expanded);
    auto* toggle = new QToolButton;
    toggle->setObjectName("mapSection_" + key);
    toggle->setText(title);
    toggle->setCheckable(true);
    toggle->setChecked(expanded);
    toggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    left->addWidget(toggle);
    left->addWidget(content);
    content->setVisible(expanded);
    connect(toggle, &QToolButton::toggled, this, [this, toggle, content, path, key](bool checked)
        {
            content->setVisible(checked);
            toggle->setArrowType(checked ? Qt::DownArrow : Qt::RightArrow);
            if (!path.isEmpty() && !saveMapSectionExpanded(path, key, checked))
            {
                m_statusBar->showMessage(tr("折叠状态保存失败，下次打开可能无法恢复"));
            }
        });
    return toggle;
}

void IsoMapEditor::setupSections(QVBoxLayout* left, const QString& prefix, const QList<QPair<QString, QList<QWidget*>>>& sections,
    const QStringList& keys)
{
    while (auto* item = left->takeAt(0))
    {
        if (auto* widget = item->widget())
        {
            widget->hide();
        }
        delete item;
    }
    int sectionIndex = 0;
    for (const auto& section : sections)
    {
        auto* content = new QWidget;
        auto* items = new QVBoxLayout(content);
        for (auto* widget : section.second)
        {
            items->addWidget(widget);
            widget->show();
        }
        const QString key = sectionIndex < keys.size() ? keys[sectionIndex] : prefix + QString::number(sectionIndex);
        ++sectionIndex;
        addSection(left, key, section.first, content, true);
    }
    left->addStretch();
    auto* container = new QWidget;
    static_cast<QHBoxLayout*>(layout())->removeItem(left);
    container->setLayout(left);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setWidget(container);
    scroll->setMinimumWidth(280);
    scroll->setMaximumWidth(400);
    static_cast<QHBoxLayout*>(layout())->insertWidget(0, scroll);
}

bool IsoMapEditor::eventFilter(QObject* obj, QEvent* event)
{
    if (obj == m_mapLabel && event->type() == QEvent::Paint && !m_mapImage.isNull())
    {
        QPainter painter(m_mapLabel);
        painter.scale(m_displayZoom, m_displayZoom);
        painter.drawImage(QPoint(), m_mapImage);
        return true;
    }
    if (obj == m_mapLabel || obj == m_scroll->viewport())
    {
        const bool onViewport = obj == m_scroll->viewport();
        if (event->type() == QEvent::MouseButtonPress)
        {
            auto* source = static_cast<QMouseEvent*>(event);
            const QPoint position = onViewport ? m_mapLabel->mapFrom(m_scroll->viewport(), source->pos()) : source->pos();
            QMouseEvent translated(source->type(), canvasPoint(position), source->button(), source->buttons(), source->modifiers());
            handleMousePress(&translated);
            return true;
        }
        if (event->type() == QEvent::MouseMove)
        {
            auto* source = static_cast<QMouseEvent*>(event);
            const QPoint position = onViewport ? m_mapLabel->mapFrom(m_scroll->viewport(), source->pos()) : source->pos();
            QMouseEvent translated(source->type(), canvasPoint(position), source->button(), source->buttons(), source->modifiers());
            handleMouseMove(&translated);
            return true;
        }
        if (event->type() == QEvent::MouseButtonRelease)
        {
            auto* source = static_cast<QMouseEvent*>(event);
            const QPoint position = onViewport ? m_mapLabel->mapFrom(m_scroll->viewport(), source->pos()) : source->pos();
            QMouseEvent translated(source->type(), canvasPoint(position), source->button(), source->buttons(), source->modifiers());
            handleMouseRelease(&translated);
            return true;
        }
        if (event->type() == QEvent::Wheel)
        {
            auto* wheel = static_cast<QWheelEvent*>(event);
            if (wheel->angleDelta().isNull() && wheel->pixelDelta().isNull())
            {
                return true;
            }
            const double factor = wheel->angleDelta().y() > 0 ? 1.15 : 1.0 / 1.15;
            const QPoint anchor = onViewport ? wheel->position().toPoint() : m_mapLabel->mapTo(m_scroll->viewport(), wheel->position().toPoint());
            setCanvasZoom(m_canvasZoom * factor, anchor);
            return true;
        }
    }
    return QWidget::eventFilter(obj, event);
}

void IsoMapEditor::handleMousePress(QMouseEvent* event)
{
    QPoint iso = screenToIso(event->pos().x(), event->pos().y());
    m_selIsoX = iso.x();
    m_selIsoY = iso.y();
    onTileClicked(iso.x(), iso.y(), event->button());
}

void IsoMapEditor::handleMouseMove(QMouseEvent* event)
{
    QPoint iso = screenToIso(event->pos().x(), event->pos().y());
    if (m_statusBar)
    {
        m_statusBar->showMessage(QString("(%1, %2)").arg(iso.x()).arg(iso.y()));
    }
}

void IsoMapEditor::handleMouseRelease(QMouseEvent* /*event*/)
{
}

// ============ WarMapEdit ============

WarMapEdit::WarMapEdit(QWidget* parent) : IsoMapEditor(parent)
{
    m_layerCombo->addItems({ tr("未选择"), tr("地面"), tr("建筑"), tr("全部") });
    m_layerCombo->setCurrentIndex(3);    // 默认全部

    auto* leftLayout = static_cast<QVBoxLayout*>(layout()->itemAt(0)->layout());
    m_mapCombo = new QComboBox;
    auto* btnNew = new QPushButton(tr("新增"));
    auto* btnDel = new QPushButton(tr("删除"));
    auto* btnExport = new QPushButton(tr("导出图片"));
    auto* btnImportModule = new QPushButton(tr("导入模块"));
    auto* btnExportModule = new QPushButton(tr("导出模块"));

    leftLayout->insertWidget(0, new QLabel(tr("地图索引:")));
    leftLayout->insertWidget(1, m_mapCombo);
    leftLayout->insertWidget(4, btnNew);
    leftLayout->insertWidget(5, btnDel);
    leftLayout->insertWidget(6, btnExport);
    leftLayout->insertWidget(7, btnImportModule);
    leftLayout->insertWidget(8, btnExportModule);

    // 贴图预览 GroupBox
    auto* tileGroup = new QGroupBox(tr("当前贴图"));
    auto* tileLayout = new QVBoxLayout(tileGroup);
    auto addTileRow = [&](const QString& label, QLabel*& valLabel, QLabel*& imgLabel)
    {
        auto* h = new QHBoxLayout;
        auto* lbl = new QLabel(label);
        valLabel = new QLabel;
        h->addWidget(lbl);
        h->addWidget(valLabel);
        tileLayout->addLayout(h);
        imgLabel = new QLabel;
        imgLabel->setFixedSize(85, 50);
        imgLabel->setFrameStyle(QFrame::Panel | QFrame::Sunken);
        imgLabel->setAlignment(Qt::AlignCenter);
        tileLayout->addWidget(imgLabel);
    };
    addTileRow(tr("地面"), m_lblGroundVal, m_imgGround);
    addTileRow(tr("建筑"), m_lblBuildingVal, m_imgBuilding);
    tileGroup->setFixedWidth(200);
    leftLayout->addWidget(tileGroup);

    // 缩略图
    m_thumbLabel = new QLabel;
    m_thumbLabel->setFixedSize(256, 128);
    m_thumbLabel->setFrameStyle(QFrame::Panel | QFrame::Sunken);
    m_thumbLabel->setAlignment(Qt::AlignCenter);
    m_thumbLabel->setScaledContents(true);
    leftLayout->addWidget(new QLabel(tr("缩略图")));
    leftLayout->addWidget(m_thumbLabel);

    auto* importBackdrop = new QPushButton(tr("导入战场大图"));
    auto* saveBackdrop = new QPushButton(tr("保存战场大图"));
    auto* loadProject = new QPushButton(tr("打开遮挡项目"));
    auto* saveProject = new QPushButton(tr("保存遮挡项目"));
    auto* undoMask = new QPushButton(tr("撤销遮挡"));
    auto* redoMask = new QPushButton(tr("重做遮挡"));
    undoMask->setObjectName("warBackdropUndo");
    redoMask->setObjectName("warBackdropRedo");
    m_backdropTool = new QComboBox;
    m_backdropTool->addItems({ tr("原战场编辑"), tr("选择建筑落地点"), tr("涂绘遮挡"), tr("擦除遮挡"), tr("移动预览人物") });
    m_backdropOverlay = new QCheckBox(tr("显示遮挡区域"));
    m_actorVisible = new QCheckBox(tr("显示预览人物 2501"));
    auto* maskControls = new QWidget;
    auto* maskLayout = new QFormLayout(maskControls);
    m_brushRadius = new QSpinBox;
    m_brushRadius->setRange(1, 128);
    m_brushRadius->setValue(12);
    m_anchorX = new QSpinBox;
    m_anchorX->setRange(0, 63);
    m_anchorY = new QSpinBox;
    m_anchorY->setRange(0, 63);
    m_backdropDepthInfo = new QLabel(tr("像素：-\n深度：-1（无遮挡）\n落点：-"));
    m_backdropDepthInfo->setFixedHeight(m_backdropDepthInfo->fontMetrics().lineSpacing() * 3 + 6);
    m_backdropDepthInfo->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_backdropDepthInfo->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_brushRadius->setParent(maskControls);
    m_brushRadius->hide();
    m_originX = new QSpinBox;
    m_originX->setRange(-32767, 32767);
    m_originX->setValue(1152);
    m_originY = new QSpinBox;
    m_originY->setRange(-32767, 32767);
    m_originY->setValue(18);
    maskLayout->addRow(tr("大图内地图原点 X"), m_originX);
    maskLayout->addRow(tr("大图内地图原点 Y"), m_originY);
    for (auto* origin : { m_originX, m_originY })
    {
        connect(origin, &QSpinBox::valueChanged, this, [this]
            {
                if (!m_backdrop.isNull() && m_geometry)
                {
                    m_geometry->dirty = true;
                }
                renderMap();
            });
    }
    for (QWidget* widget : QList<QWidget*>{ m_anchorX, m_anchorY, m_backdropDepthInfo })
    {
        widget->setParent(maskControls);
        widget->hide();
    }
    m_backdropEnabled = new QCheckBox(tr("启用战场大图"));
    m_geometry = new OcclusionEditor;
    m_geometry->getOrigin = [this]
    {
        return QPoint(m_originX->value(), m_originY->value());
    };
    m_geometry->setOrigin = [this](QPoint origin)
    {
        m_originX->setValue(origin.x());
        m_originY->setValue(origin.y());
    };
    m_geometry->binding = [this]
    {
        return QString("war:%1").arg(m_currentMapIndex);
    };
    m_geometry->changed = [this]
    {
        renderMap();
    };
    for (QWidget* widget : QList<QWidget*>{ loadProject, saveProject, undoMask, redoMask, m_backdropTool, m_backdropOverlay })
    {
        widget->setParent(this);
        widget->hide();
    }
    connect(importBackdrop, &QPushButton::clicked, this, [this]
        {
            if (m_currentMapIndex < 0)
            {
                return;
            }
            const QString path = QFileDialog::getOpenFileName(this, tr("导入战场大图"), {}, "Images (*.webp *.png *.jpg *.jpeg)");
            if (path.isEmpty() || !confirmBackdropDiscard())
            {
                return;
            }
            const QImage image = ImzIO::decodeImage(FileIO::readFileAll(path));
            if (image.isNull() || qint64(image.width()) * image.height() > 16000000)
            {
                QMessageBox::warning(this, tr("战场大图"), tr("图片无效或超过 1600 万像素"));
                return;
            }
            m_backdrop = image;
            m_geometry->reset();
            m_backdropDepth.clear();
            m_backdropHistory.clear();
            m_backdropHistoryPos = -1;
            m_backdropDirty = true;
            m_maskStroke = false;
            m_backdropMap = m_currentMapIndex;
            m_backdropEnabled->setChecked(true);
            renderMap();
        });
    connect(saveBackdrop, &QPushButton::clicked, this, [this]
        {
            if (m_backdrop.isNull() || m_backdropMap != m_currentMapIndex)
            {
                return;
            }
            QString path = QFileDialog::getSaveFileName(this, tr("保存战场大图"), {}, "PNG (*.png)");
            if (path.isEmpty())
            {
                return;
            }
            if (!path.endsWith(".png", Qt::CaseInsensitive))
            {
                path += ".png";
            }
            QSaveFile file(path);
            if (!file.open(QIODevice::WriteOnly) || !m_backdrop.save(&file, "PNG") || !file.commit())
            {
                QMessageBox::warning(this, tr("战场大图"), tr("保存失败"));
            }
        });
    connect(m_backdropEnabled, &QCheckBox::toggled, this, [this]
        {
            renderMap();
        });
    connect(m_backdropOverlay, &QCheckBox::toggled, this, [this]
        {
            renderMap();
        });
    connect(m_actorVisible, &QCheckBox::toggled, this, [this](bool visible)
        {
            if (visible && (m_tileCache.size() <= 2501 || m_tileCache[2501].isNull()))
            {
                m_statusBar->showMessage(tr("战场贴图库缺少预览人物图片 2501"));
            }
            renderMap();
        });
    connect(m_backdropTool, &QComboBox::currentIndexChanged, this, [this](int tool)
        {
            m_isSelecting = false;
            recordBackdropStroke();
            if (tool == 2 || tool == 3)
            {
                m_backdropOverlay->setChecked(true);
            }
            if (tool == 4)
            {
                m_actorVisible->setChecked(true);
            }
            renderMap();
        });
    connect(undoMask, &QPushButton::clicked, this, [this]
        {
            recordBackdropStroke();
            if (m_backdropHistoryPos <= 0)
            {
                return;
            }
            m_backdropDepth = m_backdropHistory[--m_backdropHistoryPos];
            m_backdropDirty = true;
            renderMap();
        });
    connect(redoMask, &QPushButton::clicked, this, [this]
        {
            if (m_backdropHistoryPos + 1 >= m_backdropHistory.size())
            {
                return;
            }
            m_backdropDepth = m_backdropHistory[++m_backdropHistoryPos];
            m_backdropDirty = true;
            renderMap();
        });
    connect(saveProject, &QPushButton::clicked, this, [this]
        {
            if (!backdropActive())
            {
                return;
            }
            QString path = QFileDialog::getSaveFileName(this, tr("保存战场遮挡项目"), {}, "War backdrop (*.wbg)");
            if (path.isEmpty())
            {
                return;
            }
            if (!path.endsWith(".wbg", Qt::CaseInsensitive))
            {
                path += ".wbg";
            }
            if (!this->saveBackdrop(path))
            {
                QMessageBox::warning(this, tr("战场遮挡"), tr("保存失败，原项目未替换"));
            }
        });
    connect(loadProject, &QPushButton::clicked, this, [this]
        {
            if (m_currentMapIndex < 0)
            {
                return;
            }
            const QString path = QFileDialog::getOpenFileName(this, tr("打开战场遮挡项目"), {}, "War backdrop (*.wbg)");
            if (path.isEmpty() || !confirmBackdropDiscard())
            {
                return;
            }
            if (!loadBackdrop(path))
            {
                QMessageBox::warning(this, tr("战场遮挡"), tr("项目损坏或不属于当前地图，保留原项目"));
            }
            renderMap();
        });
    setupSections(leftLayout, "War", { { tr("战场文件"), { m_mapCombo, m_btnSave, btnNew, btnDel, btnExport } }, { tr("地图编辑"), { m_layerCombo, m_tileSourceCombo, m_btnSelectTile } }, { tr("区域模块"), { btnImportModule, btnExportModule } }, { tr("大图与遮挡"), { importBackdrop, saveBackdrop, m_backdropEnabled, m_geometry, m_actorVisible, maskControls } }, { tr("当前位置贴图"), { tileGroup } }, { tr("缩略图与坐标"), { m_thumbLabel, m_statusBar } } }, { "War0", "War1", "War2", "War3", "War5", "War6" });

    connect(m_mapCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &WarMapEdit::onLoadMap);
    connect(m_layerCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]
        {
            renderMap();
        });
    connect(m_btnSave, &QPushButton::clicked, this, &WarMapEdit::onSaveMap);
    connect(btnNew, &QPushButton::clicked, this, &WarMapEdit::onNewMap);
    connect(btnDel, &QPushButton::clicked, this, &WarMapEdit::onDeleteMap);
    connect(btnExport, &QPushButton::clicked, this, &WarMapEdit::onExportImage);
    connect(btnImportModule, &QPushButton::clicked, this, &WarMapEdit::onImportModule);
    connect(btnExportModule, &QPushButton::clicked, this, &WarMapEdit::onExportModule);

    // 初始加载数据
    readWarMapDef();
    readWarMapGrp();
    connect(m_tileSourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]
        {
            readWarMapGrp();
            renderMap();
        });
    if (m_mapData.num > 0)
    {
        m_mapCombo->setCurrentIndex(0);
        onLoadMap(0);
    }
}

bool WarMapEdit::backdropActive() const
{
    return m_backdropEnabled->isChecked() && !m_backdrop.isNull() && m_backdropMap == m_currentMapIndex
        && m_currentMapIndex >= 0 && m_currentMapIndex < m_mapData.map.size();
}

QPoint WarMapEdit::backdropOffset() const
{
    if (!backdropActive())
    {
        return {};
    }
    const auto& map = m_mapData.map[m_currentMapIndex];
    const QSize padded((map.x + map.y) * tileW() + 2 * tilePadding(),
        (map.x + map.y) * tileH() + 2 * tilePadding());
    return QPoint(padded.width() / 2 - m_originX->value(),
        padded.height() / 2 - 31 * tileW() - m_originY->value());
}

int WarMapEdit::backdropDepth(int x, int y) const
{
    if (!inCurrentMap(x, y))
    {
        return -1;
    }
    const auto& map = m_mapData.map[m_currentMapIndex];
    const int diagonal = qMin(x, y);
    return diagonal * (map.x + map.y) + (y == diagonal ? x - diagonal : map.x - diagonal + y - diagonal - 1);
}

void WarMapEdit::paintBackdrop(QPoint position, bool erase)
{
    if (!backdropActive())
    {
        return;
    }
    if (m_backdropDepth.size() != m_backdrop.width() * m_backdrop.height())
    {
        m_backdropDepth.fill(-1, m_backdrop.width() * m_backdrop.height());
    }
    if (m_backdropHistory.isEmpty())
    {
        m_backdropHistory = { m_backdropDepth };
        m_backdropHistoryPos = 0;
    }
    const QPoint center = position - backdropOffset();
    const int radius = m_brushRadius->value();
    const int depth = erase ? -1 : backdropDepth(m_anchorX->value(), m_anchorY->value());
    for (int row = qMax(0, center.y() - radius); row <= qMin(m_backdrop.height() - 1, center.y() + radius); ++row)
    {
        for (int column = qMax(0, center.x() - radius); column <= qMin(m_backdrop.width() - 1, center.x() + radius); ++column)
        {
            if ((column - center.x()) * (column - center.x()) + (row - center.y()) * (row - center.y()) <= radius * radius)
            {
                auto& pixel = m_backdropDepth[row * m_backdrop.width() + column];
                if (pixel != depth)
                {
                    pixel = depth;
                    m_backdropDirty = true;
                    m_maskStroke = true;
                }
            }
        }
    }
}

void WarMapEdit::recordBackdropStroke()
{
    if (!m_maskStroke)
    {
        return;
    }
    m_backdropHistory.resize(m_backdropHistoryPos + 1);
    m_backdropHistory.append(m_backdropDepth);
    m_backdropHistoryPos = m_backdropHistory.size() - 1;
    const qint64 bytes = qint64(m_backdropDepth.size()) * sizeof(qint32);
    while (m_backdropHistory.size() > 2 && (m_backdropHistory.size() > 8 || bytes * m_backdropHistory.size() > 128 * 1024 * 1024))
    {
        m_backdropHistory.removeFirst();
        --m_backdropHistoryPos;
    }
    m_maskStroke = false;
}

void WarMapEdit::drawBackdropSprite(QPainter& painter, const QImage& sprite, QPoint position, int depth)
{
    QImage visible = m_geometry->maskSprite(sprite, position - backdropOffset(),
        isoToScreen(m_hoverIsoX, m_hoverIsoY) - backdropOffset());
    const QPoint offset = backdropOffset();
    if (m_backdropDepth.size() == m_backdrop.width() * m_backdrop.height())
    {
        for (int row = 0; row < visible.height(); ++row)
        {
            auto* pixels = reinterpret_cast<QRgb*>(visible.scanLine(row));
            for (int column = 0; column < visible.width(); ++column)
            {
                const QPoint pixel = position + QPoint(column, row) - offset;
                if (m_backdrop.rect().contains(pixel)
                    && m_backdropDepth[pixel.y() * m_backdrop.width() + pixel.x()] > depth)
                {
                    pixels[column] = 0;
                }
            }
        }
    }
    painter.drawImage(position, visible);
}

bool WarMapEdit::confirmBackdropDiscard()
{
    return m_geometry->confirmDiscard();
}

void WarMapEdit::closeEvent(QCloseEvent* event)
{
    if (confirmBackdropDiscard())
    {
        event->accept();
    }
    else
    {
        event->ignore();
    }
}

bool WarMapEdit::saveBackdrop(const QString& path)
{
    if (!backdropActive() || m_backdropDepth.size() != m_backdrop.width() * m_backdrop.height())
    {
        return false;
    }
    recordBackdropStroke();
    QByteArray encoded, raw;
    QBuffer buffer(&encoded);
    if (!buffer.open(QIODevice::WriteOnly) || !m_backdrop.save(&buffer, "PNG"))
    {
        return false;
    }
    QDataStream depths(&raw, QIODevice::WriteOnly);
    depths.setByteOrder(QDataStream::LittleEndian);
    for (auto depth : m_backdropDepth)
    {
        depths << depth;
    }
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
    {
        return false;
    }
    QDataStream stream(&file);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.setByteOrder(QDataStream::LittleEndian);
    const auto& map = m_mapData.map[m_currentMapIndex];
    stream << quint32(0x32474257) << qint32(m_currentMapIndex) << qint32(map.x) << qint32(map.y)
           << qint32(m_backdrop.width()) << qint32(m_backdrop.height())
           << qint32(m_originX->value()) << qint32(m_originY->value()) << encoded << raw;
    if (stream.status() != QDataStream::Ok || !file.commit())
    {
        return false;
    }
    m_backdropDirty = false;
    return true;
}

bool WarMapEdit::loadBackdrop(const QString& path)
{
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.map.size())
    {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024 * 1024)
    {
        return false;
    }
    QDataStream stream(&file);
    stream.setVersion(QDataStream::Qt_6_0);
    stream.setByteOrder(QDataStream::LittleEndian);
    quint32 magic = 0;
    qint32 index = -1, mapWidth = 0, mapHeight = 0, width = 0, height = 0;
    stream >> magic >> index >> mapWidth >> mapHeight >> width >> height;
    const auto& map = m_mapData.map[m_currentMapIndex];
    if (stream.status() != QDataStream::Ok || (magic != 0x31474257 && magic != 0x32474257) || index != m_currentMapIndex
        || mapWidth != map.x || mapHeight != map.y || width <= 0 || height <= 0
        || qint64(width) * height > 16000000)
    {
        return false;
    }
    const QSize padded((map.x + map.y) * tileW() + 2 * tilePadding(),
        (map.x + map.y) * tileH() + 2 * tilePadding());
    qint32 originX = map.y * tileW(), originY = 2 * tileH();
    if (QSize(width, height) == padded)
    {
        originX = padded.width() / 2;
        originY = padded.height() / 2 - 31 * tileW();
    }
    if (magic == 0x32474257)
    {
        stream >> originX >> originY;
    }
    if (stream.status() != QDataStream::Ok || qAbs(qint64(originX)) > 32767 || qAbs(qint64(originY)) > 32767)
    {
        return false;
    }
    auto readBlock = [&]()
    {
        quint32 size = 0;
        stream >> size;
        if (stream.status() != QDataStream::Ok || size > quint64(file.bytesAvailable()) || size > 128 * 1024 * 1024)
        {
            return QByteArray();
        }
        return file.read(size);
    };
    const QByteArray encoded = readBlock(), raw = readBlock();
    const QImage image = ImzIO::decodeImage(encoded);
    if (stream.status() != QDataStream::Ok || !file.atEnd() || image.size() != QSize(width, height)
        || raw.size() != qint64(width) * height * 4)
    {
        return false;
    }
    QVector<qint32> candidate(width * height);
    QDataStream depths(raw);
    depths.setByteOrder(QDataStream::LittleEndian);
    for (auto& depth : candidate)
    {
        depths >> depth;
        if (depth < -1 || depth >= map.x * (map.x + map.y))
        {
            return false;
        }
    }
    m_backdrop = image;
    m_backdropDepth = candidate;
    m_backdropMap = index;
    m_geometry->reset();
    {
        const QSignalBlocker blockX(m_originX), blockY(m_originY);
        m_originX->setValue(originX);
        m_originY->setValue(originY);
    }
    m_backdropHistory = { candidate };
    m_backdropHistoryPos = 0;
    m_maskStroke = false;
    m_backdropDirty = false;
    m_backdropEnabled->setChecked(true);
    return true;
}

void WarMapEdit::readWarMapDef()
{
    IniConfig& cfg = IniConfig::instance();
    QString defIdxPath = cfg.gamePath + "/" + cfg.warMapDefIdx;
    QString defGrpPath = cfg.gamePath + "/" + cfg.warMapDefGrp;

    QByteArray idxData = FileIO::readFileAll(defIdxPath);
    QByteArray grpData = FileIO::readFileAll(defGrpPath);
    if (idxData.isEmpty() || grpData.isEmpty() || idxData.size() % 4 != 0)
    {
        return;
    }

    // idx: cumulative END offsets, each 4 bytes
    int totalEntries = idxData.size() / 4;
    const uint32_t* offsets = reinterpret_cast<const uint32_t*>(idxData.constData());

    // Count non-zero offsets (Delphi: stop at first zero)
    int num = 0;
    for (int i = 0; i < totalEntries; ++i)
    {
        if (offsets[i] > 0)
        {
            ++num;
        }
        else
        {
            break;
        }
    }
    for (int entry = num; entry < totalEntries; ++entry)
    {
        if (offsets[entry] != 0)
        {
            return;
        }
    }
    if (num == 0 || offsets[num - 1] != quint32(grpData.size()))
    {
        return;
    }
    auto candidate = m_mapData;
    candidate.num = num;
    candidate.map.resize(num);

    const int mapW = 64, mapH = 64;
    for (int i = 0; i < num; ++i)
    {
        if (offsets[i] > quint32(grpData.size())
            || (i > 0 && offsets[i] <= offsets[i - 1]))
        {
            return;
        }
        int startOff = (i == 0) ? 0 : static_cast<int>(offsets[i - 1]);
        int byteCount = int(offsets[i]) - startOff;
        if (byteCount <= 0 || byteCount % (mapW * mapH * 2) != 0
            || offsets[i] > quint32(grpData.size()))
        {
            return;
        }
        int actualLayers = byteCount / (mapW * mapH * 2);
        if (actualLayers > 64 || !MapIO::readSingleMap(grpData, startOff, candidate.map[i], actualLayers, mapW, mapH))
        {
            return;
        }
    }
    m_mapData = std::move(candidate);

    m_mapCombo->blockSignals(true);
    m_mapCombo->clear();
    for (int i = 0; i < m_mapData.num; ++i)
    {
        m_mapCombo->addItem(QString::number(i));
    }
    m_mapCombo->blockSignals(false);
}

void WarMapEdit::readWarMapGrp()
{
    IniConfig& cfg = IniConfig::instance();
    int source = m_tileSourceCombo->currentIndex();
    if ((source == 0 || source == 2) && !cfg.wmapImz.isEmpty()
        && MapIO::loadPngTiles(cfg.gamePath + cfg.wmapImz, m_grpPics, m_tileCache))
    {
        return;
    }
    if ((source == 0 || source == 3) && !cfg.wmapPNGPath.isEmpty()
        && MapIO::loadPngTiles(cfg.gamePath + cfg.wmapPNGPath, m_grpPics, m_tileCache))
    {
        return;
    }
    if (source == 2 || source == 3)
    {
        QMessageBox::warning(this, tr("贴图"), tr("PNG贴图读取失败"));
        return;
    }
    GrpIO::readGrp(cfg.gamePath + "/" + cfg.warMapIdx,
        cfg.gamePath + "/" + cfg.warMapGrp, m_grpPics);

    // 构建解码缓存
    uint8_t pr[256] = {}, pg[256] = {}, pb[256] = {};
    if (!cfg.palette.isEmpty())
    {
        MapIO::readPalette(cfg.gamePath + cfg.palette, pr, pg, pb);
    }

    m_tileCache.resize(m_grpPics.size());
    for (int i = 0; i < m_grpPics.size(); ++i)
    {
        const auto& pic = m_grpPics[i];
        if (pic.data.isEmpty())
        {
            continue;
        }
        if (GrpIO::isPNG(pic))
        {
            m_tileCache[i] = GrpIO::decodePNG(pic);
        }
        else
        {
            m_tileCache[i] = GrpIO::decodeRLE(pic, pr, pg, pb);
        }
    }
}

void WarMapEdit::onLoadMap(int index)
{
    if (index < 0)
    {
        return;
    }
    if (index != m_currentMapIndex && m_geometry && (!m_geometry->shapes.isEmpty() || m_geometry->dirty))
    {
        if (!m_geometry->confirmDiscard())
        {
            const QSignalBlocker block(m_mapCombo);
            m_mapCombo->setCurrentIndex(m_currentMapIndex);
            return;
        }
        m_geometry->reset();
    }
    if (m_mapData.num == 0)
    {
        readWarMapDef();
        readWarMapGrp();
        if (index >= m_mapData.num)
        {
            return;
        }
    }
    if (m_tileCache.isEmpty())
    {
        readWarMapGrp();
    }
    const bool mapChanged = m_currentMapIndex != index;
    if (mapChanged)
    {
        m_selectedRegion = QRect();
        m_isSelecting = false;
        m_hoverIsoX = m_hoverIsoY = -1;
    }
    m_currentMapIndex = index;
    renderMap();
    if (mapChanged)
    {
        const Map& map = m_mapData.map[index];
        const QPoint center = isoToScreen(map.x / 2, map.y / 2);
        m_scroll->horizontalScrollBar()->setValue(qRound(center.x() * m_displayZoom) - m_scroll->viewport()->width() / 2);
        m_scroll->verticalScrollBar()->setValue(qRound(center.y() * m_displayZoom) - m_scroll->viewport()->height() / 2);
    }
}

void WarMapEdit::renderMap()
{
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.num)
    {
        return;
    }
    const Map& curMap = m_mapData.map[m_currentMapIndex];
    int mapW = curMap.x, mapH = curMap.y;
    int tw = tileW(), th = tileH(), pad = tilePadding();

    int imgW = (mapW + mapH) * tw + pad * 2;
    int imgH = (mapW + mapH) * th + pad * 2;

    // Delphi: pointx = width/2, pointy = height/2 - 31*18
    m_renderCenterX = imgW / 2;
    m_renderCenterY = imgH / 2 - 31 * tw;

    m_mapImage = QImage(imgW, imgH, QImage::Format_ARGB32);
    m_mapImage.fill(Qt::black);
    QPainter p(&m_mapImage);

    int layer = m_layerCombo->currentIndex();
    int startLayer = (layer <= 0 || layer == 3) ? 0 : layer - 1;
    int endLayer = (layer <= 0 || layer == 3) ? curMap.layerNum : layer;
    const bool backdrop = m_backdropEnabled && m_backdropEnabled->isChecked()
        && m_backdropMap == m_currentMapIndex && !m_backdrop.isNull();
    if (backdrop)
    {
        const QPoint offset = backdropOffset();
        p.drawImage(offset, m_backdrop);
        endLayer = startLayer;
    }

    // 对角线遍历 (匹配 Delphi displaywareditmap)
    for (int i = 0; i < qMin(mapW, mapH); ++i)
    {
        // 行扫描: ix from i to mapW-1, iy = i
        for (int ix = i; ix < mapW; ++ix)
        {
            int iy = i;
            QPoint sp = isoToScreen(ix, iy);
            for (int ly = startLayer; ly < endLayer && ly < curMap.mapLayer.size(); ++ly)
            {
                const auto& layerData = curMap.mapLayer[ly];
                if (ix >= layerData.pic.size() || iy >= layerData.pic[ix].size())
                {
                    continue;
                }
                int tileId = layerData.pic[ix][iy] / 2;
                // 地面层(0): tileId>=0 均绘制; 其他层: tileId>0 才绘制
                if (ly == 0)
                {
                    if (tileId < 0 || tileId >= m_tileCache.size())
                    {
                        continue;
                    }
                }
                else
                {
                    if (tileId <= 0 || tileId >= m_tileCache.size())
                    {
                        continue;
                    }
                }
                const auto& tile = m_tileCache[tileId];
                if (tile.isNull())
                {
                    continue;
                }
                int xoff = (tileId < m_grpPics.size()) ? m_grpPics[tileId].xoff : 0;
                int yoff = (tileId < m_grpPics.size()) ? m_grpPics[tileId].yoff : 0;
                p.drawImage(sp.x() - xoff, sp.y() - yoff, tile);
            }
        }
        // 列扫描: ix = i, iy from i+1 to mapH-1
        for (int iy = i + 1; iy < mapH; ++iy)
        {
            int ix = i;
            QPoint sp = isoToScreen(ix, iy);
            for (int ly = startLayer; ly < endLayer && ly < curMap.mapLayer.size(); ++ly)
            {
                const auto& layerData = curMap.mapLayer[ly];
                if (ix >= layerData.pic.size() || iy >= layerData.pic[ix].size())
                {
                    continue;
                }
                int tileId = layerData.pic[ix][iy] / 2;
                if (ly == 0)
                {
                    if (tileId < 0 || tileId >= m_tileCache.size())
                    {
                        continue;
                    }
                }
                else
                {
                    if (tileId <= 0 || tileId >= m_tileCache.size())
                    {
                        continue;
                    }
                }
                const auto& tile = m_tileCache[tileId];
                if (tile.isNull())
                {
                    continue;
                }
                int xoff = (tileId < m_grpPics.size()) ? m_grpPics[tileId].xoff : 0;
                int yoff = (tileId < m_grpPics.size()) ? m_grpPics[tileId].yoff : 0;
                p.drawImage(sp.x() - xoff, sp.y() - yoff, tile);
            }
        }
    }

    m_backdropDepthInfo->setText(tr("像素：-\n深度：-1（无遮挡）\n落点：-"));
    if (backdrop)
    {
        const QPoint offset = backdropOffset();
        const bool validMask = m_backdropDepth.size() == m_backdrop.width() * m_backdrop.height();
        if (m_backdropOverlay->isChecked() && validMask)
        {
            QImage overlay(m_backdrop.size(), QImage::Format_ARGB32);
            overlay.fill(Qt::transparent);
            for (int row = 0; row < overlay.height(); ++row)
            {
                auto* pixels = reinterpret_cast<QRgb*>(overlay.scanLine(row));
                for (int column = 0; column < overlay.width(); ++column)
                {
                    if (m_backdropDepth[row * overlay.width() + column] >= 0)
                    {
                        pixels[column] = qRgba(230, 40, 80, 100);
                    }
                }
            }
            p.drawImage(offset, overlay);
        }
        if ((m_actorVisible->isChecked() || m_geometry->simulating()) && inCurrentMap(m_hoverIsoX, m_hoverIsoY) && m_tileCache.size() > 2501)
        {
            QPoint position = isoToScreen(m_hoverIsoX, m_hoverIsoY);
            if (m_grpPics.size() > 2501)
            {
                position -= QPoint(m_grpPics[2501].xoff, m_grpPics[2501].yoff);
            }
            drawBackdropSprite(p, m_tileCache[2501], position, backdropDepth(m_hoverIsoX, m_hoverIsoY));
        }
        const QPoint pixel = m_backdropCursor - offset;
        m_geometry->draw(p, offset, isoToScreen(m_hoverIsoX, m_hoverIsoY) - offset);
        if (m_backdrop.rect().contains(pixel))
        {
            const int depth = validMask ? m_backdropDepth[pixel.y() * m_backdrop.width() + pixel.x()] : -1;
            QString anchor = "-";
            if (depth >= 0)
            {
                for (int column = 0; column < mapW; ++column)
                {
                    for (int row = 0; row < mapH; ++row)
                    {
                        if (backdropDepth(column, row) == depth)
                        {
                            anchor = QString("(%1, %2)").arg(column).arg(row);
                        }
                    }
                }
            }
            const QString text = tr("像素 (%1, %2)\n深度 %3%4\n落点 %5").arg(pixel.x()).arg(pixel.y()).arg(depth).arg(depth < 0 ? tr("（无遮挡）") : QString()).arg(anchor);
            m_backdropDepthInfo->setText(text);
            m_backdropDepthInfo->setToolTip(text);
        }
    }
    drawRegion(p, m_selectedRegion, Qt::yellow);
    if (inCurrentMap(m_hoverIsoX, m_hoverIsoY))
    {
        drawSelection(p, m_hoverIsoX, m_hoverIsoY);
    }

    if ((!backdrop || (m_backdropTool->currentIndex() == 0 && !m_geometry->active())) && !m_isSelecting && inCurrentMap(m_hoverIsoX, m_hoverIsoY)
        && (m_hasClipboard || m_selectedTileId >= 0))
    {
        const Map& source = m_clipboardMap;
        const int width = m_hasClipboard ? source.x : 1;
        const int height = m_hasClipboard ? source.y : 1;
        const QPoint origin(m_hoverIsoX - width + 1, m_hoverIsoY - height + 1);
        const int selected = selectedLayerIndex();
        p.setOpacity(0.65);
        for (int column = 0; column < width; ++column)
        {
            for (int row = 0; row < height; ++row)
            {
                const QPoint target = origin + QPoint(column, row);
                if (!inCurrentMap(target.x(), target.y()))
                {
                    continue;
                }
                for (int ly = 0; ly < curMap.layerNum; ++ly)
                {
                    if (!isLayerAll() && ly != selected)
                    {
                        continue;
                    }
                    if (!m_hasClipboard && ly != selected)
                    {
                        continue;
                    }
                    if (m_hasClipboard && ly >= source.mapLayer.size())
                    {
                        continue;
                    }
                    const int tile = m_hasClipboard ? source.mapLayer[ly].pic[column][row] / 2 : m_selectedTileId;
                    if (tile < 0 || (ly > 0 && tile == 0) || tile >= m_tileCache.size())
                    {
                        continue;
                    }
                    QPoint position = isoToScreen(target.x(), target.y());
                    if (tile < m_grpPics.size())
                    {
                        position -= QPoint(m_grpPics[tile].xoff, m_grpPics[tile].yoff);
                    }
                    p.drawImage(position, m_tileCache[tile]);
                }
            }
        }
        p.setOpacity(1);
        drawRegion(p, QRect(origin, QSize(width, height)).intersected(QRect(0, 0, mapW, mapH)), Qt::green);
    }

    if (m_isSelecting && inCurrentMap(m_pressIsoX, m_pressIsoY) && inCurrentMap(m_hoverIsoX, m_hoverIsoY))
    {
        drawRegion(p, QRect(QPoint(m_pressIsoX, m_pressIsoY), QPoint(m_hoverIsoX, m_hoverIsoY)).normalized(), Qt::yellow);
    }

    updateCanvasDisplay();

    updateThumbnail();
}

void WarMapEdit::onTileClicked(int ix, int iy, Qt::MouseButton btn)
{
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.num)
    {
        return;
    }
    if (!inCurrentMap(ix, iy))
    {
        return;
    }

    m_selIsoX = ix;
    m_selIsoY = iy;
    m_hoverIsoX = ix;
    m_hoverIsoY = iy;

    if (btn == Qt::LeftButton)
    {
        m_isSelecting = true;
        m_pressIsoX = ix;
        m_pressIsoY = iy;
        renderMap();
        return;
    }

    if (btn == Qt::RightButton)
    {
        int ly = selectedLayerIndex();
        Map& curMap = m_mapData.map[m_currentMapIndex];

        if (m_hasClipboard)
        {
            pasteClipboardAt(ix, iy);
            renderMap();
            return;
        }

        if (ly < 0 || ly >= curMap.mapLayer.size())
        {
            return;
        }
        if (m_selectedTileId < 0)
        {
            return;
        }
        if (ix >= curMap.mapLayer[ly].pic.size() || iy >= curMap.mapLayer[ly].pic[ix].size())
        {
            return;
        }

        curMap.mapLayer[ly].pic[ix][iy] = m_selectedTileId * 2;
        renderMap();
    }
}

void WarMapEdit::handleMouseMove(QMouseEvent* event)
{
    IsoMapEditor::handleMouseMove(event);
    QPoint iso = screenToIso(event->pos().x(), event->pos().y());
    m_hoverIsoX = iso.x();
    m_hoverIsoY = iso.y();
    updateTilePreview(iso.x(), iso.y());
    m_backdropCursor = event->pos();
    if (backdropActive() && m_geometry->active())
    {
        m_geometry->move(event->pos() - backdropOffset());
        return;
    }
    if (backdropActive() && (m_backdropTool->currentIndex() == 2 || m_backdropTool->currentIndex() == 3)
        && (event->buttons() & (Qt::LeftButton | Qt::RightButton)))
    {
        paintBackdrop(event->pos(), m_backdropTool->currentIndex() == 3 || (event->buttons() & Qt::RightButton));
    }

    renderMap();
}

void WarMapEdit::handleMousePress(QMouseEvent* event)
{
    if (backdropActive() && m_geometry->active())
    {
        const QPoint tile = screenToIso(event->pos().x(), event->pos().y());
        m_hoverIsoX = tile.x();
        m_hoverIsoY = tile.y();
        m_geometry->press(event->pos() - backdropOffset(), event->button());
        return;
    }
    if (!backdropActive() || m_backdropTool->currentIndex() == 0)
    {
        IsoMapEditor::handleMousePress(event);
        return;
    }
    if (event->button() != Qt::LeftButton && event->button() != Qt::RightButton)
    {
        return;
    }
    m_backdropCursor = event->pos();
    const QPoint tile = screenToIso(event->pos().x(), event->pos().y());
    m_hoverIsoX = tile.x();
    m_hoverIsoY = tile.y();
    const int tool = m_backdropTool->currentIndex();
    if (tool == 2 || tool == 3)
    {
        recordBackdropStroke();
        paintBackdrop(event->pos(), tool == 3 || event->button() == Qt::RightButton);
    }
    else if (tool == 1 && inCurrentMap(tile.x(), tile.y()))
    {
        m_anchorX->setValue(tile.x());
        m_anchorY->setValue(tile.y());
    }
    renderMap();
}

void WarMapEdit::handleMouseRelease(QMouseEvent* event)
{
    if (backdropActive() && m_geometry->active())
    {
        m_geometry->release();
        return;
    }
    if (m_maskStroke)
    {
        recordBackdropStroke();
        renderMap();
        return;
    }
    if (backdropActive() && m_backdropTool->currentIndex() != 0)
    {
        return;
    }
    if (event->button() != Qt::LeftButton || !m_isSelecting)
    {
        return;
    }
    m_isSelecting = false;

    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.num)
    {
        return;
    }
    QPoint iso = screenToIso(event->pos().x(), event->pos().y());
    m_hoverIsoX = iso.x();
    m_hoverIsoY = iso.y();

    if (!inCurrentMap(m_pressIsoX, m_pressIsoY))
    {
        renderMap();
        return;
    }

    int ex = qBound(0, iso.x(), m_mapData.map[m_currentMapIndex].x - 1);
    int ey = qBound(0, iso.y(), m_mapData.map[m_currentMapIndex].y - 1);

    bool singleCell = (m_pressIsoX == ex && m_pressIsoY == ey);
    m_selectedRegion = QRect(QPoint(m_pressIsoX, m_pressIsoY), QPoint(ex, ey)).normalized();
    if (singleCell && !isLayerAll())
    {
        int ly = selectedLayerIndex();
        const Map& curMap = m_mapData.map[m_currentMapIndex];
        if (ly >= 0 && ly < curMap.mapLayer.size()
            && ex < curMap.mapLayer[ly].pic.size()
            && ey < curMap.mapLayer[ly].pic[ex].size())
        {
            m_selectedTileId = curMap.mapLayer[ly].pic[ex][ey] / 2;
            m_hasClipboard = false;
        }
    }
    else
    {
        copySelectionToClipboard(m_pressIsoX, m_pressIsoY, ex, ey);
        m_selectedTileId = -1;
    }

    renderMap();
}

void WarMapEdit::onSaveMap()
{
    IniConfig& cfg = IniConfig::instance();
    QString defIdxPath = cfg.gamePath + "/" + cfg.warMapDefIdx;
    QString defGrpPath = cfg.gamePath + "/" + cfg.warMapDefGrp;

    QByteArray grpData;
    QByteArray idxData(m_mapData.num * 4, '\0');
    uint32_t* offsets = reinterpret_cast<uint32_t*>(idxData.data());

    for (int i = 0; i < m_mapData.num; ++i)
    {
        const Map& m = m_mapData.map[i];
        // War maps: no header, write tile data directly
        for (int l = 0; l < m.layerNum && l < m.mapLayer.size(); ++l)
        {
            const MapLayer& layer = m.mapLayer[l];
            for (int y = 0; y < m.y; ++y)
            {
                for (int x = 0; x < m.x; ++x)
                {
                    int16_t v = (x < layer.pic.size() && y < layer.pic[x].size()) ? layer.pic[x][y] : 0;
                    grpData.append(reinterpret_cast<const char*>(&v), 2);
                }
            }
        }
        // Cumulative END offset
        offsets[i] = static_cast<uint32_t>(grpData.size());
    }

    if (!FileIO::writeFiles({ { defGrpPath, grpData }, { defIdxPath, idxData } }))
    {
        QMessageBox::warning(this, tr("保存"), tr("战场地图保存失败"));
        return;
    }
    QMessageBox::information(this, tr("保存"), tr("战场地图保存成功"));
}

void WarMapEdit::onNewMap()
{
    Map newMap;
    newMap.x = 64;
    newMap.y = 64;
    newMap.layerNum = 2;
    newMap.mapLayer.resize(2);
    for (auto& ml : newMap.mapLayer)
    {
        ml.pic.resize(newMap.x);
        for (auto& col : ml.pic)
        {
            col.resize(newMap.y, 0);
        }
    }
    m_mapData.map.append(newMap);
    m_mapData.num = m_mapData.map.size();
    m_mapCombo->addItem(QString::number(m_mapData.num - 1));
}

void WarMapEdit::onDeleteMap()
{
    int idx = m_mapCombo->currentIndex();
    if (idx < 0 || idx >= m_mapData.num)
    {
        return;
    }
    if (m_backdropMap == idx && !confirmBackdropDiscard())
    {
        return;
    }
    if (m_backdropMap == idx)
    {
        m_backdrop = QImage();
        m_backdropMap = -1;
        m_geometry->reset();
        m_backdropDirty = false;
    }
    else if (m_backdropMap > idx)
    {
        --m_backdropMap;
    }
    m_mapData.map.removeAt(idx);
    m_mapData.num = m_mapData.map.size();
    m_mapCombo->removeItem(idx);
}

void WarMapEdit::onExportImage()
{
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.map.size())
    {
        return;
    }
    QString f = QFileDialog::getSaveFileName(this, tr("导出地图图片"), {}, "PNG (*.png);;BMP (*.bmp)");
    if (f.isEmpty())
    {
        return;
    }
    int layer = selectedLayerIndex();
    QImage image = exportImage(layer < 0 || layer == 0, layer < 0 || layer == 1);
    if (image.isNull())
    {
        QMessageBox::warning(this, tr("导出"), tr("地图尺寸超限或内存不足"));
        return;
    }
    if (f.endsWith(".bmp", Qt::CaseInsensitive))
    {
        QImage opaque(image.size(), QImage::Format_RGB32);
        opaque.fill(Qt::black);
        QPainter painter(&opaque);
        painter.drawImage(0, 0, image);
        painter.end();
        image = opaque;
    }
    if (!image.save(f))
    {
        QMessageBox::warning(this, tr("导出"), tr("图片写入失败"));
    }
}

QImage WarMapEdit::exportImage(bool ground, bool building) const
{
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.map.size())
    {
        return {};
    }
    if (m_backdropEnabled && m_backdropEnabled->isChecked() && m_backdropMap == m_currentMapIndex
        && !m_backdrop.isNull())
    {
        const Map& source = m_mapData.map[m_currentMapIndex];
        const QSize size((source.x + source.y) * tileW() + 2 * tilePadding(),
            (source.x + source.y) * tileH() + 2 * tilePadding());
        QImage image(size, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        const QPoint offset = backdropOffset();
        painter.drawImage(offset, m_backdrop);
        return image;
    }
    Map map = m_mapData.map[m_currentMapIndex];
    map.layerNum = 3;
    map.mapLayer.resize(3);
    map.mapLayer[2].pic.resize(map.x);
    for (auto& column : map.mapLayer[2].pic)
    {
        column.fill(0, map.y);
    }
    return MapIO::renderMainMap(map, m_tileCache, m_grpPics, ground, building, false, m_tileScale);
}

void WarMapEdit::updateTilePreview(int ix, int iy)
{
    m_lblGroundVal->clear();
    m_lblBuildingVal->clear();
    m_imgGround->clear();
    m_imgBuilding->clear();
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.num)
    {
        return;
    }
    const Map& curMap = m_mapData.map[m_currentMapIndex];
    if (ix < 0 || iy < 0 || ix >= curMap.x || iy >= curMap.y)
    {
        return;
    }

    auto showTile = [&](int layerIdx, QLabel* valLbl, QLabel* imgLbl)
    {
        if (layerIdx >= (int)curMap.mapLayer.size())
        {
            return;
        }
        const auto& layer = curMap.mapLayer[layerIdx];
        if (ix >= layer.pic.size() || iy >= layer.pic[ix].size())
        {
            return;
        }
        int tileId = layer.pic[ix][iy] / 2;
        valLbl->setText(QString::number(tileId));
        if (tileId >= 0 && (layerIdx == 0 || tileId > 0) && tileId < m_tileCache.size() && !m_tileCache[tileId].isNull())
        {
            imgLbl->setPixmap(QPixmap::fromImage(m_tileCache[tileId]).scaled(imgLbl->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
        }
        else
        {
            imgLbl->clear();
        }
    };

    showTile(0, m_lblGroundVal, m_imgGround);
    showTile(1, m_lblBuildingVal, m_imgBuilding);
}

void WarMapEdit::updateThumbnail()
{
    if (m_mapImage.isNull() || !m_thumbLabel)
    {
        return;
    }
    m_thumbLabel->setPixmap(QPixmap::fromImage(m_mapImage).scaled(m_thumbLabel->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

bool WarMapEdit::isLayerAll() const
{
    return m_layerCombo->currentIndex() == 3;
}

int WarMapEdit::selectedLayerIndex() const
{
    int layer = m_layerCombo->currentIndex();
    if (layer <= 0 || layer == 3)
    {
        return -1;
    }
    return layer - 1;
}

bool WarMapEdit::inCurrentMap(int ix, int iy) const
{
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.num)
    {
        return false;
    }
    const Map& curMap = m_mapData.map[m_currentMapIndex];
    return ix >= 0 && iy >= 0 && ix < curMap.x && iy < curMap.y;
}

void WarMapEdit::copySelectionToClipboard(int sx, int sy, int ex, int ey)
{
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.num)
    {
        return;
    }
    const Map& src = m_mapData.map[m_currentMapIndex];

    int minX = qMin(sx, ex), maxX = qMax(sx, ex);
    int minY = qMin(sy, ey), maxY = qMax(sy, ey);
    minX = qBound(0, minX, src.x - 1);
    maxX = qBound(0, maxX, src.x - 1);
    minY = qBound(0, minY, src.y - 1);
    maxY = qBound(0, maxY, src.y - 1);

    m_clipboardMap.layerNum = src.layerNum;
    m_clipboardMap.x = maxX - minX + 1;
    m_clipboardMap.y = maxY - minY + 1;
    m_clipboardMap.mapLayer.resize(src.layerNum);

    for (int l = 0; l < src.layerNum; ++l)
    {
        m_clipboardMap.mapLayer[l].pic.resize(m_clipboardMap.x);
        for (int x = 0; x < m_clipboardMap.x; ++x)
        {
            m_clipboardMap.mapLayer[l].pic[x].resize(m_clipboardMap.y, 0);
            for (int y = 0; y < m_clipboardMap.y; ++y)
            {
                int srcX = minX + x;
                int srcY = minY + y;
                if (srcX < src.mapLayer[l].pic.size() && srcY < src.mapLayer[l].pic[srcX].size())
                {
                    m_clipboardMap.mapLayer[l].pic[x][y] = src.mapLayer[l].pic[srcX][srcY];
                }
            }
        }
    }
    m_hasClipboard = true;
}

void WarMapEdit::pasteClipboardAt(int tx, int ty)
{
    if (!m_hasClipboard)
    {
        return;
    }
    if (m_currentMapIndex < 0 || m_currentMapIndex >= m_mapData.num)
    {
        return;
    }

    Map& dst = m_mapData.map[m_currentMapIndex];
    int ly = selectedLayerIndex();

    auto pasteLayer = [&](int layerIdx)
    {
        if (layerIdx < 0 || layerIdx >= dst.layerNum || layerIdx >= m_clipboardMap.layerNum)
        {
            return;
        }
        for (int dx = 0; dx < m_clipboardMap.x; ++dx)
        {
            for (int dy = 0; dy < m_clipboardMap.y; ++dy)
            {
                int dstX = tx - dx;
                int dstY = ty - dy;
                if (dstX < 0 || dstY < 0 || dstX >= dst.x || dstY >= dst.y)
                {
                    continue;
                }

                int srcX = m_clipboardMap.x - dx - 1;
                int srcY = m_clipboardMap.y - dy - 1;
                if (srcX < 0 || srcY < 0)
                {
                    continue;
                }
                if (srcX >= m_clipboardMap.mapLayer[layerIdx].pic.size())
                {
                    continue;
                }
                if (srcY >= m_clipboardMap.mapLayer[layerIdx].pic[srcX].size())
                {
                    continue;
                }
                if (dstX >= dst.mapLayer[layerIdx].pic.size())
                {
                    continue;
                }
                if (dstY >= dst.mapLayer[layerIdx].pic[dstX].size())
                {
                    continue;
                }

                dst.mapLayer[layerIdx].pic[dstX][dstY] = m_clipboardMap.mapLayer[layerIdx].pic[srcX][srcY];
            }
        }
    };

    if (isLayerAll())
    {
        for (int l = 0; l < qMin(dst.layerNum, m_clipboardMap.layerNum); ++l)
        {
            pasteLayer(l);
        }
    }
    else
    {
        pasteLayer(ly);
    }
}

bool WarMapEdit::loadModuleFile(const QString& filePath, Map& moduleMap)
{
    return MapIO::decodeModule(FileIO::readFileAll(filePath), 2, moduleMap, 64);
}

bool WarMapEdit::saveModuleFile(const QString& filePath, const Map& moduleMap)
{
    QFile f(filePath);
    if (!f.open(QIODevice::WriteOnly))
    {
        return false;
    }

    QDataStream ds(&f);
    ds.setByteOrder(QDataStream::LittleEndian);
    ds << static_cast<qint32>(moduleMap.x) << static_cast<qint32>(moduleMap.y);

    int layers = qMin(2, moduleMap.layerNum);
    for (int l = 0; l < layers; ++l)
    {
        for (int y = 0; y < moduleMap.y; ++y)
        {
            for (int x = 0; x < moduleMap.x; ++x)
            {
                qint16 v = 0;
                if (x < moduleMap.mapLayer[l].pic.size() && y < moduleMap.mapLayer[l].pic[x].size())
                {
                    v = static_cast<qint16>(moduleMap.mapLayer[l].pic[x][y]);
                }
                ds << v;
            }
        }
    }
    return ds.status() == QDataStream::Ok;
}

void WarMapEdit::onImportModule()
{
    QString filePath = QFileDialog::getOpenFileName(this, tr("导入模块"), {}, tr("War Module (*.wmd);;All Files (*.*)"));
    if (filePath.isEmpty())
    {
        return;
    }

    Map moduleMap;
    if (!loadModuleFile(filePath, moduleMap))
    {
        QMessageBox::warning(this, tr("导入失败"), tr("无法读取模块文件。"));
        return;
    }

    m_clipboardMap = moduleMap;
    m_hasClipboard = true;
    m_selectedTileId = -1;
    m_layerCombo->setCurrentIndex(3);    // 全部层
    renderMap();
    QMessageBox::information(this, tr("导入成功"), tr("模块已载入，右键可粘贴。"));
}

void WarMapEdit::onExportModule()
{
    if (!m_hasClipboard)
    {
        QMessageBox::information(this, tr("提示"), tr("请先左键框选区域以复制模块。"));
        return;
    }

    QString filePath = QFileDialog::getSaveFileName(this, tr("导出模块"), {}, tr("War Module (*.wmd)"));
    if (filePath.isEmpty())
    {
        return;
    }
    if (!filePath.endsWith(".wmd", Qt::CaseInsensitive))
    {
        filePath += ".wmd";
    }

    if (!saveModuleFile(filePath, m_clipboardMap))
    {
        QMessageBox::warning(this, tr("导出失败"), tr("无法写入模块文件。"));
        return;
    }
    Map previewMap = m_clipboardMap;
    previewMap.layerNum = 3;
    previewMap.mapLayer.resize(3);
    previewMap.mapLayer[2].pic.resize(previewMap.x);
    for (int column = 0; column < previewMap.x; ++column)
    {
        previewMap.mapLayer[2].pic[column].resize(previewMap.y, 0);
    }
    QImage preview = MapIO::renderMainMap(previewMap, m_tileCache, m_grpPics, true, true, false, m_tileScale);
    if (preview.isNull() || !preview.save(filePath + ".png"))
    {
        QMessageBox::warning(this, tr("导出"), tr("模块已保存，但预览图写入失败"));
        return;
    }
    QMessageBox::information(this, tr("导出成功"), tr("模块导出成功。"));
}

void WarMapEdit::drawSelectionArea(QPainter& p, int sx, int sy, int ex, int ey)
{
    int minX = qMin(sx, ex), maxX = qMax(sx, ex);
    int minY = qMin(sy, ey), maxY = qMax(sy, ey);
    p.setPen(QPen(Qt::red, 2));
    for (int x = minX; x <= maxX; ++x)
    {
        for (int y = minY; y <= maxY; ++y)
        {
            if (!inCurrentMap(x, y))
            {
                continue;
            }
            QPoint sp = isoToScreen(x, y);
            int tw = tileW(), th = tileH();
            QPolygon diamond;
            diamond << QPoint(sp.x(), sp.y() - th)
                    << QPoint(sp.x() + tw, sp.y())
                    << QPoint(sp.x(), sp.y() + th)
                    << QPoint(sp.x() - tw, sp.y());
            p.drawPolygon(diamond);
        }
    }
}
