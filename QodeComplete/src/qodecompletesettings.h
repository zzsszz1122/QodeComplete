// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (settings structure) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <utils/aspects.h>

#include "buttonaspect.h"

#include <QHash>

namespace QodeComplete {

enum class ApiStyle
{
    ChatCompletions,
    Responses
};

class Settings : public Utils::AspectContainer
{
public:
    Settings();

    // Connection
    Utils::BoolAspect enabled{this};
    Utils::SelectionAspect apiStyle{this};
    Utils::StringAspect baseUrl{this};
    Utils::StringAspect apiKey{this};
    Utils::StringAspect model{this};
    ButtonAspect fetchModels{this};
    Utils::StringAspect extraHeadersJson{this};
    ButtonAspect testConnection{this};

    // Behaviour
    Utils::SelectionAspect triggerMode{this};
    Utils::IntegerAspect triggerChars{this};
    Utils::IntegerAspect requestDelayMs{this};
    Utils::IntegerAspect contextLinesBefore{this};
    Utils::IntegerAspect contextLinesAfter{this};
    Utils::IntegerAspect timeoutSec{this};
    Utils::BoolAspect commentLineJump{this};
    Utils::BoolAspect deepFallback{this};
    Utils::IntegerAspect deepContextFiles{this};
    Utils::IntegerAspect deepContextChars{this};

    // Generation
    Utils::IntegerAspect maxOutputTokens{this};
    Utils::DoubleAspect temperature{this};
    Utils::SelectionAspect thinkingMode{this};
    Utils::SelectionAspect reasoningEffort{this};
    Utils::StringAspect systemPrompt{this};
    Utils::TextDisplay aboutText{this};

    ApiStyle apiStyleValue() const;
    QString endpointUrl() const;
    QHash<QString, QString> extraHeaders() const;
    bool isReasoningModel() const;
    bool thinkingDisabled() const;
    bool canDisableThinking() const;
    QString reasoningEffortValue() const;
};

Settings &settings();

class TestConnection
{
public:
    static void run(QWidget *parent);
};

} // namespace QodeComplete
