// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "textprocessor.h"

#include <QRegularExpression>

#include <algorithm>

namespace QodeComplete::TextProcessor {

namespace {

QString stripCodeFences(QString text)
{
    // ```cpp\n...\n```  ->  content of the first fenced block
    static const QRegularExpression fence(
        "^\\s*```[A-Za-z0-9_+-]*\\s*\\n([\\s\\S]*?)\\n?```",
        QRegularExpression::MultilineOption);
    const QRegularExpressionMatch match = fence.match(text);
    if (match.hasMatch())
        return match.captured(1);

    // ``` without a trailing fence (truncated answer)
    static const QRegularExpression openFence("^\\s*```[A-Za-z0-9_+-]*\\s*\\n?",
                                               QRegularExpression::MultilineOption);
    if (openFence.match(text).hasMatch())
        return text.remove(openFence);

    return text;
}

QString removeEchoedCursorMarkers(QString text)
{
    static const QStringList markers = {"<|cursor|>", "<cursor>", "<|end_of_cursor|>"};
    for (const QString &marker : markers) {
        if (text.contains(marker))
            text.remove(marker);
    }
    return text;
}

void removeRepeatedPrefix(QString &text, const QString &prefix)
{
    if (text.isEmpty() || prefix.isEmpty())
        return;

    const int maxLen = std::min({int(prefix.size()), int(text.size()), 4000});
    for (int len = maxLen; len >= 2; --len) {
        if (prefix.endsWith(text.left(len))) {
            text.remove(0, len);
            return;
        }
    }

    // A single repeated character is only removed when it is a blank, which is the
    // common "echoed indentation" case.
    if (maxLen >= 1 && text.at(0).isSpace() && prefix.endsWith(text.at(0)))
        text.remove(0, 1);
}

} // namespace

QString clean(const QString &raw, const QString &prefix)
{
    QString text = raw;
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));

    text = stripCodeFences(text);
    text = removeEchoedCursorMarkers(text);
    removeRepeatedPrefix(text, prefix);

    // Drop trailing whitespace but keep the indentation the model produced at the end of
    // a line only when the completion is multi-line (that indentation belongs to the next line).
    while (text.endsWith(QLatin1Char('\n')) || text.endsWith(QLatin1Char(' '))
           || text.endsWith(QLatin1Char('\t')))
        text.chop(1);

    return text;
}

} // namespace QodeComplete::TextProcessor
