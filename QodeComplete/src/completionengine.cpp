// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (completion engine design) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#include "completionengine.h"

#include "tr.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>

#include <algorithm>
#include <chrono>

namespace QodeComplete {

namespace {

QString buildUserMessage(const CompletionInput &input)
{
    // Stable context goes first (prompt-cache friendly), cursor context last.
    QString message;
    if (!input.language.isEmpty())
        message += QStringLiteral("Language: %1\n\n").arg(input.language);
    if (!input.extraContext.isEmpty()) {
        message += QStringLiteral("Project context (exact identifiers and reference code; do NOT repeat them in output):\n%1\n")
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
    const QString system = s.systemPrompt().trimmed();
    const QString user = buildUserMessage(input);

    QJsonObject payload;
    payload["model"] = model;
    payload["stream"] = true;

    // Reasoning models spend output tokens on thinking first; too small a cap
    // would leave no room for the actual completion text.
    qint64 cap = s.maxOutputTokens();
    if (input.deep)
        cap = std::max<qint64>(cap, 2048);
    if (reasoning)
        cap = std::max<qint64>(cap, 1024);
    else if (sendThinkingSwitch)
        cap = std::max<qint64>(cap, 512);
    if (bumpTokens)
        cap = std::max<qint64>(cap, input.deep ? 4096 : 1024);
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
            payload["temperature"] = s.temperature();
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

    const bool disableThinking = !input.deep
                                 && (s.thinkingDisabled() || m_thinkingDisabledModels.contains(model));
    startRequest(requestId, input, disableThinking, false);
}

void CompletionEngine::startRequest(quint64 requestId,
                                    const CompletionInput &input,
                                    bool disableThinking,
                                    bool retried)
{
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

    QNetworkReply *reply = m_nam->post(request, buildPayload(input, disableThinking, retried));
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
    m_replyToRequest.remove(req->reply.data());
    if (req->reply) {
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
        if (req->reply) {
            req->reply->disconnect(this);
            req->reply->abort();
            req->reply->deleteLater();
        }
        delete req;
    }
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
    req.text += delta.value("content").toString();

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
            req.text += message.value("content").toString();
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
    // onReplyFinished also uses a temporary ActiveRequest to flush a final SSE
    // line or parse a non-streaming response. Only tracked heap requests may
    // be removed and deleted here.
    if (!m_requests.contains(id) || m_requests.value(id) != &req)
        return;

    const CompletionInput input = req.input;
    const bool thinkingDisabled = req.thinkingDisabled;
    const bool retried = req.retried;
    const ApiStyle style = req.style;
    const QString text = req.text;
    const int reasoningChars = req.reasoningChars;
    const QString finishReason = req.finishReason;

    const QPointer<QNetworkReply> reply = req.reply;
    if (reply) {
        reply->disconnect(this);
        reply->abort();
        reply->deleteLater();
    }
    m_replyToRequest.remove(reply.data());
    m_requests.remove(id);
    delete &req;

    finalize(id, input, thinkingDisabled, retried, style, text, reasoningChars, finishReason,
             QByteArray());
}

void CompletionEngine::failRequest(ActiveRequest &req, const QString &error)
{
    if (req.finished)
        return;
    req.finished = true;
    const quint64 id = req.id;
    if (!m_requests.contains(id) || m_requests.value(id) != &req)
        return;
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

void CompletionEngine::finalize(quint64 id,
                                const CompletionInput &input,
                                bool thinkingDisabled,
                                bool retried,
                                ApiStyle style,
                                const QString &text,
                                int reasoningChars,
                                const QString &finishReason,
                                const QByteArray &body)
{
    Q_UNUSED(style)
    const Settings &s = settings();
    const QString model = s.effectiveModel();

    if (text.trimmed().isEmpty()) {
        // Deep mode keeps thinking on: give the model more room before giving up.
        if (input.deep && !retried) {
            startRequest(id, input, false, true);
            return;
        }
        // The model spent the whole answer budget on its chain of thought and
        // never produced code. Retry once with thinking switched off.
        if (reasoningChars > 0 && !thinkingDisabled && !retried && s.canDisableThinking()) {
            m_thinkingDisabledModels.insert(model);
            startRequest(id, input, true, false);
            return;
        }
        // Thinking is off (or absent) but the token cap was still exhausted.
        if (finishReason == QLatin1String("length") && !retried) {
            startRequest(id, input, true, true);
            return;
        }

        QString message;
        if (reasoningChars > 0) {
            message = Tr::tr("模型只思考没有输出代码（思考了 %1 个字符，已自动关闭思考重试）。"
                             "请调大“最大输出 Token”，或在 设置 → QodeComplete 中把"
                             "“思考模式”设为“强制关闭”。")
                          .arg(reasoningChars);
        } else {
            message = Tr::tr("接口没有返回可用的补全内容。");
        }
        if (!body.isEmpty()) {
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
    ActiveRequest *req = m_requests.take(it.value());
    m_replyToRequest.erase(it);
    reply->deleteLater();
    if (!req)
        return;

    const quint64 id = req->id;
    const CompletionInput input = req->input;
    const bool thinkingDisabled = req->thinkingDisabled;
    const bool retried = req->retried;
    const ApiStyle style = req->style;
    QString text = req->text;
    QString finishReason = req->finishReason;
    int reasoningChars = req->reasoningChars;
    const bool sawSse = req->sawSse;
    QByteArray body = req->rawBody + reply->readAll();
    delete req;

    if (reply->error() == QNetworkReply::OperationCanceledError) {
        // aborted by completeRequest/failRequest
        return;
    }

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

    if (reply->error() != QNetworkReply::NoError) {
        // Some gateways reject the non-standard "thinking" switch with 400.
        // Retry once without it so the request still succeeds.
        if (status == 400 && thinkingDisabled && !retried) {
            startRequest(id, input, false, true);
            return;
        }
        QString detail = errorMessageFromJson(body);
        if (detail.isEmpty())
            detail = QString::fromUtf8(body.left(300));
        emit completionFailed(id,
                             Tr::tr("HTTP %1: %2\n%3")
                                 .arg(status)
                                 .arg(reply->errorString(), detail));
        return;
    }

    // flush the last line of a stream that did not end with a newline
    if (sawSse) {
        const QByteArray last = body.trimmed();
        if (last.startsWith("data:")) {
            ActiveRequest tmp;
            tmp.style = style;
            tmp.text = text;
            processLine(tmp, last);
            text = tmp.text;
            if (!tmp.finishReason.isEmpty())
                finishReason = tmp.finishReason;
            reasoningChars += tmp.reasoningChars;
        }
        finalize(id, input, thinkingDisabled, retried, style, text, reasoningChars, finishReason,
                 QByteArray());
        return;
    }

    // the server ignored "stream": true and returned a single JSON document
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (doc.isObject()) {
        ActiveRequest tmp;
        tmp.style = style;
        handlePlainJson(tmp, doc.object());
        text = tmp.text;
        reasoningChars += tmp.reasoningChars;
        if (!tmp.finishReason.isEmpty())
            finishReason = tmp.finishReason;
    }

    finalize(id, input, thinkingDisabled, retried, style, text, reasoningChars, finishReason, body);
}

} // namespace QodeComplete
