// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "providerprofiles.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUrl>
#include <QUuid>
#include <QVariant>
#include <algorithm>

namespace QodeComplete {

namespace {

int parseApiStyle(const QVariant &v)
{
    if (!v.isValid() || v.isNull())
        return 0;
    const QString s = v.toString().trimmed();
    if (s.compare(QLatin1String("Responses"), Qt::CaseInsensitive) == 0)
        return 1;
    if (s.compare(QLatin1String("Chat Completions"), Qt::CaseInsensitive) == 0)
        return 0;
    bool ok = false;
    const int n = v.toInt(&ok);
    return (ok && n == 1) ? 1 : 0;
}

int parseIntInRange(const QVariant &v, int fallback, int minV, int maxV)
{
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const int n = v.toInt(&ok);
    if (!ok || n < minV || n > maxV)
        return fallback;
    return n;
}

QString normalizeBaseUrl(QString url)
{
    url = url.trimmed();
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);
    return url;
}

QVariantMap fieldsFromRawIni(const QVariantMap &raw)
{
    QVariantMap out;
    out.insert(QStringLiteral("apiStyle"), parseApiStyle(raw.value(QStringLiteral("ApiStyle"))));
    out.insert(QStringLiteral("baseUrl"), raw.value(QStringLiteral("BaseUrl")).toString().trimmed());
    out.insert(QStringLiteral("apiKey"), raw.value(QStringLiteral("ApiKey")).toString());
    out.insert(QStringLiteral("model"), raw.value(QStringLiteral("Model")).toString().trimmed());
    const QString headers = raw.value(QStringLiteral("ExtraHeaders")).toString().trimmed();
    out.insert(QStringLiteral("extraHeadersJson"), headers.isEmpty() ? QStringLiteral("{}") : headers);
    out.insert(QStringLiteral("thinkingMode"),
               parseIntInRange(raw.value(QStringLiteral("ThinkingMode")), 1, 0, 1));
    out.insert(QStringLiteral("reasoningEffort"),
               parseIntInRange(raw.value(QStringLiteral("ReasoningEffort")), 0, 0, 4));
    return out;
}

} // namespace

QStringList ProviderProfile::missingRequiredFields() const
{
    QStringList missing;
    if (name.trimmed().isEmpty())
        missing.append(QStringLiteral("供应商名称"));
    if (baseUrl.trimmed().isEmpty())
        missing.append(QStringLiteral("Base URL"));
    else if (!baseUrl.trimmed().contains(QLatin1String("://")))
        missing.append(QStringLiteral("Base URL（需包含 http:// 或 https://）"));
    if (model.trimmed().isEmpty())
        missing.append(QStringLiteral("模型名称"));
    const QString headers = extraHeadersJson.trimmed();
    if (!headers.isEmpty() && headers != QLatin1String("{}")) {
        const QJsonDocument doc = QJsonDocument::fromJson(headers.toUtf8());
        if (!doc.isObject())
            missing.append(QStringLiteral("附加请求头（必须是 JSON 对象，如 {}）"));
    }
    return missing;
}

bool ProviderProfile::operator==(const ProviderProfile &other) const
{
    return id == other.id && name == other.name && apiStyle == other.apiStyle
           && baseUrl == other.baseUrl && apiKey == other.apiKey && model == other.model
           && extraHeadersJson == other.extraHeadersJson && thinkingMode == other.thinkingMode
           && reasoningEffort == other.reasoningEffort;
}

void ProviderProfilesStore::slotToGridPos(int slotIndex, int *row, int *col)
{
    const int safe = qMax(0, slotIndex);
    if (col)
        *col = safe / kRows;
    if (row)
        *row = (kRows - 1) - (safe % kRows);
}

int ProviderProfilesStore::slotAtGridPos(int row, int col)
{
    if (row < 0 || row >= kRows || col < 0)
        return -1;
    return col * kRows + (kRows - 1 - row);
}

void ProviderProfilesStore::setActiveId(const QString &id)
{
    m_activeId = (indexOfId(id) >= 0) ? id : QString();
}

int ProviderProfilesStore::indexOfId(const QString &id) const
{
    if (id.isEmpty())
        return -1;
    for (int i = 0; i < m_profiles.size(); ++i) {
        if (m_profiles.at(i).id == id)
            return i;
    }
    return -1;
}

const ProviderProfile *ProviderProfilesStore::profileById(const QString &id) const
{
    const int idx = indexOfId(id);
    return idx >= 0 ? &m_profiles.at(idx) : nullptr;
}

int ProviderProfilesStore::indexAtSlot(int slotIndex) const
{
    const QString id = idAtSlot(slotIndex);
    return indexOfId(id);
}

QString ProviderProfilesStore::idAtSlot(int slotIndex) const
{
    if (slotIndex < 0 || slotIndex >= m_slots.size())
        return QString();
    return m_slots.at(slotIndex);
}

int ProviderProfilesStore::slotForId(const QString &id) const
{
    if (id.isEmpty())
        return -1;
    return m_slots.indexOf(id);
}

int ProviderProfilesStore::firstFreeSlot() const
{
    for (int s = 0; s < m_slots.size(); ++s) {
        if (m_slots.at(s).isEmpty() || indexOfId(m_slots.at(s)) < 0)
            return s;
    }
    return m_slots.size();
}

int ProviderProfilesStore::gridColumnCount() const
{
    const int minSlots = kMinColumns * kRows;
    // Always show at least one "+" slot beyond the highest occupied slot.
    int highestNeeded = qMax(m_slots.size(), firstFreeSlot() + 1);
    highestNeeded = qMax(highestNeeded, minSlots);
    int maxCol = kMinColumns - 1;
    for (int s = 0; s < highestNeeded; ++s) {
        int r = 0, c = 0;
        slotToGridPos(s, &r, &c);
        maxCol = qMax(maxCol, c);
    }
    return maxCol + 1;
}

bool ProviderProfilesStore::migrateAndLoad(const QByteArray &json, const QVariantMap &legacyFields)
{
    bool migrated = false;
    if (!json.trimmed().isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(json);
        if (doc.isObject())
            migrated = doc.object().value(QStringLiteral("legacyMigrated")).toBool(false);
        QString err;
        if (!fromJson(json, &err)) {
            qWarning("QodeComplete: ignoring invalid provider profiles store: %s", qPrintable(err));
            m_profiles.clear();
            m_slots.clear();
            m_activeId.clear();
        }
    }

    if (!migrated) {
        ProviderProfile p;
        p.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QString suggested = legacyFields.value(QStringLiteral("suggestedName")).toString().trimmed();
        p.name = suggested.isEmpty() ? QStringLiteral("默认供应商") : suggested;
        p.apiStyle = parseIntInRange(legacyFields.value(QStringLiteral("apiStyle")), 0, 0, 1);
        const QString legacyUrl = legacyFields.value(QStringLiteral("baseUrl")).toString().trimmed();
        if (!legacyUrl.isEmpty())
            p.baseUrl = normalizeBaseUrl(legacyUrl);
        p.apiKey = legacyFields.value(QStringLiteral("apiKey")).toString();
        const QString legacyModel = legacyFields.value(QStringLiteral("model")).toString().trimmed();
        if (!legacyModel.isEmpty())
            p.model = legacyModel;
        const QString legacyHeaders = legacyFields.value(QStringLiteral("extraHeadersJson")).toString().trimmed();
        if (!legacyHeaders.isEmpty())
            p.extraHeadersJson = legacyHeaders;
        p.thinkingMode = parseIntInRange(legacyFields.value(QStringLiteral("thinkingMode")), 1, 0, 1);
        p.reasoningEffort = parseIntInRange(legacyFields.value(QStringLiteral("reasoningEffort")), 0, 0, 4);

        m_profiles.append(p);
        m_slots.clear();
        m_slots.append(p.id); // slot 0 = bottom-left of the 3x3 grid
        m_activeId = p.id;    // existing configuration is the currently effective one
    }
    return true;
}

QString ProviderProfilesStore::upsertProfile(const ProviderProfile &profile, int preferredSlot)
{
    ProviderProfile copy = profile;
    copy.name = copy.name.trimmed();
    copy.baseUrl = normalizeBaseUrl(copy.baseUrl);
    copy.model = copy.model.trimmed();
    if (copy.extraHeadersJson.trimmed().isEmpty())
        copy.extraHeadersJson = QStringLiteral("{}");
    if (copy.id.isEmpty())
        copy.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    if (!copy.missingRequiredFields().isEmpty())
        return QString();

    for (int i = 0; i < m_profiles.size(); ++i) {
        if (m_profiles.at(i).id == copy.id) {
            // Editing an existing profile: keep its id and its exact grid slot.
            m_profiles[i] = copy;
            if (m_slots.indexOf(copy.id) < 0) {
                int s = firstFreeSlot();
                if (s == m_slots.size())
                    m_slots.append(copy.id);
                else
                    m_slots[s] = copy.id;
            }
            return copy.id;
        }
    }

    m_profiles.append(copy);
    int targetSlot = -1;
    if (preferredSlot >= 0 && preferredSlot <= m_slots.size()
        && (preferredSlot == m_slots.size() || m_slots.at(preferredSlot).isEmpty())) {
        targetSlot = preferredSlot;
    } else {
        targetSlot = firstFreeSlot();
    }
    if (targetSlot == m_slots.size())
        m_slots.append(copy.id);
    else
        m_slots[targetSlot] = copy.id;
    return copy.id;
}

bool ProviderProfilesStore::removeProfileByIndex(int index, ProviderProfile *removedOut)
{
    if (index < 0 || index >= m_profiles.size())
        return false;
    if (removedOut)
        *removedOut = m_profiles.at(index);

    const QString removedId = m_profiles.at(index).id;
    // Clear its slot without shifting any other tile; trailing blanks are trimmed
    // so gridColumnCount shrinks cleanly when empty columns appear on the right.
    for (int s = 0; s < m_slots.size(); ++s) {
        if (m_slots.at(s) == removedId)
            m_slots[s].clear();
    }
    while (!m_slots.isEmpty() && m_slots.last().isEmpty())
        m_slots.removeLast();

    m_profiles.removeAt(index);
    if (m_activeId == removedId)
        m_activeId.clear();
    return true;
}

QByteArray ProviderProfilesStore::toJson() const
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("legacyMigrated"), true);
    root.insert(QStringLiteral("activeId"), m_activeId);

    QJsonArray slotArr;
    for (const QString &id : m_slots)
        slotArr.append(indexOfId(id) >= 0 ? id : QString());
    root.insert(QStringLiteral("slots"), slotArr);

    QJsonArray arr;
    for (const ProviderProfile &p : m_profiles) {
        QJsonObject o;
        o.insert(QStringLiteral("id"), p.id);
        o.insert(QStringLiteral("name"), p.name);
        o.insert(QStringLiteral("apiStyle"), p.apiStyle);
        o.insert(QStringLiteral("baseUrl"), p.baseUrl);
        o.insert(QStringLiteral("apiKey"), p.apiKey);
        o.insert(QStringLiteral("model"), p.model);
        o.insert(QStringLiteral("extraHeadersJson"), p.extraHeadersJson);
        o.insert(QStringLiteral("thinkingMode"), p.thinkingMode);
        o.insert(QStringLiteral("reasoningEffort"), p.reasoningEffort);
        arr.append(o);
    }
    root.insert(QStringLiteral("providers"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

bool ProviderProfilesStore::fromJson(const QByteArray &json, QString *error)
{
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject()) {
        if (error)
            *error = QStringLiteral("provider store JSON root is not an object");
        return false;
    }
    const QJsonObject root = doc.object();
    QList<ProviderProfile> parsed;
    QSet<QString> seenIds;
    const QJsonArray arr = root.value(QStringLiteral("providers")).toArray();
    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        const QJsonObject o = v.toObject();
        ProviderProfile p;
        p.id = o.value(QStringLiteral("id")).toString().trimmed();
        if (p.id.isEmpty() || seenIds.contains(p.id))
            p.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        seenIds.insert(p.id);
        p.name = o.value(QStringLiteral("name")).toString().trimmed();
        if (p.name.isEmpty())
            p.name = QStringLiteral("未命名供应商");
        p.apiStyle = parseIntInRange(o.value(QStringLiteral("apiStyle")), 0, 0, 1);
        p.baseUrl = o.value(QStringLiteral("baseUrl")).toString(QStringLiteral("https://api.openai.com/v1"));
        p.apiKey = o.value(QStringLiteral("apiKey")).toString();
        p.model = o.value(QStringLiteral("model")).toString(QStringLiteral("gpt-4o-mini"));
        p.extraHeadersJson = o.value(QStringLiteral("extraHeadersJson")).toString(QStringLiteral("{}"));
        p.thinkingMode = parseIntInRange(o.value(QStringLiteral("thinkingMode")), 1, 0, 1);
        p.reasoningEffort = parseIntInRange(o.value(QStringLiteral("reasoningEffort")), 0, 0, 4);
        parsed.append(p);
    }

    QList<QString> slotIds;
    QSet<QString> placedIds;
    const QJsonArray slotArr = root.value(QStringLiteral("slots")).toArray();
    for (const QJsonValue &v : slotArr) {
        const QString id = v.toString();
        if (!id.isEmpty() && !placedIds.contains(id)
            && std::any_of(parsed.cbegin(), parsed.cend(), [&](const ProviderProfile &p) { return p.id == id; })) {
            slotIds.append(id);
            placedIds.insert(id);
        } else {
            slotIds.append(QString());
        }
    }
    // Place any profile omitted from `slotIds` into the smallest free slot.
    for (const ProviderProfile &p : parsed) {
        if (placedIds.contains(p.id))
            continue;
        int freeS = 0;
        while (freeS < slotIds.size() && !slotIds.at(freeS).isEmpty())
            ++freeS;
        if (freeS == slotIds.size())
            slotIds.append(p.id);
        else
            slotIds[freeS] = p.id;
    }
    while (!slotIds.isEmpty() && slotIds.last().isEmpty())
        slotIds.removeLast();

    m_profiles = parsed;
    m_slots = slotIds;
    const QString activeId = root.value(QStringLiteral("activeId")).toString();
    setActiveId(activeId);
    return true;
}

QVariantMap ProviderProfilesStore::legacyFieldNames()
{
    return {
        {QStringLiteral("ApiStyle"), QStringLiteral("QodeComplete/ApiStyle")},
        {QStringLiteral("BaseUrl"), QStringLiteral("QodeComplete/BaseUrl")},
        {QStringLiteral("ApiKey"), QStringLiteral("QodeComplete/ApiKey")},
        {QStringLiteral("Model"), QStringLiteral("QodeComplete/Model")},
        {QStringLiteral("ExtraHeaders"), QStringLiteral("QodeComplete/ExtraHeaders")},
        {QStringLiteral("ThinkingMode"), QStringLiteral("QodeComplete/ThinkingMode")},
        {QStringLiteral("ReasoningEffort"), QStringLiteral("QodeComplete/ReasoningEffort")},
    };
}

QVariantMap readLegacyFieldsFromIniKeys(const std::function<QVariant(const QString &)> &valueGetter)
{
    QVariantMap raw;
    const QVariantMap keys = ProviderProfilesStore::legacyFieldNames();
    for (auto it = keys.constBegin(); it != keys.constEnd(); ++it)
        raw.insert(it.key(), valueGetter(it.value().toString()));

    QVariantMap out = fieldsFromRawIni(raw);
    const QString host = QUrl(raw.value(QStringLiteral("BaseUrl")).toString()).host();
    out.insert(QStringLiteral("suggestedName"),
               host.isEmpty() ? QStringLiteral("默认供应商") : host);
    return out;
}

QVariantMap readLegacyFieldsFromVolatileValues(
    const std::function<QVariant(const char *)> &valueGetter)
{
    QVariantMap raw;
    raw.insert(QStringLiteral("ApiStyle"), valueGetter("ApiStyle"));
    raw.insert(QStringLiteral("BaseUrl"), valueGetter("BaseUrl"));
    raw.insert(QStringLiteral("ApiKey"), valueGetter("ApiKey"));
    raw.insert(QStringLiteral("Model"), valueGetter("Model"));
    raw.insert(QStringLiteral("ExtraHeaders"), valueGetter("ExtraHeaders"));
    raw.insert(QStringLiteral("ThinkingMode"), valueGetter("ThinkingMode"));
    raw.insert(QStringLiteral("ReasoningEffort"), valueGetter("ReasoningEffort"));
    QVariantMap out = fieldsFromRawIni(raw);
    out.insert(QStringLiteral("suggestedName"), QString());
    return out;
}

} // namespace QodeComplete
