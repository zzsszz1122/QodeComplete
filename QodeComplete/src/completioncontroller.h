// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (CodeCompletionController) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QTimer>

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
    void addJumpMark(TextEditor::TextEditorWidget *editor, int lineNumber);
    void clearJumpMark(TextEditor::TextEditorWidget *editor);
    void pruneJumpMarks();
    void updateEscalation(TextEditor::TextEditorWidget *editor);
    QString collectRelatedContext(TextEditor::TextEditorWidget *editor) const;

    struct RunningRequest
    {
        quint64 id = 0;
        int position = 0;
        bool jump = false;
        int anchor = -1;
        int markLine = -1;
        QString suffix;
        bool manual = false;
    };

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
    QHash<TextEditor::TextEditorWidget *, TextEditor::TextMark *> m_jumpMarks;
    QHash<TextEditor::TextEditorWidget *, EscalationState> m_escalation;
    QTimer m_markWatch;
    quint64 m_lastRequestId = 0;
    int m_recentCharCount = 0;
};

} // namespace QodeComplete
