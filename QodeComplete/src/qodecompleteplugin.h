// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <extensionsystem/iplugin.h>

class QToolButton;

namespace QodeComplete {

class CompletionController;
class CompletionEngine;

class QodeCompletePlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QtCreatorPlugin" FILE "QodeComplete.json")

public:
    QodeCompletePlugin();
    ~QodeCompletePlugin() final;

    void initialize() final;
    void extensionsInitialized() final;

private:
    void setStatus(quint64 requestId, bool started);

    CompletionEngine *m_engine = nullptr;
    CompletionController *m_controller = nullptr;
    ::QToolButton *m_statusButton = nullptr;
    int m_runningRequests = 0;
    bool m_configErrorShown = false;
};

} // namespace QodeComplete
