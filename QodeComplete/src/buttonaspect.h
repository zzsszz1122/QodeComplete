// Derived from QodeAssist (ButtonAspect)
// Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later
// QodeAssist is licensed under GPLv3 — see the LICENSE file and NOTICE.md

#pragma once

#include <utils/aspects.h>
#include <utils/layoutbuilder.h>

#include <QIcon>
#include <QPushButton>
#include <QTimer>

namespace QodeComplete {

class ButtonAspect : public Utils::BaseAspect
{
    Q_OBJECT

public:
    ButtonAspect(Utils::AspectContainer *container = nullptr)
        : Utils::BaseAspect(container)
    {}

    void addToLayoutImpl(Layouting::Layout &parent) override
    {
        auto *button = new QPushButton(m_buttonText);
        button->setAutoDefault(false);
        button->setDefault(false);
        button->setFocusPolicy(Qt::TabFocus);
        button->setToolTip(m_tooltip.isEmpty() ? m_buttonText : m_tooltip);
        button->setCursor(Qt::PointingHandCursor);
        button->setMinimumHeight(28);

        // Icons use Qt's built-in standard pixmaps, so no extra icon
        // resources need to be bundled with the plugin.
        if (!m_icon.isNull()) {
            button->setIcon(m_icon);
            button->setIconSize(QSize(14, 14));
        }

        connect(button, &QPushButton::clicked, this, &ButtonAspect::clicked);
        parent.addItem(button);
    }

    QString m_buttonText;
    QIcon m_icon;
    QString m_tooltip;

signals:
    void clicked();
};

} // namespace QodeComplete
