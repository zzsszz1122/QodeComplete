// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "providerprofilesui.h"

#include "qodecompletesettings.h"
#include "tr.h"

#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFont>
#include <QFontMetrics>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPalette>
#include <QPushButton>
#include <QSizePolicy>
#include <QStyle>
#include <QUrl>
#include <QVBoxLayout>
#include <utils/guiutils.h>

namespace QodeComplete {

namespace {

QString shortHostOf(const QString &url)
{
    const QUrl u(url.trimmed());
    QString host = u.host();
    if (host.isEmpty()) {
        host = url.trimmed();
        const int schemeEnd = host.indexOf(QStringLiteral("://"));
        if (schemeEnd >= 0)
            host = host.mid(schemeEnd + 3);
        host = host.section(QLatin1Char('/'), 0, 0);
    }
    return host;
}

class SupplierTile : public QPushButton
{
public:
    SupplierTile(const ProviderProfile &p, bool isSelected, bool isActive, QWidget *parent)
        : QPushButton(parent)
        , m_isSelected(isSelected)
        , m_isActive(isActive)
    {
        setObjectName(QStringLiteral("qcSupplierTile"));
        setProperty("profileId", p.id);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setCheckable(false);
        setMinimumSize(172, 108);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setToolTip(QStringLiteral("%1\n地址：%2\n模型：%3\n协议：%4%5")
                       .arg(p.name, p.baseUrl, p.model,
                            p.apiStyle == 1 ? QStringLiteral("Responses")
                                            : QStringLiteral("Chat Completions"),
                            isActive ? QStringLiteral("\n当前生效") : QString(),
                            isSelected ? QStringLiteral("\n已选中（待应用切换）") : QString()));
        buildContent(p, isSelected, isActive);
    }

    void setHighlightState(bool isSelected, bool isActive)
    {
        m_isSelected = isSelected;
        m_isActive = isActive;
        applyStyle();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        QPushButton::paintEvent(event);
        Q_UNUSED(event);
        // Draw a clear bottom accent bar when this supplier is currently active.
        if (m_isActive) {
            QPainter painter(this);
            painter.fillRect(QRect(2, height() - 5, width() - 4, 3), QColor(QStringLiteral("#2e7d32")));
        }
    }

private:
    void buildContent(const ProviderProfile &p, bool isSelected, bool isActive)
    {
        auto *lay = new QVBoxLayout(this);
        lay->setContentsMargins(10, 8, 10, 8);
        lay->setSpacing(4);

        auto makeLabel = [this](const QString &text, bool bold, int pointDelta, const QColor &fg) {
            auto *l = new QLabel(text, this);
            l->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            QFont f = font();
            f.setBold(bold);
            f.setPointSizeF(qMax(7.0, font().pointSizeF() + pointDelta));
            l->setFont(f);
            l->setStyleSheet(QStringLiteral("color: %1; background: transparent; border: none;")
                                 .arg(fg.name()));
            return l;
        };

        const QColor baseFg = palette().color(QPalette::ButtonText);
        const QColor mutedFg = palette().color(QPalette::Disabled, QPalette::ButtonText).isValid()
                                   ? QColor(110, 110, 110) : baseFg;
        Q_UNUSED(mutedFg);

        m_nameLabel = makeLabel(p.name, true, 1.0, baseFg);
        m_nameLabel->setWordWrap(false);
        lay->addWidget(m_nameLabel);

        m_hostLabel = makeLabel(shortHostOf(p.baseUrl), false, -0.5, baseFg);
        m_hostLabel->setWordWrap(false);
        lay->addWidget(m_hostLabel);

        m_modelLabel = makeLabel(p.model, false, -0.5, baseFg);
        m_modelLabel->setWordWrap(false);
        lay->addWidget(m_modelLabel);

        auto *badgeRow = new QHBoxLayout;
        badgeRow->setContentsMargins(0, 0, 0, 0);
        badgeRow->setSpacing(4);
        m_activeBadge = new QLabel(QStringLiteral("当前生效"), this);
        m_activeBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_activeBadge->setStyleSheet(QStringLiteral(
            "background-color: #2e7d32; color: #ffffff; border-radius: 3px; padding: 1px 5px; font-size: 11px;"));
        m_selectedBadge = new QLabel(QStringLiteral("已选中"), this);
        m_selectedBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        m_selectedBadge->setStyleSheet(QStringLiteral(
            "background-color: #1565c0; color: #ffffff; border-radius: 3px; padding: 1px 5px; font-size: 11px;"));
        auto *protoLabel = makeLabel(p.apiStyle == 1 ? QStringLiteral("Responses") : QStringLiteral("Chat"),
                                     false, -1.0, baseFg);
        badgeRow->addWidget(m_activeBadge);
        badgeRow->addWidget(m_selectedBadge);
        badgeRow->addStretch(1);
        badgeRow->addWidget(protoLabel);
        lay->addLayout(badgeRow);

        Q_UNUSED(isSelected);
        Q_UNUSED(isActive);
        applyStyle();
    }

    void applyStyle()
    {
        // Accent border colors that read well on both light and dark Qt Creator themes.
        const QString borderColor = m_isSelected ? QStringLiteral("#1976d2")
                                  : m_isActive    ? QStringLiteral("#2e7d32")
                                                  : palette().color(QPalette::Mid).name();
        const int borderWidth = (m_isSelected || m_isActive) ? 2 : 1;
        const QString bg = m_isSelected
                               ? QStringLiteral("palette(light)")
                               : QStringLiteral("palette(button)");
        setStyleSheet(QStringLiteral(
                          "QPushButton#qcSupplierTile {"
                          " border: %1px solid %2; border-radius: 7px;"
                          " background-color: %3; text-align: left; padding: 2px; }"
                          "QPushButton#qcSupplierTile:hover {"
                          " border: 2px solid %4; }")
                          .arg(borderWidth)
                          .arg(borderColor, bg,
                               m_isSelected ? QStringLiteral("#1976d2") : borderColor));
        if (m_activeBadge)
            m_activeBadge->setVisible(m_isActive);
        if (m_selectedBadge)
            m_selectedBadge->setVisible(m_isSelected);
    }

    bool m_isSelected = false;
    bool m_isActive = false;
    QLabel *m_nameLabel = nullptr;
    QLabel *m_hostLabel = nullptr;
    QLabel *m_modelLabel = nullptr;
    QLabel *m_activeBadge = nullptr;
    QLabel *m_selectedBadge = nullptr;
};

class PlusTile : public QPushButton
{
public:
    explicit PlusTile(int slotIndex, QWidget *parent = nullptr)
        : QPushButton(QStringLiteral("＋"), parent)
    {
        setObjectName(QStringLiteral("qcSupplierPlusTile"));
        setProperty("slotIndex", slotIndex);
        setCursor(Qt::PointingHandCursor);
        setMinimumSize(172, 108);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setToolTip(Tr::tr("新建供应商配置（放在该空闲格）"));
        QFont f = font();
        f.setPointSize(qMax(24, f.pointSize() + 14));
        f.setBold(true);
        setFont(f);
        setStyleSheet(QStringLiteral(
            "QPushButton#qcSupplierPlusTile {"
            " border: 2px dashed #2e7d32; border-radius: 7px;"
            " color: #2e7d32; background-color: palette(base); }"
            "QPushButton#qcSupplierPlusTile:hover {"
            " background-color: palette(light); border-color: #1b5e20; color: #1b5e20; }"
            "QPushButton#qcSupplierPlusTile:pressed {"
            " background-color: palette(midlight); }"));
    }
};

} // namespace

ProviderProfileDialog::ProviderProfileDialog(QWidget *parent, const ProviderProfile *existing)
    : QDialog(parent)
    , m_id(existing ? existing->id : QString())
{
    setWindowTitle(existing ? Tr::tr("编辑供应商") : Tr::tr("新建供应商"));
    setMinimumWidth(520);
    setModal(true);

    auto *mainLay = new QVBoxLayout(this);
    auto *note = new QLabel(
        Tr::tr("每套供应商配置独立保存。API Key 默认以密文显示，不会被写入方格卡片。"), this);
    note->setWordWrap(true);
    QPalette pal = note->palette();
    pal.setColor(QPalette::WindowText, palette().color(QPalette::Disabled, QPalette::WindowText));
    note->setPalette(pal);
    mainLay->addWidget(note);

    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    m_nameEdit = new QLineEdit(this);
    m_nameEdit->setPlaceholderText(Tr::tr("例如：DeepSeek 官方 / 公司中转站 / 本地 Ollama"));
    form->addRow(Tr::tr("供应商名称："), m_nameEdit);

    m_styleCombo = new QComboBox(this);
    m_styleCombo->addItem(QStringLiteral("Chat Completions"));
    m_styleCombo->addItem(QStringLiteral("Responses"));
    form->addRow(Tr::tr("接口协议："), m_styleCombo);

    m_baseUrlEdit = new QLineEdit(this);
    m_baseUrlEdit->setPlaceholderText(QStringLiteral("https://api.example.com/v1"));
    form->addRow(Tr::tr("Base URL："), m_baseUrlEdit);

    auto *keyRow = new QHBoxLayout;
    m_apiKeyEdit = new QLineEdit(this);
    m_apiKeyEdit->setEchoMode(QLineEdit::Password); // sensitive info hidden by default
    m_apiKeyEdit->setPlaceholderText(Tr::tr("本地模型可留空"));
    m_showKeyCheck = new QCheckBox(Tr::tr("显示"), this);
    m_showKeyCheck->setChecked(false);
    connect(m_showKeyCheck, &QCheckBox::toggled, this, [this](bool on) {
        m_apiKeyEdit->setEchoMode(on ? QLineEdit::Normal : QLineEdit::Password);
    });
    keyRow->addWidget(m_apiKeyEdit, 1);
    keyRow->addWidget(m_showKeyCheck);
    form->addRow(QStringLiteral("API Key："), keyRow);

    m_modelEdit = new QLineEdit(this);
    m_modelEdit->setPlaceholderText(QStringLiteral("deepseek-chat / gpt-4o-mini / qwen-plus"));
    form->addRow(Tr::tr("模型名称："), m_modelEdit);

    m_headersEdit = new QLineEdit(this);
    m_headersEdit->setPlaceholderText(QStringLiteral("{}"));
    form->addRow(Tr::tr("附加请求头 (JSON)："), m_headersEdit);

    m_thinkingCombo = new QComboBox(this);
    m_thinkingCombo->addItem(Tr::tr("自动（思考为空时自动关闭并重试）"));
    m_thinkingCombo->addItem(Tr::tr("强制关闭（最快，推荐补全场景）"));
    form->addRow(Tr::tr("思考模式："), m_thinkingCombo);

    m_effortCombo = new QComboBox(this);
    m_effortCombo->addItem(Tr::tr("默认（模型自行决定）"));
    m_effortCombo->addItem(Tr::tr("Minimal（最快，几乎不思考）"));
    m_effortCombo->addItem(Tr::tr("Low（快速）"));
    m_effortCombo->addItem(Tr::tr("Medium（均衡）"));
    m_effortCombo->addItem(Tr::tr("High（深度思考，慢）"));
    form->addRow(Tr::tr("推理强度："), m_effortCombo);

    mainLay->addLayout(form);

    m_hintLabel = new QLabel(this);
    m_hintLabel->setWordWrap(true);
    m_hintLabel->setStyleSheet(QStringLiteral("color: #c62828;"));
    mainLay->addWidget(m_hintLabel);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    m_okButton = buttons->button(QDialogButtonBox::Ok);
    m_okButton->setText(Tr::tr("保存供应商"));
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
        const QStringList missing = profile().missingRequiredFields();
        if (!missing.isEmpty()) {
            QMessageBox::warning(this, Tr::tr("无法保存供应商"),
                                 Tr::tr("请检查以下项：\n- %1").arg(missing.join(QStringLiteral("\n- "))));
            return;
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    mainLay->addWidget(buttons);

    const auto refreshHint = [this] { updateValidationHint(); };
    connect(m_nameEdit, &QLineEdit::textChanged, this, refreshHint);
    connect(m_baseUrlEdit, &QLineEdit::textChanged, this, refreshHint);
    connect(m_modelEdit, &QLineEdit::textChanged, this, refreshHint);
    connect(m_headersEdit, &QLineEdit::textChanged, this, refreshHint);

    // Fill initial values from defaults or the profile being edited.
    m_nameEdit->setText(existing ? existing->name : QString());
    m_styleCombo->setCurrentIndex(existing ? qBound(0, existing->apiStyle, 1) : 0);
    m_baseUrlEdit->setText(existing ? existing->baseUrl : QStringLiteral("https://api.openai.com/v1"));
    m_apiKeyEdit->setText(existing ? existing->apiKey : QString());
    m_apiKeyEdit->setEchoMode(QLineEdit::Password);
    m_modelEdit->setText(existing ? existing->model : QStringLiteral("gpt-4o-mini"));
    m_headersEdit->setText(existing ? existing->extraHeadersJson : QStringLiteral("{}"));
    m_thinkingCombo->setCurrentIndex(existing ? qBound(0, existing->thinkingMode, 1) : 1);
    m_effortCombo->setCurrentIndex(existing ? qBound(0, existing->reasoningEffort, 4) : 0);
    updateValidationHint();
}

void ProviderProfileDialog::setSuggestedName(const QString &name)
{
    if (m_id.isEmpty() && m_nameEdit->text().trimmed().isEmpty())
        m_nameEdit->setText(name);
}

ProviderProfile ProviderProfileDialog::profile() const
{
    ProviderProfile p;
    p.id = m_id;
    p.name = m_nameEdit->text().trimmed();
    p.apiStyle = qBound(0, m_styleCombo->currentIndex(), 1);
    p.baseUrl = m_baseUrlEdit->text().trimmed();
    while (p.baseUrl.endsWith(QLatin1Char('/')))
        p.baseUrl.chop(1);
    p.apiKey = m_apiKeyEdit->text();
    p.model = m_modelEdit->text().trimmed();
    p.extraHeadersJson = m_headersEdit->text().trimmed();
    if (p.extraHeadersJson.isEmpty())
        p.extraHeadersJson = QStringLiteral("{}");
    p.thinkingMode = qBound(0, m_thinkingCombo->currentIndex(), 1);
    p.reasoningEffort = qBound(0, m_effortCombo->currentIndex(), 4);
    return p;
}

void ProviderProfileDialog::updateValidationHint()
{
    const QStringList missing = profile().missingRequiredFields();
    m_hintLabel->setText(missing.isEmpty()
                             ? QString()
                             : Tr::tr("待完善：%1").arg(missing.join(QStringLiteral("、"))));
}

ProviderGridWidget::ProviderGridWidget(Settings &settings, QWidget *parent)
    : QWidget(parent)
    , m_settings(settings)
{
    m_selectedId = m_settings.providerStore().activeId();

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);

    m_gridHost = new QWidget(this);
    new QGridLayout(m_gridHost);
    auto *gridLayout = qobject_cast<QGridLayout *>(m_gridHost->layout());
    gridLayout->setContentsMargins(0, 0, 0, 0);
    gridLayout->setSpacing(10);
    root->addWidget(m_gridHost);

    m_statusLabel = new QLabel(this);
    m_statusLabel->setWordWrap(true);
    root->addWidget(m_statusLabel);

    auto *actions = new QHBoxLayout;
    actions->setSpacing(8);
    m_editBtn = new QPushButton(Tr::tr("编辑选中"), this);
    m_editBtn->setIcon(style()->standardIcon(QStyle::SP_FileDialogDetailedView));
    m_editBtn->setToolTip(Tr::tr("编辑当前选中供应商的名称、URL、Key、模型等参数"));
    m_deleteBtn = new QPushButton(Tr::tr("删除"), this);
    m_deleteBtn->setIcon(style()->standardIcon(QStyle::SP_TrashIcon));
    m_deleteBtn->setToolTip(Tr::tr("删除当前选中的供应商（会要求二次确认）"));
    m_applyBtn = new QPushButton(Tr::tr("应用选中供应商"), this);
    m_applyBtn->setDefault(false);
    m_applyBtn->setAutoDefault(false);
    m_applyBtn->setIcon(style()->standardIcon(QStyle::SP_DialogApplyButton));
    m_applyBtn->setToolTip(Tr::tr("一次性切换当前选中供应商的全部参数，立即生效并记住"));

    connect(m_editBtn, &QPushButton::clicked, this, [this] {
        if (!m_selectedId.isEmpty())
            openEditDialog(m_selectedId);
    });
    connect(m_deleteBtn, &QPushButton::clicked, this, [this] {
        if (!m_selectedId.isEmpty())
            confirmDelete(m_selectedId);
    });
    connect(m_applyBtn, &QPushButton::clicked, this, &ProviderGridWidget::applySelectedProvider);

    actions->addWidget(m_editBtn);
    actions->addWidget(m_deleteBtn);
    actions->addStretch(1);
    actions->addWidget(m_applyBtn);
    root->addLayout(actions);

    auto *tip = new QLabel(
        Tr::tr("排列规则：从左下角开始、按列自下而上排列，列满后向右扩展；空格处点大号「＋」新建。"
               "「当前生效」= 正在使用的连接；「已选中」= 刚点选的目标，点「应用选中供应商」或设置窗口底部「应用/确定」即可一键切换。"),
        this);
    tip->setWordWrap(true);
    QFont tf = tip->font();
    tf.setPointSizeF(qMax(7.0, tf.pointSizeF() - 1.0));
    tip->setFont(tf);
    tip->setStyleSheet(QStringLiteral("color: palette(mid);"));
    root->addWidget(tip);

    refreshAll();
}

bool ProviderGridWidget::hasPendingSelectionChange() const
{
    return m_selectedId != m_settings.providerStore().activeId();
}

void ProviderGridWidget::setSelectedProfileId(const QString &id)
{
    if (m_settings.providerStore().indexOfId(id) < 0)
        m_selectedId.clear();
    else
        m_selectedId = id;
    refreshAll();
    // Mark page dirty so Qt Creator's bottom "Apply" / "OK" buttons become active;
    // do NOT mutate underlying connection fields until the user clicks Apply/OK.
    Utils::markSettingsDirty();
}

void ProviderGridWidget::rebuildGrid()
{
    auto *gridLayout = qobject_cast<QGridLayout *>(m_gridHost->layout());
    while (QLayoutItem *item = gridLayout->takeAt(0)) {
        if (QWidget *w = item->widget()) {
            w->hide();
            delete w;
        }
        delete item;
    }

    const ProviderProfilesStore &store = m_settings.providerStore();
    const int cols = store.gridColumnCount();
    for (int c = 0; c < cols; ++c) {
        gridLayout->setColumnStretch(c, 1);
        for (int r = 0; r < ProviderProfilesStore::kRows; ++r) {
            const int slot = ProviderProfilesStore::slotAtGridPos(r, c);
            const int pIdx = store.indexAtSlot(slot);
            if (pIdx >= 0) {
                const ProviderProfile &p = store.profiles().at(pIdx);
                const bool isSelected = (p.id == m_selectedId);
                const bool isActive = (p.id == store.activeId());
                auto *tile = new SupplierTile(p, isSelected, isActive, m_gridHost);
                connect(tile, &QPushButton::clicked, this, [this, id = p.id] {
                    setSelectedProfileId(id);
                });
                // Double-click applies a supplier directly for power users.
                gridLayout->addWidget(tile, r, c);
            } else {
                auto *plus = new PlusTile(slot, m_gridHost);
                connect(plus, &QPushButton::clicked, this, [this, slot] {
                    openCreateDialog(slot);
                });
                gridLayout->addWidget(plus, r, c);
            }
        }
    }
}

void ProviderGridWidget::updateActionBar()
{
    const ProviderProfilesStore &store = m_settings.providerStore();
    const ProviderProfile *selected = store.profileById(m_selectedId);
    const ProviderProfile *active = store.profileById(store.activeId());

    m_editBtn->setEnabled(selected != nullptr);
    m_deleteBtn->setEnabled(selected != nullptr);
    m_applyBtn->setEnabled(selected != nullptr);

    QString selText = selected ? selected->name : Tr::tr("（未选中，可点击上方方块选择）");
    QString actText = active ? active->name : Tr::tr("手动配置（未绑定供应商档案）");
    if (active) {
        const bool manualDiff = (m_settings.baseUrl.value().trimmed() != active->baseUrl)
                                || (m_settings.model.value().trimmed() != active->model)
                                || (m_settings.apiStyle.value() != active->apiStyle);
        if (manualDiff)
            actText += Tr::tr("（当前参数有手动微调）");
    }
    m_statusLabel->setText(Tr::tr("当前生效：%1    ｜    已选中：%2").arg(actText, selText));
}

void ProviderGridWidget::refreshAll()
{
    rebuildGrid();
    updateActionBar();
}

void ProviderGridWidget::openCreateDialog(int preferredSlot)
{
    ProviderProfileDialog dlg(this, nullptr);
    if (dlg.exec() != QDialog::Accepted)
        return;

    const ProviderProfile p = dlg.profile();
    const QString newId = m_settings.providerStore().upsertProfile(p, preferredSlot);
    if (newId.isEmpty()) {
        QMessageBox::warning(this, Tr::tr("保存失败"), Tr::tr("供应商信息不完整或格式不正确，未保存。"));
        return;
    }
    m_settings.markProviderStoreDirty();
    m_selectedId = newId; // newly created profile becomes selected, ready to apply
    refreshAll();
    m_settings.refreshProviderUiAfterStoreChange();
    m_statusLabel->setText(
        Tr::tr("已保存「%1」（当前已选中但未切换）。点击「应用选中供应商」或窗口底部「应用/确定」即可切换。")
            .arg(p.name));
    Utils::markSettingsDirty();
}

void ProviderGridWidget::openEditDialog(const QString &profileId)
{
    const int idx = m_settings.providerStore().indexOfId(profileId);
    if (idx < 0)
        return;
    const ProviderProfile existing = m_settings.providerStore().profiles().at(idx);
    ProviderProfileDialog dlg(this, &existing);
    if (dlg.exec() != QDialog::Accepted)
        return;

    const bool wasActive = (existing.id == m_settings.providerStore().activeId());
    if (!m_settings.providerStore().upsertProfile(dlg.profile())) {
        QMessageBox::warning(this, Tr::tr("保存失败"), Tr::tr("供应商信息不完整或格式不正确，未保存。"));
        return;
    }
    m_settings.markProviderStoreDirty();
    m_selectedId = existing.id;
    // If user edited the profile currently in effect, sync its parameters right away
    // so the running completion config stays consistent with the profile it shows.
    if (wasActive) {
        if (const ProviderProfile *updated = m_settings.providerStore().profileById(existing.id))
            m_settings.applyProfileToCurrentSettings(*updated, true);
    }
    refreshAll();
    m_settings.refreshProviderUiAfterStoreChange();
}

void ProviderGridWidget::confirmDelete(const QString &profileId)
{
    const int idx = m_settings.providerStore().indexOfId(profileId);
    if (idx < 0)
        return;
    const ProviderProfile p = m_settings.providerStore().profiles().at(idx);
    const bool isActive = (p.id == m_settings.providerStore().activeId());

    QMessageBox box(QMessageBox::Warning,
                    Tr::tr("确认删除供应商"),
                    Tr::tr("确定要删除供应商「%1」吗？\n\n地址：%2\n模型：%3%4\n\n删除后其保存的 URL、Key 和模型配置将一并从列表移除。")
                        .arg(p.name, p.baseUrl, p.model,
                             isActive ? Tr::tr("\n\n注意：该供应商当前正在生效，删除后当前连接参数仍会保留，但不会自动切到其它供应商。")
                                      : QString()),
                    QMessageBox::Yes | QMessageBox::No,
                    this);
    box.setDefaultButton(QMessageBox::No);
    box.button(QMessageBox::Yes)->setText(Tr::tr("确认删除"));
    box.button(QMessageBox::No)->setText(Tr::tr("取消"));
    if (box.exec() != QMessageBox::Yes)
        return;

    m_settings.providerStore().removeProfileByIndex(idx);
    m_settings.markProviderStoreDirty();
    m_selectedId = m_settings.providerStore().activeId();
    refreshAll();
    m_settings.refreshProviderUiAfterStoreChange();
    Utils::markSettingsDirty();
}

void ProviderGridWidget::applySelectedProvider()
{
    const ProviderProfile *p = m_settings.providerStore().profileById(m_selectedId);
    if (!p)
        return;
    const QString name = p->name;
    m_settings.applyProfileToCurrentSettings(*p, true);
    refreshAll();
    QMessageBox::information(this,
                             Tr::tr("已切换供应商"),
                             Tr::tr("已应用供应商「%1」的全部配置（URL、Key、模型、协议等），立即生效并已写入设置。")
                                 .arg(name));
}

} // namespace QodeComplete
