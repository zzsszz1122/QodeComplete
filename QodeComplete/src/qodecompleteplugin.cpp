// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "qodecompleteplugin.h"

#include "completioncontroller.h"
#include "completionengine.h"
#include "qodecompletesettings.h"
#include "tr.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/actionmanager/actioncontainer.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/dialogs/ioptionspage.h>
#include <coreplugin/icore.h>
#include <coreplugin/messagemanager.h>
#include <coreplugin/statusbarmanager.h>
#include <texteditor/texteditor.h>

#include <QToolButton>

using namespace Core;
using namespace Utils;

namespace QodeComplete {

QodeCompletePlugin::QodeCompletePlugin() = default;

QodeCompletePlugin::~QodeCompletePlugin()
{
    delete m_controller;
    delete m_engine;
}

void QodeCompletePlugin::initialize()
{
    IOptionsPage::registerCategory(
        "QodeComplete", "QodeComplete", FilePath::fromString(":/qodecomplete/resources/sidebar_icon.png"));

    m_engine = new CompletionEngine(this);
    m_controller = new CompletionController(m_engine, this);
    connect(m_controller, &CompletionController::requestStarted, this, [this](quint64 id) {
        setStatus(id, true);
    });
    connect(m_controller, &CompletionController::requestFinished, this, [this](quint64 id) {
        setStatus(id, false);
    });

    connect(m_engine, &CompletionEngine::configError, this, [this](const QString &msg) {
        MessageManager::writeSilently(Tr::tr("QodeComplete 配置错误：%1").arg(msg));
        m_configErrorShown = true;
        if (m_statusButton) {
            m_statusButton->setText(Tr::tr("QodeComplete（模型/密钥被拒绝，点此修复）"));
            m_statusButton->setStyleSheet(QStringLiteral("color: #e06c75; font-weight: bold;"));
            m_statusButton->setToolTip(msg);
        }
    });
    connect(m_engine, &CompletionEngine::completionReady, this,
            [this](quint64, const QString &text) {
        if (m_configErrorShown && !text.isEmpty()) {
            m_configErrorShown = false;
            if (m_statusButton) {
                m_statusButton->setStyleSheet(QString());
                m_statusButton->setText(QStringLiteral("QodeComplete"));
            }
        }
    });

    // Manual trigger: Alt+\ (configurable in Tools > Options > Environment > Keyboard)
    ActionBuilder requestAction(this, "QodeComplete.RequestSuggestion");
    requestAction.setText(Tr::tr("请求 AI 代码补全"));
    requestAction.setToolTip(Tr::tr("在当前光标位置调用模型生成补全 (Alt+\\)"));
    requestAction.setDefaultKeySequence(QKeySequence(Qt::ALT | Qt::Key_Backslash));
    requestAction.addToContainer(Core::Constants::M_TOOLS, Core::Constants::G_DEFAULT_TWO);
    requestAction.addOnTriggered(this, [this] {
        if (auto *editor = TextEditor::TextEditorWidget::currentTextEditorWidget()) {
            if (!settings().enabled()) {
                MessageManager::writeDisrupting(
                    Tr::tr("QodeComplete 已在设置中关闭，请在 设置 → QodeComplete 中启用。"));
                return;
            }
            m_controller->requestCompletions(editor, true);
        }
    });

    // Next Edit Suggestions (NES): predict follow-up edits elsewhere in the file
    // and walk them with Tab (accept & next), Alt+J (next/skip), Esc (dismiss).
    ActionBuilder nextEditAction(this, "QodeComplete.NextEdit");
    nextEditAction.setText(Tr::tr("AI 下一处联动修改 (NES)"));
    nextEditAction.setToolTip(Tr::tr(
        "根据你最近的编辑（如改了类名/函数名/参数），预测文件中其他需要跟着修改的位置并跳过去。\n"
        "按 Alt+J 发起或跳到下一处；在预览处按 Tab 接受并自动跳到下一处；Esc 取消全部。"));
    nextEditAction.setDefaultKeySequence(QKeySequence(Qt::ALT | Qt::Key_J));
    nextEditAction.addToContainer(Core::Constants::M_TOOLS, Core::Constants::G_DEFAULT_TWO);
    nextEditAction.addOnTriggered(this, [this] {
        if (auto *editor = TextEditor::TextEditorWidget::currentTextEditorWidget()) {
            if (!settings().enabled()) {
                MessageManager::writeDisrupting(
                    Tr::tr("QodeComplete 已在设置中关闭，请在 设置 → QodeComplete 中启用。"));
                return;
            }
            m_controller->requestNextEdit(editor);
        }
    });

    // Structured cross-file insert / delete / replace with verified context and diff preview
    ActionBuilder editAction(this, "QodeComplete.RequestEdit");
    editAction.setText(Tr::tr("QodeComplete AI 编辑（插入/删除/替换）..."));
    editAction.setToolTip(Tr::tr("对选区或光标附近代码执行跨文件插入、删除或替换，带真实符号校验与 diff 预览 (Alt+E)"));
    editAction.setDefaultKeySequence(QKeySequence(Qt::ALT | Qt::Key_E));
    editAction.addToContainer(Core::Constants::M_TOOLS, Core::Constants::G_DEFAULT_TWO);
    editAction.addOnTriggered(this, [this] {
        if (auto *editor = TextEditor::TextEditorWidget::currentTextEditorWidget()) {
            if (!settings().enabled()) {
                MessageManager::writeDisrupting(
                    Tr::tr("QodeComplete 已在设置中关闭，请在 设置 → QodeComplete 中启用。"));
                return;
            }
            m_controller->requestEdit(editor);
        }
    });

    ActionBuilder settingsAction(this, "QodeComplete.OpenSettings");
    settingsAction.setText(Tr::tr("QodeComplete 设置..."));
    settingsAction.setToolTip(Tr::tr("配置 API Key、Base URL 与模型"));
    settingsAction.addToContainer(Core::Constants::M_TOOLS, Core::Constants::G_DEFAULT_TWO);
    settingsAction.addOnTriggered(this, [this] {
        ICore::showSettings(Utils::Id("QodeComplete.Settings"));
    });

    // Status bar indicator: click opens the settings page.
    m_statusButton = new QToolButton;
    m_statusButton->setObjectName("QodeComplete.StatusButton");
    m_statusButton->setText("QodeComplete");
    m_statusButton->setAutoRaise(true);
    m_statusButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_statusButton->setPopupMode(QToolButton::InstantPopup);
    m_statusButton->setToolTip(Tr::tr("QodeComplete：AI 代码补全。点击打开设置。"));
    connect(m_statusButton, &QToolButton::clicked, this, [this] {
        ICore::showSettings(Utils::Id("QodeComplete.Settings"));
    });
    StatusBarManager::addStatusBarWidget(m_statusButton, StatusBarManager::RightCorner);

    if (!settings().enabled()) {
        m_statusButton->setText(Tr::tr("QodeComplete（已关闭）"));
        m_statusButton->setToolTip(Tr::tr("QodeComplete 已关闭，点击打开设置。"));
    }
}

void QodeCompletePlugin::extensionsInitialized() {}

void QodeCompletePlugin::setStatus(quint64 requestId, bool started)
{
    Q_UNUSED(requestId)
    m_runningRequests = qMax(0, m_runningRequests + (started ? 1 : -1));
    if (!m_statusButton)
        return;

    if (m_configErrorShown)
        return;
    const bool enabled = settings().enabled();
    if (m_runningRequests > 0) {
        m_statusButton->setText(Tr::tr("QodeComplete ⋯ 正在生成"));
        m_statusButton->setToolTip(Tr::tr("正在等待模型返回补全，按 Esc 可取消。"));
    } else if (!enabled) {
        m_statusButton->setText(Tr::tr("QodeComplete（已关闭）"));
        m_statusButton->setToolTip(Tr::tr("QodeComplete 已关闭，点击打开设置。"));
    } else {
        m_statusButton->setText("QodeComplete");
        m_statusButton->setToolTip(Tr::tr("QodeComplete：AI 补全 (Alt+\\) / 下一处联动修改 (Alt+J)。点击打开设置。"));
    }
}

} // namespace QodeComplete
