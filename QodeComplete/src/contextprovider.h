// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QString>

namespace TextEditor {
class TextDocument;
}

namespace QodeComplete {

// Lightweight, cache-backed cross-file context collector.
class ContextProvider
{
public:
    static QString collect(const TextEditor::TextDocument *currentDocument,
                           const QString &prefixText,
                           int maxChars);
    static void clearCache();
};

} // namespace QodeComplete
