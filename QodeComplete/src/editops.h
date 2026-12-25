// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace QodeComplete {

class ProjectIndex;

enum class EditOpKind
{
    Insert,
    Delete,
    Replace
};

struct EditOperation
{
    EditOpKind kind = EditOpKind::Insert;
    QString fileRef;
    int line = 1;         // 1-based; anchor line for insert
    int endLine = 1;      // inclusive end line for delete/replace
    bool insertAfter = false;
    QString expected;     // exact original lines (LF-separated, no line-number prefix)
    QString text;         // replacement / inserted code
    QString reason;
};

enum class ModelReplyKind
{
    RawInline,
    Ready,
    NeedContext,
    Invalid
};

struct ModelReply
{
    ModelReplyKind kind = ModelReplyKind::Invalid;
    QString rawText; // for RawInline
    QVector<EditOperation> operations;
    QStringList missing; // for NeedContext
    QString question;    // for NeedContext
    QString error;       // for Invalid
};

ModelReply parseModelReply(const QString &raw, bool allowRawInline);

// Deterministic cleanup for cursor-in-middle-of-statement completions:
// removes echoed prefix brackets/text and cuts off any re-typed copy of the
// code that already sits after the cursor, keeping only the missing middle piece.
QString bridgeMidLineCompletion(const QString &completion,
                                const QString &lineBeforeCursor,
                                const QString &lineAfterCursor);

struct ValidationInput
{
    const ProjectIndex *index = nullptr;
    QString currentFilePath;
    QSet<QString> allowedFiles; // ProjectIndex::pathKey of ATTACHED_FILE paths in this request
    QHash<QString, QVector<QPair<int, int>>> shownRanges; // pathKey -> inclusive shown line ranges
    QHash<QString, QString> freshContents; // pathKey -> current editor buffer / disk text
    bool strictSymbols = true;
    int maxOps = 40;
};

struct PlannedEdit
{
    EditOperation op;
    QString fileAbs;
    int startOffset = 0; // offsets into freshContents value (raw QString)
    int endOffset = 0;
    QString removedText;      // exact removed substring (may contain newlines)
    QString insertedText;     // exact replacement substring applied at offsets
    QString displayOldLines;  // clean line text for diff preview
};

struct ValidationResult
{
    bool ok = false;
    bool needContext = false; // missing info / stale context -> ask user and retry, never apply
    QString error;
    QStringList missing;
    QString question;
    QVector<PlannedEdit> edits;
    QHash<QString, QString> projectedContents; // pathKey -> simulated full file text
    QStringList notes; // non-blocking fixes such as verified line-number relocation
    QString previewText;
};

ValidationResult validateEditOperations(const QVector<EditOperation> &operations,
                                        const ValidationInput &input);

QString applyPlannedEditsToString(const QString &original,
                                  const QVector<PlannedEdit> &fileEdits);

QString structuredEditSystemPrompt();
QString inlineIntegrityPromptSuffix();
QString recommendedInlineSystemPrompt();

} // namespace QodeComplete
