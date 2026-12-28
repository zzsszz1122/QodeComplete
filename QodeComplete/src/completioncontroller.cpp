// Copyright (C) 2026 QodeComplete contributors
// Derived from QodeAssist (CodeCompletionController) — Copyright (C) 2024-2026 Petr Mironychev
// SPDX-License-Identifier: GPL-3.0-or-later

#include "completioncontroller.h"

#include "completionengine.h"
#include "contextprovider.h"
#include "llmsuggestion.h"
#include "qodecompletesettings.h"
#include "textprocessor.h"
#include "tr.h"

#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/icore.h>
#include <coreplugin/messagemanager.h>
#include <texteditor/fontsettings.h>
#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>
#include <texteditor/texteditorconstants.h>
#include <texteditor/textmark.h>
#include <texteditor/textsuggestion.h>

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>

#include <algorithm>

#include <climits>
#include <functional>

using namespace Utils;
using namespace TextEditor;
using namespace Core;

namespace QodeComplete {

namespace {

constexpr int kMaxContextChars = 60000;

bool isIdentifierChar(QChar c)
{
    return c.isLetterOrNumber() || c == QLatin1Char('_');
}

// The cursor sits between two identifier characters: fo<cursor>o. Native completion
// handles this better, and LLM output here is usually noise.
bool isInsideIdentifier(const QTextCursor &cursor)
{
    const QTextBlock block = cursor.block();
    const int col = cursor.positionInBlock();
    const QString text = block.text();
    if (col <= 0 || col > text.size())
        return false;
    return isIdentifierChar(text.at(col - 1)) && col < text.size() && isIdentifierChar(text.at(col));
}

// The line only contains whitespace so far: the user just started a new statement.
bool isFreshIndentedLine(const QTextCursor &cursor)
{
    const int col = cursor.positionInBlock();
    if (col == 0)
        return false;
    const QString leftText = cursor.block().text().left(col);
    for (const QChar &ch : leftText) {
        if (!ch.isSpace())
            return false;
    }
    return true;
}

// Right after a character that strongly suggests "code continues here".
bool isAfterEagerTrigger(const QTextCursor &cursor)
{
    const QString text = cursor.block().text().left(cursor.positionInBlock());
    if (text.isEmpty())
        return false;
    static const QString triggers = QStringLiteral("{(=;:,>[");
    return triggers.contains(text.at(text.size() - 1));
}

bool isManualOnly()
{
    // SelectionAspect stores the option index; comparing translated display
    // strings silently broke auto-trigger as soon as the label changed.
    return settings().triggerMode() != 0;
}

// Qt Creator's native completion list (GenericProposalWidget) and function-hint popup are
// Qt::Popup windows. Never show AI inline ghost text at the same time: both manipulate the
// same QTextBlock layout/cursor, which causes re-entrant filtering, UI freeze and TextEditor.dll crashes.
bool isNativeAssistPopupOpen()
{
    QWidget *popup = QApplication::activePopupWidget();
    return popup && popup->isVisible() && (popup->windowFlags() & Qt::Popup);
}

// Ensure every block { opened inside the completion gets its matching closing }.
// Also removes extra echoed closing braces that close an outer scope (suffix).
// Ignores braces inside string/char literals and line comments.
QString balanceCompletionBraces(const QString &text, const QString &suffix)
{
    Q_UNUSED(suffix)
    const QStringList lines = text.split(QLatin1Char('\n'));
    QStringList outLines;
    QStringList openIndents; // indentation of each still-open '{' line

    for (const QString &line : lines) {
        // First strip string/comment content to locate real braces on this line.
        QList<int> braceCols;
        QList<QChar> braceKinds;
        bool inDouble = false;
        bool inSingle = false;
        bool escaped = false;
        for (int c = 0; c < line.size(); ++c) {
            const QChar ch = line.at(c);
            if (escaped) {
                escaped = false;
                continue;
            }
            if ((inDouble || inSingle) && ch == QLatin1Char('\\')) {
                escaped = true;
                continue;
            }
            if (!inSingle && ch == QLatin1Char('"')) {
                inDouble = !inDouble;
                continue;
            }
            if (!inDouble && ch == QLatin1Char('\'')) {
                inSingle = !inSingle;
                continue;
            }
            if (!inDouble && !inSingle) {
                if (ch == QLatin1Char('/') && c + 1 < line.size()
                    && line.at(c + 1) == QLatin1Char('/')) {
                    break;
                }
                if (ch == QLatin1Char('{') || ch == QLatin1Char('}')) {
                    braceCols.append(c);
                    braceKinds.append(ch);
                }
            }
        }

        const int firstNonSpace = line.indexOf(QRegularExpression(QStringLiteral("\\S")));
        const QString lineIndent = firstNonSpace > 0 ? line.left(firstNonSpace) : QString();

        QList<int> removeCols;
        bool lineHasExtraClose = false;
        for (int b = 0; b < braceCols.size(); ++b) {
            if (braceKinds.at(b) == QLatin1Char('{')) {
                openIndents.append(lineIndent);
            } else {
                if (openIndents.isEmpty()) {
                    // Closing more than we opened -> echoed outer-scope '}'.
                    removeCols.append(braceCols.at(b));
                    lineHasExtraClose = true;
                } else {
                    openIndents.removeLast();
                }
            }
        }

        if (removeCols.isEmpty()) {
            outLines.append(line);
        } else {
            QString t = line.trimmed();
            static const QRegularExpression braceOnlyLine(QStringLiteral(R"(^[\}\)\]\s;,]*$)"));
            if (lineHasExtraClose && braceOnlyLine.match(t).hasMatch()) {
                // The whole line is just echoed closing punctuation -> drop the line.
                continue;
            }
            QString rebuilt = line;
            for (int i = removeCols.size() - 1; i >= 0; --i)
                rebuilt.remove(removeCols.at(i), 1);
            outLines.append(rebuilt);
        }
    }

    while (!outLines.isEmpty() && outLines.last().trimmed().isEmpty())
        outLines.removeLast();

    // Append missing closing braces (innermost first) using each block's recorded indent.
    for (int i = openIndents.size() - 1; i >= 0; --i)
        outLines.append(openIndents.at(i) + QLatin1String("}"));

    return outLines.join(QLatin1Char('\n'));
}

QString languageForDocument(const TextDocument *document)
{
    const QString mimeType = document->mimeType();
    const QString suffix = QFileInfo(document->filePath().toUrlishString()).suffix().toLower();

    if (mimeType.contains("qml") || suffix == QLatin1String("qml"))
        return "QML";
    if (mimeType.contains("c++") || suffix == QLatin1String("cpp") || suffix == QLatin1String("cc")
        || suffix == QLatin1String("cxx") || suffix == QLatin1String("hpp")
        || suffix == QLatin1String("hh") || suffix == QLatin1String("hxx")) {
        return "C++";
    }
    if (mimeType.contains("csrc") || suffix == QLatin1String("c") || suffix == QLatin1String("h"))
        return "C";
    if (mimeType.contains("python") || suffix == QLatin1String("py"))
        return "Python";
    if (mimeType.contains("javascript") || suffix == QLatin1String("js"))
        return "JavaScript";
    if (mimeType.contains("rust") || suffix == QLatin1String("rs"))
        return "Rust";
    if (mimeType.contains("java") || suffix == QLatin1String("java"))
        return "Java";
    if (mimeType.contains("cmake") || suffix == QLatin1String("cmake"))
        return "CMake";
    if (!suffix.isEmpty())
        return suffix;
    return "plaintext";
}

// Text of the lines before the cursor (including the current line up to the cursor).
QString textBefore(const QTextDocument *document, int position, int lines)
{
    const QTextBlock cursorBlock = document->findBlock(position);
    QTextBlock block = cursorBlock;
    QStringList linesOut;
    linesOut.prepend(cursorBlock.text().left(position - cursorBlock.position()));
    int count = 1;
    while (block.previous().isValid() && count < lines) {
        block = block.previous();
        linesOut.prepend(block.text());
        ++count;
    }
    QString result = linesOut.join(QLatin1Char('\n'));
    if (result.size() > kMaxContextChars)
        result = result.right(kMaxContextChars);
    return result;
}

// Text after the cursor limited to the given number of lines.
QString textAfter(const QTextDocument *document, int position, int lines)
{
    const QTextBlock cursorBlock = document->findBlock(position);
    QStringList linesOut;
    linesOut.append(cursorBlock.text().mid(position - cursorBlock.position()));
    QTextBlock block = cursorBlock;
    int count = 1;
    while (block.next().isValid() && count < lines) {
        block = block.next();
        linesOut.append(block.text());
        ++count;
    }
    QString result = linesOut.join(QLatin1Char('\n'));
    if (result.size() > kMaxContextChars)
        result = result.left(kMaxContextChars);
    return result;
}

// The line only contains a comment so far: code belongs on the line below it.
bool isCommentOnlyLine(const QString &leftText, const QString &language)
{
    const QString trimmed = leftText.trimmed();
    if (trimmed.isEmpty())
        return false;
    if (trimmed.startsWith(QLatin1String("//")))
        return true;
    if ((language == QLatin1String("Python") || language == QLatin1String("CMake"))
        && trimmed.startsWith(QLatin1Char('#'))) {
        return true;
    }
    return false;
}

// Find the best QTextBlock matching a line hint + expected verbatim text.
QTextBlock findMatchingLineBlock(QTextDocument *doc, int lineHint, const QString &oldLine)
{
    if (!doc || oldLine.isEmpty() || doc->blockCount() == 0)
        return {};
    const int hint = qBound(0, lineHint - 1, doc->blockCount() - 1);

    auto searchRange = [&](int from, int to, bool exact) -> QTextBlock {
        int bestDist = INT_MAX;
        QTextBlock best;
        for (int b = from; b <= to; ++b) {
            const QTextBlock block = doc->findBlockByNumber(b);
            if (!block.isValid())
                continue;
            const bool match = exact ? (block.text() == oldLine)
                                     : (block.text().trimmed() == oldLine.trimmed());
            if (match && qAbs(b - hint) < bestDist) {
                bestDist = qAbs(b - hint);
                best = block;
            }
        }
        return best;
    };

    const int lo = qMax(0, hint - 40);
    const int hi = qMin(doc->blockCount() - 1, hint + 40);
    QTextBlock found = searchRange(lo, hi, true);
    if (found.isValid())
        return found;
    found = searchRange(0, doc->blockCount() - 1, true);
    if (found.isValid())
        return found;
    found = searchRange(lo, hi, false);
    if (found.isValid())
        return found;
    return searchRange(0, doc->blockCount() - 1, false);
}

QString normaliseLineBreaks(QString text)
{
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QChar(0x2029), QLatin1Char('\n'));
    return text;
}

void appendUnique(QStringList *list, const QString &item)
{
    const QString trimmed = item.trimmed();
    if (!trimmed.isEmpty() && !list->contains(trimmed))
        list->append(trimmed);
}

void extractFileAndLineHints(const QString &text,
                             QStringList *nonUiFiles,
                             QStringList *uiFiles,
                             QHash<QString, int> *focusLines)
{
    static const QRegularExpression fileRe(
        QStringLiteral("((?:[A-Za-z0-9_.-]+[\\\\/])*[A-Za-z0-9_.-]+\\."
                       "(?:cpp|cc|cxx|c|h|hpp|hh|hxx|qml|cmake|pro|qrc|ui))"));
    QRegularExpressionMatchIterator it = fileRe.globalMatch(text);
    while (it.hasNext()) {
        const QString rel = it.next().captured(1);
        if (rel.endsWith(QLatin1String(".ui"), Qt::CaseInsensitive)) {
            if (uiFiles)
                appendUnique(uiFiles, rel);
        } else if (nonUiFiles) {
            appendUnique(nonUiFiles, rel);
        }
    }

    if (focusLines) {
        static const QRegularExpression locRe(
            QStringLiteral("((?:[A-Za-z0-9_.-]+[\\\\/])*[A-Za-z0-9_.-]+\\."
                           "(?:cpp|cc|cxx|c|h|hpp|hh|ui|qml))\\s*[:#]\\s*(\\d+)"));
        QRegularExpressionMatchIterator lit = locRe.globalMatch(text);
        while (lit.hasNext()) {
            const QRegularExpressionMatch m = lit.next();
            focusLines->insert(m.captured(1), m.captured(2).toInt());
        }
    }
}

int levenshteinDistance(const QString &a, const QString &b)
{
    const int n = a.size();
    const int m = b.size();
    QVector<int> prev(m + 1);
    QVector<int> cur(m + 1);
    for (int j = 0; j <= m; ++j)
        prev[j] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = (a.at(i - 1) == b.at(j - 1)) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        prev.swap(cur);
    }
    return prev[m];
}

// Native-QtCreator inline suggestion subclass that replaces ONE whole line
// (and optionally expands it into multiple lines). Reuses Qt Creator's native
// ghost-text painting, Tab-to-apply action and gutter marker.
class NextEditSuggestion : public TextEditor::TextSuggestion
{
public:
    NextEditSuggestion(const Data &data,
                       TextEditor::TextEditorWidget *editor,
                       int lineHint,
                       const QString &oldLine,
                       const QString &newText,
                       std::function<void()> onApplied)
        : TextEditor::TextSuggestion(data, editor->document())
        , m_editor(editor)
        , m_doc(editor->document())
        , m_lineHint(lineHint)
        , m_oldLine(oldLine)
        , m_newText(newText)
        , m_expectedPos(data.position.toPositionInDocument(m_doc))
        , m_onApplied(std::move(onApplied))
    {
        replacementDocument()->setPlainText(newText);
    }

    bool apply() override
    {
        if (!m_doc || !m_editor || m_editor->isReadOnly())
            return false;
        const QTextBlock block = findMatchingLineBlock(m_doc, m_lineHint, m_oldLine);
        if (!block.isValid())
            return false;

        int startPos = block.position();
        int endPos = block.position() + block.text().size();
        QString replacement = m_newText;

        if (replacement.isEmpty()) {
            // Delete the line together with its line break.
            if (block.next().isValid()) {
                endPos = block.next().position();
            } else if (block.previous().isValid()) {
                startPos = block.previous().position() + block.previous().text().size();
            }
        } else if (m_oldLine != block.text()) {
            // Old line matched after trimming: preserve original indentation.
            const QString origIndent = block.text().left(
                block.text().indexOf(QRegularExpression(QStringLiteral("\\S"))));
            const QString replIndent = replacement.left(
                replacement.indexOf(QRegularExpression(QStringLiteral("\\S"))));
            if (!origIndent.isEmpty() && replIndent.isEmpty())
                replacement = origIndent + replacement;
        }

        // Copy all needed data to locals BEFORE mutating the document or clearing anything.
        // Do NOT call editor->clearSuggestion() here: it destroys this TextSuggestion object
        // while its own apply() method is still executing (use-after-free -> heap corruption).
        const std::function<void()> cb = m_onApplied;
        QTextDocument *docPtr = m_doc;
        const quintptr selfAddr = reinterpret_cast<quintptr>(this);
        QPointer<TextEditor::TextEditorWidget> editorGuard = m_editor;

        QTextCursor editCursor(docPtr);
        editCursor.setPosition(startPos);
        editCursor.setPosition(endPos, QTextCursor::KeepAnchor);
        editCursor.beginEditBlock();
        editCursor.insertText(replacement);
        editCursor.endEditBlock();

        // Nothing below touches 'this' or any member variables: insertText/endEditBlock
        // may synchronously cause Qt Creator to replace/clear this suggestion.
        if (cb || editorGuard) {
            QTimer::singleShot(0, docPtr, [cb, editorGuard, selfAddr]() mutable {
                if (editorGuard) {
                    TextEditor::TextSuggestion *cur = editorGuard->currentSuggestion();
                    if (reinterpret_cast<quintptr>(cur) == selfAddr)
                        editorGuard->clearSuggestion();
                }
                if (cb)
                    cb();
            });
        }
        return true;
    }

    bool filterSuggestions(TextEditor::TextEditorWidget *widget) override
    {
        if (!widget || !m_doc)
            return false;
        return widget->textCursor().position() == m_expectedPos;
    }

private:
    QPointer<TextEditor::TextEditorWidget> m_editor;
    QTextDocument *m_doc = nullptr;
    int m_lineHint = 1;
    QString m_oldLine;
    QString m_newText;
    int m_expectedPos = 0;
    std::function<void()> m_onApplied;
};

} // namespace

CompletionController::CompletionController(CompletionEngine *engine, QObject *parent)
    : QObject(parent)
    , m_engine(engine)
{
    connect(m_engine,
            &CompletionEngine::completionReady,
            this,
            &CompletionController::handleCompletionReady);
    connect(m_engine,
            &CompletionEngine::completionFailed,
            this,
            &CompletionController::handleCompletionFailed);

    m_documentOpenedConnection = connect(
        EditorManager::instance(), &EditorManager::documentOpened, this, [this](IDocument *doc) {
            if (auto *textDocument = qobject_cast<TextDocument *>(doc))
                openDocument(textDocument);
        });
    m_documentClosedConnection = connect(
        EditorManager::instance(), &EditorManager::documentClosed, this, [this](IDocument *doc) {
            if (auto *textDocument = qobject_cast<TextDocument *>(doc))
                closeDocument(textDocument);
        });

    for (IDocument *doc : DocumentModel::openedDocuments()) {
        if (auto *textDocument = qobject_cast<TextDocument *>(doc))
            openDocument(textDocument);
    }

}

CompletionController::~CompletionController()
{
    disconnect(m_documentOpenedConnection);
    disconnect(m_documentClosedConnection);
    for (auto it = m_documentConnections.constBegin(); it != m_documentConnections.constEnd(); ++it)
        disconnect(it.value());
    qDeleteAll(m_debounceTimers);
}

void CompletionController::openDocument(TextEditor::TextDocument *document)
{
    m_indexDirty = true;
    if (m_documentConnections.contains(document))
        return;

    const QMetaObject::Connection connection = connect(
        document,
        &TextDocument::contentsChangedWithPosition,
        this,
        [this, document](int position, int charsRemoved, int charsAdded) {
            handleDocumentChanged(document, position, charsRemoved, charsAdded);
        });

    m_documentConnections.insert(document, connection);
    if (!m_docSnapshots.contains(document))
        m_docSnapshots.insert(document, document->plainText());

    // Esc cancels a running request and hides the progress indicator.
    const QList<BaseTextEditor *> editors = BaseTextEditor::textEditorsForDocument(document);
    for (BaseTextEditor *editor : editors) {
        if (auto *widget = editor->editorWidget())
            widget->installEventFilter(this);
    }
}

void CompletionController::closeDocument(TextEditor::TextDocument *document)
{
    m_indexDirty = true;
    const auto it = m_documentConnections.find(document);
    if (it == m_documentConnections.end())
        return;
    disconnect(it.value());
    m_documentConnections.erase(it);
    m_docSnapshots.remove(document);
    m_editHistory.remove(document);

    // Marks of a closed document must not outlive it.
    pruneJumpMarks();
}

void CompletionController::handleDocumentChanged(TextEditor::TextDocument *document,
                                                 int position,
                                                 int charsRemoved,
                                                 int charsAdded)
{
    m_indexDirty = true;
    const Settings &s = settings();

    // Always track user edits (including deletions and in-place replacements)
    // so Next Edit Suggestions knows what was just renamed/changed.
    if (s.enabled())
        recordEditHistory(document, position, charsRemoved, charsAdded);

    if (!s.enabled() || isManualOnly())
        return;
    if (isNativeAssistPopupOpen())
        return; // user is browsing Qt Creator's own completion list; do not interfere

    auto *textEditor = BaseTextEditor::currentTextEditor();
    if (!textEditor || textEditor->document() != document)
        return;

    TextEditorWidget *widget = textEditor->editorWidget();
    if (!widget || widget->isReadOnly() || widget->multiTextCursor().hasMultipleCursors())
        return;

    // Optional automatic NES: deleting or replacing existing code (e.g. renaming
    // a class/function right before its other occurrences) schedules a prediction.
    if (s.nextEditAuto() && charsRemoved > 0) {
        QTimer *&nesTimer = m_nextEditTimers[widget];
        if (!nesTimer) {
            nesTimer = new QTimer(this);
            nesTimer->setSingleShot(true);
            connect(nesTimer, &QTimer::timeout, this, [this, widget]() {
                if (m_runningRequests.contains(widget))
                    return;
                requestNextEditInternal(widget, false);
            });
            connect(widget, &QObject::destroyed, this, [this, widget]() {
                m_nextEditTimers.remove(widget);
            });
        }
        nesTimer->start(1200);
    }

    if (widget->textCursor().hasSelection())
        return;

    const int cursorPosition = widget->textCursor().position();
    if (cursorPosition < position || cursorPosition > position + charsAdded)
        return;

    if (charsRemoved > 0 || charsAdded <= 0) {
        m_recentCharCount = 0;
        return;
    }

    QTextCursor cursor = widget->textCursor();
    cursor.movePosition(QTextCursor::Left, QTextCursor::KeepAnchor, 1);
    const QString lastChar = cursor.selectedText();
    if (lastChar.isEmpty())
        return;

    const QChar lastCh = lastChar.at(0);
    const bool isNewline = lastCh == QLatin1Char('\n') || lastCh == QChar::ParagraphSeparator
                           || lastCh == QChar::LineSeparator;

    if (isNewline) {
        m_recentCharCount = 0;
        // A fresh line is the most natural moment for a completion.
        scheduleRequest(widget);
        return;
    }

    if (isInsideIdentifier(widget->textCursor()))
        return;

    if (!lastCh.isSpace())
        m_recentCharCount += charsAdded;

    const bool eager = isFreshIndentedLine(widget->textCursor())
                       || isAfterEagerTrigger(widget->textCursor());
    if (eager || m_recentCharCount >= s.triggerChars())
        scheduleRequest(widget);
}

void CompletionController::scheduleRequest(TextEditor::TextEditorWidget *editor)
{
    // One single shot timer per editor so that fast typists do not trigger a
    // request for every keystroke.
    QTimer *timer = m_debounceTimers.value(editor);
    if (!timer) {
        timer = new QTimer(this);
        timer->setSingleShot(true);
        const QPointer<TextEditorWidget> guard(editor);
        connect(timer, &QTimer::timeout, this, [this, guard]() {
            if (!guard)
                return;
            if (guard->isReadOnly() || guard->textCursor().hasSelection())
                return;
            requestCompletions(guard);
        });
        connect(editor, &QObject::destroyed, this, [this, editor]() {
            delete m_debounceTimers.take(editor);
            m_runningRequests.remove(editor);
            m_escalation.remove(editor);
        });
        m_debounceTimers.insert(editor, timer);
    }

    m_recentCharCount = 0;
    timer->start(settings().requestDelayMs());
}

void CompletionController::requestCompletions(TextEditor::TextEditorWidget *editor, bool manual)
{
    const Settings &s = settings();
    if (!s.enabled())
        return;

    MultiTextCursor cursor = editor->multiTextCursor();
    if (cursor.hasMultipleCursors())
        return;
    if (cursor.hasSelection()) {
        // Alt+\ with selected code opens the structured edit dialog instead of overwriting blindly.
        if (manual)
            requestEdit(editor);
        return;
    }

    // A stale ghost suggestion from the previous request must not block a new one.
    if (editor->suggestionVisible())
        editor->clearSuggestion();

    cancelRunningRequest(editor);
    trackEditor(editor);
    clearNextEdit(editor);
    clearJumpMark(editor);

    const int position = cursor.mainCursor().position();
    const auto *textDocument = editor->textDocument();
    const QString language = languageForDocument(textDocument);

    bool jump = false;
    int anchor = -1;
    int markLine = -1;

    if (s.commentLineJump()) {
        const QTextBlock block = editor->document()->findBlock(position);
        const QString blockText = block.text();
        const int column = position - block.position();
        if (blockText.mid(column).trimmed().isEmpty()
            && isCommentOnlyLine(blockText.left(column), language)) {
            jump = true;
            anchor = block.position() + blockText.size();
            markLine = block.blockNumber() + 1;
        }
    }

    CompletionInput input;
    input.filePath = textDocument->filePath().toFSPathString();
    input.language = language;
    input.manual = manual;

    if (jump) {
        // The model continues on the line below the comment, so the marker sits
        // at the start of the next line.
        input.prefix = textBefore(editor->document(), anchor, s.contextLinesBefore())
                       + QLatin1Char('\n');
        const QTextBlock next = editor->document()->findBlock(anchor).next();
        input.suffix = next.isValid()
                           ? textAfter(editor->document(), next.position(), s.contextLinesAfter())
                           : QString();
    } else {
        input.prefix = textBefore(editor->document(), position, s.contextLinesBefore());
        input.suffix = textAfter(editor->document(), position, s.contextLinesAfter());
    }
    input.multiLine = s.multiLineCompletion();

    const EscalationState &state = m_escalation[editor];
    RunningRequest rr;
    rr.position = position;
    rr.jump = jump;
    rr.anchor = anchor;
    rr.markLine = markLine;
    rr.suffix = input.suffix;
    rr.manual = manual;

    if (s.crossFileContext()) {
        // Verified cross-file index: exact .ui XML components, exports, members and line-numbered excerpts.
        std::shared_ptr<ProjectIndex> idx = projectIndexFor(editor, {}, manual, 8000);
        const int cursorLine = editor->document()->findBlock(position).blockNumber() + 1;
        const QString focusText = editor->document()->findBlock(position).text();
        ContextBundle bundle = idx->buildContext(input.filePath,
                                                 cursorLine,
                                                 focusText,
                                                 false,
                                                 0,
                                                 0,
                                                 input.deep ? 28000 : 32000,
                                                 qMax<int>(s.deepContextFiles(), 12),
                                                 qMax<int>(s.deepContextChars(), 5000));
        input.extraContext = bundle.text;
        rr.index = idx;
        rr.allowedFiles = bundle.attachedFiles;
        rr.shownRanges = bundle.shownRanges;
    } else if (s.fastCrossFile()) {
        // Lightweight fallback context when verified cross-file toggle is off.
        input.extraContext = ContextProvider::collect(textDocument, input.prefix, s.fastCrossFileChars());
    }

    // Optional slow deep fallback (opt-in, default off): only when explicitly enabled
    // and previous completions did not change line count.
    if (s.deepFallback() && state.unchanged >= 2) {
        input.deep = true;
        if (input.extraContext.isEmpty())
            input.extraContext = collectRelatedContext(editor);
    }

    const quint64 requestId = ++m_lastRequestId;
    rr.id = requestId;
    m_runningRequests.insert(editor, rr);
    m_requestEditors.insert(requestId, editor);

    emit requestStarted(requestId);
    m_engine->request(requestId, input);
}

void CompletionController::handleCompletionReady(quint64 requestId, const QString &text)
{
    const auto editorIt = m_requestEditors.find(requestId);
    if (editorIt == m_requestEditors.end())
        return;

    const QPointer<TextEditorWidget> editor = editorIt.value();
    m_requestEditors.erase(editorIt);

    if (!editor) {
        dropRunningRequestById(requestId);
        emit requestFinished(requestId);
        return;
    }

    auto runningIt = m_runningRequests.find(editor);
    if (runningIt == m_runningRequests.end() || runningIt.value().id != requestId) {
        // The request was superseded or cancelled; always balance requestStarted.
        emit requestFinished(requestId);
        return;
    }

    const RunningRequest running = runningIt.value();
    m_runningRequests.erase(runningIt);

    emit requestFinished(requestId);
    if (running.structuredEdit) {
        processStructuredReply(editor, running, text);
        return;
    }
    if (running.nextEdit) {
        handleNextEditResult(editor, text, running.manual, running.originLine);
        return;
    }
    if (handleInlineReply(editor, running, text))
        return; // consumed as need_context / strict-symbol rejection
    applyCompletion(editor, text, running.position, running.jump, running.anchor, running.markLine, running.suffix);
    updateEscalation(editor);
}

void CompletionController::handleCompletionFailed(quint64 requestId, const QString &error)
{
    const auto editorIt = m_requestEditors.find(requestId);
    if (editorIt == m_requestEditors.end())
        return;

    bool manual = false;
    bool nextEdit = false;
    bool structuredEdit = false;
    for (auto it = m_runningRequests.constBegin(); it != m_runningRequests.constEnd(); ++it) {
        if (it.value().id == requestId) {
            manual = it.value().manual;
            nextEdit = it.value().nextEdit;
            structuredEdit = it.value().structuredEdit;
            break;
        }
    }

    m_requestEditors.erase(editorIt);
    dropRunningRequestById(requestId);
    emit requestFinished(requestId);

    if (structuredEdit) {
        QMessageBox::warning(ICore::dialogParent(),
                             Tr::tr("QodeComplete：编辑请求失败（未修改任何文件）"),
                             error.isEmpty() ? Tr::tr("模型未返回有效编辑结果，请重试。") : error);
        return;
    }

    // Automatic background failures (empty answer, transient errors after silent
    // retries) never disrupt the editor. Only write non-disrupting lines to the
    // General Messages pane, throttling identical messages.
    if (error.isEmpty() && !manual)
        return;

    QString fallbackMsg = Tr::tr("模型这次未给出补全建议（可换个位置再按 Alt+\\ 重试）。");
    if (nextEdit)
        fallbackMsg = Tr::tr("下一处联动修改预测未完成（可再按 Alt+J 重试）。");
    const QString full = Tr::tr("QodeComplete：%1")
                             .arg(error.isEmpty() ? fallbackMsg : error);
    static QString s_lastMessage;
    static qint64 s_lastMs = 0;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (full == s_lastMessage && nowMs - s_lastMs < 5000)
        return;
    s_lastMessage = full;
    s_lastMs = nowMs;
    MessageManager::writeSilently(full);
}

void CompletionController::dropRunningRequestById(quint64 requestId)
{
    for (auto it = m_runningRequests.begin(); it != m_runningRequests.end(); ++it) {
        if (it.value().id == requestId) {
            m_runningRequests.erase(it);
            return;
        }
    }
}

void CompletionController::applyCompletion(TextEditor::TextEditorWidget *editor,
                                          const QString &rawText,
                                          int requestPosition,
                                          bool jump,
                                          int jumpAnchor,
                                          int markLine,
                                          const QString &suffix)
{
    const MultiTextCursor cursors = editor->multiTextCursor();
    if (cursors.hasMultipleCursors() || cursors.hasSelection())
        return;

    const int currentPosition = cursors.mainCursor().position();

    if (jump) {
        // The user must not have typed or moved while the request was in flight.
        if (jumpAnchor < 0 || currentPosition != requestPosition)
            return;

        const QTextBlock block = editor->document()->findBlock(jumpAnchor);
        if (!block.isValid() || block.position() + block.text().size() != jumpAnchor)
            return;

        QString completionText = TextProcessor::clean(rawText, QString());
        if (completionText.trimmed().isEmpty())
            return;

        // Keep the indentation of the comment line when the model did not add one.
        QString indent;
        for (const QChar &ch : block.text()) {
            if (!ch.isSpace())
                break;
            indent += ch;
        }
        if (!indent.isEmpty() && !completionText.startsWith(QLatin1Char(' '))
            && !completionText.startsWith(QLatin1Char('\t'))) {
            completionText = indent + completionText;
        }

        const Text::Position anchorPosition
            = Text::Position::fromPositionInDocument(editor->document(), jumpAnchor);
        const TextSuggestion::Data suggestion{Text::Range{anchorPosition, anchorPosition},
                                              anchorPosition,
                                              QLatin1Char('\n') + completionText};

        clearJumpMark(editor);
        editor->insertSuggestion(std::make_unique<LLMSuggestion>(
            QList<TextSuggestion::Data>{suggestion}, editor->document()));
        if (editor->suggestionVisible())
            addJumpMark(editor, markLine);
        return;
    }

    if (requestPosition < 0 || currentPosition < requestPosition)
        return;
    if (isNativeAssistPopupOpen())
        return; // native completion popup appeared while request was in flight -> yield

    // Text typed while the request was in flight. The suggestion is shifted by it.
    QString typedSinceRequest;
    if (currentPosition > requestPosition) {
        QTextCursor diffCursor(editor->document());
        diffCursor.setPosition(requestPosition);
        diffCursor.setPosition(currentPosition, QTextCursor::KeepAnchor);
        typedSinceRequest = diffCursor.selectedText();
        if (typedSinceRequest.contains(QChar::ParagraphSeparator)
            || typedSinceRequest.contains(QLatin1Char('\n'))) {
            return;
        }
    }

    QTextBlock block = editor->document()->findBlock(requestPosition);
    const QString lineBeforeCursor = block.text().left(requestPosition - block.position());

    QString completionText = TextProcessor::clean(rawText, lineBeforeCursor);
    if (completionText.isEmpty())
        return;

    // Copilot-style suffix overlap trim: never insert text that duplicates what
    // already sits immediately after the cursor (e.g. "));" when ");" follows).
    if (!suffix.isEmpty() && !completionText.isEmpty()) {
        // Trim trailing characters that already exist right after the cursor.
        const QString cleanSuffix = suffix.left(4000);
        const int maxOverlap = std::min({int(completionText.size()), int(cleanSuffix.size()), 200});
        int overlap = 0;
        for (int len = maxOverlap; len >= 1; --len) {
            // Skip whitespace-only overlap of length 1..2 unless multi-char
            const QString tail = completionText.right(len);
            // Never strip trailing closing braces just because `suffix` also starts with '}'
            // (that brace usually belongs to the OUTER scope). Only trim overlaps that
            // contain real tokens beyond bare closing brackets/semicolons/whitespace.
            static const QRegularExpression bareClosers(QStringLiteral(R"(^[\s\}\)\]\};,]*$)"));
            if (bareClosers.match(tail).hasMatch())
                continue;
            if (cleanSuffix.startsWith(tail)) {
                if (len >= 2 || (len == 1 && !tail.at(0).isSpace())) {
                    overlap = len;
                    break;
                }
            }
        }
        if (overlap > 0)
            completionText.chop(overlap);
    }

    if (!typedSinceRequest.isEmpty()) {
        if (completionText.startsWith(typedSinceRequest)) {
            completionText = completionText.mid(typedSinceRequest.size());
        } else if (!typedSinceRequest.startsWith(completionText.left(1))) {
            // the user typed something that the model did not predict: drop it
            return;
        }
    }

    if (completionText.trimmed().isEmpty())
        return;

    const int anchorPosition = requestPosition + typedSinceRequest.size();

    if (settings().multiLineCompletion()) {
        // If the cursor is in the middle of a line with real code to its right (not just
        // closing brackets/punctuation), only keep the first line so we never push the
        // tail of the line into a broken position.
        const QTextBlock curBlock = editor->document()->findBlock(anchorPosition);
        const QString rightOfLine = curBlock.isValid()
                                        ? curBlock.text().mid(anchorPosition - curBlock.position())
                                        : QString();
        const QString trimmedRight = rightOfLine.trimmed();
        static const QRegularExpression closingOnly(QStringLiteral(R"(^[\s\)\]\};,<>]*$)"));
        const bool safeForMultiLine = trimmedRight.isEmpty() || closingOnly.match(trimmedRight).hasMatch();

        if (!safeForMultiLine) {
            const int nl = completionText.indexOf(QLatin1Char('\n'));
            if (nl >= 0)
                completionText = completionText.left(nl);
        } else {
            // Line-by-line suffix de-duplication: if the model starts echoing the lines that
            // already exist right after <cursor>, cut from that point so nothing is doubled.
            const QStringList sufLines = suffix.split(QLatin1Char('\n'));
            QStringList sufNonEmpty;
            for (const QString &sl : sufLines) {
                if (!sl.trimmed().isEmpty())
                    sufNonEmpty.append(sl.trimmed());
            }
            if (!sufNonEmpty.isEmpty()) {
                const QStringList genLines = completionText.split(QLatin1Char('\n'));
                int cutLine = -1;
                for (int i = 1; i < genLines.size(); ++i) {
                    const QString g = genLines.at(i).trimmed();
                    if (!g.isEmpty() && (g == sufNonEmpty.value(0)
                                         || (sufNonEmpty.size() > 1 && g == sufNonEmpty.value(1)))) {
                        cutLine = i;
                        break;
                    }
                }
                if (cutLine >= 0)
                    completionText = genLines.mid(0, cutLine).join(QLatin1Char('\n'));
            }
        }
        while (completionText.endsWith(QLatin1Char('\n')) || completionText.endsWith(QLatin1Char(' ')))
            completionText.chop(1);
    }

    // Mid-line bridge guard (always active, independent of multiLineCompletion):
    // never insert a block that duplicates code already present to the right of the cursor.
    {
        const QTextBlock curBlock = editor->document()->findBlock(anchorPosition);
        const QString rightOfLine = curBlock.isValid()
                                        ? curBlock.text().mid(anchorPosition - curBlock.position())
                                        : QString();
        if (!rightOfLine.trimmed().isEmpty()) {
            completionText = bridgeMidLineCompletion(completionText,
                                                     lineBeforeCursor + typedSinceRequest,
                                                     rightOfLine);
        } else if (!settings().multiLineCompletion()) {
            const int nl = completionText.indexOf(QLatin1Char('\n'));
            if (nl >= 0)
                completionText = completionText.left(nl);
            while (completionText.endsWith(QLatin1Char('\n')) || completionText.endsWith(QLatin1Char(' ')))
                completionText.chop(1);
        }
    }

    // Guarantee balanced { } braces even if the model omitted a closing brace or suffix
    // trimming touched it, and drop echoed outer-scope closing braces.
    completionText = balanceCompletionBraces(completionText, suffix);
    if (completionText.trimmed().isEmpty())
        return;

    const Text::Position anchor
        = Text::Position::fromPositionInDocument(editor->document(), anchorPosition);

    const TextSuggestion::Data suggestion{Text::Range{anchor, anchor}, anchor, completionText};
    auto suggestionPtr = std::make_unique<LLMSuggestion>(QList<TextSuggestion::Data>{suggestion},
                                                        editor->document());
    LLMSuggestion *rawSuggestion = suggestionPtr.get();
    editor->insertSuggestion(std::move(suggestionPtr));
    if (completionText.contains(QLatin1Char('\n'))) {
        const QTextCharFormat disabledFormat
            = TextEditor::globalFontSettings().data().toTextCharFormat(
                TextEditor::TextStyles{TextEditor::C_TEXT, {TextEditor::C_DISABLED_CODE}});
        rawSuggestion->setGhostFormat(disabledFormat);
    }
}

void CompletionController::trackEditor(TextEditor::TextEditorWidget *editor)
{
    if (m_editorDestroyedConnections.contains(editor))
        return;
    editor->installEventFilter(this);

    const QMetaObject::Connection connection
        = connect(editor, &QObject::destroyed, this, [this, editor]() {
              m_editorDestroyedConnections.remove(editor);
              m_escalation.remove(editor);
              m_nextEditSessions.remove(editor);
          });
    m_editorDestroyedConnections.insert(editor, connection);
}

void CompletionController::addJumpMark(TextEditor::TextEditorWidget *editor,
                                       int lineNumber,
                                       const QString &toolTip)
{
    // Disabled for stability: manually managed TextMark objects caused use-after-free
    // and heap corruption (0xc0000374) when blocks/documents/editors were closed.
    // Native inline grey ghost text + Tab-to-accept remains fully functional.
    Q_UNUSED(editor)
    Q_UNUSED(lineNumber)
    Q_UNUSED(toolTip)
}

void CompletionController::clearJumpMark(TextEditor::TextEditorWidget *editor)
{
    Q_UNUSED(editor)
}

void CompletionController::pruneJumpMarks()
{
    // Only drop inactive NES sessions by key value (never dereference editor pointers).
    for (auto it = m_nextEditSessions.begin(); it != m_nextEditSessions.end();) {
        if (!it.value().active)
            it = m_nextEditSessions.erase(it);
        else
            ++it;
    }
}

void CompletionController::updateEscalation(TextEditor::TextEditorWidget *editor)
{
    EscalationState &state = m_escalation[editor];
    const int blocks = editor->document()->blockCount();
    if (state.lastBlockCount >= 0 && blocks == state.lastBlockCount)
        ++state.unchanged;
    else
        state.unchanged = 0;
    state.lastBlockCount = blocks;
}

QString CompletionController::collectRelatedContext(TextEditor::TextEditorWidget *editor) const
{
    const Settings &s = settings();
    const int maxFiles = static_cast<int>(s.deepContextFiles());
    const int maxChars = static_cast<int>(s.deepContextChars());
    if (maxFiles <= 0 || maxChars <= 0)
        return {};

    const QFileInfo own(editor->textDocument()->filePath().toFSPathString());
    const QDir dir(own.absolutePath());
    if (own.fileName().isEmpty() || !dir.exists())
        return {};

    // Files included by the current document come first.
    QStringList mentioned;
    static const QRegularExpression includeRe(
        QStringLiteral("#\\s*include\\s*[<\"]([^\">]+)[>\"]"));
    QRegularExpressionMatchIterator it
        = includeRe.globalMatch(editor->document()->toPlainText());
    while (it.hasNext())
        mentioned << QFileInfo(it.next().captured(1)).fileName();

    const QString suffix = own.suffix();
    QStringList primary;
    QStringList secondary;
    const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo &info : entries) {
        if (info.fileName() == own.fileName())
            continue;
        if (mentioned.contains(info.fileName()))
            primary << info.absoluteFilePath();
        else if (!suffix.isEmpty() && info.suffix().compare(suffix, Qt::CaseInsensitive) == 0)
            secondary << info.absoluteFilePath();
    }

    QStringList chosen = primary + secondary;
    if (chosen.size() > maxFiles)
        chosen = chosen.mid(0, maxFiles);

    constexpr int kTotalBudget = 20000;
    QString context;
    const QStringList paths = chosen;
    for (const QString &path : paths) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
            continue;
        const QString content = QString::fromUtf8(file.read(maxChars));
        if (content.trimmed().isEmpty())
            continue;
        const QString entry
            = QStringLiteral("=== %1 ===\n%2\n").arg(QFileInfo(path).fileName(), content);
        if (context.size() + entry.size() > kTotalBudget)
            break;
        context += entry;
    }
    return context;
}

void CompletionController::cancelRunningRequest(TextEditor::TextEditorWidget *editor)
{
    const auto it = m_runningRequests.constFind(editor);
    if (it == m_runningRequests.constEnd())
        return;
    const quint64 requestId = it->id;
    m_runningRequests.erase(it);
    m_requestEditors.remove(requestId);
    emit requestFinished(requestId);
    m_engine->cancel(requestId);
}

bool CompletionController::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::KeyPress) {
        auto *keyEvent = static_cast<QKeyEvent *>(event);
        const int k = keyEvent->key();
        if (k != Qt::Key_Escape && k != Qt::Key_Control && k != Qt::Key_Shift
            && k != Qt::Key_Alt && k != Qt::Key_Meta && k != Qt::Key_AltGr) {
            if (auto *ed = qobject_cast<TextEditorWidget *>(watched)) {
                const QPointer<TextEditorWidget> guard(ed);
                QTimer::singleShot(25, ed, [guard]() {
                    if (!guard)
                        return;
                    TextEditor::TextSuggestion *cur = guard->currentSuggestion();
                    // Only yield OUR inline completion ghosts; never touch NES previews here.
                    if (cur && dynamic_cast<LLMSuggestion *>(cur) && isNativeAssistPopupOpen())
                        guard->clearSuggestion();
                });
            }
        }
        if (keyEvent->key() == Qt::Key_Escape) {
            if (auto *editor = qobject_cast<TextEditorWidget *>(watched)) {
                if (QTimer *timer = m_debounceTimers.value(editor); timer && timer->isActive())
                    timer->stop();
                if (QTimer *nesTimer = m_nextEditTimers.value(editor); nesTimer && nesTimer->isActive())
                    nesTimer->stop();
                cancelRunningRequest(editor);
                clearNextEdit(editor);
                clearJumpMark(editor);
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

// ---------------------------------------------------------------------------
// Next Edit Suggestions (NES / Alt+J) — Copilot NES & Cursor Tab style
// ---------------------------------------------------------------------------

void CompletionController::requestNextEdit(TextEditor::TextEditorWidget *editor)
{
    if (!editor || !settings().enabled())
        return;
    // If an NES preview is already showing, pressing Alt+J again skips to the
    // next predicted edit (consistent with Copilot/Cursor NES navigation).
    if (editor->suggestionVisible() && m_nextEditSessions.value(editor).active) {
        skipCurrentNextEdit(editor);
        return;
    }
    requestNextEditInternal(editor, true);
}

void CompletionController::requestNextEditInternal(TextEditor::TextEditorWidget *editor, bool manual)
{
    const Settings &s = settings();
    if (!s.enabled() || editor->isReadOnly())
        return;

    trackEditor(editor);
    cancelRunningRequest(editor);
    clearNextEdit(editor);
    if (editor->suggestionVisible())
        editor->clearSuggestion();
    clearJumpMark(editor);

    QTextDocument *doc = editor->document();
    TextDocument *textDocument = editor->textDocument();
    if (!doc || !textDocument)
        return;

    int originLine = editor->textCursor().blockNumber() + 1;
    const auto histIt = m_editHistory.constFind(textDocument);
    if (histIt != m_editHistory.constEnd() && !histIt.value().isEmpty())
        originLine = histIt.value().constLast().line;

    const int cursorLine = editor->textCursor().blockNumber() + 1;
    CompletionInput input;
    input.filePath = textDocument->filePath().toFSPathString();
    input.language = languageForDocument(textDocument);
    input.manual = manual;
    input.nextEdit = true;
    input.deep = false;
    input.editFocusLine = originLine;
    input.recentEdits = recentEditHistoryText(textDocument);
    input.prefix = numberedCodeWindow(doc, originLine, cursorLine);

    if (s.fastCrossFile()) {
        const QTextBlock centerBlock = doc->findBlockByNumber(qBound(0, originLine - 1, doc->blockCount() - 1));
        input.extraContext = ContextProvider::collect(textDocument,
                                                      centerBlock.text(),
                                                      qMin(s.fastCrossFileChars(), 3000));
    }

    const quint64 requestId = ++m_lastRequestId;
    RunningRequest rr;
    rr.id = requestId;
    rr.position = editor->textCursor().position();
    rr.suffix = textAfter(doc, rr.position, s.contextLinesAfter());
    rr.manual = manual;
    rr.nextEdit = true;
    rr.originLine = originLine;
    m_runningRequests.insert(editor, rr);
    m_requestEditors.insert(requestId, editor);

    emit requestStarted(requestId);
    m_engine->request(requestId, input);
}

QList<CompletionController::NextEditItem>
CompletionController::parseNextEditItems(const QString &text, QTextDocument *doc) const
{
    QList<NextEditItem> out;
    if (!doc || text.trimmed().isEmpty())
        return out;
    if (text.trimmed().contains(QStringLiteral("NO_EDITS")))
        return out;

    QList<QJsonObject> objects;
    const int firstBracket = text.indexOf(QLatin1Char('['));
    const int lastBracket = text.lastIndexOf(QLatin1Char(']'));
    bool parsedArray = false;
    if (firstBracket >= 0 && lastBracket > firstBracket) {
        const QByteArray slice = text.mid(firstBracket, lastBracket - firstBracket + 1).toUtf8();
        const QJsonDocument docJson = QJsonDocument::fromJson(slice);
        if (docJson.isArray()) {
            parsedArray = true;
            const QJsonArray arr = docJson.array();
            for (const QJsonValue &v : arr) {
                if (v.isObject())
                    objects.append(v.toObject());
            }
        }
    }
    if (!parsedArray) {
        // Salvage complete flat objects if the output was cut off mid-JSON.
        static const QRegularExpression objRe(QStringLiteral("\\{[^{}]*\\}"));
        const int startPos = firstBracket >= 0 ? firstBracket : 0;
        auto it = objRe.globalMatch(text.mid(startPos));
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            const QJsonDocument d = QJsonDocument::fromJson(m.captured(0).toUtf8());
            if (d.isObject())
                objects.append(d.object());
        }
    }

    QSet<int> seenLines;
    for (const QJsonObject &obj : std::as_const(objects)) {
        if (!obj.contains(QStringLiteral("new")) || !obj.contains(QStringLiteral("old")))
            continue;
        int line = obj.value(QStringLiteral("line")).toInt(0);
        if (line <= 0)
            line = obj.value(QStringLiteral("start")).toInt(0);
        const QString oldStr = obj.value(QStringLiteral("old")).toString();
        const QString newStr = obj.value(QStringLiteral("new")).toString();
        if (line <= 0 || oldStr.isEmpty())
            continue;

        const QStringList oldLines = oldStr.split(QLatin1Char('\n'));
        const QStringList newLines = newStr.isEmpty()
                                         ? QStringList()
                                         : newStr.split(QLatin1Char('\n'));
        for (int i = 0; i < oldLines.size(); ++i) {
            if (oldLines.at(i).isEmpty())
                continue;
            QString repl;
            if (i < newLines.size()) {
                repl = (i == oldLines.size() - 1 && newLines.size() > oldLines.size())
                           ? newLines.mid(i).join(QLatin1Char('\n'))
                           : newLines.at(i);
            }
            NextEditItem item;
            item.line = line + i;
            item.oldText = oldLines.at(i);
            item.newText = repl;
            if (item.oldText.trimmed() == item.newText.trimmed())
                continue;
            // Validate against real document text; drop hallucinated lines.
            const int blockNum = locateNextEditBlock(doc, item);
            if (blockNum < 0)
                continue;
            if (seenLines.contains(blockNum))
                continue;
            seenLines.insert(blockNum);
            item.line = blockNum + 1;
            out.append(item);
        }
    }

    // Sort by proximity to the origin edit for Copilot-like flow is done by the
    // caller (originLine); keep document order here so top-to-bottom reading is
    // predictable, except put nearer items first after sorting in handleResult.
    std::sort(out.begin(), out.end(), [](const NextEditItem &a, const NextEditItem &b) {
        return a.line < b.line;
    });
    while (out.size() > 8)
        out.removeLast();
    return out;
}

int CompletionController::locateNextEditBlock(QTextDocument *doc, const NextEditItem &item) const
{
    const QTextBlock block = findMatchingLineBlock(doc, item.line, item.oldText);
    return block.isValid() ? block.blockNumber() : -1;
}

void CompletionController::handleNextEditResult(TextEditor::TextEditorWidget *editor,
                                               const QString &text,
                                               bool manual,
                                               int originLine)
{
    if (!editor)
        return;
    QList<NextEditItem> items = parseNextEditItems(text, editor->document());
    if (!items.isEmpty() && originLine > 0) {
        // Prefer edits closest to what the user just changed first (Copilot NES flow).
        std::sort(items.begin(), items.end(), [originLine](const NextEditItem &a, const NextEditItem &b) {
            return qAbs(a.line - originLine) < qAbs(b.line - originLine);
        });
    }

    if (items.isEmpty()) {
        if (manual) {
            MessageManager::writeSilently(
                Tr::tr("QodeComplete：模型认为当前文件暂无需要联动修改的位置。"
                       "（若只是改类名/函数名想全项目重命名，先用 Ctrl+Shift+R 语义重命名，再按 Alt+J 处理后续逻辑。）"));
        }
        return;
    }

    NextEditSession session;
    session.items = items;
    session.current = 0;
    session.originLine = originLine;
    session.active = true;
    m_nextEditSessions.insert(editor, session);
    showCurrentNextEdit(editor);
}

void CompletionController::showCurrentNextEdit(TextEditor::TextEditorWidget *editor)
{
    if (!editor)
        return;
    auto it = m_nextEditSessions.find(editor);
    if (it == m_nextEditSessions.end() || !it->active)
        return;

    while (it->current < it->items.size()) {
        const NextEditItem &item = it->items.at(it->current);
        const int blockNum = locateNextEditBlock(editor->document(), item);
        if (blockNum < 0) {
            ++it->current;
            continue;
        }

        const QTextBlock block = editor->document()->findBlockByNumber(blockNum);
        const int blockStart = block.position();
        const auto pos = Text::Position::fromPositionInDocument(editor->document(), blockStart);
        const auto endPos = Text::Position::fromPositionInDocument(editor->document(),
                                                                   blockStart + block.text().size());

        if (editor->suggestionVisible())
            editor->clearSuggestion();
        clearJumpMark(editor);

        // Move cursor to the target line BEFORE insertSuggestion (Qt Creator binds
        // m_suggestionBlock to cursor.block() inside insertSuggestion).
        QTextCursor moveCursor(editor->document());
        moveCursor.setPosition(blockStart);
        editor->setTextCursor(moveCursor);
        editor->ensureCursorVisible();

        const QPointer<TextEditorWidget> guard(editor);
        auto onApplied = [this, guard]() {
            if (!guard)
                return;
            auto sIt = m_nextEditSessions.find(guard.data());
            if (sIt == m_nextEditSessions.end() || !sIt->active)
                return;
            sIt->advancing = true;
            ++sIt->current;
            showCurrentNextEdit(guard.data());
            auto again = m_nextEditSessions.find(guard.data());
            if (again != m_nextEditSessions.end())
                again->advancing = false;
        };

        const TextSuggestion::Data data{Text::Range{pos, endPos}, pos, item.newText};
        editor->insertSuggestion(std::make_unique<NextEditSuggestion>(
            data, editor, item.line, item.oldText, item.newText, onApplied));

        if (editor->suggestionVisible()) {
            const QString tip = Tr::tr("QodeComplete NES：按 Tab 接受此修改并跳到下一处（Alt+J 跳过，Esc 取消全部）");
            addJumpMark(editor, blockNum + 1, tip);
        }

        const QString preview = item.newText.split(QLatin1Char('\n')).value(0).trimmed().left(60);
        MessageManager::writeSilently(
            Tr::tr("QodeComplete 联动修改 [%1/%2] 第 %3 行 → %4   （Tab 接受并跳下一处 · Alt+J 跳过 · Esc 取消）")
                .arg(it->current + 1)
                .arg(it->items.size())
                .arg(blockNum + 1)
                .arg(preview));
        return;
    }

    // All items processed or invalid.
    clearNextEdit(editor);
    MessageManager::writeSilently(Tr::tr("QodeComplete：本次联动修改已全部处理完成。"));
}

void CompletionController::skipCurrentNextEdit(TextEditor::TextEditorWidget *editor)
{
    if (!editor)
        return;
    auto it = m_nextEditSessions.find(editor);
    if (it == m_nextEditSessions.end() || !it->active) {
        clearNextEdit(editor);
        return;
    }
    if (editor->suggestionVisible())
        editor->clearSuggestion();
    clearJumpMark(editor);
    it->advancing = true;
    ++it->current;
    showCurrentNextEdit(editor);
    auto again = m_nextEditSessions.find(editor);
    if (again != m_nextEditSessions.end())
        again->advancing = false;
}

void CompletionController::clearNextEdit(TextEditor::TextEditorWidget *editor)
{
    if (!editor)
        return;
    if (m_nextEditSessions.contains(editor)) {
        m_nextEditSessions.remove(editor);
        if (editor->suggestionVisible())
            editor->clearSuggestion();
    }
}

void CompletionController::recordEditHistory(TextEditor::TextDocument *document,
                                            int position,
                                            int charsRemoved,
                                            int charsAdded)
{
    if (!document || position < 0)
        return;
    auto snapIt = m_docSnapshots.find(document);
    if (snapIt == m_docSnapshots.end()) {
        m_docSnapshots.insert(document, document->plainText());
        return;
    }

    const QString oldText = snapIt.value();
    const QString newText = document->plainText();
    if (position > newText.size() || position + charsAdded > newText.size())
        return;
    const int safePos = qMin(position, int(oldText.size()));
    const int removed = qBound(0, charsRemoved, qMax(0, int(oldText.size()) - safePos));

    const QString rebuilt = oldText.left(safePos) + newText.mid(position, charsAdded)
                            + oldText.mid(safePos + removed);
    // Trust the local splice only when the sizes line up (guards full-document resets).
    m_docSnapshots[document] = (rebuilt.size() == newText.size()) ? rebuilt : newText;

    if (charsRemoved <= 0 && charsAdded <= 0)
        return;

    int oldStart = position - 1;
    while (oldStart >= 0 && oldText.at(oldStart) != QLatin1Char('\n'))
        --oldStart;
    ++oldStart;
    int oldEnd = oldText.indexOf(QLatin1Char('\n'), position + removed);
    if (oldEnd < 0)
        oldEnd = oldText.size();

    int newStart = position - 1;
    while (newStart >= 0 && newText.at(newStart) != QLatin1Char('\n'))
        --newStart;
    ++newStart;
    int newEnd = newText.indexOf(QLatin1Char('\n'), position + charsAdded);
    if (newEnd < 0)
        newEnd = newText.size();

    const QString oldLine = oldText.mid(oldStart, qMin(oldEnd - oldStart, 240));
    const QString newLine = newText.mid(newStart, qMin(newEnd - newStart, 240));
    if (oldLine.trimmed() == newLine.trimmed())
        return;

    const int line = int(oldText.left(safePos).count(QLatin1Char('\n'))) + 1;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<EditHistoryEntry> &list = m_editHistory[document];
    if (!list.isEmpty()) {
        EditHistoryEntry &last = list.last();
        // Coalesce rapid keystrokes on the same line into ONE semantic edit so
        // "type MainWindow then fix to MyWindow" stays a single clean diff.
        if (now - last.timeMs < 1500 && qAbs(line - last.line) <= 1) {
            last.newLine = newLine;
            last.line = line;
            last.timeMs = now;
            return;
        }
    }
    EditHistoryEntry e;
    e.timeMs = now;
    e.line = line;
    e.oldLine = oldLine;
    e.newLine = newLine;
    list.append(e);
    while (list.size() > 10)
        list.removeFirst();
}

QString CompletionController::recentEditHistoryText(TextEditor::TextDocument *document) const
{
    const auto it = m_editHistory.constFind(document);
    if (it == m_editHistory.constEnd() || it.value().isEmpty())
        return {};

    QString out;
    const auto &list = it.value();
    const int first = qMax(0, list.size() - 6);
    for (int i = first; i < list.size(); ++i) {
        const EditHistoryEntry &e = list.at(i);
        out += QStringLiteral("--- edit (line %1) ---\n- %2\n+ %3\n")
                   .arg(e.line)
                   .arg(e.oldLine)
                   .arg(e.newLine);
    }
    if (out.size() > 2200)
        out = out.right(2200);
    return out;
}

QString CompletionController::numberedCodeWindow(QTextDocument *doc,
                                                int centerLine,
                                                int otherLine) const
{
    const int total = doc->blockCount();
    const int lo = qMax(1, qMin(centerLine, otherLine) - 50);
    const int hi = qMin(total, qMax(centerLine, otherLine) + 90);
    QString out;
    out.reserve(16000);
    for (int ln = lo; ln <= hi; ++ln) {
        const QString line = doc->findBlockByNumber(ln - 1).text();
        const QString entry = QStringLiteral("L%1: %2\n").arg(ln).arg(line);
        if (out.size() + entry.size() > 20000) {
            out += QStringLiteral("... (truncated)\n");
            break;
        }
        out += entry;
    }
    return out;
}


// ---------------------------------------------------------------------------
// Verified cross-file index & structured insert / delete / replace (Alt+E)
// ---------------------------------------------------------------------------

void CompletionController::requestEdit(TextEditor::TextEditorWidget *editor)
{
    const Settings &s = settings();
    if (!s.enabled() || !editor)
        return;
    if (editor->isReadOnly()) {
        MessageManager::writeDisrupting(Tr::tr("QodeComplete：当前编辑器为只读，无法写入修改。"));
        return;
    }

    const QTextCursor cursor = editor->textCursor();
    QString defaultInstruction;
    QString scopeNote;
    if (cursor.hasSelection()) {
        const int startBlock = editor->document()->findBlock(cursor.selectionStart()).blockNumber() + 1;
        const int endBlock = editor->document()->findBlock(qMax(cursor.selectionStart(), cursor.selectionEnd() - 1))
                                 .blockNumber() + 1;
        scopeNote = Tr::tr("当前已选第 %1-%2 行（也可要求联动修改其他相关文件）。\n").arg(startBlock).arg(endBlock);
        defaultInstruction = Tr::tr("根据上下文修改/替换选区代码，使其与现有组件、命名和依赖一致");
    } else {
        scopeNote = Tr::tr("未选择文本，目标为光标附近代码（也可要求跨文件修改）。\n");
        defaultInstruction = Tr::tr("根据上下文补全或修正光标附近的代码");
    }

    bool ok = false;
    const QString instruction = QInputDialog::getMultiLineText(
        ICore::dialogParent(),
        Tr::tr("QodeComplete AI 编辑（插入 / 删除 / 替换）"),
        scopeNote + Tr::tr("描述要做的修改，例如：\n"
                           "  删除：删掉多余的 connect 或注释掉的调试代码\n"
                           "  替换：把 ui->port 改成真实的端口输入框名；把 onOld 重命名为 onNew 并同步所有引用\n"
                           "  插入：在构造函数补上对真实成员变量的初始化\n"
                           "若缺少跨文件信息，插件会列出缺失项并请你确认，不会输出猜测代码。"),
        defaultInstruction,
        &ok);
    if (!ok)
        return;

    launchStructuredEdit(editor,
                         true,
                         instruction.trimmed().isEmpty() ? defaultInstruction : instruction.trimmed(),
                         QString(),
                         QStringList(),
                         QStringList(),
                         {},
                         0,
                         true);
}

std::shared_ptr<ProjectIndex> CompletionController::projectIndexFor(TextEditor::TextEditorWidget *editor,
                                                                    const QStringList &buildHints,
                                                                    bool forceRebuild,
                                                                    int minTtlMs)
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const bool hintsChanged = m_indexBuildHints != buildHints;
    const bool ageStale = (now - m_indexBuiltAtMs) > minTtlMs;
    const bool dirtyExpired = m_indexDirty && (now - m_indexBuiltAtMs > 2000);

    if (!m_index || forceRebuild || hintsChanged || ageStale || dirtyExpired) {
        auto fresh = std::make_shared<ProjectIndex>();
        ProjectIndex::BuildOptions opts;
        opts.maxFiles = 600;
        fresh->build(editor->textDocument()->filePath().toFSPathString(), openBufferTexts(), buildHints, opts);
        m_index = fresh;
        m_indexBuildHints = buildHints;
        m_indexBuiltAtMs = now;
        m_indexDirty = false;
    }
    return m_index;
}

QHash<QString, QString> CompletionController::openBufferTexts() const
{
    QHash<QString, QString> buffers;
    for (IDocument *doc : DocumentModel::openedDocuments()) {
        if (auto *td = qobject_cast<TextDocument *>(doc)) {
            const QString path = td->filePath().toFSPathString();
            if (!path.isEmpty())
                buffers.insert(ProjectIndex::normalisedAbsolutePath(path), td->plainText());
        }
    }
    return buffers;
}

QHash<QString, QString> CompletionController::freshContentsForIndex(
    const std::shared_ptr<ProjectIndex> &index) const
{
    QHash<QString, QString> result;
    if (!index)
        return result;
    QHash<QString, QString> openByKey;
    const QHash<QString, QString> buffers = openBufferTexts();
    for (auto it = buffers.constBegin(); it != buffers.constEnd(); ++it)
        openByKey.insert(ProjectIndex::pathKey(it.key()), it.value());

    for (const IndexedFile &f : index->files()) {
        const QString key = ProjectIndex::pathKey(f.absolutePath);
        QString text = openByKey.value(key, f.content);
        text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        result.insert(key, text);
    }
    return result;
}

void CompletionController::launchStructuredEdit(TextEditor::TextEditorWidget *editor,
                                                bool structuredEdit,
                                                const QString &instruction,
                                                const QString &clarification,
                                                const QStringList &buildHints,
                                                const QStringList &priorityHints,
                                                const QHash<QString, int> &focusLines,
                                                int retryCount,
                                                bool manualTrigger,
                                               int positionOverride)
{
    if (!editor || editor->isReadOnly() || !settings().enabled())
        return;

    if (QTimer *timer = m_debounceTimers.value(editor); timer && timer->isActive())
        timer->stop();
    cancelRunningRequest(editor);
    clearNextEdit(editor);
    if (editor->suggestionVisible())
        editor->clearSuggestion();
    trackEditor(editor);

    const QTextCursor cursor = editor->textCursor();
    const int position = (positionOverride >= 0 && positionOverride <= editor->document()->characterCount())
                             ? positionOverride
                             : cursor.position();
    QTextDocument *document = editor->document();
    TextDocument *textDocument = editor->textDocument();
    const QString filePath = textDocument->filePath().toFSPathString();

    CompletionInput input;
    input.filePath = filePath;
    input.language = languageForDocument(textDocument);
    input.manual = true;
    input.structuredEdit = structuredEdit;
    input.editInstruction = instruction;
    input.userClarification = clarification;
    input.multiLine = settings().multiLineCompletion();

    input.prefix = textBefore(document, position, settings().contextLinesBefore());
    input.suffix = textAfter(document, position, settings().contextLinesAfter());
    if (structuredEdit) {
        input.selectionStartLine = cursor.hasSelection()
                                       ? document->findBlock(cursor.selectionStart()).blockNumber() + 1
                                       : 0;
        input.selectionEndLine = cursor.hasSelection()
                                     ? document->findBlock(qMax(cursor.selectionStart(), cursor.selectionEnd() - 1))
                                                   .blockNumber() + 1
                                     : 0;
        input.selectedText = cursor.hasSelection()
                                 ? normaliseLineBreaks(cursor.selectedText())
                                 : QString();
    }

    std::shared_ptr<ProjectIndex> index = projectIndexFor(editor, buildHints, true);
    // Automatically pull in sibling projects under D:/QT_work mentioned in instruction/clarification.
    index->includeProjectsMentionedIn(instruction + QLatin1Char('\n') + clarification, openBufferTexts());

    const int cursorLine = document->findBlock(position).blockNumber() + 1;
    const QString focusText = document->findBlock(position).text() + QLatin1Char('\n')
                              + instruction + QLatin1Char('\n') + input.selectedText;

    QStringList resolvedPriorityHints;
    for (const QString &h : priorityHints) {
        if (const IndexedFile *f = index->fileForPath(h))
            appendUnique(&resolvedPriorityHints, f->absolutePath);
    }

    const int maxFiles = qMax<int>(settings().deepContextFiles(), structuredEdit ? 14 : 10);
    const int maxCharsPerFile = qMax<int>(settings().deepContextChars(), structuredEdit ? 6000 : 4500);
    ContextBundle bundle = index->buildContext(filePath,
                                               cursorLine,
                                               focusText,
                                               structuredEdit,
                                               input.selectionStartLine,
                                               input.selectionEndLine,
                                               structuredEdit ? 60000 : 24000,
                                               maxFiles,
                                               maxCharsPerFile,
                                               resolvedPriorityHints,
                                               focusLines);

    input.extraContext = bundle.text;

    const quint64 requestId = ++m_lastRequestId;
    RunningRequest rr;
    rr.id = requestId;
    rr.position = position;
    rr.suffix = input.suffix;
    rr.manual = manualTrigger;
    rr.structuredEdit = structuredEdit;
    rr.instruction = instruction;
    rr.clarification = clarification;
    rr.buildHints = buildHints;
    rr.priorityHints = resolvedPriorityHints;
    rr.focusLines = focusLines;
    rr.retryCount = retryCount;
    rr.index = index;
    rr.allowedFiles = bundle.attachedFiles;
    rr.shownRanges = bundle.shownRanges;

    m_runningRequests.insert(editor, rr);
    m_requestEditors.insert(requestId, editor);

    emit requestStarted(requestId);
    m_engine->request(requestId, input);
}

bool CompletionController::validateInlineSnippet(const QString &filePath,
                                                 const QString &snippet,
                                                 QStringList *problems) const
{
    if (!m_index || snippet.trimmed().isEmpty())
        return true;
    bool ok = true;

    static const QRegularExpression uiRefRe(QStringLiteral("\\bui\\s*->\\s*([A-Za-z_]\\w*)"));
    QSet<QString> usedUi;
    QRegularExpressionMatchIterator uit = uiRefRe.globalMatch(snippet);
    while (uit.hasNext())
        usedUi.insert(uit.next().captured(1));

    if (!usedUi.isEmpty()) {
        const UiFileInfo *ui = m_index->uiForFile(filePath);
        if (ui) {
            const QSet<QString> valid = ui->componentNames();
            QStringList bad;
            for (const QString &n : usedUi) {
                if (!valid.contains(n))
                    bad.append(QStringLiteral("ui->") + n);
            }
            if (!bad.isEmpty()) {
                QStringList allowed;
                for (const UiComponent &c : ui->components)
                    allowed.append(c.name + QLatin1Char(':') + c.className);
                problems->append(QStringLiteral("模型生成了 %1 中不存在的组件：%2。真实组件为：%3")
                                     .arg(ui->relativePath, bad.join(QStringLiteral(", ")),
                                          allowed.join(QStringLiteral(", "))));
                ok = false;
            }
        } else {
            const QStringList candidates = m_index->uiCandidatesForFile(filePath);
            problems->append(QStringLiteral("模型生成了 ui-> 引用，但当前文件未唯一绑定 .ui 文件（候选：%1），无法核实组件是否存在。")
                                 .arg(candidates.isEmpty() ? QStringLiteral("无") : candidates.join(QStringLiteral(", "))));
            ok = false;
        }
    }

    const QStringList missingHeaders = m_index->unresolvedLocalIncludes(filePath, snippet);
    if (!missingHeaders.isEmpty()) {
        problems->append(QStringLiteral("模型生成了项目中不存在的本地头文件引用：%1")
                             .arg(missingHeaders.join(QStringLiteral(", "))));
        ok = false;
    }

    if (settings().strictSymbolValidation()) {
    static const QRegularExpression memberPtrRe(
        QStringLiteral("&\\s*([A-Za-z_]\\w*)\\s*::\\s*([A-Za-z_]\\w*)"));
    QRegularExpressionMatchIterator mit = memberPtrRe.globalMatch(snippet);
    while (mit.hasNext()) {
        const QRegularExpressionMatch m = mit.next();
        const QString cls = m.captured(1);
        const QString member = m.captured(2);
        if (!m_index->isKnownProjectClass(cls))
            continue;
        if (!m_index->isKnownClassMember(cls, member)) {
            problems->append(QStringLiteral("模型在 connect/成员指针中引用了不存在的 &%1::%2；该类现有成员示例：%3")
                                 .arg(cls, member,
                                      m_index->classMemberSignatures(cls, 12).join(QStringLiteral(" | "))));
            ok = false;
        }
    }
    }
    return ok;
}

bool CompletionController::handleInlineReply(TextEditor::TextEditorWidget *editor,
                                             const RunningRequest &running,
                                             const QString &text)
{
    const ModelReply reply = parseModelReply(text, true);
    const QString filePath = editor->textDocument()->filePath().toFSPathString();
    const QString lineText = editor->document()->findBlock(qMin(running.position, qMax(0, editor->document()->characterCount()))).text();

    if (reply.kind == ModelReplyKind::NeedContext) {
        handleNeedContext(editor, running, reply.missing, reply.question,
                          Tr::tr("光标行代码：%1").arg(lineText), false);
        return true;
    }

    if (reply.kind == ModelReplyKind::Invalid) {
        // Never insert broken JSON into C++ code. Retry silently with fresh context; never nag with popups.
        if (running.retryCount < 2) {
            const QString clar = Tr::tr(
                "上次输出未通过解析（%1）。请只输出光标处可直接插入的纯 C++ 代码片段，"
                "禁止输出 JSON、Markdown 代码块或解释文字；不确定就输出空字符串。").arg(reply.error);
            launchStructuredEdit(editor, false, running.instruction, clar,
                                 running.buildHints, running.priorityHints, running.focusLines,
                                 running.retryCount + 1, false, running.position);
        } else {
            MessageManager::writeSilently(
                Tr::tr("QodeComplete：模型连续返回残缺/非纯代码内容，已阻止插入（未修改代码）：%1").arg(reply.error));
        }
        return true;
    }

    // ui-> component names and local quoted #includes are ALWAYS verified (never optional via INI).
    if (running.index) {
        QStringList problems;
        if (!validateInlineSnippet(filePath, reply.rawText, &problems)) {
            handleNeedContext(editor, running, problems,
                              Tr::tr("补全代码包含不存在的组件或头文件，已拦截。"),
                              Tr::tr("原光标行代码：%1").arg(lineText), false);
            return true;
        }
    }
    return false;
}

void CompletionController::processStructuredReply(TextEditor::TextEditorWidget *editor,
                                                   const RunningRequest &running,
                                                   const QString &text)
{
    const ModelReply reply = parseModelReply(text, false);
    if (reply.kind == ModelReplyKind::Invalid) {
        if (running.retryCount < 2) {
            const QString clar = Tr::tr("上次编辑输出未通过格式检查（%1）。请严格返回单个合法 JSON 对象："
                                        "status=\"ok\" 且 operations 非空，或信息确实缺失时 status=\"need_context\"。")
                                     .arg(reply.error);
            launchStructuredEdit(editor, true, running.instruction, clar,
                                 running.buildHints, running.priorityHints, running.focusLines,
                                 running.retryCount + 1, running.manual, running.position);
        } else {
            QMessageBox::warning(ICore::dialogParent(),
                                 Tr::tr("QodeComplete：未写入任何代码"),
                                 Tr::tr("自动重试 2 次后模型仍未返回合法编辑 JSON，已整批放弃（未改动任何文件）：\n%1")
                                     .arg(reply.error));
        }
        return;
    }

    if (reply.kind == ModelReplyKind::NeedContext) {
        handleNeedContext(editor, running, reply.missing, reply.question, running.instruction, false);
        return;
    }

    if (reply.kind == ModelReplyKind::RawInline || reply.operations.isEmpty()) {
        if (running.retryCount < 2) {
            const QString clar = Tr::tr("上次返回为空或非 insert/delete/replace 操作。请返回 operations 数组中的 insert/delete/replace 操作（JSON）。");
            launchStructuredEdit(editor, true, running.instruction, clar,
                                 running.buildHints, running.priorityHints, running.focusLines,
                                 running.retryCount + 1, running.manual, running.position);
        } else {
            MessageManager::writeDisrupting(
                Tr::tr("QodeComplete：模型多次未返回可执行的 insert/delete/replace 操作，未修改任何文件。"));
        }
        return;
    }

    // Auto mode is never allowed to rewrite files silently.
    if (!running.manual) {
        MessageManager::writeDisrupting(
            Tr::tr("QodeComplete：模型给出了多文件修改建议，已阻止自动改写。请用 Alt+E 手动确认后应用。"));
        return;
    }

    ValidationInput vi;
    vi.index = running.index.get();
    vi.currentFilePath = editor->textDocument()->filePath().toFSPathString();
    vi.allowedFiles = running.allowedFiles;
    vi.shownRanges = running.shownRanges;
    vi.freshContents = freshContentsForIndex(running.index);
    const QString currentKey = ProjectIndex::pathKey(vi.currentFilePath);
    if (!vi.freshContents.contains(currentKey))
        vi.freshContents.insert(currentKey, normaliseLineBreaks(editor->document()->toPlainText()));
    vi.strictSymbols = settings().strictSymbolValidation();

    const ValidationResult vr = validateEditOperations(reply.operations, vi);
    if (!vr.ok) {
        RunningRequest ctxRunning = running;
        for (const EditOperation &op : reply.operations) {
            QString err;
            const QString abs = running.index
                                    ? running.index->resolveProjectFile(op.fileRef, vi.currentFilePath, &err)
                                    : QString();
            if (!abs.isEmpty()) {
                appendUnique(&ctxRunning.priorityHints, abs);
                ctxRunning.focusLines.insert(abs, qMax(1, op.line));
            }
        }
        const QStringList miss = vr.missing.isEmpty() ? QStringList{vr.error} : vr.missing;
        handleNeedContext(editor, ctxRunning, miss,
                          vr.question.isEmpty() ? vr.error : vr.question,
                          running.instruction, false);
        return;
    }

    confirmAndApplyPlan(vr, vi.freshContents);
}

void CompletionController::handleNeedContext(TextEditor::TextEditorWidget *editor,
                                             const RunningRequest &running,
                                             const QStringList &missing,
                                             const QString &question,
                                             const QString &extraInstructionContext,
                                             bool offerStructuredFallback)
{
    Q_UNUSED(offerStructuredFallback)

    if (running.retryCount >= 2) {
        const QString shortReason = missing.isEmpty() ? question.left(240)
                                                      : missing.mid(0, 2).join(QStringLiteral("；")).left(360);
        const QString summary = Tr::tr("QodeComplete：已自动检索跨文件上下文并重试 2 次，仍有未核实信息，本次未写入任何猜测代码。原因：%1")
                                    .arg(shortReason.isEmpty() ? question.left(200) : shortReason);
        MessageManager::writeSilently(summary + QLatin1Char('\n') + missing.join(QLatin1Char('\n')));
        if (running.structuredEdit)
            MessageManager::writeDisrupting(summary);
        return;
    }

    const QString currentFilePath = editor->textDocument()->filePath().toFSPathString();
    const QHash<QString, QString> buffers = openBufferTexts();
    std::shared_ptr<ProjectIndex> work = running.index
                                             ? std::make_shared<ProjectIndex>(*running.index)
                                             : std::make_shared<ProjectIndex>();
    if (!running.index)
        work->build(currentFilePath, buffers, running.buildHints);

    QStringList buildHints = running.buildHints;
    QStringList priorityHints = running.priorityHints;
    QHash<QString, int> focusLines = running.focusLines;

    const QString modelText = missing.join(QLatin1Char('\n')) + QLatin1Char('\n') + question;

    // 1. Auto-include sibling projects mentioned by project dir name, CMake project() name or target name
    //    (for example "ModbusSlave" -> D:/QT_work/Modbusserver, "client" -> D:/QT_work/client).
    work->includeProjectsMentionedIn(modelText + QLatin1Char('\n') + running.instruction + QLatin1Char('\n')
                                         + extraInstructionContext,
                                     buffers);
    // Persist those extra project dirs into buildHints (as directories, not .ui files, so no +200 fake binding bonus).
    for (const WorkspaceProjectInfo &wp : work->workspaceProjects()) {
        if (ProjectIndex::pathKey(wp.dirPath) == ProjectIndex::pathKey(work->rootPath()))
            continue;
        bool included = false;
        for (const IndexedFile &f : work->files()) {
            if (ProjectIndex::pathKey(work->projectRootFor(f.absolutePath))
                == ProjectIndex::pathKey(wp.dirPath)) {
                included = true;
                break;
            }
        }
        if (included)
            appendUnique(&buildHints, wp.dirPath);
    }

    // 2. Resolve file references (with optional :line) in missing/question; if not indexed, search D:/QT_work siblings.
    QStringList fileRefs, uiRefsFromModel;
    QHash<QString, int> locHints;
    extractFileAndLineHints(modelText, &fileRefs, &uiRefsFromModel, &locHints);
    QStringList allRefs = fileRefs + uiRefsFromModel;

    for (const QString &ref : allRefs) {
        QString err;
        QString abs = work->resolveProjectFile(ref, currentFilePath, &err);
        if (abs.isEmpty()) {
            const QStringList diskMatches = work->findWorkspaceFiles(QFileInfo(ref).fileName());
            int attachedCount = 0;
            for (const QString &m : diskMatches) {
                if (attachedCount >= 4)
                    break;
                const QString projDir = work->projectRootFor(m);
                if (ProjectIndex::pathKey(projDir) != ProjectIndex::pathKey(work->rootPath())) {
                    if (work->includeProjectDirectory(projDir, buffers))
                        appendUnique(&buildHints, projDir);
                }
                // After including its project dir, absolute path lookup resolves deterministically.
                const IndexedFile *f = work->fileForPath(m);
                if (f) {
                    appendUnique(&priorityHints, f->absolutePath);
                    ++attachedCount;
                }
            }
        } else {
            appendUnique(&priorityHints, abs);
        }
    }
    for (auto it = locHints.constBegin(); it != locHints.constEnd(); ++it) {
        const QStringList matches = work->findWorkspaceFiles(QFileInfo(it.key()).fileName());
        for (const QString &m : matches) {
            const IndexedFile *f = work->fileForPath(m);
            if (f)
                focusLines.insert(f->absolutePath, qMax(1, it.value()));
        }
    }

    // 3. Class names / identifiers mentioned in missing/question: attach headers and reference definitions.
    static const QRegularExpression idRe(QStringLiteral("\\b[A-Za-z_]\\w{3,}\\b"));
    QRegularExpressionMatchIterator iit = idRe.globalMatch(modelText);
    int idCount = 0;
    while (iit.hasNext() && idCount < 16) {
        const QString id = iit.next().captured(0);
        ++idCount;
        if (work->isKnownProjectClass(id)) {
            const QString hdr = work->headerForClass(id);
            const IndexedFile *hf = work->fileForPath(hdr);
            if (hf)
                appendUnique(&priorityHints, hf->absolutePath);
        }
        const QStringList locs = work->referenceLocations(id, 3);
        QStringList refFiles;
        QHash<QString, int> refLines;
        extractFileAndLineHints(locs.join(QLatin1Char('\n')), &refFiles, nullptr, &refLines);
        for (const QString &rf : refFiles) {
            QString err;
            const QString abs = work->resolveProjectFile(rf, currentFilePath, &err);
            if (!abs.isEmpty()) {
                appendUnique(&priorityHints, abs);
                for (auto fl = refLines.constBegin(); fl != refLines.constEnd(); ++fl) {
                    if (QFileInfo(fl.key()).fileName().compare(QFileInfo(rf).fileName(), Qt::CaseInsensitive) == 0)
                        focusLines.insert(abs, qMax(1, fl.value()));
                }
            }
        }
    }

    // 4. Build grounded clarification: tell model which exact ui-> names were fake + nearest REAL names to pick from.
    QStringList symbolFeedback = missing;
    static const QRegularExpression uiRefRe(QStringLiteral("ui\\s*->\\s*([A-Za-z_]\\w*)"));
    QSet<QString> rejectedNames;
    QRegularExpressionMatchIterator uit = uiRefRe.globalMatch(modelText);
    while (uit.hasNext())
        rejectedNames.insert(uit.next().captured(1));

    const UiFileInfo *boundUi = work->uiForFile(currentFilePath);
    if (!rejectedNames.isEmpty() && boundUi) {
        const QSet<QString> valid = boundUi->componentNames();
        QStringList notes;
        for (const QString &bad : rejectedNames) {
            if (valid.contains(bad))
                continue;
            // Find up to 3 closest real widget names purely to inform the model's re-pick.
            QVector<QPair<int, QString>> near;
            for (const QString &realName : valid) {
                const int d = levenshteinDistance(bad.toLower(), realName.toLower());
                if (d <= 4)
                    near.append(qMakePair(d, realName));
            }
            std::sort(near.begin(), near.end(), [](const QPair<int, QString> &a, const QPair<int, QString> &b) {
                return a.first < b.first;
            });
            QStringList suggestions;
            for (int k = 0; k < near.size() && k < 3; ++k) {
                const QString rn = near.at(k).second;
                QString cls;
                for (const UiComponent &c : boundUi->components) {
                    if (c.name == rn) {
                        cls = c.className;
                        break;
                    }
                }
                suggestions.append(rn + QLatin1Char('(') + cls + QLatin1Char(')'));
            }
            notes.append(suggestions.isEmpty()
                             ? QStringLiteral("ui->%1 (无相近名字，必须从 Allowed ui-> names 中原样挑选)").arg(bad)
                             : QStringLiteral("ui->%1 (本表单真实相近组件: %2)").arg(bad, suggestions.join(QStringLiteral(", "))));
        }
        if (!notes.isEmpty()) {
            symbolFeedback.append(
                Tr::tr("以下 ui-> 组件名在 %1 中不存在，严禁再次输出：\n%2\n正确写法必须从上下文 Allowed ui-> names 中原样选择，"
                       "不要自行拼接或修改大小写/字母。")
                    .arg(boundUi->relativePath, notes.join(QLatin1Char('\n'))));
        }
    }

    QString nextInstruction = running.instruction;
    if (running.structuredEdit && nextInstruction.isEmpty())
        nextInstruction = extraInstructionContext;

    const QString clar = QStringLiteral(
        "[插件本地自动跨文件检索第 %1 轮——无需用户输入，已自动附加相关真实文件源码]\n"
        "上次请求未直接完成的原因：\n%2\n"
        "检索说明：%3\n"
        "要求：严格依据上下文中的 CONFIRMED ui_file 组件清单、ATTACHED_FILE 真实源码和已声明成员生成；"
        "只能使用其中真实存在的名字。%4")
        .arg(running.retryCount + 1)
        .arg(symbolFeedback.join(QStringLiteral("\n- ")).left(4000))
        .arg(QStringLiteral("已在项目及工作区目录（%1）自动按项目名、文件名、类名和符号位置检索并附上相关文件。")
                 .arg(work->workspaceRoot().isEmpty() ? work->rootPath() : work->workspaceRoot()))
        .arg(running.structuredEdit
                 ? QStringLiteral("按结构化编辑 JSON 格式输出 insert/delete/replace。")
                 : QStringLiteral("只输出光标处要插入的纯 C++ 代码片段（无 JSON、无解释），不确定就输出空字符串。"));

    const bool nextStructured = running.structuredEdit; // keep inline inline; never force multi-file rewrite
    launchStructuredEdit(editor,
                         nextStructured,
                         nextInstruction,
                         clar.left(8000),
                         buildHints,
                         priorityHints,
                         focusLines,
                         running.retryCount + 1,
                         nextStructured ? running.manual : false,
                         running.position);
}

bool CompletionController::confirmAndApplyPlan(const ValidationResult &plan,
                                               const QHash<QString, QString> &validatedContents)
{
    if (!plan.ok || plan.edits.isEmpty())
        return false;

    QDialog dialog(ICore::dialogParent());
    dialog.setWindowTitle(Tr::tr("QodeComplete：确认插入/删除/替换修改"));
    dialog.resize(920, 680);
    auto *layout = new QVBoxLayout(&dialog);

    auto *summary = new QLabel(Tr::tr("以下为经过真实文件与引用一致性校验的修改预览。只有点击确认后才会写入编辑器缓冲区（不自动保存，可 Ctrl+Z 撤销）。"));
    summary->setWordWrap(true);
    layout->addWidget(summary);

    auto *preview = new QPlainTextEdit(&dialog);
    preview->setReadOnly(true);
    preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview->setPlainText(plan.previewText);
    layout->addWidget(preview, 1);

    auto *buttons = new QDialogButtonBox(&dialog);
    QPushButton *applyBtn = buttons->addButton(Tr::tr("确认应用（不自动保存）"), QDialogButtonBox::AcceptRole);
    buttons->addButton(Tr::tr("取消"), QDialogButtonBox::RejectRole);
    applyBtn->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return false;

    QStringList fileKeys;
    QHash<QString, QVector<PlannedEdit>> editsByKey;
    QHash<QString, QString> absByKey;
    for (const PlannedEdit &pe : plan.edits) {
        const QString key = ProjectIndex::pathKey(pe.fileAbs);
        if (!editsByKey.contains(key)) {
            fileKeys.append(key);
            absByKey.insert(key, pe.fileAbs);
        }
        editsByKey[key].append(pe);
    }

    // Step 1: open every target in Qt Creator's editor manager BEFORE touching anything.
    QHash<QString, TextDocument *> docsByKey;
    for (const QString &key : fileKeys) {
        const FilePath fp = FilePath::fromString(absByKey.value(key));
        EditorManager::openEditor(fp,
                                  {},
                                  EditorManager::DoNotMakeVisible | EditorManager::IgnoreNavigationHistory);
        TextDocument *td = TextDocument::textDocumentForFilePath(fp);
        if (!td || !td->document()) {
            QMessageBox::warning(ICore::dialogParent(),
                                 Tr::tr("QodeComplete：无法打开目标文件"),
                                 Tr::tr("无法在内置编辑器中打开 %1。为保证原子性，本次所有文件均未修改。")
                                     .arg(absByKey.value(key)));
            return false;
        }
        docsByKey.insert(key, td);
    }

    // Step 2: verify no concurrent user edits happened while diff dialog was open,
    // verify exact QTextCursor selection, and clear visible suggestions safely first.
    for (const QString &key : fileKeys) {
        TextDocument *td = docsByKey.value(key);
        const QString nowText = normaliseLineBreaks(td->plainText());
        if (nowText != normaliseLineBreaks(validatedContents.value(key))) {
            QMessageBox::warning(ICore::dialogParent(),
                                 Tr::tr("QodeComplete：文件已变化，已取消写入"),
                                 Tr::tr("确认期间文件 %1 的内容又被修改。为避免错位覆盖，所有文件均未改动。"
                                        "请重新发起编辑请求。")
                                     .arg(absByKey.value(key)));
            return false;
        }
        QTextDocument *doc = td->document();
        for (const PlannedEdit &pe : editsByKey.value(key)) {
            QTextCursor checkCursor(doc);
            checkCursor.setPosition(pe.startOffset);
            checkCursor.setPosition(pe.endOffset, QTextCursor::KeepAnchor);
            const QString selected = normaliseLineBreaks(checkCursor.selectedText());
            if (selected != normaliseLineBreaks(pe.removedText)) {
                QMessageBox::warning(
                    ICore::dialogParent(),
                    Tr::tr("QodeComplete：范围核对失败"),
                    Tr::tr("文件 %1 的目标区间原文核对不一致，已取消全部写入（未改动任何文件）。")
                        .arg(absByKey.value(key)));
                return false;
            }
        }
    }

    // Clear any visible inline/NES suggestion BEFORE applying text edits (never from inside apply()).
    for (const QString &key : fileKeys) {
        for (BaseTextEditor *be : BaseTextEditor::textEditorsForDocument(docsByKey.value(key))) {
            if (TextEditorWidget *w = be->editorWidget()) {
                if (w->suggestionVisible())
                    w->clearSuggestion();
                clearNextEdit(w);
            }
        }
    }

    // Step 3: apply bottom-to-top inside one undo group per document (buffers only, never save to disk).
    for (const QString &key : fileKeys) {
        QTextDocument *doc = docsByKey.value(key)->document();
        QVector<PlannedEdit> ordered = editsByKey.value(key);
        std::sort(ordered.begin(), ordered.end(), [](const PlannedEdit &a, const PlannedEdit &b) {
            return a.startOffset > b.startOffset;
        });
        QTextCursor groupCursor(doc);
        groupCursor.beginEditBlock();
        for (const PlannedEdit &pe : ordered) {
            QTextCursor c(doc);
            c.setPosition(pe.startOffset);
            c.setPosition(pe.endOffset, QTextCursor::KeepAnchor);
            c.insertText(pe.insertedText);
        }
        groupCursor.endEditBlock();
    }

    m_indexDirty = true;
    const QString firstAbs = absByKey.value(fileKeys.first());
    EditorManager::openEditor(FilePath::fromString(firstAbs));
    if (TextDocument *firstTd = TextDocument::textDocumentForFilePath(FilePath::fromString(firstAbs))) {
        const QList<BaseTextEditor *> editors = BaseTextEditor::textEditorsForDocument(firstTd);
        for (BaseTextEditor *be : editors) {
            if (TextEditorWidget *w = be->editorWidget()) {
                QTextCursor tc(w->document());
                const int docMax = qMax(0, w->document()->characterCount() - 1);
                const int pos = qBound(0, editsByKey.value(fileKeys.first()).first().startOffset, docMax);
                tc.setPosition(pos);
                w->setTextCursor(tc);
                w->setFocus();
                break;
            }
        }
    }

    MessageManager::writeDisrupting(
        Tr::tr("QodeComplete：已应用 %1 项跨文件编辑（写入编辑器缓冲区，未自动保存；Ctrl+Z 可撤销）")
            .arg(plan.edits.size()));
    return true;
}

} // namespace QodeComplete
