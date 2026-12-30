// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "providerprofiles.h"

#include <QDialog>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace QodeComplete {

class Settings;

// Modal dialog for creating or editing one provider profile. Independent of
// the main settings page widgets until the user clicks OK.
class ProviderProfileDialog : public QDialog
{
    Q_OBJECT

public:
    // existing = nullptr -> create mode; otherwise edit mode (id and slot preserved).
    explicit ProviderProfileDialog(QWidget *parent, const ProviderProfile *existing = nullptr);

    ProviderProfile profile() const;
    void setSuggestedName(const QString &name);

private:
    void updateValidationHint();

    QString m_id;
    QLineEdit *m_nameEdit = nullptr;
    QComboBox *m_styleCombo = nullptr;
    QLineEdit *m_baseUrlEdit = nullptr;
    QLineEdit *m_apiKeyEdit = nullptr;
    QCheckBox *m_showKeyCheck = nullptr;
    QLineEdit *m_modelEdit = nullptr;
    QLineEdit *m_headersEdit = nullptr;
    QComboBox *m_thinkingCombo = nullptr;
    QComboBox *m_effortCombo = nullptr;
    QLabel *m_hintLabel = nullptr;
    QPushButton *m_okButton = nullptr;
};

// Supplier grid embedded at the top of QodeComplete's settings page.
class ProviderGridWidget : public QWidget
{
    Q_OBJECT

public:
    explicit ProviderGridWidget(Settings &settings, QWidget *parent = nullptr);

    // Selected provider id (candidate for switching). May differ from activeId().
    QString selectedProfileId() const { return m_selectedId; }
    void setSelectedProfileId(const QString &id);

    bool hasPendingSelectionChange() const;
    void refreshAll();

private:
    void rebuildGrid();
    void updateActionBar();
    void openCreateDialog(int preferredSlot);
    void openEditDialog(const QString &profileId);
    void confirmDelete(const QString &profileId);
    void applySelectedProvider();

    Settings &m_settings;
    QString m_selectedId;

    QWidget *m_gridHost = nullptr;
    QLabel *m_statusLabel = nullptr;
    QPushButton *m_editBtn = nullptr;
    QPushButton *m_deleteBtn = nullptr;
    QPushButton *m_applyBtn = nullptr;
};

} // namespace QodeComplete
