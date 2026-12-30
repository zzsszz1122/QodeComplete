// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (settings structure) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#include "qodecompletesettings.h"

#include "editops.h"
#include "providerprofilesui.h"

#include "tr.h"

#include <coreplugin/dialogs/ioptionspage.h>
#include <coreplugin/icore.h>

#include <utils/guiutils.h>
#include <utils/layoutbuilder.h>
#include <utils/qtcsettings.h>

#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFont>
#include <QFrame>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStyle>
#include <QTimer>

namespace QodeComplete {

namespace {

const char GROUP[] = "QodeComplete";

const char KEY_ENABLED[] = "Enabled";
const char KEY_API_STYLE[] = "ApiStyle";
const char KEY_BASE_URL[] = "BaseUrl";
const char KEY_API_KEY[] = "ApiKey";
const char KEY_MODEL[] = "Model";
const char KEY_EXTRA_HEADERS[] = "ExtraHeaders";
const char KEY_TRIGGER_MODE[] = "TriggerMode";
const char KEY_TRIGGER_CHARS[] = "TriggerChars";
const char KEY_REQUEST_DELAY[] = "RequestDelayMs";
const char KEY_CONTEXT_BEFORE[] = "ContextLinesBefore";
const char KEY_CONTEXT_AFTER[] = "ContextLinesAfter";
const char KEY_TIMEOUT[] = "TimeoutSec";
const char KEY_MAX_TOKENS[] = "MaxOutputTokens";
const char KEY_TEMPERATURE[] = "Temperature";
const char KEY_THINKING_MODE[] = "ThinkingMode";
const char KEY_REASONING_EFFORT[] = "ReasoningEffort";
const char KEY_SYSTEM_PROMPT[] = "SystemPrompt";
const char KEY_COMMENT_JUMP[] = "CommentLineJump";
const char KEY_MULTI_LINE_COMPLETION[] = "MultiLineCompletion";
const char KEY_NEXT_EDIT_AUTO[] = "NextEditAuto";
const char KEY_DEEP_FALLBACK[] = "DeepFallback";
const char KEY_DEEP_FILES[] = "DeepContextFiles";
const char KEY_DEEP_CHARS[] = "DeepContextChars";
const char KEY_FAST_CROSS_FILE[] = "FastCrossFile";
const char KEY_FAST_CROSS_CHARS[] = "FastCrossFileChars";
const char KEY_CROSS_FILE_CONTEXT[] = "CrossFileContext";
const char KEY_STRICT_SYMBOLS[] = "StrictSymbolValidation";
const char KEY_PROVIDER_STORE[] = "QodeComplete/ProvidersJson";

const char STYLE_CHAT[] = "Chat Completions";
const char STYLE_RESPONSES[] = "Responses";

const char MODE_AUTO[] = "自动触发";
const char MODE_MANUAL[] = "仅手动触发";

constexpr int MAX_CONTEXT_CHARS = 60000;

QString defaultSystemPrompt()
{
    return QStringLiteral(
        "You are a code completion engine running inside an IDE. The user message contains the "
        "source code around the cursor position, which is marked with the text <cursor>.\n"
        "Continue the code exactly at the cursor position.\n"
        "Rules:\n"
        "- Output ONLY the code that must be inserted at the cursor. No explanations, no markdown "
        "fences, no repetition of code that already exists before or after the cursor.\n"
        "- Keep the existing indentation, naming and coding style. The completion must connect "
        "seamlessly to the code after the cursor.\n"
        "- Prefer a short, meaningful completion: one line up to a few lines. Stop at a natural "
        "boundary.\n"
        "- Never add comments that describe the completion itself.\n"
        "- IDENTIFIER RULE: When writing member access like ui->name, object->method() or signal/slot "
        "connections, ONLY use identifiers that explicitly appear in the provided context or current file. "
        "Never invent or guess widget/object names (for example do not guess pubbt if the UI context lists pubbt1). "
        "If no exact name is known, write generic logic without guessing specific member names.\n"
        "- SUFFIX RULE: The text after <cursor> is ALREADY in the file. Never repeat statements that follow "
        "<cursor>, BUT keep braces balanced: every opening '{' you write for a new block must get its own "
        "matching closing '}' (aligned with the '{' line) unless the next line after <cursor> already closes "
        "that exact block at the same indentation. Never leave an 'if' or loop unclosed.");
}

QHash<QString, QString> parseExtraHeaders(const QString &json)
{
    QHash<QString, QString> result;
    const QString trimmed = json.trimmed();
    if (trimmed.isEmpty() || trimmed == "{}")
        return result;

    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8());
    if (!doc.isObject()) {
        qWarning() << "QodeComplete: extra headers is not a JSON object:" << trimmed;
        return result;
    }
    const QJsonObject obj = doc.object();
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (it.value().isString())
            result.insert(it.key(), it.value().toString());
    }
    return result;
}

QString normalizedBaseUrl(const QString &raw)
{
    QString url = raw.trimmed();
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);
    if (url.endsWith("/chat/completions"))
        url.chop(17);
    else if (url.endsWith("/responses"))
        url.chop(10);
    return url;
}

// Magpie model ids look like "provider/model" (e.g. deepseek/deepseek-v4-flash).
// The heuristics below only look at the model part, so drop everything up to
// the last '/'.
QString modelBaseName(const QString &modelName)
{
    QString name = modelName.trimmed().toLower();
    const int slash = name.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0)
        name = name.mid(slash + 1);
    return name;
}

bool isReasoningName(const QString &modelName)
{
    static const QStringList prefixes = {"o1", "o3", "o4", "gpt-5", "gpt-6"};
    const QString name = modelBaseName(modelName);
    for (const QString &prefix : prefixes) {
        if (name.startsWith(prefix))
            return true;
    }
    return false;
}

// Models that accept the non-standard "thinking": {"type": "disabled"} switch
// (DeepSeek, GLM, Kimi, MiniMax, Qwen, Ling, ...). For everything else the
// switch is not sent, so strict OpenAI endpoints never see an unknown field.
bool canDisableThinkingName(const QString &modelName)
{
    static const QStringList prefixes = {"deepseek", "glm", "kimi", "moonshot",
                                         "minimax", "qwen", "ling", "step"};
    const QString name = modelBaseName(modelName);
    for (const QString &prefix : prefixes) {
        if (name.startsWith(prefix))
            return true;
    }
    return false;
}

void fetchModelList(QWidget *parent)
{
    Settings &s = settings();
    // With the Magpie overlay active, talk to the endpoint and key that
    // completions will really use.
    const ExternalConfig ext = externalConfig();
    const QString rawBase = ext.baseUrl.isEmpty() ? s.baseUrl.volatileValue() : ext.baseUrl;
    const QString base = normalizedBaseUrl(rawBase);
    if (base.isEmpty()) {
        QMessageBox::warning(parent, Tr::tr("QodeComplete"), Tr::tr("请先填写 Base URL。"));
        return;
    }
    const QString url = base + "/models";

    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    const QString key = (ext.apiKey.isEmpty() ? s.apiKey.volatileValue() : ext.apiKey).trimmed();
    if (!key.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + key.toUtf8());
    const auto headers = parseExtraHeaders(s.extraHeadersJson.volatileValue());
    for (auto it = headers.constBegin(); it != headers.constEnd(); ++it)
        request.setRawHeader(it.key().toUtf8(), it.value().toUtf8());

    QNetworkAccessManager nam;
    QNetworkReply *reply = nam.get(request);
    QEventLoop loop;
    QTimer::singleShot(15000, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    if (!reply->isFinished())
        reply->abort();

    const QByteArray data = reply->readAll();
    if (reply->error() != QNetworkReply::NoError) {
        QMessageBox::warning(
            parent,
            Tr::tr("QodeComplete"),
            Tr::tr("获取模型失败：\n%1\n\nHTTP %2\n%3\n%4")
                .arg(url)
                .arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt())
                .arg(reply->errorString(), QString::fromUtf8(data.left(300))));
        reply->deleteLater();
        return;
    }

    QStringList models;
    const auto collect = [&models](const QJsonArray &arr) {
        for (const QJsonValue &v : arr) {
            if (v.isString()) {
                models.append(v.toString());
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                const QString id = o.value("id").toString(o.value("name").toString());
                if (!id.isEmpty())
                    models.append(id);
            }
        }
    };
    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (doc.isObject()) {
        const QJsonObject obj = doc.object();
        collect(obj.value("data").toArray());
        if (models.isEmpty())
            collect(obj.value("models").toArray());
    } else if (doc.isArray()) {
        collect(doc.array());
    }
    models.removeDuplicates();
    models.sort(Qt::CaseInsensitive);

    if (models.isEmpty()) {
        QMessageBox::warning(parent,
                             Tr::tr("QodeComplete"),
                             Tr::tr("接口未返回模型列表，可直接在“模型名称”中手动填写。\n\n%1")
                                 .arg(QString::fromUtf8(data.left(300))));
        reply->deleteLater();
        return;
    }

    const QString current = ext.model.isEmpty() ? s.model.volatileValue().trimmed() : ext.model;
    int idx = models.indexOf(current);
    if (idx < 0)
        idx = 0;
    bool ok = false;
    const QString chosen = QInputDialog::getItem(parent,
                                                 Tr::tr("选择模型"),
                                                 Tr::tr("共 %1 个模型（也可直接输入自定义名称）：")
                                                     .arg(models.size()),
                                                 models,
                                                 idx,
                                                 true,
                                                 &ok);
    if (ok && !chosen.trimmed().isEmpty())
        s.model.setVolatileValue(chosen.trimmed());
    reply->deleteLater();
}

} // namespace

ExternalConfig externalConfig()
{
    ExternalConfig cfg;
    const QString path = QDir::homePath() + QStringLiteral("/.config/qodecomplete/magpie.json");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return cfg;
    const QByteArray data = file.readAll();
    const QJsonDocument doc = QJsonDocument::fromJson(data);
    if (!doc.isObject()) {
        if (!data.trimmed().isEmpty())
            qWarning() << "QodeComplete: ignoring malformed overlay config:" << path;
        return cfg;
    }
    const QJsonObject obj = doc.object();
    cfg.baseUrl = obj.value("baseUrl").toString().trimmed();
    cfg.apiKey = obj.value("apiKey").toString().trimmed();
    cfg.model = obj.value("model").toString().trimmed();
    cfg.apiStyle = obj.value("apiStyle").toString().trimmed().toLower();
    cfg.active = !cfg.baseUrl.isEmpty() || !cfg.apiKey.isEmpty() || !cfg.model.isEmpty();
    return cfg;
}

Settings::Settings()
{
    setAutoApply(false);
    setDisplayName("QodeComplete");

    enabled.setSettingsKey(GROUP, KEY_ENABLED);
    enabled.setLabelText(Tr::tr("启用 QodeComplete 补全"));
    enabled.setDefaultValue(true);
    enabled.setToolTip(Tr::tr("关闭后插件不再发起任何补全请求，其余设置保留不变。"));

    apiStyle.setSettingsKey(GROUP, KEY_API_STYLE);
    apiStyle.setLabelText(Tr::tr("接口协议"));
    apiStyle.setDisplayStyle(Utils::SelectionAspect::DisplayStyle::ComboBox);
    apiStyle.addOption(Tr::tr("Chat Completions"));
    apiStyle.addOption(Tr::tr("Responses"));
    apiStyle.setDefaultValue(0);
    apiStyle.setToolTip(Tr::tr(
        "Chat Completions：POST {Base URL}/chat/completions，兼容 OpenAI、DeepSeek、通义千问、"
        "Moonshot、Ollama、LM Studio 等所有 OpenAI 兼容接口。\n"
        "Responses：POST {Base URL}/responses，使用 OpenAI 新版 Responses 接口。"));

    baseUrl.setSettingsKey(GROUP, KEY_BASE_URL);
    baseUrl.setLabelText(Tr::tr("Base URL"));
    baseUrl.setDisplayStyle(Utils::StringAspect::LineEditDisplay);
    baseUrl.setDefaultValue("https://api.openai.com/v1");
    baseUrl.setToolTip(Tr::tr(
        "接口根地址，不带末尾的 /chat/completions 或 /responses。\n"
        "示例：https://api.deepseek.com/v1、https://dashscope.aliyuncs.com/compatible-mode/v1、"
        "http://localhost:11434/v1"));

    apiKey.setSettingsKey(GROUP, KEY_API_KEY);
    apiKey.setLabelText(Tr::tr("API Key"));
    apiKey.setDisplayStyle(Utils::StringAspect::PasswordLineEditDisplay);
    apiKey.setDefaultValue("");
    apiKey.setToolTip(Tr::tr("以 Authorization: Bearer 方式发送；本地模型（如 Ollama）可留空。"));

    model.setSettingsKey(GROUP, KEY_MODEL);
    model.setLabelText(Tr::tr("模型名称"));
    model.setDisplayStyle(Utils::StringAspect::LineEditDisplay);
    model.setDefaultValue("gpt-4o-mini");
    model.setToolTip(Tr::tr("示例：gpt-4o-mini、deepseek-chat、qwen-plus、qwen2.5-coder:7b"));

    extraHeadersJson.setSettingsKey(GROUP, KEY_EXTRA_HEADERS);
    extraHeadersJson.setLabelText(Tr::tr("附加请求头 (JSON)"));
    extraHeadersJson.setDisplayStyle(Utils::StringAspect::LineEditDisplay);
    extraHeadersJson.setDefaultValue("{}");
    extraHeadersJson.setToolTip(Tr::tr(
        "可选。需要额外请求头的中转站可在此填写，例如：{\"X-Api-Version\": \"2024-06-01\"}"));

    testConnection.m_buttonText = Tr::tr("测试连接");
    testConnection.m_tooltip = Tr::tr("使用当前填写的配置发送一次小请求，检查 Key 和 Base URL 是否可用");
    testConnection.m_icon = QApplication::style()->standardIcon(QStyle::SP_CommandLink);
    connect(&testConnection, &ButtonAspect::clicked, this, [] {
        TestConnection::run(Core::ICore::dialogParent());
    });

    fetchModels.m_buttonText = Tr::tr("获取模型列表");
    fetchModels.m_tooltip = Tr::tr("从 {Base URL}/models 拉取可用模型，选中后自动填入\"模型名称\"");
    fetchModels.m_icon = QApplication::style()->standardIcon(QStyle::SP_BrowserReload);
    connect(&fetchModels, &ButtonAspect::clicked, this, [] {
        fetchModelList(Core::ICore::dialogParent());
    });

    triggerMode.setSettingsKey(GROUP, KEY_TRIGGER_MODE);
    triggerMode.setLabelText(Tr::tr("触发方式"));
    triggerMode.setDisplayStyle(Utils::SelectionAspect::DisplayStyle::ComboBox);
    triggerMode.addOption(Tr::tr("自动触发"));
    triggerMode.addOption(Tr::tr("仅手动触发"));
    triggerMode.setDefaultValue(0);

    triggerChars.setSettingsKey(GROUP, KEY_TRIGGER_CHARS);
    triggerChars.setLabelText(Tr::tr("自动触发：连续输入字符数"));
    triggerChars.setRange(1, 100);
    triggerChars.setDefaultValue(3);
    triggerChars.setToolTip(Tr::tr("连续输入达到该字符数后自动请求补全。"));

    requestDelayMs.setSettingsKey(GROUP, KEY_REQUEST_DELAY);
    requestDelayMs.setLabelText(Tr::tr("自动触发：停止输入后延迟 (ms)"));
    requestDelayMs.setRange(0, 10000);
    requestDelayMs.setDefaultValue(300);
    requestDelayMs.setToolTip(Tr::tr("等待一段时间没有新输入再发送请求，避免频繁请求。"));

    contextLinesBefore.setSettingsKey(GROUP, KEY_CONTEXT_BEFORE);
    contextLinesBefore.setLabelText(Tr::tr("上下文：光标前行数"));
    contextLinesBefore.setRange(0, 2000);
    contextLinesBefore.setDefaultValue(80);

    contextLinesAfter.setSettingsKey(GROUP, KEY_CONTEXT_AFTER);
    contextLinesAfter.setLabelText(Tr::tr("上下文：光标后行数"));
    contextLinesAfter.setRange(0, 1000);
    contextLinesAfter.setDefaultValue(20);

    timeoutSec.setSettingsKey(GROUP, KEY_TIMEOUT);
    timeoutSec.setLabelText(Tr::tr("请求超时 (秒)"));
    timeoutSec.setRange(15, 600);
    timeoutSec.setDefaultValue(60);
    timeoutSec.setToolTip(Tr::tr(
        "连接/读取空闲超时。流式输出时每收到一段数据就重新计时；思考型模型首段"
        "可能超过 10 秒，建议不低于 30 秒。"));

    maxOutputTokens.setSettingsKey(GROUP, KEY_MAX_TOKENS);
    maxOutputTokens.setLabelText(Tr::tr("最大输出 Token"));
    maxOutputTokens.setRange(16, 8192);
    maxOutputTokens.setDefaultValue(256);
    maxOutputTokens.setToolTip(Tr::tr(
        "补全通常很短，256 已足够。思考型模型（DeepSeek-V4 等）的思考内容也计入该额度，"
        "额度太小会只思考不出代码；此时插件会自动重试并关闭思考，也可在下方把“思考模式”"
        "设为“强制关闭”以获得最快响应。"));

    temperature.setSettingsKey(GROUP, KEY_TEMPERATURE);
    temperature.setLabelText(Tr::tr("Temperature"));
    temperature.setRange(0.0, 2.0);
    temperature.setSingleStep(0.1);
    temperature.setDefaultValue(0.2);
    temperature.setToolTip(Tr::tr("推理模型（o1/o3/gpt-5/gpt-6 系列）会自动忽略该参数。"));

    thinkingMode.setSettingsKey(GROUP, KEY_THINKING_MODE);
    thinkingMode.setLabelText(Tr::tr("思考模式（DeepSeek/GLM/Kimi 等）"));
    thinkingMode.setDisplayStyle(Utils::SelectionAspect::DisplayStyle::ComboBox);
    thinkingMode.addOption(Tr::tr("自动（思考为空时自动关闭并重试）"));
    thinkingMode.addOption(Tr::tr("强制关闭（最快，推荐补全场景）"));
    thinkingMode.setDefaultValue(1);
    thinkingMode.setToolTip(Tr::tr(
        "仅对支持 thinking 开关的模型（DeepSeek、GLM、Kimi、MiniMax、Qwen、Ling 等）生效，"
        "通过 {\"thinking\": {\"type\": \"disabled\"}} 关闭思考。关闭后补全从数秒降到约 1 秒，"
        "且不会再出现“只思考不输出”。OpenAI o 系列 / gpt-5 不受此项影响。"));

    reasoningEffort.setSettingsKey(GROUP, KEY_REASONING_EFFORT);
    reasoningEffort.setLabelText(Tr::tr("推理强度（仅 o1/o3/gpt-5 系列）"));
    reasoningEffort.setDisplayStyle(Utils::SelectionAspect::DisplayStyle::ComboBox);
    reasoningEffort.addOption(Tr::tr("默认（模型自行决定）"));
    reasoningEffort.addOption(Tr::tr("Minimal（最快，几乎不思考）"));
    reasoningEffort.addOption(Tr::tr("Low（快速）"));
    reasoningEffort.addOption(Tr::tr("Medium（均衡）"));
    reasoningEffort.addOption(Tr::tr("High（深度思考，慢）"));
    reasoningEffort.setDefaultValue(0);
    reasoningEffort.setToolTip(Tr::tr(
        "只对 o1/o3/o4/gpt-5/gpt-6 系列生效（发送 reasoning_effort）。补全场景建议 Minimal "
        "或 Low。DeepSeek-V4 等模型请用上方的“思考模式”。"));

    commentLineJump.setSettingsKey(GROUP, KEY_COMMENT_JUMP);
    commentLineJump.setLabelText(Tr::tr("注释行跳行补全"));
    commentLineJump.setDefaultValue(true);
    commentLineJump.setToolTip(Tr::tr(
        "光标停在只含注释的行末时，把补全写到下一行并在行号旁显示绿色对勾（点击或按 Tab 接受）。"));

    multiLineCompletion.setSettingsKey(GROUP, KEY_MULTI_LINE_COMPLETION);
    multiLineCompletion.setLabelText(Tr::tr("跨行补全（一次补多行灰字，Tab 全收）"));
    multiLineCompletion.setDefaultValue(false);
    multiLineCompletion.setToolTip(Tr::tr(
        "默认关闭：严格遵守系统提示词中的“只补当前行”规则。\n"
        "即使开启，也绝不删除你自定义提示词里的“只补当前行/禁止换行/模糊不输出”规则，并始终尊重 MaxOutputTokens；"
        "ui-> 组件名与本地头文件存在性校验始终强制开启，幻觉代码一律拦截。"));

    nextEditAuto.setSettingsKey(GROUP, KEY_NEXT_EDIT_AUTO);
    nextEditAuto.setLabelText(Tr::tr("自动预测下一处联动修改（NES）"));
    nextEditAuto.setDefaultValue(false);
    nextEditAuto.setToolTip(Tr::tr(
        "默认关闭，避免额外消耗 Token。\n"
        "无论是否开启此项，随时可以按 Alt+J 请求“下一处联动修改”：根据你最近的编辑历史，\n"
        "预测文件中其他需要跟着改的位置（改类名/函数名/参数后的关联行），自动跳过去显示灰字预览，\n"
        "按 Tab 接受并跳到下一处，Esc 取消。\n"
        "开启此项后，删除或修改已有代码并停顿约 1.2 秒也会自动发起预测（仅预测，不自动改代码）。"));

    fastCrossFile.setSettingsKey(GROUP, KEY_FAST_CROSS_FILE);
    fastCrossFile.setLabelText(Tr::tr("启用快速跨文件上下文（推荐）"));
    fastCrossFile.setDefaultValue(true);
    fastCrossFile.setToolTip(Tr::tr(
        "每次补全时自动附带精准的跨文件信息：同名 .ui 文件的全部控件名（ui->xxx，防止 AI 猜错组件名）、\n"
        "同名配对 .h/.cpp 的声明，以及与当前代码最相关的片段。\n"
        "完全在本地用缓存提取，不发起额外请求、不开启模型思考，因此几乎不增加延迟。"));

    fastCrossFileChars.setSettingsKey(GROUP, KEY_FAST_CROSS_CHARS);
    fastCrossFileChars.setLabelText(Tr::tr("快速跨文件：上下文总字符上限"));
    fastCrossFileChars.setRange(500, 30000);
    fastCrossFileChars.setDefaultValue(4500);
    fastCrossFileChars.setToolTip(Tr::tr(
        "跨文件上下文压缩后的总预算（字符数）。4500 约 1500 token，足以容纳几十上百个控件名和关键声明。"));

    deepFallback.setSettingsKey(GROUP, KEY_DEEP_FALLBACK);
    deepFallback.setLabelText(Tr::tr("深度回退：连续补全无变化后允许思考+检索"));
    deepFallback.setDefaultValue(false);
    deepFallback.setToolTip(Tr::tr(
        "默认关闭以保持极速补全。开启后，连续两次补全后代码行数未变化时，下一次请求允许模型思考，响应约 10 秒。"));

    deepContextFiles.setSettingsKey(GROUP, KEY_DEEP_FILES);
    deepContextFiles.setLabelText(Tr::tr("深度回退：最多参考文件数"));
    deepContextFiles.setRange(1, 20);
    deepContextFiles.setDefaultValue(5);

    deepContextChars.setSettingsKey(GROUP, KEY_DEEP_CHARS);
    deepContextChars.setLabelText(Tr::tr("深度回退：单文件字符上限"));
    deepContextChars.setRange(500, 30000);
    deepContextChars.setDefaultValue(4000);

    systemPrompt.setSettingsKey(GROUP, KEY_SYSTEM_PROMPT);
    systemPrompt.setLabelText(Tr::tr("系统提示词"));
    systemPrompt.setDisplayStyle(Utils::StringAspect::TextEditDisplay);
    crossFileContext.setSettingsKey(GROUP, KEY_CROSS_FILE_CONTEXT);
    crossFileContext.setLabelText(Tr::tr("行内补全附带已验证跨文件上下文（.ui/导出/引用）"));
    crossFileContext.setDefaultValue(true);
    crossFileContext.setToolTip(Tr::tr(
        "开启后，行内补全与 Alt+E 使用从真实项目解析的 .ui 组件清单、导出/成员签名和引用行号片段，"
        "替代简单的同目录片段猜测。关闭后行内退回“快速跨文件”片段；Alt+E 始终附带已验证上下文。"));

    strictSymbolValidation.setSettingsKey(GROUP, KEY_STRICT_SYMBOLS);
    strictSymbolValidation.setLabelText(Tr::tr("严格拦截不存在的组件与引用"));
    strictSymbolValidation.setDefaultValue(true);
    strictSymbolValidation.setToolTip(Tr::tr(
        "拦截模型编造的 ui-> 组件名、项目中不存在的本地引号头文件和 &项目类::不存在成员。"
        "行内补全被拦截时不显示幽灵文本，只提示缺少什么上下文；Alt+E 还会核对删除/替换的精确原文和跨文件残留引用。"));

    systemPrompt.setDefaultValue(defaultSystemPrompt());

    resetPrompt.m_buttonText = Tr::tr("恢复推荐提示词");
    resetPrompt.m_tooltip = Tr::tr("把上方普通行内补全提示词恢复为插件推荐版本（点击设置页“确定”保存后生效，不会自动改写 INI）");
    resetPrompt.m_icon = QApplication::style()->standardIcon(QStyle::SP_BrowserReload);
    connect(&resetPrompt, &ButtonAspect::clicked, this, [this] {
        systemPrompt.setVolatileValue(recommendedInlineSystemPrompt());
    });

    aboutText.setText(Tr::tr("QodeComplete 是基于 QodeAssist（作者 Petr Mironychev，https://github.com/Palm1r/QodeAssist）"
                                "修改开发的 Qt Creator 21 代码补全插件，遵循 GPL-3.0 许可证。"));

    setLayouter([this] {
        using namespace Layouting;

        auto sectionNote = [](const QString &text) {
            auto *label = new QLabel(text);
            QFont font = label->font();
            font.setItalic(true);
            font.setPointSizeF(font.pointSizeF() - 1);
            label->setFont(font);
            label->setWordWrap(true);
            label->setStyleSheet("color: palette(mid);");
            return label;
        };

        auto horizontalRule = [] {
            auto *line = new QFrame;
            line->setFrameShape(QFrame::HLine);
            line->setFrameShadow(QFrame::Sunken);
            return line;
        };

        return Column {
            // Master switch sits above every group so it reads as the one
            // control that overrides everything below it, not just another
            // row inside "API 连接".
            Row { enabled, st },
            Space(8),
            Group {
                title(Tr::tr("供应商")),
                Column {
                    sectionNote(Tr::tr("保存多套供应商配置，一键切换 URL、Key、模型与相关参数。原有配置已自动作为首个供应商。")),
                    [this] {
                        auto *grid = new ProviderGridWidget(*this);
                        m_providerGrid = grid;
                        return grid;
                    }
                }
            },
            Group {
                title(Tr::tr("API 连接")),
                Column {
                    sectionNote(Tr::tr("配置一次即可，之后一般不需要再改。")),
                    Form {
                        apiStyle, br,
                        baseUrl, br,
                        apiKey, br,
                        model, br,
                        Row { fetchModels, st }, br,
                        extraHeadersJson, br,
                        Row { testConnection, st }
                    }
                }
            },
            Group {
                title(Tr::tr("触发与上下文")),
                Column {
                    sectionNote(Tr::tr("控制补全何时发起、取多少上下文，影响响应速度。")),
                    Form {
                        triggerMode, br,
                        triggerChars, br,
                        requestDelayMs, br,
                        contextLinesBefore, br,
                        contextLinesAfter, br,
                        timeoutSec, br,
                        commentLineJump, br,
                        multiLineCompletion, br,
                        nextEditAuto, br,
                        fastCrossFile, br,
                        fastCrossFileChars, br,
                        crossFileContext, br,
                        strictSymbolValidation, br,
                        deepFallback, br,
                        deepContextFiles, br,
                        deepContextChars
                    }
                }
            },
            Group {
                title(Tr::tr("生成参数")),
                Column {
                    sectionNote(Tr::tr("控制模型输出的长度与风格，推理模型另有专属选项。")),
                    Form {
                        maxOutputTokens, br,
                        temperature, br,
                        thinkingMode, br,
                        reasoningEffort
                    }
                }
            },
            Group {
                title(Tr::tr("系统提示词")),
                Column {
                    sectionNote(Tr::tr("仅用于普通行内补全；代码会自动追加符号真实性规则。Alt+E 编辑使用独立的结构化提示词，不受“只补当前行”限制。")),
                    Row { resetPrompt, st },
                    systemPrompt
                }
            },
            Space(12),
            horizontalRule(),
            Space(6),
            aboutText,
            st
        };
    });

    readSettings();
    loadProviderStoreFromDisk();
}

Settings::~Settings() = default;

void Settings::loadProviderStoreFromDisk()
{
    const QByteArray json = Utils::userSettings().value(QLatin1String(KEY_PROVIDER_STORE)).toByteArray();
    const QVariantMap legacy = readLegacyFieldsFromIniKeys(
        [](const QString &k) { return Utils::userSettings().value(k); });
    m_providerStore.migrateAndLoad(json, legacy);
    // Persist the migration result right away so slot 0 survives restarts and
    // subsequent launches never re-import a deleted initial profile.
    persistProviderStoreNow();
}

void Settings::persistProviderStoreNow() const
{
    Utils::userSettings().setValue(QLatin1String(KEY_PROVIDER_STORE), m_providerStore.toJson());
    m_providerStoreDirty = false;
}

void Settings::writeProviderAspectsNow()
{
    Utils::userSettings().setValueWithDefault(QStringLiteral("QodeComplete/ApiStyle"), apiStyle.value(),
                                              apiStyle.defaultValue());
    Utils::userSettings().setValueWithDefault(QStringLiteral("QodeComplete/BaseUrl"), baseUrl.value(),
                                              baseUrl.defaultValue());
    Utils::userSettings().setValueWithDefault(QStringLiteral("QodeComplete/ApiKey"), apiKey.value(),
                                              apiKey.defaultValue());
    Utils::userSettings().setValueWithDefault(QStringLiteral("QodeComplete/Model"), model.value(),
                                              model.defaultValue());
    Utils::userSettings().setValueWithDefault(QStringLiteral("QodeComplete/ExtraHeaders"),
                                              extraHeadersJson.value(),
                                              extraHeadersJson.defaultValue());
    Utils::userSettings().setValueWithDefault(QStringLiteral("QodeComplete/ThinkingMode"),
                                              thinkingMode.value(), thinkingMode.defaultValue());
    Utils::userSettings().setValueWithDefault(QStringLiteral("QodeComplete/ReasoningEffort"),
                                              reasoningEffort.value(), reasoningEffort.defaultValue());
}

void Settings::applyProfileToCurrentSettings(const ProviderProfile &p, bool persistImmediately)
{
    apiStyle.setValue(qBound(0, p.apiStyle, 1));
    baseUrl.setValue(p.baseUrl);
    apiKey.setValue(p.apiKey);
    model.setValue(p.model);
    extraHeadersJson.setValue(p.extraHeadersJson.isEmpty() ? QStringLiteral("{}") : p.extraHeadersJson);
    thinkingMode.setValue(qBound(0, p.thinkingMode, 1));
    reasoningEffort.setValue(qBound(0, p.reasoningEffort, 4));

    m_providerStore.setActiveId(p.id);
    m_providerStoreDirty = true;

    if (persistImmediately) {
        writeProviderAspectsNow();
        persistProviderStoreNow();
        if (m_providerGrid)
            m_providerGrid->refreshAll();
        Utils::checkSettingsDirty();
    }
}

void Settings::markProviderStoreDirty()
{
    m_providerStoreDirty = true;
    Utils::markSettingsDirty();
}

void Settings::refreshProviderUiAfterStoreChange()
{
    if (m_providerGrid)
        m_providerGrid->refreshAll();
}

QString Settings::selectedProviderId() const
{
    return m_providerGrid ? m_providerGrid->selectedProfileId() : m_providerStore.activeId();
}

bool Settings::isDirty() const
{
    if (AspectContainer::isDirty() || m_providerStoreDirty)
        return true;
    return m_providerGrid && m_providerGrid->hasPendingSelectionChange();
}

void Settings::apply()
{
    // One-shot switch when user selected a tile and then clicked the settings
    // window's bottom Apply / OK button (instead of the inline button).
    if (m_providerGrid && m_providerGrid->hasPendingSelectionChange()) {
        const ProviderProfile *p = m_providerStore.profileById(m_providerGrid->selectedProfileId());
        if (p)
            applyProfileToCurrentSettings(*p, false);
    }
    AspectContainer::apply();
    AspectContainer::writeSettings();
    persistProviderStoreNow();
    if (m_providerGrid)
        m_providerGrid->refreshAll();
    Utils::checkSettingsDirty();
}

void Settings::cancel()
{
    AspectContainer::cancel();
    // Discard unsaved store changes (profiles already applied via "应用选中供应商"
    // are already on disk, so reloading from disk is always the ground truth).
    const QByteArray json = Utils::userSettings().value(QLatin1String(KEY_PROVIDER_STORE)).toByteArray();
    if (!json.trimmed().isEmpty())
        m_providerStore.fromJson(json);
    m_providerStoreDirty = false;
    if (m_providerGrid) {
        m_providerGrid->setSelectedProfileId(m_providerStore.activeId());
        m_providerGrid->refreshAll();
    }
    Utils::checkSettingsDirty();
}

void Settings::writeSettings() const
{
    AspectContainer::writeSettings();
    persistProviderStoreNow();
}

Settings &settings()
{
    static Settings instance;
    return instance;
}

ApiStyle Settings::apiStyleValue() const
{
    return apiStyle.stringValue() == QLatin1String(STYLE_RESPONSES) ? ApiStyle::Responses
                                                                     : ApiStyle::ChatCompletions;
}

QString Settings::effectiveBaseUrl() const
{
    const ExternalConfig ext = externalConfig();
    return ext.baseUrl.isEmpty() ? baseUrl().trimmed() : ext.baseUrl;
}

QString Settings::effectiveApiKey() const
{
    const ExternalConfig ext = externalConfig();
    return ext.apiKey.isEmpty() ? apiKey().trimmed() : ext.apiKey;
}

QString Settings::effectiveModel() const
{
    const ExternalConfig ext = externalConfig();
    return ext.model.isEmpty() ? model().trimmed() : ext.model;
}

ApiStyle Settings::effectiveApiStyleValue() const
{
    const ExternalConfig ext = externalConfig();
    if (ext.apiStyle == QLatin1String("responses"))
        return ApiStyle::Responses;
    if (ext.apiStyle == QLatin1String("chat"))
        return ApiStyle::ChatCompletions;
    return apiStyleValue();
}

QString Settings::endpointUrl() const
{
    QString url = effectiveBaseUrl();
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);

    // The user may paste the full endpoint directly.
    if (url.endsWith("/chat/completions") || url.endsWith("/responses"))
        return url;

    return url + (effectiveApiStyleValue() == ApiStyle::Responses ? "/responses"
                                                                  : "/chat/completions");
}

QHash<QString, QString> Settings::extraHeaders() const
{
    return parseExtraHeaders(extraHeadersJson());
}

bool Settings::isReasoningModel() const
{
    return isReasoningName(effectiveModel());
}

bool Settings::thinkingDisabled() const
{
    // Stored as an index, never compare translated option text.
    return thinkingMode() == 1;
}

bool Settings::canDisableThinking() const
{
    return canDisableThinkingName(effectiveModel());
}

QString Settings::reasoningEffortValue() const
{
    switch (reasoningEffort()) {
    case 1: return QStringLiteral("minimal");
    case 2: return QStringLiteral("low");
    case 3: return QStringLiteral("medium");
    case 4: return QStringLiteral("high");
    default: return {};
    }
}

void TestConnection::run(QWidget *parent)
{
    Settings &s = settings();
    // Read the values currently shown in the GUI, even if not applied yet.
    // With the Magpie overlay active, test what a completion will really use.
    const ExternalConfig ext = externalConfig();
    const bool responses = ext.apiStyle.isEmpty() ? (s.apiStyle.volatileValue() == 1)
                                                  : (ext.apiStyle == QLatin1String("responses"));
    const QString modelName = ext.model.isEmpty() ? s.model.volatileValue().trimmed() : ext.model;
    const QString base = ext.baseUrl.isEmpty() ? s.baseUrl.volatileValue() : ext.baseUrl;
    const QString url = normalizedBaseUrl(base)
                        + (responses ? "/responses" : "/chat/completions");
    QNetworkRequest request{QUrl(url)};
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    const QString key = (ext.apiKey.isEmpty() ? s.apiKey.volatileValue() : ext.apiKey).trimmed();
    if (!key.isEmpty())
        request.setRawHeader("Authorization", "Bearer " + key.toUtf8());
    const auto headers = parseExtraHeaders(s.extraHeadersJson.volatileValue());
    for (auto it = headers.constBegin(); it != headers.constEnd(); ++it)
        request.setRawHeader(it.key().toUtf8(), it.value().toUtf8());

    QJsonObject body;
    body["model"] = modelName;
    body["messages"] = QJsonArray{QJsonObject{{"role", "user"}, {"content", "Say OK"}}};
    // Some relays (e.g. Codex-style gateways) only accept streaming requests.
    body["stream"] = true;
    if (isReasoningName(modelName)) {
        body["max_completion_tokens"] = 64;
    } else {
        body["max_tokens"] = 64;
        // A thinking model with a 64-token cap only thinks and returns empty content.
        // Disable thinking for the probe when the user asked for that, so the test
        // reports a real failure instead of a misleading success.
        if (s.thinkingMode.volatileValue() == 1 && canDisableThinkingName(modelName))
            body["thinking"] = QJsonObject{{"type", "disabled"}};
    }
    if (responses) {
        QJsonObject responsesBody;
        responsesBody["model"] = modelName;
        responsesBody["input"] = "Say OK";
        responsesBody["max_output_tokens"] = 64;
        responsesBody["stream"] = true;
        responsesBody["store"] = false;
        body = responsesBody;
    }
    // requests are intentionally small so that the test costs almost nothing
    QNetworkAccessManager nam;
    QNetworkReply *reply = nam.post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));

    QEventLoop loop;
    QTimer::singleShot(20000, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    if (!reply->isFinished())
        reply->abort(); // timed out: report as failure instead of a false success

    if (reply->error() == QNetworkReply::NoError) {
        QMessageBox::information(parent,
                                 Tr::tr("QodeComplete"),
                                 Tr::tr("连接成功：\n%1\n\n模型 %2 已响应。")
                                     .arg(url, modelName));
    } else {
        const QByteArray data = reply->readAll();
        QString detail;
        const QJsonDocument doc = QJsonDocument::fromJson(data);
        if (doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (obj.contains("error")) {
                const QJsonValue err = obj.value("error");
                detail = err.isObject() ? err.toObject().value("message").toString()
                                        : err.toString();
            } else if (obj.contains("message")) {
                detail = obj.value("message").toString();
            }
        }
        if (detail.isEmpty())
            detail = QString::fromUtf8(data.left(300));

        QMessageBox::warning(
            parent,
            Tr::tr("QodeComplete"),
            Tr::tr("连接失败：\n%1\n\nHTTP %2\n%3\n%4")
                .arg(url)
                .arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt())
                .arg(reply->errorString(), detail));
    }
    reply->deleteLater();
}

namespace {

class SettingsPage : public Core::IOptionsPage
{
public:
    SettingsPage()
    {
        setId("QodeComplete.Settings");
        setDisplayName("QodeComplete");
        setCategory("QodeComplete");
        setSettingsProvider([] { return &settings(); });
    }
};

const SettingsPage settingsPage;

} // namespace

} // namespace QodeComplete
