// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (CodeCompletionController) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "editops.h"
#include "projectindex.h"

#include <QHash>
#include <QSet>
#include <memory>
#include <QObject>
#include <QPointer>
#include <QTimer>

class QTextDocument;

namespace TextEditor {
class TextDocument;
class TextEditorWidget;
class TextMark;
} // namespace TextEditor

namespace QodeComplete {

class CompletionEngine;

class CompletionController : public QObject
{
    Q_OBJECT

public:
    explicit CompletionController(CompletionEngine *engine, QObject *parent = nullptr);
    ~CompletionController() override;

    void requestCompletions(TextEditor::TextEditorWidget *editor, bool manual = false);
    // Next Edit Suggestions (Alt+J): predict follow-up edits across the file and
    // walk them with Tab (accept & jump) / Alt+J (skip) / Esc (dismiss all).
    void requestNextEdit(TextEditor::TextEditorWidget *editor);
    // Structured cross-file insert / delete / replace with verified context and diff preview (Alt+E).
    void requestEdit(TextEditor::TextEditorWidget *editor);

signals:
    void requestStarted(quint64 requestId);
    void requestFinished(quint64 requestId);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void openDocument(TextEditor::TextDocument *document);
    void closeDocument(TextEditor::TextDocument *document);
    void handleDocumentChanged(TextEditor::TextDocument *document,
                              int position,
                              int charsRemoved,
                              int charsAdded);
    void scheduleRequest(TextEditor::TextEditorWidget *editor);
    void handleCompletionReady(quint64 requestId, const QString &text);
    void handleCompletionFailed(quint64 requestId, const QString &error);
    void applyCompletion(TextEditor::TextEditorWidget *editor,
                         const QString &text,
                         int requestPosition,
                         bool jump,
                         int jumpAnchor,
                         int markLine,
                         const QString &suffix);
    void cancelRunningRequest(TextEditor::TextEditorWidget *editor);
    void dropRunningRequestById(quint64 requestId);
    void trackEditor(TextEditor::TextEditorWidget *editor);
    void addJumpMark(TextEditor::TextEditorWidget *editor,
                     int lineNumber,
                     const QString &toolTip = QString());
    void clearJumpMark(TextEditor::TextEditorWidget *editor);
    void pruneJumpMarks();
    void updateEscalation(TextEditor::TextEditorWidget *editor);
    QString collectRelatedContext(TextEditor::TextEditorWidget *editor) const;

    struct NextEditItem
    {
        int line = 1;        // 1-based hint line number
        QString oldText;     // expected full text of that line
        QString newText;     // replacement text ('\n' allowed; empty deletes the line)
    };

    struct NextEditSession
    {
        QList<NextEditItem> items;
        int current = 0;
        int originLine = 1;
        bool active = false;
        bool advancing = false;
    };

    struct EditHistoryEntry
    {
        qint64 timeMs = 0;
        int line = 1;
        QString oldLine;
        QString newLine;
    };

    void requestNextEditInternal(TextEditor::TextEditorWidget *editor, bool manual);
    void handleNextEditResult(TextEditor::TextEditorWidget *editor,
                              const QString &text,
                              bool manual,
                              int originLine);
    QList<NextEditItem> parseNextEditItems(const QString &text,
                                          QTextDocument *doc) const;
    int locateNextEditBlock(QTextDocument *doc, const NextEditItem &item) const;
    void showCurrentNextEdit(TextEditor::TextEditorWidget *editor);
    void skipCurrentNextEdit(TextEditor::TextEditorWidget *editor);
    void clearNextEdit(TextEditor::TextEditorWidget *editor);
    void recordEditHistory(TextEditor::TextDocument *document,
                           int position,
                           int charsRemoved,
                           int charsAdded);
    QString recentEditHistoryText(TextEditor::TextDocument *document) const;
    QString numberedCodeWindow(QTextDocument *doc, int centerLine, int otherLine) const;

    struct RunningRequest
    {
        quint64 id = 0;
        int position = 0;
        bool jump = false;
        int anchor = -1;
        int markLine = -1;
        QString suffix;
        bool manual = false;
        bool nextEdit = false;
        int originLine = 1;
        bool structuredEdit = false;
        QString instruction;
        QString clarification;
        QStringList buildHints;
        QStringList priorityHints;
        QHash<QString, int> focusLines;
        int retryCount = 0;
        std::shared_ptr<ProjectIndex> index;
        QSet<QString> allowedFiles; // ProjectIndex::pathKey
        QHash<QString, QVector<QPair<int, int>>> shownRanges;
    };

    void launchStructuredEdit(TextEditor::TextEditorWidget *editor,
                              bool structuredEdit,
                              const QString &instruction,
                              const QString &clarification,
                              const QStringList &buildHints,
                              const QStringList &priorityHints,
                              const QHash<QString, int> &focusLines,
                              int retryCount,
                              bool manualTrigger,
                              int positionOverride = -1);
    void processStructuredReply(TextEditor::TextEditorWidget *editor,
                                const RunningRequest &running,
                                const QString &text);
    bool handleInlineReply(TextEditor::TextEditorWidget *editor,
                           const RunningRequest &running,
                           const QString &text);
    void handleNeedContext(TextEditor::TextEditorWidget *editor,
                           const RunningRequest &running,
                           const QStringList &missing,
                           const QString &question,
                           const QString &extraInstructionContext,
                           bool offerStructuredFallback);
    bool validateInlineSnippet(const QString &filePath,
                               const QString &snippet,
                               QStringList *problems) const;
    bool confirmAndApplyPlan(const ValidationResult &plan,
                             const QHash<QString, QString> &validatedContents);
    std::shared_ptr<ProjectIndex> projectIndexFor(TextEditor::TextEditorWidget *editor,
                                                  const QStringList &buildHints,
                                                  bool forceRebuild,
                                                  int minTtlMs = 5000);
    QHash<QString, QString> openBufferTexts() const;
    QHash<QString, QString> freshContentsForIndex(const std::shared_ptr<ProjectIndex> &index) const;

    // Counts completions that did not change the number of lines in the document.
    struct EscalationState
    {
        int lastBlockCount = -1;
        int unchanged = 0;
    };

    CompletionEngine *m_engine = nullptr;
    QMetaObject::Connection m_documentOpenedConnection;
    QMetaObject::Connection m_documentClosedConnection;
    QHash<TextEditor::TextDocument *, QMetaObject::Connection> m_documentConnections;
    QHash<QWidget *, QMetaObject::Connection> m_editorDestroyedConnections;
    QHash<TextEditor::TextEditorWidget *, QTimer *> m_debounceTimers;
    QHash<TextEditor::TextEditorWidget *, RunningRequest> m_runningRequests;
    QHash<quint64, QPointer<TextEditor::TextEditorWidget>> m_requestEditors;
    QHash<TextEditor::TextEditorWidget *, EscalationState> m_escalation;
    QHash<TextEditor::TextDocument *, QString> m_docSnapshots;
    QHash<TextEditor::TextDocument *, QList<EditHistoryEntry>> m_editHistory;
    QHash<TextEditor::TextEditorWidget *, NextEditSession> m_nextEditSessions;
    QHash<TextEditor::TextEditorWidget *, QTimer *> m_nextEditTimers;
    quint64 m_lastRequestId = 0;
    int m_recentCharCount = 0;

    std::shared_ptr<ProjectIndex> m_index;
    QStringList m_indexBuildHints;
    qint64 m_indexBuiltAtMs = 0;
    bool m_indexDirty = true;
};

} // namespace QodeComplete
