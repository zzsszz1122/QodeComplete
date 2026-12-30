// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <functional>

namespace QodeComplete {

// Self-contained provider connection profile. Mirrors the connection and
// provider-dependent generation fields of QodeComplete's settings page.
// Enum fields store aspect option indices (0/1/2...), never translated labels.
struct ProviderProfile
{
    QString id;
    QString name;
    int apiStyle = 0; // 0 = Chat Completions, 1 = Responses (aspect index)
    QString baseUrl = QStringLiteral("https://api.openai.com/v1");
    QString apiKey;
    QString model = QStringLiteral("gpt-4o-mini");
    QString extraHeadersJson = QStringLiteral("{}");
    int thinkingMode = 1;    // aspect index: 0 = auto, 1 = disabled
    int reasoningEffort = 0; // aspect index: 0..4

    bool isValid() const { return !id.isEmpty(); }
    QStringList missingRequiredFields() const;

    bool operator==(const ProviderProfile &other) const;
    bool operator!=(const ProviderProfile &other) const { return !(*this == other); }
};

// Pure-QtCore store for provider profiles, fixed slot positions and the
// currently effective provider id. Independent of QWidget and Qt Creator so
// it runs directly inside the Qt6::Core/Qt6::Test CI unit tests.
//
// Fixed slot coordinates (never shift existing tiles when slots fill or expand):
//   slot 0 -> grid (row 2, col 0)  = bottom-left of the initial 3x3 grid
//   slot 1 -> grid (row 1, col 0)  = middle-left
//   slot 2 -> grid (row 0, col 0)  = top-left
//   slot 3 -> grid (row 2, col 1)  = bottom of column 1
//   ... column-major bottom-to-top, columns left-to-right. Grid always has
//   3 rows and grows columns to the right (minimum 3 columns = 9 cells).
class ProviderProfilesStore
{
public:
    static constexpr int kRows = 3;
    static constexpr int kMinColumns = 3;

    static void slotToGridPos(int slotIndex, int *row, int *col);
    static int slotAtGridPos(int row, int col);

    const QList<ProviderProfile> &profiles() const { return m_profiles; }

    QString activeId() const { return m_activeId; }
    void setActiveId(const QString &id); // invalid/empty id clears active marker
    int activeIndex() const { return indexOfId(m_activeId); }

    int indexOfId(const QString &id) const;
    const ProviderProfile *profileById(const QString &id) const;
    int indexAtSlot(int slotIndex) const; // profile index or -1 if empty/out-of-range
    QString idAtSlot(int slotIndex) const;
    int slotCount() const { return m_slots.size(); }
    int slotForId(const QString &id) const;
    int firstFreeSlot() const; // smallest non-negative slot index with no profile
    int gridColumnCount() const; // >= 3 and covers all slots + primary "+"

    // Loads persisted JSON. On first run after upgrading (legacyMigrated absent),
    // seeds slot 0 with the existing single-provider configuration and marks it
    // active so pre-upgrade behaviour is preserved unchanged.
    bool migrateAndLoad(const QByteArray &json, const QVariantMap &legacyFields);
    // Returns the persisted profile id (generated when input id is empty),
    // or an empty string when validation fails. Never relies on caller's id field.
    QString upsertProfile(const ProviderProfile &profile, int preferredSlot = -1);
    bool removeProfileByIndex(int index, ProviderProfile *removedOut = nullptr);

    QByteArray toJson() const;
    bool fromJson(const QByteArray &json, QString *error = nullptr);

    static QVariantMap legacyFieldNames();

private:
    QList<ProviderProfile> m_profiles;
    QList<QString> m_slots; // parallel id list by slot index; "" = empty slot
    QString m_activeId;     // currently effective profile id; "" = none/manual
};

QVariantMap readLegacyFieldsFromIniKeys(const std::function<QVariant(const QString &)> &valueGetter);
QVariantMap readLegacyFieldsFromVolatileValues(
    const std::function<QVariant(const char *)> &valueGetter);

} // namespace QodeComplete
