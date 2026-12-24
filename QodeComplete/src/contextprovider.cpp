// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "contextprovider.h"

#include <coreplugin/editormanager/documentmodel.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/idocument.h>
#include <texteditor/textdocument.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace QodeComplete {

namespace {

constexpr qint64 kMaxFileReadBytes = 512 * 1024; // never read huge generated files fully

struct CachedFileEntry
{
    qint64 size = -1;
    qint64 mtime = 0;
    QString content;
    QString symbols; // UI object names or header declarations
};

QMutex g_cacheMutex;
QHash<QString, CachedFileEntry> g_cache;

struct SnapshotEntry
{
    qint64 timestampMs = 0;
    int maxChars = 0;
    QString text;
};
QHash<QString, SnapshotEntry> g_snapshots;

QString extractUiObjectsImpl(const QString &xmlContent)
{
    static const QRegularExpression widgetRe(
        QStringLiteral("<(?:widget|layout)\\s+[^>]*?class=\"([^\"]+)\"[^>]*?name=\"([^\"]+)\""));
    QStringList pairs;
    QSet<QString> seen;
    auto it = widgetRe.globalMatch(xmlContent);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString name = m.captured(2);
        const QString item = name + QLatin1Char(':') + m.captured(1);
        if (name == QLatin1String("MainWindow") || name == QLatin1String("Form")
            || item.section(QLatin1Char(':'), 1).contains(QLatin1String("Layout"))
            || name == QLatin1String("centralwidget") || name == QLatin1String("menubar")
            || name == QLatin1String("statusbar") || seen.contains(item))
            continue;
        seen.insert(item);
        pairs.append(item);
    }
    // Also handle reversed attribute order (name= before class=)
    static const QRegularExpression widgetRe2(
        QStringLiteral("<(?:widget|layout)\\s+[^>]*?name=\"([^\"]+)\"[^>]*?class=\"([^\"]+)\""));
    it = widgetRe2.globalMatch(xmlContent);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString name = m.captured(1);
        const QString item = name + QLatin1Char(':') + m.captured(2);
        if (name == QLatin1String("MainWindow") || name == QLatin1String("Form")
            || item.section(QLatin1Char(':'), 1).contains(QLatin1String("Layout"))
            || name == QLatin1String("centralwidget") || name == QLatin1String("menubar")
            || name == QLatin1String("statusbar") || seen.contains(item))
            continue;
        seen.insert(item);
        pairs.append(item);
    }
    return pairs.join(QStringLiteral(", "));
}

QString extractDeclarationsImpl(const QString &codeContent)
{
    QString s = codeContent;
    s.remove(QRegularExpression(QStringLiteral("/\\*[\\s\\S]*?\\*/")));

    QStringList kept;
    const QStringList lines = s.split(QLatin1Char('\n'));
    int braceDepth = 0;
    for (QString line : lines) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1String("//")))
            continue;
        if (line.startsWith(QLatin1String("#"))) continue;
        if (line.startsWith(QLatin1String("class "))
            || line.startsWith(QLatin1String("struct ")) || line.startsWith(QLatin1String("enum "))
            || line == QLatin1String("Q_OBJECT") || line.endsWith(QLatin1String("slots:"))
            || line.endsWith(QLatin1String(":")) || line.endsWith(QLatin1String(" signals:"))) {
            kept.append(line);
        } else {
            const int depthBefore = braceDepth;
            for (const QChar c : line) {
                if (c == QLatin1Char('{')) ++braceDepth;
                else if (c == QLatin1Char('}')) --braceDepth;
            }
            if (depthBefore <= 1 && !line.contains(QLatin1Char('{'))) {
                if (line.endsWith(QLatin1String(");")) || line.endsWith(QLatin1String("const;"))
                    || (line.endsWith(QLatin1Char(';')) && line.contains(QLatin1Char('*'))))
                    kept.append(line);
            }
        }
        if (kept.join(QLatin1Char('\n')).size() > 6000)
            break;
    }
    return kept.join(QLatin1Char('\n'));
}

bool isSourceLikeSuffix(const QString &suffix)
{
    static const QStringList list = {
        "h", "hpp", "hh", "hxx", "cpp", "cc", "cxx", "c", "ui", "qml", "py", "js", "ts", "java", "rs", "cmake"
    };
    return list.contains(suffix.toLower());
}

bool isHeaderSuffix(const QString &suffix)
{
    const QString s = suffix.toLower();
    return s == QLatin1String("h") || s == QLatin1String("hpp") || s == QLatin1String("hh") || s == QLatin1String("hxx");
}

bool isCppSourceSuffix(const QString &suffix)
{
    const QString s = suffix.toLower();
    return s == QLatin1String("cpp") || s == QLatin1String("cc") || s == QLatin1String("cxx") || s == QLatin1String("c");
}

bool shouldSkipDir(const QString &name)
{
    static const QStringList skip = {
        "build", "cmake-build-debug", "cmake-build-release", "third_party", "thirdparty",
        "3rdparty", "external", "vendor", ".git", ".svn", ".qtc_clangd", "generated", "node_modules"
    };
    if (skip.contains(name.toLower()))
        return true;
    return name.startsWith(QLatin1String("build-")) || name.startsWith(QLatin1Char('.'));
}

const CachedFileEntry *loadCached(const QFileInfo &info)
{
    if (!info.exists() || !info.isFile() || info.size() > kMaxFileReadBytes)
        return nullptr;

    const QString key = info.absoluteFilePath();
    const qint64 size = info.size();
    const qint64 mtime = info.lastModified().toMSecsSinceEpoch();

    QMutexLocker locker(&g_cacheMutex);
    auto it = g_cache.find(key);
    if (it != g_cache.end() && it->size == size && it->mtime == mtime)
        return &it.value();

    QFile file(key);
    if (!file.open(QIODevice::ReadOnly))
        return nullptr;
    const QByteArray raw = file.read(kMaxFileReadBytes);
    if (raw.left(2048).contains('\0'))
        return nullptr;

    CachedFileEntry entry;
    entry.size = size;
    entry.mtime = mtime;
    entry.content = QString::fromUtf8(raw);

    if (info.suffix().compare(QLatin1String("ui"), Qt::CaseInsensitive) == 0)
        entry.symbols = extractUiObjectsImpl(entry.content);
    else if (isHeaderSuffix(info.suffix()))
        entry.symbols = extractDeclarationsImpl(entry.content);

    if (g_cache.size() > 512)
        g_cache.clear();
    auto inserted = g_cache.insert(key, entry);
    return &inserted.value();
}

QStringList extractKeywords(const QString &text, int maxCount)
{
    static const QRegularExpression identRe(QStringLiteral("[A-Za-z_][A-Za-z0-9_]{2,}"));
    QStringList out;
    QSet<QString> seen;
    static const QSet<QString> stopWords = {
        "the", "and", "for", "void", "int", "const", "this", "auto", "return", "include",
        "namespace", "using", "class", "struct", "public", "private", "QString", "true", "false", "nullptr"
    };
    // ui->xxx identifiers get top priority
    static const QRegularExpression uiRefRe(QStringLiteral("ui->([A-Za-z_][A-Za-z0-9_]*)"));
    auto uit = uiRefRe.globalMatch(text);
    while (uit.hasNext()) {
        const QString name = uit.next().captured(1);
        if (!seen.contains(name)) {
            seen.insert(name);
            out.append(name);
        }
    }
    auto it = identRe.globalMatch(text);
    while (it.hasNext() && out.size() < maxCount) {
        const QString word = it.next().captured(0);
        if (stopWords.contains(word) || seen.contains(word))
            continue;
        seen.insert(word);
        out.append(word);
    }
    return out;
}

QStringList relevantSnippets(const QString &content, const QStringList &keywords, int budgetChars)
{
    if (budgetChars <= 200 || keywords.isEmpty())
        return {};
    const QStringList lines = content.split(QLatin1Char('\n'));
    constexpr int windowSize = 25;
    QVector<QPair<int, int>> candidates; // <score, startLine>
    const int total = lines.size();
    for (int start = 0; start < total; start += windowSize / 2) {
        const int end = std::min(total, start + windowSize);
        int score = 0;
        for (int i = start; i < end; ++i) {
            const QString &l = lines.at(i);
            for (const QString &kw : keywords) {
                if (l.contains(kw))
                    score += kw.size() >= 5 ? 2 : 1;
            }
            if (l.contains(QStringLiteral("connect(")) || l.contains(QStringLiteral("->set")))
                score += 1;
        }
        if (score > 0)
            candidates.append({score, start});
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const auto &a, const auto &b) { return a.first > b.first; });

    QVector<QPair<int, int>> chosenRanges;
    QVector<QPair<int, QString>> chosen; // <startLine, block>
    int used = 0;
    for (const auto &c : candidates) {
        const int start = c.second;
        const int end = std::min(total, start + windowSize);
        bool overlap = false;
        for (const auto &r : chosenRanges) {
            if (!(end <= r.first || start >= r.second)) {
                overlap = true;
                break;
            }
        }
        if (overlap)
            continue;

        const QString snippet = lines.mid(start, end - start).join(QLatin1Char('\n'));
        const QString header = QStringLiteral("--- lines %1-%2 ---\n").arg(start + 1).arg(end);
        if (used + snippet.size() + header.size() > budgetChars)
            continue;
        chosenRanges.append({start, end});
        chosen.append({start, header + snippet});
        used += snippet.size() + header.size();
        if (chosen.size() >= 2)
            break;
    }
    std::sort(chosen.begin(), chosen.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    QStringList result;
    for (const auto &c : chosen)
        result.append(c.second);
    return result;
}

} // namespace

QString ContextProvider::collect(const TextEditor::TextDocument *currentDocument,
                                 const QString &prefixText,
                                 int maxChars)
{
    if (!currentDocument || maxChars <= 0)
        return {};

    const QString ownPath = currentDocument->filePath().toFSPathString();
    const QFileInfo ownInfo(ownPath);
    if (ownPath.isEmpty() || !ownInfo.exists())
        return {};

    // Snapshot cache (10s TTL): keeps Project context byte-identical across
    // consecutive keystrokes so server-side prompt caching hits reliably.
    {
        QMutexLocker locker(&g_cacheMutex);
        const auto it = g_snapshots.constFind(ownPath);
        if (it != g_snapshots.constEnd() && it->maxChars == maxChars
            && QDateTime::currentMSecsSinceEpoch() - it->timestampMs < 10000) {
            return it->text;
        }
    }

    const QString ownDir = ownInfo.absolutePath();
    const QString baseName = ownInfo.completeBaseName();
    const QString ownSuffix = ownInfo.suffix().toLower();

    QHash<QString, int> candidates; // absPath -> priority
    auto addCandidate = [&](const QString &p, int priority) {
        if (p.isEmpty())
            return;
        const QFileInfo fi(QDir::cleanPath(p));
        if (!fi.exists() || !fi.isFile())
            return;
        const QString abs = fi.absoluteFilePath();
        if (QDir::cleanPath(abs).compare(QDir::cleanPath(ownPath), Qt::CaseInsensitive) == 0)
            return;
        if (shouldSkipDir(fi.dir().dirName()))
            return;
        if (!isSourceLikeSuffix(fi.suffix().toLower()))
            return;
        if (!candidates.contains(abs) || candidates.value(abs) > priority)
            candidates.insert(abs, priority);
    };

    // 1a. Matching .ui file (highest priority — solves widget-name guessing)
    if (ownSuffix != QLatin1String("ui"))
        addCandidate(ownDir + QLatin1Char('/') + baseName + QStringLiteral(".ui"), 0);

    // 1b. Paired header/source
    if (isCppSourceSuffix(ownSuffix)) {
        const QString hdrPath = ownDir + QLatin1Char('/') + baseName + QStringLiteral(".h");
        addCandidate(hdrPath, 1);
        addCandidate(ownDir + QLatin1Char('/') + baseName + QStringLiteral(".hpp"), 1);
        if (const CachedFileEntry *hdr = loadCached(QFileInfo(hdrPath))) {
            static const QRegularExpression uiIncludeRe(QStringLiteral("#\\s*include\\s*\"ui_([^\"]+)\\.h\""));
            const auto m = uiIncludeRe.match(hdr->content);
            if (m.hasMatch())
                addCandidate(ownDir + QLatin1Char('/') + m.captured(1) + QStringLiteral(".ui"), 0);
        }
    } else if (isHeaderSuffix(ownSuffix)) {
        addCandidate(ownDir + QLatin1Char('/') + baseName + QStringLiteral(".cpp"), 2);
    }

    // 1c. Open documents in Qt Creator (in-memory text via TextDocument)
    int openIdx = 0;
    QHash<QString, QString> openDocText;
    for (Core::IDocument *doc : Core::DocumentModel::openedDocuments()) {
        if (auto *td = qobject_cast<TextEditor::TextDocument *>(doc)) {
            const QString p = td->filePath().toFSPathString();
            const QFileInfo fi(p);
            if (p != ownPath && isSourceLikeSuffix(fi.suffix().toLower())
                && (fi.absolutePath().contains(ownDir, Qt::CaseInsensitive)
                    || ownDir.contains(fi.absolutePath(), Qt::CaseInsensitive))) {
                addCandidate(p, 2 + openIdx);
                openDocText.insert(QDir::cleanPath(p), td->plainText());
            }
            ++openIdx;
        }
    }

    // 1d. Local #include directives
    static const QRegularExpression includeRe(QStringLiteral("#\\s*include\\s*\"([^\"]+)\""));
    QRegularExpressionMatchIterator mit = includeRe.globalMatch(currentDocument->plainText());
    while (mit.hasNext()) {
        const QString inc = mit.next().captured(1).trimmed();
        if (inc.startsWith(QLatin1String("ui_")) && inc.endsWith(QLatin1String(".h"))) {
            addCandidate(ownDir + QLatin1Char('/') + inc.mid(3, inc.size() - 5) + QStringLiteral(".ui"), 1);
            continue;
        }
        addCandidate(ownDir + QLatin1Char('/') + inc, 3);
        const QString parentDir = QFileInfo(ownDir).absolutePath();
        addCandidate(parentDir + QStringLiteral("/src/") + inc, 4);
        addCandidate(parentDir + QStringLiteral("/include/") + inc, 4);
        addCandidate(parentDir + QLatin1Char('/') + inc, 4);
    }

    // 1e. Same directory light fallback
    const QFileInfoList localFiles = QDir(ownDir).entryInfoList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    int localAdded = 0;
    for (const QFileInfo &fi : localFiles) {
        if (localAdded >= 20)
            break;
        if (isSourceLikeSuffix(fi.suffix()) && fi.suffix().toLower() != QLatin1String("txt")) {
            addCandidate(fi.absoluteFilePath(), 6);
            ++localAdded;
        }
    }

    // Deterministic sort (priority, then path) for prompt cache friendliness
    QList<QPair<int, QString>> sorted;
    for (auto it = candidates.constBegin(); it != candidates.constEnd(); ++it)
        sorted.append({it.value(), it.key()});
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) {
        if (a.first != b.first)
            return a.first < b.first;
        return a.second < b.second;
    });

    const QString tailPrefix = prefixText.right(2500);
    const QStringList keywords = extractKeywords(tailPrefix, 24);

    QString uiSection;
    QString codeSection;
    const int uiCap = maxChars / 3;
    const int codeCap = maxChars - uiCap;
    int codeUsed = 0;
    int filesIncluded = 0;

    for (const auto &entry : sorted) {
        const QString &path = entry.second;
        const QFileInfo fi(path);
        if (filesIncluded >= 8)
            break;

        // Prefer in-memory open-document text when available (handles unsaved edits!)
        QString content;
        QString symbols;
        const QString cleanPath = QDir::cleanPath(path);
        if (openDocText.contains(cleanPath)) {
            content = openDocText.value(cleanPath);
            if (fi.suffix().compare(QLatin1String("ui"), Qt::CaseInsensitive) == 0)
                symbols = extractUiObjectsImpl(content);
            else if (isHeaderSuffix(fi.suffix().toLower()))
                symbols = extractDeclarationsImpl(content);
        } else {
            const CachedFileEntry *cf = loadCached(fi);
            if (!cf)
                continue;
            content = cf->content;
            symbols = cf->symbols;
        }

        const QString fileName = fi.fileName();
        if (fi.suffix().compare(QLatin1String("ui"), Qt::CaseInsensitive) == 0) {
            if (symbols.isEmpty())
                continue;
            // Keep deterministic .ui document order: reordering by cursor keywords
            // breaks prefix-cache stability and is not needed once snapshot-cached.
            QString joined = symbols;

            int budgetLeft = uiCap - uiSection.size();
            if (budgetLeft < 120)
                continue;
            QString line = QStringLiteral("[%1] %2").arg(fileName, joined);
            if (line.size() > budgetLeft) {
                line = line.left(budgetLeft);
                const int lastComma = line.lastIndexOf(QStringLiteral(", "));
                if (lastComma > 40)
                    line = line.left(lastComma);
            }
            if (!uiSection.isEmpty())
                uiSection += QLatin1Char('\n');
            uiSection += line;
        } else {
            QString block;
            if (isHeaderSuffix(fi.suffix().toLower()) && !symbols.isEmpty()) {
                block = QStringLiteral("// declarations from %1\n%2\n").arg(fileName, symbols.left(1600));
            } else {
                const QStringList snippets = relevantSnippets(content, keywords, 1600);
                if (snippets.isEmpty())
                    continue; // nothing relevant: skip rather than dumping file header
                block = QStringLiteral("// snippets from %1\n%2\n").arg(fileName, snippets.join(QLatin1Char('\n')));
            }
            if (codeUsed + block.size() > codeCap)
                continue;
            codeSection += block + QLatin1Char('\n');
            codeUsed += block.size();
            ++filesIncluded;
        }
    }

    QString result;
    if (!uiSection.isEmpty())
        result += QStringLiteral("Available UI objectNames (use EXACT names as ui->name, never invent others):\n")
                  + uiSection + QStringLiteral("\n\n");
    if (!codeSection.isEmpty())
        result += QStringLiteral("Related declarations/snippets:\n") + codeSection;

    {
        QMutexLocker locker(&g_cacheMutex);
        if (g_snapshots.size() > 64)
            g_snapshots.clear();
        g_snapshots.insert(ownPath, SnapshotEntry{QDateTime::currentMSecsSinceEpoch(), maxChars, result});
    }
    return result;
}

void ContextProvider::clearCache()
{
    QMutexLocker locker(&g_cacheMutex);
    g_cache.clear();
    g_snapshots.clear();
}

} // namespace QodeComplete
