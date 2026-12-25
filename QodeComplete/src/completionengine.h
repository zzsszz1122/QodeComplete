// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (completion engine design) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QObject>
#include <QSet>
#include <QString>

#include <QHash>
#include <QPointer>
#include <QTimer>

#include "qodecompletesettings.h"

class QNetworkAccessManager;
class QNetworkReply;
class QNetworkRequest;

namespace QodeComplete {

struct CompletionInput
{
    QString filePath;
    QString language;
    QString prefix;
    QString suffix;
    // Content of related project files, only filled in deep mode.
    QString extraContext;
    // Deep mode: cross-file context and thinking left enabled (slower, ~10 s).
    bool deep = false;
    // Manual shortcut invocation (Alt+\): report empty results instead of staying silent.
    bool manual = false;
    // Multi-line inline completion: strip single-line-only prompt rules and allow newlines.
    bool multiLine = false;
    // Next Edit Suggestions (NES, Alt+J): predict follow-up edits at OTHER locations.
    bool nextEdit = false;
    int editFocusLine = 1;
    QString recentEdits;
    // Structured cross-file insert/delete/replace mode (Alt+E). Returns strict JSON envelope.
    bool structuredEdit = false;
    QString editInstruction;
    int selectionStartLine = 0;
    int selectionEndLine = 0;
    QString selectedText;
    QString userClarification;
};

class CompletionEngine : public QObject
{
    Q_OBJECT

public:
    explicit CompletionEngine(QObject *parent = nullptr);
    ~CompletionEngine() override;

    void request(quint64 requestId, const CompletionInput &input);
    void cancel(quint64 requestId);
    void cancelAll();

signals:
    void completionReady(quint64 requestId, const QString &text);
    void completionFailed(quint64 requestId, const QString &error);
    // 401/403 invalid API key or disallowed model name: surface in status bar.
    void configError(const QString &message);

private:
    struct ActiveRequest
    {
        quint64 id = 0;
        // Unique per HTTP attempt. Used to detect that a request was completed,
        // failed or restarted while a stack reference to it was still alive.
        quint64 serial = 0;
        QPointer<QNetworkReply> reply;
        ApiStyle style = ApiStyle::ChatCompletions;
        CompletionInput input;
        bool thinkingDisabled = false;
        bool retried = false;
        bool tokenBumped = false;
        int netRetries = 0;
        QByteArray buffer;
        QByteArray rawBody;
        QString text;
        QString finishReason;
        QString error;
        int reasoningChars = 0;
        bool sawSse = false;
        bool finished = false;
        QTimer *retryTimer = nullptr;
    };

    void startRequest(quint64 requestId,
                      const CompletionInput &input,
                      bool disableThinking,
                      bool retried,
                      bool tokenBumped = false,
                      int netRetries = 0);
    void scheduleNetRetry(ActiveRequest &req, int delayMs);
    void onReadyRead();
    void onReplyFinished();
    void processLine(ActiveRequest &req, const QByteArray &line);
    void handleChatEvent(ActiveRequest &req, const QJsonObject &obj);
    void handleResponsesEvent(ActiveRequest &req, const QJsonObject &obj);
    void handlePlainJson(ActiveRequest &req, const QJsonObject &obj);
    void completeRequest(ActiveRequest &req);
    void failRequest(ActiveRequest &req, const QString &error);
    void finalize(const ActiveRequest &info,
                  const QString &text,
                  int reasoningChars,
                  const QString &finishReason,
                  const QByteArray &body);
    QByteArray buildPayload(const CompletionInput &input,
                            bool disableThinking,
                            bool bumpTokens) const;
    void applyHeaders(QNetworkRequest &request) const;

    QNetworkAccessManager *m_nam = nullptr;
    QHash<quint64, ActiveRequest *> m_requests;
    QHash<QNetworkReply *, quint64> m_replyToRequest;
    quint64 m_nextSerial = 0;
    // Models that already returned reasoning-only output once: skip thinking from
    // now on so we do not pay for a wasted request every time.
    QSet<QString> m_thinkingDisabledModels;
};

} // namespace QodeComplete
