// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (completion engine design) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#include "completionengine.h"

#include "editops.h"

#include "tr.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>
#include <chrono>

namespace QodeComplete {

namespace {

QString contentToString(const QJsonValue &value)
{
    if (value.isString())
        return value.toString();
    if (value.isArray()) {
        QString out;
        for (const QJsonValue &part : value.toArray()) {
            if (part.isObject())
                out += part.toObject().value(QStringLiteral("text")).toString();
        }
        return out;
    }
    return {};
}

QString buildUserMessage(const CompletionInput &input)
{
    if (input.structuredEdit) {
        QString message;
        message += QStringLiteral("Language: %1\nTarget file: %2\n\n").arg(input.language, input.filePath);
        message += QStringLiteral("VERIFIED PROJECT CONTEXT (real project ground truth; line-numbered excerpts below are the ONLY lines you may edit):\n%1\n\n")
                       .arg(input.extraContext);
        message += QStringLiteral("EDIT TASK INSTRUCTION://n%1//n//n").arg(input.editInstruction);
        if (input.selectionStartLine > 0) {
            message += QStringLiteral("User selected lines %1-%2 of target file://n%3//n//n")
                           .arg(input.selectionStartLine)
                           .arg(input.selectionEndLine)
                           .arg(input.selectedText);
        }
        if (!input.userClarification.isEmpty())
            message += QStringLiteral("User clarification / confirmed context from previous round://n%1//n//n").arg(input.userClarification);
        message += QStringLiteral("Return ONLY one JSON object: status=\"ok\" with operations (insert/delete/replace) OR status=\"need_context\" with missing and question. Never invent file paths, lines or symbols.");
        return message;
    }
    // Stable context goes first (prompt-cache friendly), cursor context last.
    QString message;
    if (!input.language.isEmpty())
        message += QStringLiteral("Language: %1\n\n").arg(input.language);
    if (!input.extraContext.isEmpty()) {
        message += QStringLiteral("Project context (exact identifiers and reference code; do NOT repeat them in output; names inside ATTACHED_FILE are verified ground truth):\n%1\n")
                       .arg(input.extraContext);
    }
    if (!input.filePath.isEmpty()) {
        const int slash = input.filePath.lastIndexOf(QLatin1Char('/'));
        const QString fileName = slash >= 0 ? input.filePath.mid(slash + 1) : input.filePath;
        message += QStringLiteral("Current file: %1\n").arg(fileName);
    }
    message += QStringLiteral("Code around cursor (complete ONLY between <cursor> and the end of this block):\n");
    message += input.prefix + QStringLiteral("<cursor>") + input.suffix;
    message += QStringLiteral("\n<end_of_context>");
    return message;
}

QString buildMultiLineSystemPrompt(QString system)
{
    // Remove user-prompt rules that forbid multi-line output or forbid emitting on uncertainty.
    static const QRegularExpression singleLineRule(
        QStringLiteral(R"(^\s*3\.\s*Complete only the current line[^\n]*\n?)"),
        QRegularExpression::MultilineOption);
    system.remove(singleLineRule);

    static const QRegularExpression commentSingleLineOnly(
        QStringLiteral(R"(Never emit a separate comment line\.)"));
    system.replace(commentSingleLineOnly,
                   QStringLiteral("Separate short comment lines are fine when starting a new block."));

    static const QRegularExpression ambiguousEmptyRule(
        QStringLiteral(R"(^\s*12\.\s*If the intent is ambiguous[^\n]*\n?)"),
        QRegularExpression::MultilineOption);
    system.remove(ambiguousEmptyRule);

    // Also drop generic single-line-only phrasings if a custom prompt uses different numbering.
    static const QRegularExpression genericSingleLine(
        QStringLiteral(R"((Complete only the current line|Never emit a newline character)[^\n]*)"),
        QRegularExpression::CaseInsensitiveOption);
    system.remove(genericSingleLine);

    system = system.trimmed();
    system += QStringLiteral(
        "\nMulti-line rules (highest priority, override any earlier line-only or no-newline rule):\n"
        "- You MAY and SHOULD emit newline characters to complete multiple lines at once, like GitHub Copilot.\n"
        "- When the cursor is at the end of a line, on a blank line, or right after a comment, finish the "
        "current statement if incomplete and continue writing the following lines (e.g. function body, "
        "loop body, signal-slot connections, adjacent statements). Typically 1 to 8 lines; stop at a "
        "natural boundary such as the closing brace of the current block.\n"
        "- Preserve exact indentation on every new line (use spaces matching the surrounding code).\n"
        "- NEVER repeat full statements that already appear AFTER <cursor>. However, BRACE RULE: every "
        "opening '{' you emit for a NEW block (if/for/while/switch/function/lambda) MUST have its own "
        "matching closing '}' in your output, with the same indentation as its '{' line. NEVER omit a "
        "block's closing '}' just because another '}' (belonging to the outer function) appears after "
        "<cursor>. The ONLY exception: if the very next line after <cursor> is already a closing '}' with "
        "the EXACT same indentation and closes THIS exact block, omit only that one line.\n"
        "- Give the most likely useful completion from context. Do NOT output nothing just because you "
        "are slightly unsure; only output nothing when the code at <cursor> is already complete.");
    return system;
}

const char kNextEditSystemPrompt[] =
    "You are a Next-Edit-Suggestion engine (like GitHub Copilot NES / Cursor Tab) for a Qt/C++ IDE.\n"
    "Given the user's RECENT EDITS and the current file, predict 0 to 6 FOLLOW-UP edits at OTHER "
    "places in the file that now need to change to stay consistent (e.g. a class/method/member was "
    "renamed, a function signature or parameter changed, a struct field or signal/slot name changed, "
    "or an earlier change breaks logic further down).\n"
    "Rules:\n"
    "1. NEVER undo, revert, or re-edit what the user just changed in Recent edits. Do NOT edit the line "
    "the user just edited unless absolutely necessary; prefer OTHER affected lines (declarations, "
    "definitions, call sites, connect() lines, string-based SLOT(...) names, adjacent logic).\n"
    "2. Only use exact identifiers visible in the code or Project context. Never invent ui-> widget "
    "names or member names.\n"
    "3. Each edit item MUST target ONE single existing line:\n"
    "   {\"line\": <1-based line number integer>, \"old\": \"<the exact full text of that line, verbatim "
    "with leading spaces>\", \"new\": \"<replacement text for that line; may contain \\n for multiple "
    "lines; use empty string to delete the line>\"}\n"
    "   To change several consecutive lines, emit several separate items (one per line).\n"
    "4. Skip edits that make no real change. Keep edits small and high-confidence.\n"
    "5. Output STRICT JSON array ONLY: no markdown fences, no comments, no explanation. "
    "If nothing clearly needs to change, output []";

QString buildNextEditUserMessage(const CompletionInput &input)
{
    // Stable cross-file context first (server prefix-cache friendly), changing file lines last.
    QString message;
    if (!input.language.isEmpty())
        message += QStringLiteral("Language: %1\n\n").arg(input.language);
    if (!input.extraContext.isEmpty()) {
        message += QStringLiteral("Project context (exact identifiers; never invent names):\n%1\n\n")
                       .arg(input.extraContext);
    }
    const int slash = input.filePath.lastIndexOf(QLatin1Char('/'));
    const QString fileName = slash >= 0 ? input.filePath.mid(slash + 1) : input.filePath;
    message += QStringLiteral("File: %1\n").arg(fileName);
    message += QStringLiteral("Recent user edits (oldest first, NEVER revert them):\n");
    message += input.recentEdits.isEmpty() ? QStringLiteral("(no edit history recorded)\n")
                                          : input.recentEdits;
    message += QStringLiteral("\nCurrent file lines with 1-based line numbers (\"L<num>: \" prefix is "
                              "NOT part of the line text; omit it in \"old\"):\n");
    message += input.prefix;
    message += QStringLiteral("\n<end_of_file>\nReturn ONLY the JSON array of follow-up edits.");
    return message;
}

QString errorMessageFromJson(const QByteArray &data)
{
    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject())
        return {};
    const QJsonObject obj = doc.object();
    if (obj.contains("error")) {
        const QJsonValue err = obj.value("error");
        if (err.isObject()) {
            const QJsonObject errObj = err.toObject();
            return errObj.value("message").toString(errObj.value("type").toString());
        }
        return err.toString();
    }
    if (obj.contains("message"))
        return obj.value("message").toString();
    return {};
}

} // namespace

CompletionEngine::CompletionEngine(QObject *parent)
    : QObject(parent)
    , m_nam(new QNetworkAccessManager(this))
{
}

CompletionEngine::~CompletionEngine()
{
    cancelAll();
}

void CompletionEngine::applyHeaders(QNetworkRequest &request) const
{
    const Settings &s = settings();
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setHeader(QNetworkRequest::UserAgentHeader, "QodeComplete/1.1");
    // Force HTTP/1.1: Qt's HTTP/2 stack frequently reports
    // "Server stopped accepting new streams before this stream was established" (HTTP 0)
    // on MaaS gateways / reverse proxies when streams are aborted rapidly.
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    const QString apiKey = s.effectiveApiKey();
    if (!apiKey.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + apiKey.toUtf8());
    const auto headers = s.extraHeaders();
    for (auto it = headers.constBegin(); it != headers.constEnd(); ++it)
        request.setRawHeader(it.key().toUtf8(), it.value().toUtf8());
    request.setTransferTimeout(std::chrono::seconds(std::max<qint64>(s.timeoutSec(), 15)));
}

QByteArray CompletionEngine::buildPayload(const CompletionInput &input,
                                          bool disableThinking,
                                          bool bumpTokens) const
{
    const Settings &s = settings();
    const QString model = s.effectiveModel();
    const bool reasoning = s.isReasoningModel();
    // The non-standard "thinking" switch is only sent for models known to accept
    // it (DeepSeek / GLM / Kimi / MiniMax style) and never for o-series / gpt-5
    // models, which always think and reject unknown parameters.
    const bool sendThinkingSwitch = !input.deep && disableThinking && !reasoning
                                    && s.canDisableThinking();
    QString system = input.structuredEdit ? structuredEditSystemPrompt()
                      : input.nextEdit      ? QString::fromLatin1(kNextEditSystemPrompt)
                                            : s.systemPrompt().trimmed();
    if (input.multiLine && !input.nextEdit && !input.structuredEdit)
        system = buildMultiLineSystemPrompt(system);
    if (!input.nextEdit && !input.structuredEdit)
        system += inlineIntegrityPromptSuffix();
    const QString user = input.structuredEdit ? buildUserMessage(input)
                         : input.nextEdit     ? buildNextEditUserMessage(input)
                                              : buildUserMessage(input);

    QJsonObject payload;
    payload["model"] = model;
    payload["stream"] = true;

    // Reasoning models spend output tokens on thinking first; too small a cap
    // would leave no room for the actual completion text.
    qint64 cap = s.maxOutputTokens();
    if (input.structuredEdit)
        cap = std::max<qint64>(cap, bumpTokens ? 8192 : 4096);
    else if (input.nextEdit)
        cap = std::max<qint64>(cap, 1024);
    if (input.deep)
        cap = std::max<qint64>(cap, 2048);
    if (reasoning)
        cap = std::max<qint64>(cap, 1024);
    else if (sendThinkingSwitch)
        cap = std::max<qint64>(cap, input.multiLine ? 768 : 512);
    if (bumpTokens)
        cap = std::max<qint64>(cap, input.structuredEdit ? 8192 : (input.deep ? 4096 : 1024));
    const int maxTokens = static_cast<int>(cap);
    // o-series / gpt-5 models always think; the thinking switch does not apply to
    // them, so their reasoning_effort is kept as configured.
    const QString effort = reasoning ? s.reasoningEffortValue() : QString();

    if (s.effectiveApiStyleValue() == ApiStyle::Responses) {
        // https://platform.openai.com/docs/api-reference/responses/create
        if (!system.isEmpty())
            payload["instructions"] = system;
        payload["input"] = user;
        payload["max_output_tokens"] = maxTokens;
        // Codex-style relays reject stored responses; harmless for the official API.
        payload["store"] = false;
        if (!effort.isEmpty())
            payload["reasoning"] = QJsonObject{{"effort", effort}};
        if (!reasoning)
            payload["temperature"] = s.temperature();
    } else {
        // https://platform.openai.com/docs/api-reference/chat/create
        QJsonArray messages;
        if (!system.isEmpty())
            messages.append(QJsonObject{{"role", "system"}, {"content", system}});
        messages.append(QJsonObject{{"role", "user"}, {"content", user}});
        payload["messages"] = messages;
        if (reasoning) {
            // o1/o3/gpt-5 style models only accept max_completion_tokens and no temperature
            payload["max_completion_tokens"] = maxTokens;
            if (!effort.isEmpty())
                payload["reasoning_effort"] = effort;
        } else {
            payload["max_tokens"] = maxTokens;
            payload["temperature"] = (input.nextEdit || input.structuredEdit) ? std::min(s.temperature(), 0.2) : s.temperature();
            if (sendThinkingSwitch)
                payload["thinking"] = QJsonObject{{"type", "disabled"}};
        }
    }

    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

void CompletionEngine::request(quint64 requestId, const CompletionInput &input)
{
    cancel(requestId);

    const Settings &s = settings();
    const QString model = s.effectiveModel();
    if (model.isEmpty()) {
        emit completionFailed(requestId, Tr::tr("未填写模型名称，请在 设置 → QodeComplete 中配置。"));
        return;
    }

    const bool disableThinking = input.nextEdit
                                 || (!input.deep && input.structuredEdit)
                                 || (!input.deep
                                     && (s.thinkingDisabled() || m_thinkingDisabledModels.contains(model)));
    startRequest(requestId, input, disableThinking, false, false, 0);
}

void CompletionEngine::startRequest(quint64 requestId,
                                    const CompletionInput &input,
                                    bool disableThinking,
                                    bool retried,
                                    bool tokenBumped,
                                    int netRetries)
{
    cancel(requestId);

    const Settings &s = settings();
    QNetworkRequest request{QUrl(s.endpointUrl())};
    applyHeaders(request);

    auto *req = new ActiveRequest;
    req->id = requestId;
    req->serial = ++m_nextSerial;
    req->style = s.effectiveApiStyleValue();
    req->input = input;
    req->thinkingDisabled = disableThinking;
    req->retried = retried;
    req->tokenBumped = tokenBumped;
    req->netRetries = netRetries;

    QNetworkReply *reply = m_nam->post(request, buildPayload(input, disableThinking, tokenBumped));
    req->reply = reply;

    m_requests.insert(requestId, req);
    m_replyToRequest.insert(reply, requestId);

    connect(reply, &QIODevice::readyRead, this, &CompletionEngine::onReadyRead);
    connect(reply, &QNetworkReply::finished, this, &CompletionEngine::onReplyFinished);
    connect(reply, &QObject::destroyed, this, [this, reply] {
        const auto it = m_replyToRequest.find(reply);
        if (it != m_replyToRequest.end()) {
            m_requests.remove(it.value());
            m_replyToRequest.erase(it);
        }
    });
}

void CompletionEngine::cancel(quint64 requestId)
{
    auto *req = m_requests.take(requestId);
    if (!req)
        return;
    if (req->retryTimer) {
        req->retryTimer->stop();
        req->retryTimer->disconnect(this);
        req->retryTimer->deleteLater();
        req->retryTimer = nullptr;
    }
    if (req->reply) {
        m_replyToRequest.remove(req->reply.data());
        req->reply->disconnect(this);
        req->reply->abort();
        req->reply->deleteLater();
    }
    delete req;
}

void CompletionEngine::cancelAll()
{
    const auto requests = m_requests;
    m_requests.clear();
    m_replyToRequest.clear();
    for (auto *req : requests) {
        if (req->retryTimer) {
            req->retryTimer->stop();
            req->retryTimer->disconnect(this);
            req->retryTimer->deleteLater();
            req->retryTimer = nullptr;
        }
        if (req->reply) {
            req->reply->disconnect(this);
            req->reply->abort();
            req->reply->deleteLater();
        }
        delete req;
    }
}

void CompletionEngine::scheduleNetRetry(ActiveRequest &req, int delayMs)
{
    const quint64 id = req.id;
    const quint64 serial = req.serial;
    QTimer *timer = new QTimer(this);
    timer->setSingleShot(true);
    req.retryTimer = timer;
    connect(timer, &QTimer::timeout, this, [this, id, serial, timer]() {
        auto *current = m_requests.value(id);
        if (!current || current->serial != serial)
            return;
        current->retryTimer = nullptr;
        const CompletionInput input = current->input;
        const bool thinkingDisabled = current->thinkingDisabled;
        const bool retried = current->retried;
        const bool tokenBumped = current->tokenBumped;
        const int nextNetRetries = current->netRetries + 1;
        timer->deleteLater();
        startRequest(id, input, thinkingDisabled, retried, tokenBumped, nextNetRetries);
    });
    timer->start(delayMs);
}

void CompletionEngine::onReadyRead()
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply)
        return;
    const auto it = m_replyToRequest.constFind(reply);
    if (it == m_replyToRequest.constEnd())
        return;
    const quint64 requestId = it.value();
    ActiveRequest *reqPtr = m_requests.value(requestId);
    if (!reqPtr)
        return;
    const quint64 serial = reqPtr->serial;
    ActiveRequest &req = *reqPtr;

    const QByteArray chunk = reply->readAll();
    req.buffer += chunk;
    req.rawBody += chunk;

    int newline;
    while ((newline = req.buffer.indexOf('\n')) != -1) {
        const QByteArray line = req.buffer.left(newline);
        req.buffer.remove(0, newline + 1);
        processLine(req, line.trimmed());
        // processLine may have completed, failed or restarted the request, which
        // deletes this ActiveRequest. Compare the serial so a recycled heap block
        // or a restarted request with the same id is never touched again.
        const ActiveRequest *current = m_requests.value(requestId);
        if (!current || current->serial != serial)
            return;
    }
}

void CompletionEngine::processLine(ActiveRequest &req, const QByteArray &line)
{
    if (line.isEmpty())
        return;

    if (line.startsWith("data:")) {
        const QByteArray data = line.mid(5).trimmed();
        if (data == "[DONE]") {
            completeRequest(req);
            return;
        }
        req.sawSse = true;
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(data, &error);
        if (!doc.isObject())
            return;
        const QJsonObject obj = doc.object();
        if (req.style == ApiStyle::Responses)
            handleResponsesEvent(req, obj);
        else
            handleChatEvent(req, obj);
        return;
    }
}

void CompletionEngine::handleChatEvent(ActiveRequest &req, const QJsonObject &obj)
{
    if (obj.contains("error")) {
        const QJsonValue err = obj.value("error");
        failRequest(req,
                    err.isObject() ? err.toObject().value("message").toString() : err.toString());
        return;
    }

    const QJsonArray choices = obj.value("choices").toArray();
    if (choices.isEmpty())
        return;
    const QJsonObject choice = choices.first().toObject();

    const QJsonObject delta = choice.value("delta").toObject();
    req.text += contentToString(delta.value("content"));

    // Thinking models (DeepSeek-V4, GLM, Kimi, ...) stream their chain of thought in
    // "reasoning_content" (or "reasoning"). Count it so an empty answer can be
    // explained to the user and retried with thinking switched off.
    const QString reasoning = delta.value("reasoning_content").toString();
    if (!reasoning.isEmpty())
        req.reasoningChars += reasoning.size();
    else
        req.reasoningChars += delta.value("reasoning").toString().size();

    const QString finishReason = choice.value("finish_reason").toString();
    if (!finishReason.isEmpty()) {
        req.finishReason = finishReason;
        completeRequest(req);
    }
}

void CompletionEngine::handleResponsesEvent(ActiveRequest &req, const QJsonObject &obj)
{
    const QString type = obj.value("type").toString();

    if (type == "response.output_text.delta") {
        req.text += obj.value("delta").toString();
        return;
    }
    if (type == "response.output_text.done") {
        // The full text of the completed part; only use it if no deltas arrived
        if (req.text.isEmpty())
            req.text = obj.value("text").toString();
        return;
    }
    if (type == "response.reasoning_summary_text.delta" || type == "response.reasoning_text.delta") {
        req.reasoningChars += obj.value("delta").toString().size();
        return;
    }
    if (type == "response.completed" || type == "response.incomplete") {
        const QJsonObject resp = obj.value("response").toObject();
        const QJsonValue respError = resp.value("error");
        if (!respError.isNull() && !respError.isUndefined()) {
            failRequest(req,
                        respError.isObject()
                            ? respError.toObject().value("message").toString()
                            : respError.toString());
            return;
        }
        const quint64 rid = req.id;
        const quint64 serial = req.serial;
        if (req.text.isEmpty())
            handlePlainJson(req, resp);
        // handlePlainJson may have failed and deleted the request
        const ActiveRequest *current = m_requests.value(rid);
        if (!current || current->serial != serial)
            return;
        const QJsonObject incomplete = resp.value("incomplete_details").toObject();
        if (!incomplete.isEmpty())
            req.finishReason = incomplete.value("reason").toString();
        completeRequest(req);
        return;
    }
    if (type == "error" || type == "response.failed") {
        const QJsonObject err = obj.value("error").toObject();
        const QString message = err.isEmpty()
                                   ? obj.value("response").toObject()
                                         .value("error")
                                         .toObject()
                                         .value("message")
                                         .toString()
                                   : err.value("message").toString();
        failRequest(req, message.isEmpty() ? type : message);
        return;
    }
    // all other event types (created, in_progress, output_item.added, ...) are ignored
}

void CompletionEngine::handlePlainJson(ActiveRequest &req, const QJsonObject &obj)
{
    if (obj.contains("error")) {
        const QJsonValue err = obj.value("error");
        failRequest(req,
                    err.isObject() ? err.toObject().value("message").toString() : err.toString());
        return;
    }

    if (req.style == ApiStyle::Responses) {
        const QJsonArray output = obj.value("output").toArray();
        QString text;
        for (const QJsonValue &item : output) {
            const QJsonArray content = item.toObject().value("content").toArray();
            for (const QJsonValue &part : content) {
                const QJsonObject partObj = part.toObject();
                const QString partType = partObj.value("type").toString();
                if (partType == "output_text")
                    text += partObj.value("text").toString();
                else if (partType == "reasoning_text")
                    req.reasoningChars += partObj.value("text").toString().size();
            }
        }
        if (text.isEmpty())
            text = obj.value("output_text").toString();
        req.text += text;
        const QJsonObject incomplete = obj.value("incomplete_details").toObject();
        if (!incomplete.isEmpty())
            req.finishReason = incomplete.value("reason").toString();
    } else {
        const QJsonArray choices = obj.value("choices").toArray();
        if (!choices.isEmpty()) {
            const QJsonObject choice = choices.first().toObject();
            const QJsonObject message = choice.value("message").toObject();
            req.text += contentToString(message.value("content"));
            const QString reasoning = message.value("reasoning_content").toString();
            if (!reasoning.isEmpty())
                req.reasoningChars += reasoning.size();
            else
                req.reasoningChars += message.value("reasoning").toString().size();
            req.finishReason = choice.value("finish_reason").toString();
        }
    }
}

void CompletionEngine::completeRequest(ActiveRequest &req)
{
    if (req.finished)
        return;
    req.finished = true;
    const quint64 id = req.id;
    // Only tracked heap requests may be removed and deleted here.
    if (!m_requests.contains(id) || m_requests.value(id) != &req)
        return;

    const ActiveRequest info = req;
    const QString text = req.text;
    const int reasoningChars = req.reasoningChars;
    const QString finishReason = req.finishReason;

    const QPointer<QNetworkReply> reply = req.reply;
    m_replyToRequest.remove(reply.data());
    if (reply) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    m_requests.remove(id);
    delete &req;

    finalize(info, text, reasoningChars, finishReason, info.rawBody);
}

void CompletionEngine::failRequest(ActiveRequest &req, const QString &error)
{
    if (req.finished)
        return;
    req.finished = true;
    const quint64 id = req.id;
    if (!m_requests.contains(id) || m_requests.value(id) != &req)
        return;

    // Transient server-side overload / rate limit reported mid-stream: retry silently.
    const QString lower = error.toLower();
    const bool overloaded = lower.contains("rate limit") || lower.contains("too many")
                            || lower.contains("overload") || lower.contains("busy")
                            || lower.contains("timeout");
    if (overloaded && req.netRetries < 1) {
        if (req.reply) {
            req.reply->disconnect(this);
            req.reply->abort();
            req.reply->deleteLater();
        }
        m_replyToRequest.remove(req.reply.data());
        req.reply = nullptr;
        scheduleNetRetry(req, 1000);
        return;
    }

    if (req.reply) {
        req.reply->disconnect(this);
        req.reply->abort();
        req.reply->deleteLater();
    }
    m_replyToRequest.remove(req.reply.data());
    m_requests.remove(id);
    delete &req;

    emit completionFailed(id, error);
}

void CompletionEngine::finalize(const ActiveRequest &info,
                                const QString &text,
                                int reasoningChars,
                                const QString &finishReason,
                                const QByteArray &body)
{
    const quint64 id = info.id;
    const CompletionInput &input = info.input;
    const Settings &s = settings();
    const QString model = s.effectiveModel();

    if (input.structuredEdit) {
        if (finishReason == QLatin1String("length") && !info.tokenBumped) {
            startRequest(id, input, info.thinkingDisabled || s.canDisableThinking(), true, true, info.netRetries);
            return;
        }
        if (text.trimmed().isEmpty()) {
            if (!info.tokenBumped) {
                startRequest(id, input, true, true, true, info.netRetries);
                return;
            }
            emit completionFailed(id, Tr::tr("编辑模型未返回内容（输出预算被思考耗尽或接口异常）。请确认思考模式或更换模型后重试。"));
            return;
        }
        emit completionReady(id, text);
        return;
    }

    if (input.nextEdit) {
        // NES empty output means "no follow-up edit needed": hand it back to the
        // controller silently instead of running completion retries.
        if (text.trimmed().isEmpty()) {
            emit completionReady(id, QString());
            return;
        }
        QString cleanedText = text;
        static const QString endMarker = QStringLiteral("<end_of_context>");
        const int markerIdx = cleanedText.indexOf(endMarker);
        if (markerIdx >= 0)
            cleanedText = cleanedText.left(markerIdx);
        emit completionReady(id, cleanedText);
        return;
    }

    if (text.trimmed().isEmpty()) {
        // Deep mode: retry once with thinking disabled and a larger token cap.
        if (input.deep && !info.retried) {
            startRequest(id, input, true, true, true, info.netRetries);
            return;
        }
        // The model spent the whole answer budget on its chain of thought and
        // never produced code. Retry once with thinking switched off.
        if (reasoningChars > 0 && !info.thinkingDisabled && !info.retried && s.canDisableThinking()) {
            m_thinkingDisabledModels.insert(model);
            startRequest(id, input, true, true, info.tokenBumped, info.netRetries);
            return;
        }
        // Output cap exhausted: retry once with more tokens and thinking off.
        if (finishReason == QLatin1String("length") && !info.tokenBumped) {
            startRequest(id, input, true, true, true, info.netRetries);
            return;
        }

        // Intentional empty answer from the model (e.g. cursor in a complete line
        // or prompt rule "output nothing when ambiguous"): never treat this as a
        // popup-worthy error for automatic requests. Just balance requestFinished.
        if (!input.manual) {
            emit completionFailed(id, QString());
            return;
        }

        QString message;
        if (reasoningChars > 0) {
            message = Tr::tr("模型只思考没有输出代码（思考了 %1 个字符）。"
                             "请在 设置 → QodeComplete 中把“思考模式”设为“强制关闭”。")
                          .arg(reasoningChars);
        } else {
            message = Tr::tr("模型这次未给出补全建议（可在别的位置再按 Alt+\\ 重试）。");
        }
        if (reasoningChars == 0 && !body.isEmpty() && !body.contains("\"finish_reason\"")) {
            const QString snippet = QString::fromUtf8(body.left(300)).trimmed();
            if (!snippet.isEmpty())
                message += QLatin1String("\n") + snippet;
        }
        emit completionFailed(id, message);
        return;
    }

    QString cleanedText = text;
    static const QString endMarker = QStringLiteral("<end_of_context>");
    const int markerIdx = cleanedText.indexOf(endMarker);
    if (markerIdx >= 0)
        cleanedText = cleanedText.left(markerIdx);
    emit completionReady(id, cleanedText);
}

void CompletionEngine::onReplyFinished()
{
    auto *reply = qobject_cast<QNetworkReply *>(sender());
    if (!reply)
        return;
    const auto it = m_replyToRequest.find(reply);
    if (it == m_replyToRequest.end()) {
        // request was cancelled; nothing left to do
        return;
    }
    const quint64 id = it.value();
    ActiveRequest *req = m_requests.value(id);
    m_replyToRequest.erase(it);
    const QNetworkReply::NetworkError netError = reply->error();
    const QString netErrorText = reply->errorString();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    QByteArray body = reply->readAll();
    reply->deleteLater();
    if (!req)
        return;
    body = req->rawBody + body;

    if (netError == QNetworkReply::OperationCanceledError) {
        return;
    }

    // Detach reply from req (finished signal path owns reply lifetime now).
    req->reply = nullptr;

    if (netError != QNetworkReply::NoError) {
        // Transient transport failures (HTTP 0 / GOAWAY / connection reset / timeout)
        // and 429/5xx: retry silently up to 2 times on HTTP/1.1.
        const bool retryable = (status == 0) || status == 429 || status == 500
                               || status == 502 || status == 503 || status == 504;
        if (retryable && req->netRetries < 2) {
            scheduleNetRetry(*req, req->netRetries == 0 ? 250 : 700);
            return;
        }

        m_requests.remove(id);
        delete req;

        QString detail = errorMessageFromJson(body);
        if (detail.isEmpty())
            detail = QString::fromUtf8(body.left(300));
        if (status == 401 || status == 403) {
            const QString msg = Tr::tr("模型“%1”被接口拒绝（HTTP %2：%3）。请打开 设置 → QodeComplete，"
                                       "点“获取模型列表”选择一个该网关实际支持的模型（或检查 API Key 权限）。")
                                    .arg(settings().effectiveModel()).arg(status).arg(detail);
            emit configError(msg);
        }
        emit completionFailed(id,
                             Tr::tr("HTTP %1: %2\n%3")
                                 .arg(status)
                                 .arg(netErrorText, detail));
        return;
    }

    // Some gateways reject the non-standard "thinking" switch with 400 (non-error
    // status path is handled below too, some Qt builds map 400 to NoError).
    ActiveRequest info = *req;
    QString text = req->text;
    QString finishReason = req->finishReason;
    int reasoningChars = req->reasoningChars;
    const bool sawSse = req->sawSse;
    m_requests.remove(id);
    delete req;

    if (status == 400 && info.thinkingDisabled && !info.retried && !text.size()) {
        startRequest(id, info.input, false, true, info.tokenBumped, info.netRetries);
        return;
    }

    // flush the last line of a stream that did not end with a newline
    if (sawSse) {
        const QByteArray last = body.trimmed();
        const int lastNl = last.lastIndexOf('\n');
        const QByteArray tailLine = (lastNl >= 0 ? last.mid(lastNl + 1) : last).trimmed();
        if (tailLine.startsWith("data:") && tailLine != "data: [DONE]") {
            ActiveRequest tmp;
            tmp.style = info.style;
            tmp.text = text;
            processLine(tmp, tailLine);
            text = tmp.text;
            if (!tmp.finishReason.isEmpty())
                finishReason = tmp.finishReason;
            reasoningChars += tmp.reasoningChars;
        }
        finalize(info, text, reasoningChars, finishReason, body);
        return;
    }

    // the server ignored "stream": true and returned a single JSON document
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        ActiveRequest tmp;
        tmp.style = info.style;
        handlePlainJson(tmp, doc.object());
        text = tmp.text;
        reasoningChars += tmp.reasoningChars;
        if (!tmp.finishReason.isEmpty())
            finishReason = tmp.finishReason;
    }

    finalize(info, text, reasoningChars, finishReason, body);
}

} // namespace QodeComplete
