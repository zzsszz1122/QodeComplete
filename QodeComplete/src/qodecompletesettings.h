// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (settings structure) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <utils/aspects.h>

#include "buttonaspect.h"
#include "providerprofiles.h"

#include <QHash>
#include <QPointer>

namespace QodeComplete {

class ProviderGridWidget;

enum class ApiStyle
{
    ChatCompletions,
    Responses
};

// Optional overlay written by the Magpie agent plugin (https://usemagpie.ai)
// to ~/.config/qodecomplete/magpie.json. Magpie cannot edit QtCreator.ini,
// so QodeComplete reads this JSON file instead and lets any key present there
// win over the Qt Creator settings. Removing the file (or its keys) restores
// the values stored in Qt Creator.
struct ExternalConfig
{
    bool active = false;
    QString baseUrl;
    QString apiKey;
    QString model;
    QString apiStyle; // "chat" | "responses"
};

ExternalConfig externalConfig();

class Settings : public Utils::AspectContainer
{
    Q_OBJECT

public:
    Settings();
    ~Settings() override;

    // Provider multi-profile store and grid callbacks
    ProviderProfilesStore &providerStore() { return m_providerStore; }
    const ProviderProfilesStore &providerStore() const { return m_providerStore; }
    void applyProfileToCurrentSettings(const ProviderProfile &p, bool persistImmediately);
    void markProviderStoreDirty();
    void refreshProviderUiAfterStoreChange();
    QString selectedProviderId() const;

    void writeSettings() const override;
    void apply() override;
    void cancel() override;
    bool isDirty() const override;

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
    Utils::BoolAspect multiLineCompletion{this};
    Utils::BoolAspect nextEditAuto{this};
    Utils::BoolAspect deepFallback{this};
    Utils::IntegerAspect deepContextFiles{this};
    Utils::IntegerAspect deepContextChars{this};
    Utils::BoolAspect fastCrossFile{this};
    Utils::IntegerAspect fastCrossFileChars{this};
    Utils::BoolAspect crossFileContext{this};
    Utils::BoolAspect strictSymbolValidation{this};

    // Generation
    Utils::IntegerAspect maxOutputTokens{this};
    Utils::DoubleAspect temperature{this};
    Utils::SelectionAspect thinkingMode{this};
    Utils::SelectionAspect reasoningEffort{this};
    Utils::StringAspect systemPrompt{this};
    ButtonAspect resetPrompt{this};
    Utils::TextDisplay aboutText{this};

    // Raw values stored in Qt Creator's settings (what the settings page shows).
    ApiStyle apiStyleValue() const;
    QString endpointUrl() const;

    // Values actually used for requests: the Magpie overlay wins for the keys
    // it sets, everything else falls back to the stored settings.
    QString effectiveBaseUrl() const;
    QString effectiveApiKey() const;
    QString effectiveModel() const;
    ApiStyle effectiveApiStyleValue() const;

    QHash<QString, QString> extraHeaders() const;
    bool isReasoningModel() const;
    bool thinkingDisabled() const;
    bool canDisableThinking() const;
    QString reasoningEffortValue() const;

private:
    void loadProviderStoreFromDisk();
    void persistProviderStoreNow() const;
    void writeProviderAspectsNow();

    ProviderProfilesStore m_providerStore;
    mutable bool m_providerStoreDirty = false;
    QPointer<ProviderGridWidget> m_providerGrid;
};

Settings &settings();

class TestConnection
{
public:
    static void run(QWidget *parent);
};

} // namespace QodeComplete
