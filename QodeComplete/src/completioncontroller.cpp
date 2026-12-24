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
#include <coreplugin/messagemanager.h>
#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>
#include <texteditor/textmark.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>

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

// Gutter marker shown on the comment line while a jump-line completion is pending.
class JumpMark : public TextEditor::TextMark
{
public:
    JumpMark(TextEditor::TextDocument *document, int lineNumber, std::function<void()> onClicked)
        : TextEditor::TextMark(document, lineNumber, category())
        , m_onClicked(std::move(onClicked))
    {
        QIcon markIcon(QStringLiteral(":/qodecomplete/resources/check.svg"));
        if (markIcon.isNull())
            markIcon = QIcon(QStringLiteral(":/qodecomplete/check.svg"));
        setIcon(markIcon);
        setToolTip(Tr::tr("QodeComplete：点击接受下一行的补全（也可按 Tab）"));
        setPriority(TextEditor::TextMark::NormalPriority);
    }

    bool isClickable() const override { return true; }
    void clicked() override
    {
        if (m_onClicked)
            m_onClicked();
    }

private:
    static TextEditor::TextMarkCategory category()
    {
        return TextEditor::TextMarkCategory{Tr::tr("QodeComplete"),
                                            Utils::Id("QodeComplete.JumpSuggestion")};
    }

    std::function<void()> m_onClicked;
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

    m_markWatch.setInterval(300);
    connect(&m_markWatch, &QTimer::timeout, this, &CompletionController::pruneJumpMarks);
}

CompletionController::~CompletionController()
{
    disconnect(m_documentOpenedConnection);
    disconnect(m_documentClosedConnection);
    for (auto it = m_documentConnections.constBegin(); it != m_documentConnections.constEnd(); ++it)
        disconnect(it.value());
    qDeleteAll(m_debounceTimers);
    qDeleteAll(m_jumpMarks);
    m_jumpMarks.clear();
}

void CompletionController::openDocument(TextEditor::TextDocument *document)
{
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

    // Esc cancels a running request and hides the progress indicator.
    const QList<BaseTextEditor *> editors = BaseTextEditor::textEditorsForDocument(document);
    for (BaseTextEditor *editor : editors) {
        if (auto *widget = editor->editorWidget())
            widget->installEventFilter(this);
    }
}

void CompletionController::closeDocument(TextEditor::TextDocument *document)
{
    const auto it = m_documentConnections.find(document);
    if (it == m_documentConnections.end())
        return;
    disconnect(it.value());
    m_documentConnections.erase(it);

    // Marks of a closed document must not outlive it.
    pruneJumpMarks();
}

void CompletionController::handleDocumentChanged(TextEditor::TextDocument *document,
                                                 int position,
                                                 int charsRemoved,
                                                 int charsAdded)
{
    const Settings &s = settings();

    if (!s.enabled() || isManualOnly())
        return;

    auto *textEditor = BaseTextEditor::currentTextEditor();
    if (!textEditor || textEditor->document() != document)
        return;

    TextEditorWidget *widget = textEditor->editorWidget();
    if (!widget || widget->isReadOnly() || widget->multiTextCursor().hasMultipleCursors())
        return;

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
    if (cursor.hasMultipleCursors() || cursor.hasSelection())
        return;

    // A stale ghost suggestion from the previous request must not block a new one.
    if (editor->suggestionVisible())
        editor->clearSuggestion();

    cancelRunningRequest(editor);
    trackEditor(editor);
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
    input.filePath = textDocument->filePath().toUrlishString();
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

    // Fast cross-file context (default on): exact .ui object names + paired header
    // declarations + relevant snippets. Local & cached, keeps thinking OFF.
    if (s.fastCrossFile()) {
        input.extraContext = ContextProvider::collect(textDocument,
                                                      input.prefix,
                                                      s.fastCrossFileChars());
    }

    // Optional slow deep fallback (opt-in, default off): only when explicitly enabled
    // and previous completions did not change line count.
    const EscalationState &state = m_escalation[editor];
    if (s.deepFallback() && state.unchanged >= 2) {
        input.deep = true;
        if (input.extraContext.isEmpty())
            input.extraContext = collectRelatedContext(editor);
    }

    const quint64 requestId = ++m_lastRequestId;
    m_runningRequests.insert(editor, RunningRequest{requestId, position, jump, anchor, markLine, input.suffix, manual});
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
    applyCompletion(editor, text, running.position, running.jump, running.anchor, running.markLine, running.suffix);
    updateEscalation(editor);
}

void CompletionController::handleCompletionFailed(quint64 requestId, const QString &error)
{
    const auto editorIt = m_requestEditors.find(requestId);
    if (editorIt == m_requestEditors.end())
        return;

    bool manual = false;
    for (auto it = m_runningRequests.constBegin(); it != m_runningRequests.constEnd(); ++it) {
        if (it.value().id == requestId) {
            manual = it.value().manual;
            break;
        }
    }

    m_requestEditors.erase(editorIt);
    dropRunningRequestById(requestId);
    emit requestFinished(requestId);

    // Automatic background failures (empty answer, transient errors after silent
    // retries) never disrupt the editor. Only write non-disrupting lines to the
    // General Messages pane, throttling identical messages.
    if (error.isEmpty() && !manual)
        return;

    const QString full = Tr::tr("QodeComplete：%1")
                             .arg(error.isEmpty()
                                      ? Tr::tr("模型这次未给出补全建议（可换个位置再按 Alt+\\ 重试）。")
                                      : error);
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
    const Text::Position anchor
        = Text::Position::fromPositionInDocument(editor->document(), anchorPosition);

    const TextSuggestion::Data suggestion{Text::Range{anchor, anchor}, anchor, completionText};
    editor->insertSuggestion(
        std::make_unique<LLMSuggestion>(QList<TextSuggestion::Data>{suggestion}, editor->document()));
}

void CompletionController::trackEditor(TextEditor::TextEditorWidget *editor)
{
    if (m_editorDestroyedConnections.contains(editor))
        return;

    const QMetaObject::Connection connection
        = connect(editor, &QObject::destroyed, this, [this, editor]() {
              m_editorDestroyedConnections.remove(editor);
              m_escalation.remove(editor);
              TextEditor::TextMark *mark = m_jumpMarks.take(editor);
              if (mark)
                  delete mark;
          });
    m_editorDestroyedConnections.insert(editor, connection);
}

void CompletionController::addJumpMark(TextEditor::TextEditorWidget *editor, int lineNumber)
{
    if (lineNumber < 1)
        return;

    TextDocument *document = editor->textDocument();
    if (!document)
        return;

    const QPointer<TextEditorWidget> guard(editor);
    auto *mark = new JumpMark(document, lineNumber, [guard]() {
        if (!guard)
            return;
        if (TextSuggestion *suggestion = guard->currentSuggestion()) {
            suggestion->apply();
            guard->clearSuggestion();
        }
    });
    m_jumpMarks.insert(editor, mark);

    if (!m_markWatch.isActive())
        m_markWatch.start();
}

void CompletionController::clearJumpMark(TextEditor::TextEditorWidget *editor)
{
    TextEditor::TextMark *mark = m_jumpMarks.take(editor);
    if (!mark)
        return;

    if (TextDocument *document = mark->baseTextDocument())
        document->removeMark(mark);
    delete mark;

    if (m_jumpMarks.isEmpty())
        m_markWatch.stop();
}

void CompletionController::pruneJumpMarks()
{
    for (auto it = m_jumpMarks.begin(); it != m_jumpMarks.end();) {
        TextEditor::TextEditorWidget *editor = it.key();
        TextEditor::TextMark *mark = it.value();
        const bool stale = !mark->baseTextDocument() || !editor->suggestionVisible();
        if (!stale) {
            ++it;
            continue;
        }

        if (TextDocument *document = mark->baseTextDocument())
            document->removeMark(mark);
        delete mark;
        it = m_jumpMarks.erase(it);
    }

    if (m_jumpMarks.isEmpty())
        m_markWatch.stop();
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
        if (keyEvent->key() == Qt::Key_Escape) {
            if (auto *editor = qobject_cast<TextEditorWidget *>(watched)) {
                if (QTimer *timer = m_debounceTimers.value(editor); timer && timer->isActive())
                    timer->stop();
                cancelRunningRequest(editor);
                clearJumpMark(editor);
            }
        }
    }
    return QObject::eventFilter(watched, event);
}

} // namespace QodeComplete
