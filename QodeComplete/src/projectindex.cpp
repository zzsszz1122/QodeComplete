// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "projectindex.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QXmlStreamReader>

#include <algorithm>
#include <functional>

namespace QodeComplete {

namespace {

constexpr int kMaxSearchDepth = 10;

bool isSourceLikeSuffix(const QString &suffix)
{
    static const QSet<QString> suffixes = {
        QStringLiteral("c"),   QStringLiteral("cc"),  QStringLiteral("cpp"),
        QStringLiteral("cxx"), QStringLiteral("h"),   QStringLiteral("hh"),
        QStringLiteral("hpp"), QStringLiteral("hxx"), QStringLiteral("ui"),
        QStringLiteral("qml"), QStringLiteral("qrc"), QStringLiteral("pro"),
        QStringLiteral("pri"), QStringLiteral("cmake"), QStringLiteral("js"),
        QStringLiteral("ts"),  QStringLiteral("py"),  QStringLiteral("txt")
    };
    return suffixes.contains(suffix);
}

bool isCodeSuffix(const QString &suffix)
{
    static const QSet<QString> suffixes = {
        QStringLiteral("c"),    QStringLiteral("cc"), QStringLiteral("cpp"),
        QStringLiteral("cxx"),  QStringLiteral("h"),  QStringLiteral("hh"),
        QStringLiteral("hpp"),  QStringLiteral("hxx"), QStringLiteral("qml"),
        QStringLiteral("js"),   QStringLiteral("ts"), QStringLiteral("py")
    };
    return suffixes.contains(suffix);
}

bool isCppSuffix(const QString &suffix)
{
    static const QSet<QString> suffixes = {
        QStringLiteral("c"),   QStringLiteral("cc"),  QStringLiteral("cpp"),
        QStringLiteral("cxx"), QStringLiteral("h"),   QStringLiteral("hh"),
        QStringLiteral("hpp"), QStringLiteral("hxx")
    };
    return suffixes.contains(suffix);
}

QString cleanFileContent(const QByteArray &bytes)
{
    QByteArray data = bytes;
    if (data.startsWith("\xEF\xBB\xBF"))
        data.remove(0, 3);
    return QString::fromUtf8(data);
}

QString readDiskUtf8(const QString &path, bool *ok = nullptr)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (ok)
            *ok = false;
        return {};
    }
    const QString text = cleanFileContent(file.readAll());
    if (ok)
        *ok = true;
    return text;
}

QVector<int> lineStartsOf(const QString &content)
{
    QVector<int> starts;
    starts.append(0);
    for (int i = 0; i < content.size(); ++i) {
        if (content.at(i) == QLatin1Char('\n'))
            starts.append(i + 1);
    }
    return starts;
}

int lineNumberAtOffset(const QVector<int> &starts, int offset)
{
    int lo = 0;
    int hi = starts.size() - 1;
    int ans = 0;
    while (lo <= hi) {
        const int mid = (lo + hi) / 2;
        if (starts.at(mid) <= offset) {
            ans = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return ans + 1; // 1-based
}

int findMatchingBrace(const QString &text, int openPos)
{
    int depth = 0;
    bool inLineComment = false;
    bool inBlockComment = false;
    QChar stringQuote;
    for (int i = openPos; i < text.size(); ++i) {
        const QChar c = text.at(i);
        const QChar next = i + 1 < text.size() ? text.at(i + 1) : QChar();

        if (inLineComment) {
            if (c == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (c == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (!stringQuote.isNull()) {
            if (c == QLatin1Char('\\')) {
                ++i;
            } else if (c == stringQuote) {
                stringQuote = QChar();
            }
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('/')) {
            inLineComment = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            stringQuote = c;
            continue;
        }
        if (c == QLatin1Char('{'))
            ++depth;
        else if (c == QLatin1Char('}')) {
            --depth;
            if (depth == 0)
                return i;
        }
    }
    return -1;
}

QString extractClassNameFromText(const QString &content)
{
    static const QRegularExpression classRe(
        QStringLiteral("\\bclass\\s+(?:(?:Q_DECL_EXPORT|[A-Za-z_][A-Za-z0-9_]*EXPORT[A-Za-z0-9_]*)\\s+)?"
                       "([A-Za-z_]\\w*)\\s*(?::[^\\{;]+)?\\s*\\{"));
    const QRegularExpressionMatch m = classRe.match(content);
    return m.hasMatch() ? m.captured(1) : QString();
}

QString stripTrailingCr(QString line)
{
    if (line.endsWith(QLatin1Char('\r')))
        line.chop(1);
    return line;
}

QString collapseWhitespace(const QString &s)
{
    QString out = s;
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    out.replace(ws, QStringLiteral(" "));
    return out.trimmed();
}

QString formatLine(const QString &path, int line, const QString &text)
{
    QString compact = collapseWhitespace(text);
    if (compact.size() > 150)
        compact = compact.left(147) + QStringLiteral("...");
    return QStringLiteral("%1:%2: %3").arg(path).arg(line).arg(compact);
}

QStringList extractTokens(const QString &args)
{
    static const QRegularExpression tokenRe(
        QStringLiteral("\"([^\"]*)\"|'([^']*)'|([^\\s()]+)"));
    QStringList tokens;
    QRegularExpressionMatchIterator it = tokenRe.globalMatch(args);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString t = m.captured(1).isEmpty()
                              ? (m.captured(2).isEmpty() ? m.captured(3) : m.captured(2))
                              : m.captured(1);
        const QString trimmed = t.trimmed();
        if (!trimmed.isEmpty())
            tokens.append(trimmed);
    }
    return tokens;
}

bool isSkippedDirName(const QString &name)
{
    const QString lower = name.toLower();
    if (lower.startsWith(QLatin1Char('.')))
        return true;
    if (lower == QLatin1String("node_modules") || lower == QLatin1String("cmakefiles")
        || lower == QLatin1String("_backup") || lower == QLatin1String("dist")
        || lower == QLatin1String("out") || lower == QLatin1String("third_party")
        || lower == QLatin1String("3rdparty"))
        return true;
    if (lower.contains(QLatin1String("backup")) || lower.startsWith(QLatin1String("old_version")))
        return true;
    if (lower.startsWith(QLatin1String("build")) || lower.startsWith(QLatin1String("cmake-build"))
        || lower.endsWith(QLatin1String("-build")) || lower.contains(QLatin1String("-build-")))
        return true;
    return false;
}

bool hasBuildManifest(const QString &dirPath)
{
    if (QFileInfo::exists(dirPath + QStringLiteral("/CMakeLists.txt")))
        return true;
    const QDir dir(dirPath);
    return !dir.entryList({QStringLiteral("*.pro")}, QDir::Files).isEmpty();
}

QString nearestManifestDir(const QString &startDir)
{
    QDir probe(startDir);
    for (int depth = 0; depth < 10; ++depth) {
        if (hasBuildManifest(probe.absolutePath()))
            return probe.absolutePath();
        if (!probe.cdUp())
            break;
    }
    return QString();
}

} // namespace

QSet<QString> UiFileInfo::componentNames() const
{
    QSet<QString> names;
    for (const UiComponent &c : components)
        names.insert(c.name);
    return names;
}

QString ProjectIndex::normalisedAbsolutePath(const QString &path)
{
    const QString local = path.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)
                              ? QUrl(path).toLocalFile()
                              : path;
    return QDir::cleanPath(QFileInfo(local).absoluteFilePath());
}

QString ProjectIndex::pathKey(const QString &path)
{
    const QString local = path.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)
                              ? QUrl(path).toLocalFile()
                              : path;
    const QString clean = QDir::cleanPath(local);
#ifdef Q_OS_WIN
    return clean.toLower();
#else
    return clean;
#endif
}

QString ProjectIndex::relativePath(const QString &path) const
{
    return QDir(m_rootPath).relativeFilePath(normalisedAbsolutePath(path));
}

const IndexedFile *ProjectIndex::fileForPath(const QString &path) const
{
    if (path.isEmpty())
        return nullptr;
    const QString local = path.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)
                              ? QUrl(path).toLocalFile()
                              : path;
    const QString abs = QDir::isAbsolutePath(local) ? local : QDir(m_rootPath).filePath(local);
    const auto it = m_indexByKey.constFind(pathKey(normalisedAbsolutePath(abs)));
    if (it != m_indexByKey.constEnd())
        return &m_files.at(it.value());
    // Unique basename fallback (e.g. hint given as "mainwindow.ui").
    const QString base = QFileInfo(local).fileName();
    if (!local.contains(QLatin1Char('/')) && !local.contains(QLatin1Char('\\'))) {
        const IndexedFile *hit = nullptr;
        for (const IndexedFile &f : m_files) {
            if (QFileInfo(f.absolutePath).fileName().compare(base, Qt::CaseInsensitive) == 0) {
                if (hit)
                    return nullptr; // ambiguous
                hit = &f;
            }
        }
        return hit;
    }
    return nullptr;
}

QString ProjectIndex::contentFor(const QString &filePath) const
{
    const IndexedFile *f = fileForPath(filePath);
    return f ? f->content : QString();
}

QStringList ProjectIndex::pairedContents(const QString &filePath) const
{
    const IndexedFile *f = fileForPath(filePath);
    if (!f)
        return {};
    const QFileInfo info(f->absolutePath);
    const QString base = info.completeBaseName();
    QStringList contents;
    static const QSet<QString> exts = {
        QStringLiteral("h"), QStringLiteral("hpp"), QStringLiteral("hh"),
        QStringLiteral("cpp"), QStringLiteral("cc"), QStringLiteral("cxx"),
        QStringLiteral("c")
    };
    for (const QString &ext : exts) {
        const QString candidate = info.absoluteDir().filePath(base + QLatin1Char('.') + ext);
        if (pathKey(candidate) != pathKey(f->absolutePath)) {
            const IndexedFile *pf = fileForPath(candidate);
            if (pf)
                contents.append(pf->content);
        }
    }
    // Also match headers with the same basename in another directory (e.g. include/ vs src/).
    if (contents.isEmpty() && isCppSuffix(f->suffix)) {
        for (const IndexedFile &other : m_files) {
            if (other.absolutePath != f->absolutePath
                && QFileInfo(other.absolutePath).completeBaseName() == base
                && isCppSuffix(other.suffix)) {
                contents.append(other.content);
            }
        }
    }
    return contents;
}

bool ProjectIndex::build(const QString &startFilePath,
                         const QHash<QString, QString> &openBuffers,
                         const QStringList &hintPaths,
                         const BuildOptions &options)
{
    m_files.clear();
    m_indexByKey.clear();
    m_uiFiles.clear();
    m_classSymbols.clear();
    m_classBases.clear();
    m_classHeaders.clear();
    m_targets.clear();
    m_qrcResources.clear();
    m_qmlExports.clear();
    m_explicitUiHintKeys.clear();
    m_skippedByCap = 0;

    const QString startAbs = normalisedAbsolutePath(startFilePath);
    const QString startDir = QFileInfo(startAbs).absolutePath();

    // Nearest build manifest directory is the current project root (e.g. D:/QT_work/<Proj>).
    // Do not climb to an outermost manifest and merge sibling/outer trees together.
    m_extraRoots.clear();
    m_workspaceRoot.clear();
    m_workspaceProjects.clear();
    m_projectRootCache.clear();
    QString chosenRoot = nearestManifestDir(startDir);
    if (chosenRoot.isEmpty()) {
        QDir probe(startDir);
        for (int depth = 0; depth < 8; ++depth) {
            if (QFileInfo::exists(probe.absolutePath() + QStringLiteral("/.git")))
                chosenRoot = probe.absolutePath();
            if (!probe.cdUp())
                break;
        }
    }
    m_rootIsFallback = chosenRoot.isEmpty();
    m_rootPath = m_rootIsFallback ? startDir : chosenRoot;

    QHash<QString, QString> bufferByKey;
    for (auto it = openBuffers.constBegin(); it != openBuffers.constEnd(); ++it)
        bufferByKey.insert(pathKey(normalisedAbsolutePath(it.key())), it.value());

    // 1. Enumerate candidate files under root with depth and skip-dir rules.
    QStringList allCandidates;
    QStringList buildScripts;
    std::function<void(const QString &, int)> walkDir = [&](const QString &dirPath, int depth) {
        if (depth > kMaxSearchDepth)
            return;
        const QDir dir(dirPath);
        const QFileInfoList entries = dir.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot,
                                                       QDir::Name);
        for (const QFileInfo &info : entries) {
            if (info.isDir()) {
                if (!info.isSymLink() && !isSkippedDirName(info.fileName()))
                    walkDir(info.absoluteFilePath(), depth + 1);
                continue;
            }
            const QString fileName = info.fileName();
            const QString suffix = fileName == QLatin1String("CMakeLists.txt")
                                       ? QStringLiteral("cmake")
                                       : info.suffix().toLower();
            if (fileName == QLatin1String("qmldir") || suffix == QLatin1String("cmake")
                || suffix == QLatin1String("pro") || suffix == QLatin1String("pri")) {
                buildScripts.append(info.absoluteFilePath());
                allCandidates.append(info.absoluteFilePath());
            } else if (suffix != QLatin1String("txt") && isSourceLikeSuffix(suffix)) {
                allCandidates.append(info.absoluteFilePath());
            }
        }
    };
    walkDir(m_rootPath, 0);

    // 2. Parse build manifests early so files declared by CMake/qmake get priority.
    struct ManifestRef { QString dirPath; QString token; };
    QVector<ManifestRef> manifestRefs;
    for (const QString &scriptPath : buildScripts) {
        const QString suffix = QFileInfo(scriptPath).suffix().toLower();
        if (suffix != QLatin1String("cmake") && suffix != QLatin1String("pro"))
            continue;
        bool ok = false;
        QString text = bufferByKey.value(pathKey(scriptPath));
        if (text.isEmpty())
            text = readDiskUtf8(scriptPath, &ok);
        if (text.isEmpty())
            continue;

        if (suffix == QLatin1String("cmake")) {
            QStringList cleanLines;
            const QStringList rawLines = text.split(QLatin1Char('\n'));
            for (const QString &line : rawLines) {
                const int hash = line.indexOf(QLatin1Char('#'));
                cleanLines.append(hash >= 0 ? line.left(hash) : line);
            }
            const QString cleanText = cleanLines.join(QLatin1Char('\n'));
            static const QRegularExpression callRe(
                QStringLiteral("([A-Za-z_][A-Za-z0-9_]*)\\s*\\(([^)]*)\\)"));
            QRegularExpressionMatchIterator it = callRe.globalMatch(cleanText);
            while (it.hasNext()) {
                const QRegularExpressionMatch m = it.next();
                const QString cmd = m.captured(1).toLower();
                if (cmd != QLatin1String("add_executable") && cmd != QLatin1String("add_library")
                    && cmd != QLatin1String("qt_add_executable")
                    && cmd != QLatin1String("qt_add_library")
                    && cmd != QLatin1String("target_sources")) {
                    continue;
                }
                const QStringList tokens = extractTokens(m.captured(2));
                for (const QString &tok : tokens) {
                    QString expanded = tok;
                    expanded.replace(QStringLiteral("${CMAKE_CURRENT_SOURCE_DIR}"),
                                     QDir(scriptPath).absolutePath());
                    const QString s = QFileInfo(expanded).suffix().toLower();
                    if (isSourceLikeSuffix(s) && s != QLatin1String("txt")) {
                        manifestRefs.append({QFileInfo(scriptPath).absolutePath(), expanded});
                    }
                }
            }
        } else {
            QString logical = text;
            static const QRegularExpression contRe(QString::fromLatin1(R"(\\\r?\n)"));
            logical.replace(contRe, QStringLiteral(" "));
            static const QRegularExpression assignRe(
                QStringLiteral("(SOURCES|HEADERS|FORMS|RESOURCES)\\s*(?:\\+?=)\\s*([^\\r\\n]*)"));
            QRegularExpressionMatchIterator it = assignRe.globalMatch(logical);
            while (it.hasNext()) {
                const QRegularExpressionMatch m = it.next();
                QString rhs = m.captured(2);
                rhs.replace(QStringLiteral("$$PWD"), QDir(scriptPath).absolutePath());
                const QStringList tokens = rhs.split(QRegularExpression(QStringLiteral("\\s+")),
                                                    Qt::SkipEmptyParts);
                for (const QString &tok : tokens) {
                    const QString s = QFileInfo(tok).suffix().toLower();
                    if (isSourceLikeSuffix(s) && s != QLatin1String("txt"))
                        manifestRefs.append({QFileInfo(scriptPath).absolutePath(), tok});
                }
            }
        }
    }

    // Priority order: hint files, build-declared files, same-dir files, then nearby files.
    QStringList orderedPaths;
    QSet<QString> seenPathKeys;
    auto addCandidate = [&](const QString &absPath) {
        const QString abs = normalisedAbsolutePath(absPath);
        const QString key = pathKey(abs);
        if (seenPathKeys.contains(key))
            return;
        const QFileInfo info(abs);
        if (!info.exists() && !bufferByKey.contains(key))
            return;
        if (info.size() > options.maxFileBytes && !bufferByKey.contains(key))
            return;
        seenPathKeys.insert(key);
        orderedPaths.append(abs);
    };

    m_explicitUiHintKeys.clear();
    QStringList dirHints;
    for (const QString &hint : hintPaths) {
        QString candidate = hint.trimmed();
        if (candidate.isEmpty())
            continue;
        if (candidate.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive))
            candidate = QUrl(candidate).toLocalFile();
        const QString dirCandidate = QDir::isAbsolutePath(candidate)
                                         ? candidate
                                         : QDir(m_rootPath).filePath(candidate);
        if (QFileInfo(dirCandidate).isDir()) {
            const QString cleanDir = normalisedAbsolutePath(dirCandidate);
            if (pathKey(cleanDir) != pathKey(m_rootPath) && dirHints.size() < 6
                && !dirHints.contains(cleanDir))
                dirHints.append(cleanDir);
            continue;
        }
        QString abs;
        if (QDir::isAbsolutePath(candidate) && QFileInfo::exists(candidate)) {
            abs = candidate;
        } else {
            const QString inRoot = QDir(m_rootPath).filePath(candidate);
            const QString inStart = QDir(startDir).filePath(candidate);
            if (QFileInfo::exists(inRoot))
                abs = inRoot;
            else if (QFileInfo::exists(inStart))
                abs = inStart;
            else {
                // Unique basename match among enumerated files.
                QString found;
                for (const QString &p : allCandidates) {
                    if (QFileInfo(p).fileName().compare(QFileInfo(candidate).fileName(),
                                                        Qt::CaseInsensitive) == 0) {
                        if (!found.isEmpty()) {
                            found.clear();
                            break;
                        }
                        found = p;
                    }
                }
                abs = found;
            }
        }
        if (!abs.isEmpty()) {
            addCandidate(abs);
            const QString key = pathKey(normalisedAbsolutePath(abs));
            if (QFileInfo(abs).suffix().compare(QStringLiteral("ui"), Qt::CaseInsensitive) == 0)
                m_explicitUiHintKeys.insert(key);
        }
    }

    // Pin core files FIRST so current file, paired header/source and same-dir .ui are never dropped by cap.
    auto addCore = [&](const QString &p) {
        if (QFileInfo::exists(p) || bufferByKey.contains(pathKey(p)))
            addCandidate(p);
    };
    addCore(startAbs);
    const QString startStem = QFileInfo(startAbs).completeBaseName();
    static const QStringList coreExts = { QStringLiteral("ui"), QStringLiteral("h"), QStringLiteral("hpp"),
                                          QStringLiteral("cpp"), QStringLiteral("cc") };
    for (const QString &ext : coreExts)
        addCore(QDir(startDir).filePath(startStem + QLatin1Char('.') + ext));

    for (const ManifestRef &ref : manifestRefs) {
        const QString p = ref.token.startsWith(QLatin1Char('/')) || QDir::isAbsolutePath(ref.token)
                              ? ref.token
                              : QDir(ref.dirPath).filePath(ref.token);
        addCandidate(p);
    }

    std::sort(allCandidates.begin(), allCandidates.end(), [&](const QString &a, const QString &b) {
        const QString da = QFileInfo(a).absolutePath();
        const QString db = QFileInfo(b).absolutePath();
        const bool sa = da == startDir;
        const bool sb = db == startDir;
        if (sa != sb)
            return sa;
        return a < b;
    });
    for (const QString &p : allCandidates)
        addCandidate(p);

    const int cap = qMin(orderedPaths.size(), qMax(options.maxFiles, qMin(orderedPaths.size(), 40)));

    const int count = qMin(orderedPaths.size(), cap);
    m_skippedByCap = qMax(0, orderedPaths.size() - count);
    m_files.reserve(count);
    for (int i = 0; i < count; ++i) {
        const QString abs = orderedPaths.at(i);
        bool diskOk = false;
        const QString diskText = readDiskUtf8(abs, &diskOk);
        const QString key = pathKey(abs);
        IndexedFile f;
        f.absolutePath = abs;
        f.relativePath = relativePath(abs);
        const QString fn = QFileInfo(abs).fileName();
        f.suffix = fn == QLatin1String("CMakeLists.txt")
                       ? QStringLiteral("cmake")
                       : QFileInfo(abs).suffix().toLower();
        if (fn == QLatin1String("qmldir"))
            f.suffix = QStringLiteral("qmldir");
        f.lastModifiedMs = QFileInfo(abs).lastModified().toMSecsSinceEpoch();
        if (bufferByKey.contains(key)) {
            f.content = bufferByKey.value(key);
            f.fromOpenBuffer = true;
            f.modifiedBuffer = (f.content != diskText);
        } else {
            f.content = diskText;
            f.fromOpenBuffer = false;
            f.modifiedBuffer = false;
        }
        m_indexByKey.insert(key, m_files.size());
        m_files.append(f);
    }

    reparseMetadata();

    for (const QString &dirPath : dirHints)
        includeProjectDirectory(dirPath, openBuffers);

    scanWorkspaceProjects();
    return !m_files.isEmpty() || QFileInfo::exists(startAbs);
}

void ProjectIndex::reparseMetadata()
{
    m_targets.clear();
    m_uiFiles.clear();
    m_classSymbols.clear();
    m_classBases.clear();
    m_classHeaders.clear();
    m_qrcResources.clear();
    m_qmlExports.clear();

    // 3. Parse build targets and link relationships.
    for (const IndexedFile &f : m_files) {
        if (f.suffix == QLatin1String("cmake")) {
            QStringList cleanLines;
            for (const QString &line : f.content.split(QLatin1Char('\n'))) {
                const int hash = line.indexOf(QLatin1Char('#'));
                cleanLines.append(hash >= 0 ? line.left(hash) : line);
            }
            const QString cleanText = cleanLines.join(QLatin1Char('\n'));
            static const QRegularExpression callRe(
                QStringLiteral("([A-Za-z_][A-Za-z0-9_]*)\\s*\\(([^)]*)\\)"));
            QRegularExpressionMatchIterator it = callRe.globalMatch(cleanText);
            while (it.hasNext()) {
                const QRegularExpressionMatch m = it.next();
                const QString cmd = m.captured(1).toLower();
                const QStringList tokens = extractTokens(m.captured(2));
                if (tokens.isEmpty())
                    continue;
                if (cmd == QLatin1String("add_executable") || cmd == QLatin1String("add_library")
                    || cmd == QLatin1String("qt_add_executable")
                    || cmd == QLatin1String("qt_add_library")) {
                    BuildTargetInfo t;
                    t.name = tokens.first();
                    t.buildSystem = QStringLiteral("CMake");
                    t.manifestDirAbs = QFileInfo(f.absolutePath).absolutePath();
                    t.manifestRelativePath = f.relativePath;
                    m_targets.append(t);
                } else if (cmd == QLatin1String("target_sources") && tokens.size() >= 2) {
                    for (BuildTargetInfo &t : m_targets) {
                        if (t.name == tokens.first()) {
                            for (int k = 1; k < tokens.size(); ++k) {
                                const QString s = QFileInfo(tokens.at(k)).suffix().toLower();
                                if (isSourceLikeSuffix(s) && s != QLatin1String("txt"))
                                    t.files.append(tokens.at(k));
                            }
                        }
                    }
                } else if (cmd == QLatin1String("target_link_libraries") && tokens.size() >= 2) {
                    for (BuildTargetInfo &t : m_targets) {
                        if (t.name == tokens.first()) {
                            for (int k = 1; k < tokens.size(); ++k) {
                                const QString &lib = tokens.at(k);
                                if (lib == QLatin1String("PUBLIC") || lib == QLatin1String("PRIVATE")
                                    || lib == QLatin1String("INTERFACE") || lib.startsWith(QStringLiteral("$<")))
                                    continue;
                                if (!t.linkLibraries.contains(lib))
                                    t.linkLibraries.append(lib);
                            }
                        }
                    }
                }
            }
        } else if (f.suffix == QLatin1String("pro")) {
            QString logical = f.content;
            static const QRegularExpression contRe(QString::fromLatin1(R"(\\\r?\n)"));
            logical.replace(contRe, QStringLiteral(" "));
            BuildTargetInfo t;
            t.name = QFileInfo(f.absolutePath).completeBaseName();
            t.buildSystem = QStringLiteral("qmake");
            t.manifestDirAbs = QFileInfo(f.absolutePath).absolutePath();
            t.manifestRelativePath = f.relativePath;
            static const QRegularExpression assignRe(
                QStringLiteral("(SOURCES|HEADERS|FORMS|RESOURCES|LIBS)\\s*(?:\\+?=)\\s*([^\\r\\n]*)"));
            QRegularExpressionMatchIterator it = assignRe.globalMatch(logical);
            while (it.hasNext()) {
                const QRegularExpressionMatch m = it.next();
                QString rhs = m.captured(2);
                rhs.replace(QStringLiteral("$$PWD"), QFileInfo(f.absolutePath).absolutePath());
                const QStringList tokens = rhs.split(QRegularExpression(QStringLiteral("\\s+")),
                                                    Qt::SkipEmptyParts);
                for (const QString &tok : tokens) {
                    if (m.captured(1) == QLatin1String("LIBS"))
                        t.linkLibraries.append(tok);
                    else
                        t.files.append(tok);
                }
            }
            m_targets.append(t);
        }
    }

    // Normalise target file tokens into verified relative paths where possible.
    for (BuildTargetInfo &t : m_targets) {
        QStringList resolved;
        const QString manifestDir = t.manifestDirAbs.isEmpty() ? m_rootPath : t.manifestDirAbs;
        const QFileInfo manifestAbs(QDir(manifestDir).filePath(QStringLiteral("CMakeLists.txt")));
        for (QString token : t.files) {
            token.replace(QStringLiteral("${CMAKE_CURRENT_SOURCE_DIR}"), manifestAbs.absolutePath());
            QString absCandidate = QDir(manifestAbs.absolutePath()).filePath(token);
            const IndexedFile *f = fileForPath(absCandidate);
            if (!f) {
                // Unique basename fallback for generator expressions or vars.
                QString match;
                for (const IndexedFile &cand : m_files) {
                    if (QFileInfo(cand.absolutePath).fileName().compare(QFileInfo(token).fileName(),
                                                                         Qt::CaseInsensitive) == 0) {
                        if (!match.isEmpty()) {
                            match.clear();
                            break;
                        }
                        match = cand.relativePath;
                    }
                }
                if (!match.isEmpty())
                    resolved.append(match);
            } else {
                resolved.append(f->relativePath);
            }
        }
        resolved.removeDuplicates();
        t.files = resolved;
    }

    // 4. Parse .ui XML files (authoritative source of ui-> names, layouts, actions).
    for (const IndexedFile &f : m_files) {
        if (f.suffix != QLatin1String("ui"))
            continue;
        UiFileInfo info;
        info.absolutePath = f.absolutePath;
        info.relativePath = f.relativePath;
        QXmlStreamReader reader(f.content);
        bool inCustomWidget = false;
        QVector<QPair<QString, QString>> stack; // (kind, name)
        while (!reader.atEnd()) {
            const QXmlStreamReader::TokenType token = reader.readNext();
            if (token == QXmlStreamReader::StartElement) {
                const QStringView tag = reader.name();
                const QXmlStreamAttributes attrs = reader.attributes();
                if (tag == QLatin1String("widget")) {
                    const QString name = attrs.value(QStringLiteral("name")).toString();
                    const QString cls = attrs.value(QStringLiteral("class")).toString();
                    QString parent;
                    for (int i = stack.size() - 1; i >= 0; --i) {
                        if (stack.at(i).first == QLatin1String("widget")) {
                            parent = stack.at(i).second;
                            break;
                        }
                    }
                    if (!name.isEmpty())
                        info.components.append({name, cls, QStringLiteral("widget"), parent,
                                                int(reader.lineNumber())});
                    if (info.formClassName.isEmpty())
                        info.formClassName = cls;
                    stack.append({QStringLiteral("widget"), name});
                } else if (tag == QLatin1String("layout")) {
                    const QString name = attrs.value(QStringLiteral("name")).toString();
                    const QString cls = attrs.value(QStringLiteral("class")).toString();
                    QString parent;
                    for (int i = stack.size() - 1; i >= 0; --i) {
                        if (stack.at(i).first == QLatin1String("widget")) {
                            parent = stack.at(i).second;
                            break;
                        }
                    }
                    if (!name.isEmpty())
                        info.components.append({name, cls, QStringLiteral("layout"), parent,
                                                int(reader.lineNumber())});
                    stack.append({QStringLiteral("layout"), name});
                } else if (tag == QLatin1String("action")) {
                    const QString name = attrs.value(QStringLiteral("name")).toString();
                    if (!name.isEmpty())
                        info.components.append({name, QStringLiteral("QAction"),
                                                QStringLiteral("action"), QString(),
                                                int(reader.lineNumber())});
                } else if (tag == QLatin1String("class")) {
                    const QString clsText = reader.readElementText().trimmed();
                    if (!inCustomWidget && info.uiClassName.isEmpty())
                        info.uiClassName = clsText;
                    else if (inCustomWidget && !clsText.isEmpty()
                             && !info.customWidgetClasses.contains(clsText))
                        info.customWidgetClasses.append(clsText);
                } else if (tag == QLatin1String("header") && inCustomWidget) {
                    const QString hdr = reader.readElementText().trimmed();
                    if (!hdr.isEmpty() && !info.customWidgetHeaders.contains(hdr))
                        info.customWidgetHeaders.append(hdr);
                } else if (tag == QLatin1String("customwidget")) {
                    inCustomWidget = true;
                } else if (tag == QLatin1String("connection")) {
                    UiConnection conn;
                    conn.line = int(reader.lineNumber());
                    while (reader.readNext() != QXmlStreamReader::Invalid) {
                        if (reader.tokenType() == QXmlStreamReader::EndElement
                            && reader.name() == QLatin1String("connection"))
                            break;
                        if (reader.tokenType() == QXmlStreamReader::StartElement) {
                            const QString sub = reader.name().toString();
                            if (sub == QLatin1String("sender"))
                                conn.sender = reader.readElementText().trimmed();
                            else if (sub == QLatin1String("signal"))
                                conn.signal = reader.readElementText().trimmed();
                            else if (sub == QLatin1String("receiver"))
                                conn.receiver = reader.readElementText().trimmed();
                            else if (sub == QLatin1String("slot"))
                                conn.slot = reader.readElementText().trimmed();
                        }
                    }
                    info.connections.append(conn);
                }
            } else if (token == QXmlStreamReader::EndElement) {
                const QStringView tag = reader.name();
                if (tag == QLatin1String("widget") || tag == QLatin1String("layout")) {
                    if (!stack.isEmpty())
                        stack.removeLast();
                } else if (tag == QLatin1String("customwidget")) {
                    inCustomWidget = false;
                }
            }
        }
        if (info.uiClassName.isEmpty() && !info.components.isEmpty())
            info.uiClassName = info.components.first().name;

        for (const QString &hdr : info.customWidgetHeaders) {
            bool found = false;
            const QString hdrBase = QFileInfo(hdr).fileName();
            for (const IndexedFile &cand : m_files) {
                if (QFileInfo(cand.absolutePath).fileName().compare(hdrBase, Qt::CaseInsensitive) == 0
                    || cand.relativePath.endsWith(QLatin1Char('/') + hdr, Qt::CaseInsensitive)
                    || cand.relativePath.compare(hdr, Qt::CaseInsensitive) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found)
                info.missingCustomHeaders.append(hdr);
        }
        m_uiFiles.append(info);
    }

    // 5. Parse C++ classes, exported macros, slots, signals, members and definitions.
    static const QRegularExpression classDeclRe(
        QStringLiteral("\\b(class|struct)\\s+"
                       "(?:(Q_DECL_EXPORT|[A-Za-z_][A-Za-z0-9_]*EXPORT[A-Za-z0-9_]*)\\s+)?"
                       "([A-Za-z_]\\w*)\\s*"
                       "(?:(Q_DECL_EXPORT|[A-Za-z_][A-Za-z0-9_]*EXPORT[A-Za-z0-9_]*)\\s*)?"
                       "(?::\\s*([^\\{;]+))?\\s*\\{"));
    static const QRegularExpression sectionRe(
        QStringLiteral("^\\s*(public|private|protected)(?:\\s+slots)?\\s*:"));
    static const QRegularExpression signalSectionRe(QStringLiteral("^\\s*signals\\s*:"));
    static const QRegularExpression funcRe(
        QStringLiteral("(~?[A-Za-z_]\\w*)\\s*\\("));
    static const QRegularExpression memberVarRe(
        QStringLiteral("([A-Za-z_]\\w*)\\s*(?:\\[[^\\]]*\\])?\\s*(?:=[^;]*)?;"));
    static const QRegularExpression cppDefRe(
        QStringLiteral("\\b([A-Za-z_]\\w*)\\s*::\\s*(~?[A-Za-z_]\\w*)\\s*\\("));

    for (const IndexedFile &f : m_files) {
        if (!isCppSuffix(f.suffix))
            continue;
        const QVector<int> starts = lineStartsOf(f.content);
        QRegularExpressionMatchIterator it = classDeclRe.globalMatch(f.content);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            const QString keyword = m.captured(1);
            const bool exported = !m.captured(2).isEmpty() || !m.captured(4).isEmpty();
            const QString className = m.captured(3);
            const int openBrace = m.capturedStart(0) + m.captured(0).lastIndexOf(QLatin1Char('{'));
            const int closeBrace = findMatchingBrace(f.content, openBrace);
            if (className.isEmpty() || closeBrace <= openBrace)
                continue;

            QStringList bases;
            for (QString b : m.captured(5).split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                static const QRegularExpression accessWords(
                    QStringLiteral("\\b(public|protected|private|virtual)\\b"));
                b.remove(accessWords);
                b = b.trimmed();
                const int scope = b.lastIndexOf(QStringLiteral("::"));
                if (scope >= 0)
                    b = b.mid(scope + 2);
                if (!b.isEmpty())
                    bases.append(b);
            }
            if (!m_classBases.contains(className))
                m_classBases.insert(className, bases);
            else {
                for (const QString &b : bases) {
                    if (!m_classBases[className].contains(b))
                        m_classBases[className].append(b);
                }
            }
            if (!m_classHeaders.contains(className))
                m_classHeaders.insert(className, f.relativePath);

            SymbolInfo clsSym{className, {}, exported ? QStringLiteral("class") : QStringLiteral("class"),
                              collapseWhitespace(m.captured(0)), lineNumberAtOffset(starts, m.capturedStart(0)),
                              exported};
            clsSym.kind = QStringLiteral("class");
            m_classSymbols[className].append(clsSym);

            const QString body = f.content.mid(openBrace + 1, closeBrace - openBrace - 1);
            QString accessKind = keyword == QLatin1String("struct") ? QStringLiteral("method")
                                                                    : QStringLiteral("method");
            bool inPublic = keyword == QLatin1String("struct");
            const QStringList bodyLines = body.split(QLatin1Char('\n'));
            int bodyOffset = openBrace + 1;
            QString pending;
            int pendingOffset = bodyOffset;
            for (const QString &rawLine : bodyLines) {
                const QString line = stripTrailingCr(rawLine).trimmed();
                const int currentOffset = bodyOffset;
                bodyOffset += rawLine.size() + 1;
                if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
                    continue;
                if (sectionRe.match(line).hasMatch()) {
                    const QString sec = sectionRe.match(line).captured(1);
                    const bool isSlotsSection = line.contains(QLatin1String("slots"));
                    inPublic = (sec == QLatin1String("public"));
                    if (isSlotsSection)
                        accessKind = QStringLiteral("slot");
                    else
                        accessKind = QStringLiteral("method");
                    pending.clear();
                    continue;
                }
                if (signalSectionRe.match(line).hasMatch()) {
                    accessKind = QStringLiteral("signal");
                    inPublic = true;
                    pending.clear();
                    continue;
                }
                if (line.startsWith(QLatin1String("Q_")) || line.startsWith(QLatin1String("slots")) )
                    continue;
                if (pending.isEmpty())
                    pendingOffset = currentOffset;
                pending += QLatin1Char(' ') + line;
                if (!line.contains(QLatin1Char(';')) && !line.contains(QLatin1Char('{'))) {
                    if (pending.size() > 600)
                        pending.clear();
                    continue;
                }

                const QString sig = collapseWhitespace(pending);
                pending.clear();
                if (sig.startsWith(QLatin1String("friend")) || sig.startsWith(QLatin1String("typedef"))
                    || sig.startsWith(QLatin1String("using ")) || sig.startsWith(QLatin1String("static_assert"))) {
                    continue;
                }
                const int lineNo = lineNumberAtOffset(starts, pendingOffset);
                if (sig.contains(QLatin1Char('('))) {
                    QRegularExpressionMatchIterator fit = funcRe.globalMatch(sig);
                    QString methodName;
                    while (fit.hasNext()) {
                        const QString cand = fit.next().captured(1);
                        static const QSet<QString> keywords = {
                            QStringLiteral("if"), QStringLiteral("for"), QStringLiteral("while"),
                            QStringLiteral("switch"), QStringLiteral("return"), QStringLiteral("sizeof"),
                            QStringLiteral("decltype")
                        };
                        if (!keywords.contains(cand)) {
                            methodName = cand;
                            break;
                        }
                    }
                    if (!methodName.isEmpty()) {
                        SymbolInfo sym{methodName, className, accessKind, sig, lineNo, exported && inPublic};
                        m_classSymbols[className].append(sym);
                    }
                } else if (sig.endsWith(QLatin1Char(';'))) {
                    QRegularExpressionMatchIterator vit = memberVarRe.globalMatch(sig);
                    QString varName;
                    while (vit.hasNext())
                        varName = vit.next().captured(1);
                    if (!varName.isEmpty() && varName != QLatin1String("return")) {
                        m_classSymbols[className].append(
                            {varName, className, QStringLiteral("member"), sig, lineNo, exported && inPublic});
                    }
                }
            }
        }

        // Function definitions outside/inside classes: Class::method(
        QRegularExpressionMatchIterator dit = cppDefRe.globalMatch(f.content);
        QSet<QString> seenDefs;
        while (dit.hasNext()) {
            const QRegularExpressionMatch m = dit.next();
            const QString cls = m.captured(1);
            const QString method = m.captured(2);
            const int lineNo = lineNumberAtOffset(starts, m.capturedStart(0));
            const QString key = cls + QLatin1String("::") + method;
            if (seenDefs.contains(key + QLatin1Char('@') + QString::number(lineNo)))
                continue;
            seenDefs.insert(key + QLatin1Char('@') + QString::number(lineNo));
            bool already = false;
            for (const SymbolInfo &s : m_classSymbols.value(cls)) {
                if (s.name == method && (s.kind == QLatin1String("method") || s.kind == QLatin1String("slot")
                                         || s.kind == QLatin1String("signal"))) {
                    already = true;
                    break;
                }
            }
            if (!already) {
                // Capture the current line as signature.
                const QStringList lines = f.content.split(QLatin1Char('\n'));
                const QString sig = lineNo - 1 < lines.size() ? stripTrailingCr(lines.at(lineNo - 1)).trimmed()
                                                             : method;
                m_classSymbols[cls].append({method, cls, QStringLiteral("method"), sig, lineNo, false});
            }
        }
    }

    // 6. QRC resources and QML module exports (qmldir).
    for (const IndexedFile &f : m_files) {
        if (f.suffix == QLatin1String("qrc")) {
            QXmlStreamReader reader(f.content);
            while (!reader.atEnd()) {
                if (reader.readNext() == QXmlStreamReader::StartElement && reader.name() == QLatin1String("file")) {
                    const QString alias = reader.attributes().value(QStringLiteral("alias")).toString();
                    const QString resPath = reader.readElementText().trimmed();
                    QString resolved;
                    const QFileInfo candidate(QFileInfo(f.absolutePath).absoluteDir().filePath(resPath));
                    if (candidate.exists())
                        resolved = relativePath(candidate.absoluteFilePath());
                    m_qrcResources.append(QStringLiteral("%1 -> %2 (alias: %3, %4)")
                                              .arg(f.relativePath, resPath,
                                                   alias.isEmpty() ? QStringLiteral("-") : alias,
                                                   resolved.isEmpty() ? QStringLiteral("MISSING on disk")
                                                                      : QStringLiteral("exists: ") + resolved));
                }
            }
        } else if (f.suffix == QLatin1String("qmldir")) {
            for (const QString &line : f.content.split(QLatin1Char('\n'))) {
                const QString t = line.trimmed();
                if (t.startsWith(QLatin1String("module ")) || (!t.isEmpty() && !t.startsWith(QLatin1Char('#')) && t.contains(QLatin1Char(' ')) && t[0].isUpper())) {
                    m_qmlExports.append(f.relativePath + QStringLiteral(": ") + t);
                }
            }
        }
    }
}

int ProjectIndex::scoreUiCandidate(const QString &filePath, const UiFileInfo &ui) const
{
    const QString content = contentFor(filePath);
    QString combined = content;
    for (const QString &p : pairedContents(filePath))
        combined += QLatin1Char('\n') + p;

    const QFileInfo fileInfo(filePath);
    const QString fileStem = fileInfo.completeBaseName();
    const QString uiStem = QFileInfo(ui.absolutePath).completeBaseName();
    int score = 0;

    static const QRegularExpression uiNsRe(QStringLiteral("\\bUi\\s*::\\s*([A-Za-z_]\\w*)"));
    QRegularExpressionMatchIterator uit = uiNsRe.globalMatch(combined);
    while (uit.hasNext()) {
        if (uit.next().captured(1) == ui.uiClassName) {
            score = qMax(score, 100);
            break;
        }
    }

    static const QRegularExpression uiHeaderRe(QStringLiteral("ui_([A-Za-z0-9_]+)\\.h"));
    QRegularExpressionMatchIterator hit = uiHeaderRe.globalMatch(combined);
    while (hit.hasNext()) {
        if (hit.next().captured(1).compare(uiStem, Qt::CaseInsensitive) == 0) {
            score = qMax(score, 90);
            break;
        }
    }

    if (fileStem.compare(uiStem, Qt::CaseInsensitive) == 0)
        score += 40;

    const QString ownClass = extractClassNameFromText(content);
    if (!ownClass.isEmpty() && ownClass == ui.uiClassName)
        score += 30;

    if (m_explicitUiHintKeys.contains(pathKey(ui.absolutePath)))
        score += 200;

    // Same-directory stem pair (mainwindow.cpp <-> mainwindow.ui) always beats other dirs/copies.
    if (QFileInfo(filePath).absolutePath() == QFileInfo(ui.absolutePath).absolutePath()
        && fileStem.compare(uiStem, Qt::CaseInsensitive) == 0)
        score += 1000;

    return score;
}

const UiFileInfo *ProjectIndex::uiForFile(const QString &filePath) const
{
    if (!fileForPath(filePath) && !QFileInfo::exists(filePath))
        return nullptr;
    int best = 0;
    const UiFileInfo *bestInfo = nullptr;
    bool tied = false;
    for (const UiFileInfo &ui : m_uiFiles) {
        if (pathKey(projectRootFor(ui.absolutePath)) != pathKey(projectRootFor(filePath)))
            continue;
        const int s = scoreUiCandidate(filePath, ui);
        if (s <= 0)
            continue;
        if (s > best) {
            best = s;
            bestInfo = &ui;
            tied = false;
        } else if (s == best && bestInfo && bestInfo->relativePath != ui.relativePath) {
            tied = true;
        }
    }
    if (tied || best <= 0)
        return nullptr;
    return bestInfo;
}

QStringList ProjectIndex::uiCandidatesForFile(const QString &filePath) const
{
    int best = 0;
    QVector<const UiFileInfo *> tied;
    for (const UiFileInfo &ui : m_uiFiles) {
        if (pathKey(projectRootFor(ui.absolutePath)) != pathKey(projectRootFor(filePath)))
            continue;
        const int s = scoreUiCandidate(filePath, ui);
        if (s <= 0)
            continue;
        if (s > best) {
            best = s;
            tied.clear();
            tied.append(&ui);
        } else if (s == best) {
            tied.append(&ui);
        }
    }
    QStringList result;
    for (const UiFileInfo *u : tied)
        result.append(u->relativePath);
    return result;
}

bool ProjectIndex::expectsUiPointer(const QString &filePath) const
{
    QString combined = contentFor(filePath);
    for (const QString &p : pairedContents(filePath))
        combined += QLatin1Char('\n') + p;
    return combined.contains(QLatin1String("Ui::"))
           || combined.contains(QStringLiteral("setupUi("))
           || combined.contains(QStringLiteral("ui->"))
           || QRegularExpression(QStringLiteral("ui_[A-Za-z0-9_]+\\.h")).match(combined).hasMatch();
}

QStringList ProjectIndex::verifiedUiNames(const QString &filePath) const
{
    const UiFileInfo *ui = uiForFile(filePath);
    if (!ui)
        return {};
    QStringList names;
    for (const UiComponent &c : ui->components) {
        if (!names.contains(c.name))
            names.append(c.name);
    }
    return names;
}

bool ProjectIndex::isVerifiedUiName(const QString &filePath, const QString &name) const
{
    const UiFileInfo *ui = uiForFile(filePath);
    return ui && ui->componentNames().contains(name);
}

bool ProjectIndex::isKnownProjectClass(const QString &className) const
{
    return m_classSymbols.contains(className);
}

bool ProjectIndex::isKnownClassMember(const QString &className, const QString &member) const
{
    QStringList queue{className};
    QSet<QString> visited;
    while (!queue.isEmpty()) {
        const QString cls = queue.takeFirst();
        if (visited.contains(cls))
            continue;
        visited.insert(cls);
        for (const SymbolInfo &s : m_classSymbols.value(cls)) {
            if (s.name == member)
                return true;
        }
        for (const QString &base : m_classBases.value(cls)) {
            if (!queue.contains(base))
                queue.append(base);
        }
    }
    return false;
}

QStringList ProjectIndex::classMemberSignatures(const QString &className, int limit) const
{
    QStringList out;
    for (const SymbolInfo &s : m_classSymbols.value(className)) {
        if (s.kind == QLatin1String("class"))
            continue;
        out.append(QStringLiteral("%1 L%2: %3").arg(s.kind).arg(s.line).arg(s.signature));
        if (out.size() >= limit)
            break;
    }
    return out;
}

QStringList ProjectIndex::referenceLocations(const QString &identifier, int limit) const
{
    QStringList hits;
    if (identifier.size() < 2 || limit <= 0)
        return hits;
    const QRegularExpression re(QStringLiteral("(?<![A-Za-z0-9_])")
                                + QRegularExpression::escape(identifier)
                                + QStringLiteral("(?![A-Za-z0-9_])"));
    for (const IndexedFile &f : m_files) {
        if (!f.content.contains(identifier))
            continue;
        const QStringList lines = f.content.split(QLatin1Char('\n'));
        for (int i = 0; i < lines.size(); ++i) {
            if (re.match(lines.at(i)).hasMatch()) {
                hits.append(formatLine(f.relativePath, i + 1, lines.at(i)));
                if (hits.size() >= limit)
                    return hits;
            }
        }
    }
    return hits;
}

bool ProjectIndex::resolvesLocalInclude(const QString &fromFilePath, const QString &includeName) const
{
    const QString inc = includeName.trimmed();
    if (inc.isEmpty())
        return false;

    // uic generates ui_xxx.h in the build directory; verify the source .ui exists instead.
    static const QRegularExpression uiGenRe(QStringLiteral("^ui_([A-Za-z0-9_]+)\\.h$"));
    const QRegularExpressionMatch uiMatch = uiGenRe.match(QFileInfo(inc).fileName());
    if (uiMatch.hasMatch()) {
        const QString stem = uiMatch.captured(1);
        for (const UiFileInfo &ui : m_uiFiles) {
            if (QFileInfo(ui.absolutePath).completeBaseName().compare(stem, Qt::CaseInsensitive) == 0)
                return true;
        }
        return false;
    }

    const QString fromDir = QFileInfo(fromFilePath).absolutePath();
    if (QFileInfo::exists(QDir(fromDir).filePath(inc)))
        return true;

    const QString relInc = inc;
    QString basenameHit;
    for (const IndexedFile &f : m_files) {
        if (f.relativePath.compare(relInc, Qt::CaseInsensitive) == 0
            || f.relativePath.endsWith(QLatin1Char('/') + relInc, Qt::CaseInsensitive)) {
            return true;
        }
        if (QFileInfo(f.absolutePath).fileName().compare(QFileInfo(inc).fileName(), Qt::CaseInsensitive) == 0)
            basenameHit = f.relativePath; // verified to exist in project
    }
    return !basenameHit.isEmpty();
}

QStringList ProjectIndex::unresolvedLocalIncludes(const QString &fromFilePath,
                                                  const QString &text) const
{
    static const QRegularExpression incRe(
        QStringLiteral("#\\s*include\\s*\"([^\"\\r\\n]+)\""));
    QStringList missing;
    QRegularExpressionMatchIterator it = incRe.globalMatch(text);
    while (it.hasNext()) {
        const QString inc = it.next().captured(1);
        if (!resolvesLocalInclude(fromFilePath, inc) && !missing.contains(inc))
            missing.append(inc);
    }
    return missing;
}

QString ProjectIndex::resolveProjectFile(const QString &fileRef,
                                         const QString &currentFilePath,
                                         QString *error) const
{
    const auto fail = [error](const QString &msg) {
        if (error)
            *error = msg;
        return QString();
    };
    QString ref = fileRef.trimmed();
    ref.remove(QLatin1Char('"'));
    ref.remove(QLatin1Char('\''));
    if (ref.startsWith(QStringLiteral("file://")))
        ref = QUrl(ref).toLocalFile();
    if (ref.isEmpty())
        return fail(QStringLiteral("操作缺少 file 字段。"));

    const QString cleaned = QDir::cleanPath(ref);
    QVector<const IndexedFile *> matches;
    auto addMatch = [&](const IndexedFile *f) {
        if (!f)
            return;
        for (const IndexedFile *m : matches) {
            if (pathKey(m->absolutePath) == pathKey(f->absolutePath))
                return;
        }
        matches.append(f);
    };

    // 1. Exact relative path against project root (case-insensitive on path text is OK only if unique).
    for (const IndexedFile &f : m_files) {
        if (f.relativePath.compare(cleaned, Qt::CaseInsensitive) == 0)
            addMatch(&f);
    }
    if (matches.size() == 1)
        return matches.first()->absolutePath;

    // 2. Absolute path or path relative to current file's directory.
    const QString absCandidate = QDir::isAbsolutePath(cleaned)
                                     ? normalisedAbsolutePath(cleaned)
                                     : normalisedAbsolutePath(QDir(QFileInfo(currentFilePath).absolutePath())
                                                                  .filePath(cleaned));
    if (const IndexedFile *f = fileForPath(absCandidate))
        return f->absolutePath;
    const QString rootCandidate = normalisedAbsolutePath(QDir(m_rootPath).filePath(cleaned));
    if (const IndexedFile *f = fileForPath(rootCandidate))
        return f->absolutePath;

    if (!matches.isEmpty()) {
        QStringList opts;
        for (const IndexedFile *f : matches)
            opts.append(f->relativePath);
        return fail(QStringLiteral("路径 %1 匹配多个文件：%2；请改用完整相对路径")
                        .arg(cleaned, opts.join(QStringLiteral(", "))));
    }

    // 3. Unique basename fallback.
    const QString base = QFileInfo(cleaned).fileName();
    matches.clear();
    for (const IndexedFile &f : m_files) {
        if (QFileInfo(f.absolutePath).fileName().compare(base, Qt::CaseInsensitive) == 0)
            addMatch(&f);
    }
    if (matches.size() == 1)
        return matches.first()->absolutePath;
    if (matches.size() > 1) {
        QStringList opts;
        for (const IndexedFile *f : matches)
            opts.append(f->relativePath);
        return fail(QStringLiteral("文件名 %1 不唯一，候选：%2；请明确指定路径")
                        .arg(base, opts.join(QStringLiteral(", "))));
    }

    return fail(QStringLiteral("文件 %1 不在已建立的项目索引中（不存在、被排除或超出索引上限）；"
                               "插件不会修改未经验证的文件。")
                    .arg(cleaned));
}

bool ProjectIndex::extractUiComponentNames(const QString &xml, QSet<QString> *names)
{
    if (names)
        names->clear();
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        const QXmlStreamReader::TokenType t = reader.readNext();
        if (t == QXmlStreamReader::StartElement
            && (reader.name() == QLatin1String("widget") || reader.name() == QLatin1String("layout")
                || reader.name() == QLatin1String("action"))) {
            const QString n = reader.attributes().value(QStringLiteral("name")).toString();
            if (!n.isEmpty() && names)
                names->insert(n);
        }
    }
    return reader.error() == QXmlStreamReader::NoError || names != nullptr;
}

namespace {

QString numberedExcerpt(const IndexedFile &f,
                        int startLine,
                        int maxLines,
                        int maxChars,
                        int *outStart,
                        int *outEnd)
{
    const QStringList rawLines = f.content.split(QLatin1Char('\n'));
    int total = rawLines.size();
    // A trailing newline produces an empty final element; that IS the next editable line.
    int start = qBound(1, startLine, qMax(1, total));
    int endLimit = qMin(total, start + qMax(1, maxLines) - 1);
    QString out;
    int lastIncluded = start - 1;
    for (int l = start; l <= endLimit; ++l) {
        QString line = stripTrailingCr(rawLines.at(l - 1));
        QString entry = QStringLiteral("%1| %2\n").arg(l, 5).arg(line);
        if (!out.isEmpty() && out.size() + entry.size() > maxChars)
            break;
        if (entry.size() > maxChars && out.isEmpty()) {
            entry = entry.left(maxChars);
        }
        out += entry;
        lastIncluded = l;
    }
    if (lastIncluded < start)
        lastIncluded = start;
    *outStart = start;
    *outEnd = lastIncluded;
    return out;
}

} // namespace

QString ProjectIndex::projectRootFor(const QString &filePath) const
{
    const QString abs = normalisedAbsolutePath(filePath);
    const QString dir = QFileInfo(abs).absolutePath();
    const QString cacheKey = pathKey(dir);
    const auto it = m_projectRootCache.constFind(cacheKey);
    if (it != m_projectRootCache.constEnd())
        return it.value();

    QString knownRoot;
    const auto matchRoot = [&](const QString &root) {
        const QString r = normalisedAbsolutePath(root);
        if ((dir == r || dir.startsWith(r + QLatin1Char('/'))) && r.size() > knownRoot.size())
            knownRoot = r;
    };
    matchRoot(m_rootPath);
    for (const QString &extra : m_extraRoots)
        matchRoot(extra);

    QString result = nearestManifestDir(dir);
    if (!result.isEmpty() && !m_workspaceRoot.isEmpty()
        && pathKey(result) == pathKey(m_workspaceRoot)) {
        result.clear();
    }
    if (result.isEmpty())
        result = knownRoot.isEmpty() ? dir : knownRoot;
    m_projectRootCache.insert(cacheKey, result);
    return result;
}

void ProjectIndex::scanWorkspaceProjects()
{
    m_workspaceRoot.clear();
    m_workspaceProjects.clear();
    if (m_rootPath.isEmpty())
        return;

    QDir probe(QFileInfo(m_rootPath).absolutePath()); // parent of current project dir
    for (int depth = 0; depth < 4; ++depth) {
        if (probe.isRoot() || !probe.exists())
            break;
        const QString parentDir = probe.absolutePath();
        const QFileInfoList entries = QDir(parentDir).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        QVector<WorkspaceProjectInfo> found;
        for (const QFileInfo &info : entries) {
            const QString name = info.fileName();
            if (isSkippedDirName(name) || name.contains(QLatin1String("qt-creator"), Qt::CaseInsensitive))
                continue;
            if (!hasBuildManifest(info.absoluteFilePath()))
                continue;
            WorkspaceProjectInfo wp;
            wp.dirPath = normalisedAbsolutePath(info.absoluteFilePath());
            wp.dirName = name;
            wp.names.append(name);
            bool ok = false;
            const QString cmText = readDiskUtf8(wp.dirPath + QStringLiteral("/CMakeLists.txt"), &ok);
            if (!cmText.isEmpty()) {
                static const QRegularExpression projRe(
                    QStringLiteral("\\bproject\\s*\\(\\s*([A-Za-z0-9_.+-]+)"),
                    QRegularExpression::CaseInsensitiveOption);
                QRegularExpressionMatchIterator it = projRe.globalMatch(cmText);
                while (it.hasNext())
                    wp.names.append(it.next().captured(1));
                static const QRegularExpression tgtRe(
                    QStringLiteral("\\b(?:add_executable|add_library|qt_add_executable|qt_add_library)\\s*\\(\\s*([A-Za-z0-9_.+-]+)"),
                    QRegularExpression::CaseInsensitiveOption);
                QRegularExpressionMatchIterator tit = tgtRe.globalMatch(cmText);
                while (tit.hasNext())
                    wp.names.append(tit.next().captured(1));
            }
            const QDir d(wp.dirPath);
            const QStringList pros = d.entryList({QStringLiteral("*.pro")}, QDir::Files);
            for (const QString &pro : pros) {
                const QString t = readDiskUtf8(d.filePath(pro), &ok);
                static const QRegularExpression targetRe(
                    QStringLiteral("(?:^|\\n)\\s*TARGET\\s*=\\s*([^\\r\\n#]+)"));
                const QRegularExpressionMatch m = targetRe.match(t);
                if (m.hasMatch())
                    wp.names.append(m.captured(1).trimmed());
            }
            wp.names.removeDuplicates();
            found.append(wp);
        }
        if (found.size() >= 3) {
            m_workspaceRoot = normalisedAbsolutePath(parentDir);
            m_workspaceProjects = found;
            return;
        }
        if (!probe.cdUp())
            break;
    }
}

QStringList ProjectIndex::findProjectDirs(const QString &nameOrPath) const
{
    QString q = nameOrPath.trimmed();
    q.remove(QLatin1Char('"'));
    q.remove(QLatin1Char('\''));
    q = QDir::cleanPath(q);
    if (q.isEmpty() || q == QLatin1String("."))
        return {};

    QStringList exact;
    QStringList fuzzy;
    for (const WorkspaceProjectInfo &wp : m_workspaceProjects) {
        bool isExact = pathKey(wp.dirPath) == pathKey(q)
                       || wp.dirName.compare(q, Qt::CaseInsensitive) == 0
                       || q.compare(QFileInfo(wp.dirPath).absoluteFilePath(), Qt::CaseInsensitive) == 0;
        for (const QString &n : wp.names) {
            if (n.compare(q, Qt::CaseInsensitive) == 0)
                isExact = true;
        }
        if (q.endsWith(QLatin1Char('/') + wp.dirName, Qt::CaseInsensitive))
            isExact = true;
        if (isExact) {
            exact.append(wp.dirPath);
            continue;
        }
        if (q.size() >= 4) {
            for (const QString &n : wp.names) {
                if (n.size() >= 4 && (n.contains(q, Qt::CaseInsensitive)
                                      || q.contains(n, Qt::CaseInsensitive))) {
                    fuzzy.append(wp.dirPath);
                    break;
                }
            }
        }
    }
    QStringList result = !exact.isEmpty() ? exact : fuzzy;
    QStringList unique;
    for (const QString &r : result) {
        bool dup = false;
        for (const QString &u : unique) {
            if (pathKey(u) == pathKey(r)) {
                dup = true;
                break;
            }
        }
        if (!dup)
            unique.append(r);
    }
    return unique;
}

bool ProjectIndex::includeProjectDirectory(const QString &dirPath,
                                           const QHash<QString, QString> &openBuffers,
                                           int maxFilesToAdd)
{
    const QString projDir = normalisedAbsolutePath(dirPath);
    if (projDir.isEmpty() || !QFileInfo(projDir).isDir())
        return false;
    const QString rootKey = pathKey(projDir);
    if (rootKey == pathKey(m_rootPath))
        return true;
    for (const QString &r : m_extraRoots) {
        if (pathKey(r) == rootKey)
            return true;
    }
    if (m_extraRoots.size() >= 12)
        return false;

    QHash<QString, QString> bufferByKey;
    for (auto it = openBuffers.constBegin(); it != openBuffers.constEnd(); ++it)
        bufferByKey.insert(pathKey(normalisedAbsolutePath(it.key())), it.value());

    QStringList collected;
    std::function<void(const QString &, int)> walk = [&](const QString &d, int depth) {
        if (depth > 8 || collected.size() >= maxFilesToAdd)
            return;
        const QFileInfoList entries = QDir(d).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
        for (const QFileInfo &info : entries) {
            if (info.isDir()) {
                if (!info.isSymLink() && !isSkippedDirName(info.fileName()))
                    walk(info.absoluteFilePath(), depth + 1);
                continue;
            }
            const QString fn = info.fileName();
            const QString suffix = fn == QLatin1String("CMakeLists.txt")
                                       ? QStringLiteral("cmake")
                                       : info.suffix().toLower();
            if (fn == QLatin1String("CMakeLists.txt") || suffix == QLatin1String("pro")
                || (suffix != QLatin1String("txt") && isSourceLikeSuffix(suffix))) {
                collected.append(info.absoluteFilePath());
                if (collected.size() >= maxFilesToAdd)
                    return;
            }
        }
    };
    walk(projDir, 0);

    const QString dirName = QFileInfo(projDir).fileName();
    for (const QString &p : collected) {
        const QString abs = normalisedAbsolutePath(p);
        const QString key = pathKey(abs);
        bool diskOk = false;
        const QString diskText = readDiskUtf8(abs, &diskOk);
        const QString content = bufferByKey.contains(key) ? bufferByKey.value(key) : diskText;
        const auto existing = m_indexByKey.constFind(key);
        if (existing != m_indexByKey.constEnd()) {
            if (bufferByKey.contains(key)) {
                IndexedFile &f = m_files[existing.value()];
                f.content = content;
                f.fromOpenBuffer = true;
                f.modifiedBuffer = (content != diskText);
            }
            continue;
        }
        IndexedFile f;
        f.absolutePath = abs;
        f.relativePath = dirName + QLatin1Char('/') + QDir(projDir).relativeFilePath(abs);
        f.suffix = QFileInfo(abs).fileName() == QLatin1String("CMakeLists.txt")
                       ? QStringLiteral("cmake")
                       : QFileInfo(abs).suffix().toLower();
        f.content = content;
        f.lastModifiedMs = QFileInfo(abs).lastModified().toMSecsSinceEpoch();
        f.fromOpenBuffer = bufferByKey.contains(key);
        f.modifiedBuffer = f.fromOpenBuffer && (content != diskText);
        m_indexByKey.insert(key, m_files.size());
        m_files.append(f);
    }
    m_extraRoots.append(projDir);
    m_projectRootCache.clear();
    reparseMetadata();
    return !collected.isEmpty();
}

int ProjectIndex::includeProjectsMentionedIn(const QString &text,
                                            const QHash<QString, QString> &openBuffers)
{
    if (text.isEmpty() || m_workspaceProjects.isEmpty())
        return 0;
    int added = 0;
    for (const WorkspaceProjectInfo &wp : m_workspaceProjects) {
        if (pathKey(wp.dirPath) == pathKey(m_rootPath))
            continue;
        bool already = false;
        for (const QString &r : m_extraRoots) {
            if (pathKey(r) == pathKey(wp.dirPath))
                already = true;
        }
        if (already)
            continue;
        bool mentioned = false;
        for (const QString &n : wp.names) {
            if (n.size() < 3 || n.contains(QLatin1Char(' ')))
                continue;
            int pos = 0;
            while ((pos = text.indexOf(n, pos, Qt::CaseSensitive)) >= 0) {
                const bool leftOk = pos == 0
                    || !(text.at(pos - 1).isLetterOrNumber() || text.at(pos - 1) == QLatin1Char('_'));
                const int end = pos + n.size();
                const bool rightOk = end >= text.size()
                    || !(text.at(end).isLetterOrNumber() || text.at(end) == QLatin1Char('_'));
                if (leftOk && rightOk) {
                    mentioned = true;
                    break;
                }
                pos = end;
            }
            if (mentioned)
                break;
        }
        if (mentioned && includeProjectDirectory(wp.dirPath, openBuffers))
            ++added;
    }
    return added;
}

QStringList ProjectIndex::findWorkspaceFiles(const QString &fileNameOrStem) const
{
    const QString needle = QFileInfo(fileNameOrStem.trimmed()).fileName();
    const QString needleStem = QFileInfo(needle).completeBaseName();
    auto matches = [&](const QString &absPath) {
        const QFileInfo fi(absPath);
        return fi.fileName().compare(needle, Qt::CaseInsensitive) == 0
               || (needle.contains(QLatin1Char('.'))
                   ? fi.completeBaseName().compare(needleStem, Qt::CaseInsensitive) == 0
                   : fi.completeBaseName().compare(needle, Qt::CaseInsensitive) == 0);
    };

    QStringList hits;
    for (const IndexedFile &f : m_files) {
        if (matches(f.absolutePath) && !hits.contains(f.absolutePath))
            hits.append(f.absolutePath);
    }

    QStringList projectDirs;
    for (const WorkspaceProjectInfo &wp : m_workspaceProjects)
        projectDirs.append(wp.dirPath);
    if (projectDirs.isEmpty() && !m_workspaceRoot.isEmpty())
        projectDirs.append(m_workspaceRoot);

    for (const QString &baseDir : projectDirs) {
        int visited = 0;
        std::function<void(const QString &, int)> walk = [&](const QString &d, int depth) {
            if (depth > 5 || visited >= 4000)
                return;
            const QFileInfoList entries = QDir(d).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
            for (const QFileInfo &info : entries) {
                if (++visited >= 4000)
                    return;
                if (info.isDir()) {
                    if (!info.isSymLink() && !isSkippedDirName(info.fileName()))
                        walk(info.absoluteFilePath(), depth + 1);
                    continue;
                }
                if (matches(info.absoluteFilePath())) {
                    const QString abs = normalisedAbsolutePath(info.absoluteFilePath());
                    if (!hits.contains(abs))
                        hits.append(abs);
                }
            }
        };
        walk(baseDir, 0);
    }
    hits.sort();
    return hits;
}

ContextBundle ProjectIndex::buildContext(const QString &currentFilePath,
                                         int cursorLine,
                                         const QString &focusText,
                                         bool structuredEdit,
                                         int selectionStartLine,
                                         int selectionEndLine,
                                         int maxTotalChars,
                                         int maxFiles,
                                         int maxCharsPerFile,
                                         const QStringList &priorityHintPaths,
                                         const QHash<QString, int> &focusLines) const
{
    ContextBundle bundle;
    const IndexedFile *own = fileForPath(currentFilePath);
    IndexedFile fallbackOwn;
    if (!own) {
        // Current file not indexed yet: never return an empty context bundle.
        fallbackOwn.absolutePath = normalisedAbsolutePath(currentFilePath);
        fallbackOwn.relativePath = QFileInfo(currentFilePath).fileName();
        fallbackOwn.suffix = QFileInfo(currentFilePath).suffix().toLower();
        bool ok = false;
        fallbackOwn.content = readDiskUtf8(fallbackOwn.absolutePath, &ok);
        own = &fallbackOwn;
    }

    QString text;
    auto section = [&](const QString &block) {
        if (text.size() + block.size() <= maxTotalChars)
            text += block;
        else if (text.size() < maxTotalChars - 200)
            text += block.left(qMax(0, maxTotalChars - text.size() - 160))
                    + QStringLiteral("\n...[context budget reached; unshown files/lines are NOT attached]...\n");
    };
    // Header / scope truth.
    QString projectLabel;
    for (const WorkspaceProjectInfo &wp : m_workspaceProjects) {
        if (pathKey(wp.dirPath) == pathKey(m_rootPath)) {
            projectLabel = wp.dirName + QStringLiteral(" [") + wp.names.join(QStringLiteral(", ")) + QLatin1Char(']');
            break;
        }
    }
    if (projectLabel.isEmpty())
        projectLabel = QFileInfo(m_rootPath).fileName();
    QString header = QStringLiteral(
                         "=== VERIFIED PROJECT CONTEXT (ground truth from real files; never guess) ===\n"
                         "Project name: %1\n"
                         "Project root: %2%3\n"
                         "Current file: %4\n")
                         .arg(projectLabel, m_rootPath,
                              m_rootIsFallback ? QStringLiteral(" [FALLBACK: current directory only]") : QString(),
                              own->relativePath);
    if (structuredEdit) {
        header += QStringLiteral(
            "Rule: model operations may ONLY target ATTACHED_FILE relative paths and ONLY line numbers "
            "inside the explicitly shown line ranges. Otherwise return need_context JSON.\n");
    } else {
        header += QStringLiteral(
            "These are verified facts from real files. Use ONLY ui-> names listed under CONFIRMED ui_file, "
            "and use member/function names listed here or visible around <cursor>.\n");
    }
    if (!m_workspaceRoot.isEmpty() && !m_workspaceProjects.isEmpty()) {
        header += QStringLiteral("Workspace sibling projects under %1 (folder name [CMake project/target names]):\n  ")
                      .arg(m_workspaceRoot);
        QStringList items;
        for (const WorkspaceProjectInfo &wp : m_workspaceProjects) {
            items.append(wp.dirName + QLatin1Char('[') + wp.names.mid(0, 4).join(QStringLiteral(",")) + QLatin1Char(']'));
        }
        header += items.join(QStringLiteral(", ")).left(1600) + QLatin1Char('\n');
    }
    header += QLatin1Char('\n');

    if (m_skippedByCap > 0) {
        bundle.missingNotes.append(
            QStringLiteral("索引达到文件数上限，另有 %1 个文件未纳入索引；若目标不在上下文中请通过 need_context 提供路径。")
                .arg(m_skippedByCap));
    }

    // Build targets containing current file or its paired files.
    QString buildSection = QStringLiteral("[BUILD TARGETS / LINK DEPENDENCIES]\n");
    bool hasTarget = false;
    const QString ownRel = own->relativePath;
    for (const BuildTargetInfo &t : m_targets) {
        bool contains = t.files.contains(ownRel);
        if (!contains) {
            for (const IndexedFile &other : m_files) {
                if (t.files.contains(other.relativePath)
                    && QFileInfo(other.absolutePath).completeBaseName() == QFileInfo(own->absolutePath).completeBaseName()
                    && QFileInfo(other.absolutePath).absolutePath() == QFileInfo(own->absolutePath).absolutePath()) {
                    contains = true;
                    break;
                }
            }
        }
        if (!contains)
            continue;
        hasTarget = true;
        buildSection += QStringLiteral("- %1 (%2, manifest %3) links: [%4]\n  project files (%5): %6\n")
                            .arg(t.name, t.buildSystem, t.manifestRelativePath,
                                 t.linkLibraries.mid(0, 20).join(QStringLiteral(", ")))
                            .arg(t.files.size())
                            .arg(QStringList(t.files.mid(0, 30)).join(QStringLiteral(", ")));
    }
    if (!hasTarget)
        buildSection += QStringLiteral("- (current file is not listed in any parsed CMake/.pro target)\n");

    // .ui association section.
    QString uiSection = QStringLiteral("[UI FORM BINDING - authoritative ui-> names come ONLY from .ui XML]\n");
    const UiFileInfo *ui = uiForFile(own->absolutePath);
    if (ui) {
        uiSection += QStringLiteral("CONFIRMED ui_file: %1 (Ui::%2, form class %3)\nAllowed ui-> names (%4 total):\n")
                         .arg(ui->relativePath, ui->uiClassName, ui->formClassName)
                         .arg(ui->components.size());
        QStringList byKind{QStringLiteral("widget"), QStringLiteral("layout"), QStringLiteral("action")};
        for (const QString &kind : byKind) {
            QStringList items;
            for (const UiComponent &c : ui->components) {
                if (c.kind == kind)
                    items.append(QStringLiteral("%1:%2%3")
                                     .arg(c.name, c.className,
                                          c.parentName.isEmpty() ? QString()
                                                                 : QStringLiteral("(in ") + c.parentName + QLatin1Char(')')));
            }
            uiSection += QStringLiteral("  %1: %2\n").arg(kind, items.join(QStringLiteral(", ")));
        }
        if (!ui->connections.isEmpty()) {
            uiSection += QStringLiteral("  Designer <connection> entries:\n");
            for (const UiConnection &c : ui->connections.mid(0, 30)) {
                uiSection += QStringLiteral("    L%1 %2.%3 -> %4.%5\n")
                                 .arg(c.line).arg(c.sender, c.signal, c.receiver, c.slot);
            }
        }
        if (!ui->customWidgetClasses.isEmpty()) {
            uiSection += QStringLiteral("  Custom widgets: %1; headers: %2\n")
                             .arg(ui->customWidgetClasses.join(QStringLiteral(", ")),
                                  ui->customWidgetHeaders.join(QStringLiteral(", ")));
        }
        for (const QString &missingHdr : ui->missingCustomHeaders) {
            uiSection += QStringLiteral("  MISSING custom widget header: %1 (referenced by %2)\n")
                             .arg(missingHdr, ui->relativePath);
            bundle.missingNotes.append(QStringLiteral("自定义控件头文件 %1（来自 %2）在项目索引中未找到")
                                           .arg(missingHdr, ui->relativePath));
        }
    } else {
        const QStringList candidates = uiCandidatesForFile(own->absolutePath);
        if (candidates.size() > 1) {
            uiSection += QStringLiteral("AMBIGUOUS ui_file binding (candidates tie; DO NOT emit ui-> unless user confirms): %1\n")
                             .arg(candidates.join(QStringLiteral(", ")));
            for (const UiFileInfo &u : m_uiFiles) {
                if (candidates.contains(u.relativePath)) {
                    QStringList names;
                    for (const UiComponent &c : u.components)
                        names.append(c.name + QLatin1Char(':') + c.className);
                    uiSection += QStringLiteral("  Candidate %1 (Ui::%2): %3\n")
                                     .arg(u.relativePath, u.uiClassName, names.join(QStringLiteral(", ")));
                }
            }
            bundle.missingNotes.append(QStringLiteral("当前文件对应的 .ui 文件有多个候选无法唯一确定：%1")
                                           .arg(candidates.join(QStringLiteral(", "))));
        } else {
            uiSection += QStringLiteral("NO CONFIRMED ui_file for current file (expects ui pointer: %1). "
                                        "Do NOT emit ui->NAME unless a confirmed ui_file above lists NAME.\n")
                             .arg(expectsUiPointer(own->absolutePath) ? QStringLiteral("yes") : QStringLiteral("no"));
        }
    }

    // Project exports and related class symbols.
    QString exportsSection = QStringLiteral("[EXPORTED CLASSES / HEADERS / MODULE EXPORTS]\n");
    int exportedCount = 0;
    for (auto it = m_classSymbols.constBegin(); it != m_classSymbols.constEnd(); ++it) {
        for (const SymbolInfo &s : it.value()) {
            if (s.kind == QLatin1String("class") && s.isExported) {
                exportsSection += QStringLiteral("- EXPORTED class %1 in header %2\n")
                                      .arg(it.key(), m_classHeaders.value(it.key(), QStringLiteral("?")));
                ++exportedCount;
            }
        }
    }
    if (exportedCount == 0)
        exportsSection += QStringLiteral("- (no Q_DECL_EXPORT / *_EXPORT classes detected)\n");
    if (!m_qrcResources.isEmpty())
        exportsSection += QStringLiteral("- QRC resources:\n  %1\n").arg(m_qrcResources.mid(0, 20).join(QStringLiteral("\n  ")));
    if (!m_qmlExports.isEmpty())
        exportsSection += QStringLiteral("- qmldir exports:\n  %1\n").arg(m_qmlExports.mid(0, 20).join(QStringLiteral("\n  ")));

    // Current file's declared classes and paired class info, plus focus symbols.
    QString symbolsSection = QStringLiteral("[RELEVANT CLASSES / SLOTS / SIGNALS / MEMBERS]\n");
    QSet<QString> relevantClasses;
    const QString ownHeaderContent = contentFor(own->absolutePath);
    static const QRegularExpression anyClassRe(QStringLiteral("\\bclass\\s+([A-Za-z_]\\w*)"));
    QRegularExpressionMatchIterator cit = anyClassRe.globalMatch(ownHeaderContent);
    while (cit.hasNext())
        relevantClasses.insert(cit.next().captured(1));
    for (const QString &pc : pairedContents(own->absolutePath)) {
        QRegularExpressionMatchIterator pit = anyClassRe.globalMatch(pc);
        while (pit.hasNext())
            relevantClasses.insert(pit.next().captured(1));
    }
    // Add project classes explicitly named in the current line/focus text.
    static const QRegularExpression idRe(QStringLiteral("\\b[A-Za-z_]\\w{2,}\\b"));
    QRegularExpressionMatchIterator fit = idRe.globalMatch(focusText);
    QSet<QString> focusIds;
    while (fit.hasNext())
        focusIds.insert(fit.next().captured(0));
    for (const QString &id : focusIds) {
        if (m_classSymbols.contains(id))
            relevantClasses.insert(id);
    }
    // Include classes of other attached/hint files later; cap list.
    int classBudget = 4;
    for (const QString &cls : relevantClasses) {
        if (classBudget-- <= 0)
            break;
        if (!m_classSymbols.contains(cls))
            continue;
        symbolsSection += QStringLiteral("Class %1 (header %2, bases: %3):\n")
                              .arg(cls, m_classHeaders.value(cls, QStringLiteral("?")),
                                   m_classBases.value(cls).join(QStringLiteral(", ")));
        const QStringList sigs = classMemberSignatures(cls, 25);
        for (const QString &s : sigs)
            symbolsSection += QStringLiteral("  %1\n").arg(s);
        // Show which methods have a definition in indexed sources.
        QStringList definedNames;
        for (const SymbolInfo &s : m_classSymbols.value(cls)) {
            if (s.kind == QLatin1String("class") || s.kind == QLatin1String("member"))
                continue;
            bool defined = false;
            for (const IndexedFile &f : m_files) {
                if (f.suffix != QLatin1String("cpp") && f.suffix != QLatin1String("cc")
                    && f.suffix != QLatin1String("cxx")) {
                    continue;
                }
                if (f.content.contains(cls + QStringLiteral("::") + s.name + QLatin1Char('('))
                    || f.content.contains(cls + QStringLiteral("::") + s.name + QStringLiteral(" ("))) {
                    defined = true;
                    break;
                }
            }
            if (defined && !definedNames.contains(s.name))
                definedNames.append(s.name);
        }
        if (!definedNames.isEmpty())
            symbolsSection += QStringLiteral("  Defined in .cpp: %1\n").arg(definedNames.join(QStringLiteral(", ")));
    }

    // Reference locations for focus identifiers and ui component names.
    QString refsSection = QStringLiteral("[VERIFIED REFERENCE LOCATIONS (file:line: text)]\n");
    QStringList refSymbols;
    for (const QString &id : focusIds) {
        if (m_classSymbols.contains(id) || (!ui || ui->componentNames().contains(id)) || id.size() >= 5)
            refSymbols.append(id);
        if (refSymbols.size() >= 8)
            break;
    }
    for (const QString &sym : refSymbols) {
        const QStringList locs = referenceLocations(sym, 4);
        if (!locs.isEmpty())
            refsSection += QStringLiteral("  %1:\n    %2\n").arg(sym, locs.join(QStringLiteral("\n    ")));
    }

    // Current file line-numbered window MUST be attached verbatim before optional sections.
    int curStart = 1;
    int curSpan = structuredEdit ? 90 : 50;
    if (structuredEdit && selectionStartLine > 0) {
        curStart = qMax(1, selectionStartLine - 25);
        curSpan = qMax(curSpan, selectionEndLine - curStart + 60);
    } else {
        curStart = qMax(1, cursorLine - (structuredEdit ? 30 : 20));
    }
    // CORE SOURCE EXCERPTS FIRST (current window, paired .h/.cpp, auto-found hint files, related files).
    // Budget goes to real source code before symbol summaries so cross-file code is never starved.
    section(header);
    section(uiSection);

    const QStringList localUnresolved = unresolvedLocalIncludes(own->absolutePath, own->content);
    if (!localUnresolved.isEmpty()) {
        const QString note = QStringLiteral("[UNRESOLVED QUOTED #include IN CURRENT FILE: %1 — verify before using; never invent headers]\n\n")
                                 .arg(localUnresolved.join(QStringLiteral(", ")));
        bundle.missingNotes.append(QStringLiteral("当前文件中以下引号 #include 在项目里未找到对应文件：%1")
                                       .arg(localUnresolved.join(QStringLiteral(", "))));
        section(note);
    }

    QSet<QString> attachedKeys;
    attachedKeys.insert(pathKey(own->absolutePath));

    auto attachCoreExcerpt = [&](const IndexedFile &f, int startLine, int maxLines, int maxChars) -> bool {
        const QString hk = pathKey(f.absolutePath);
        int a = 1;
        int b = 1;
        const QString body = numberedExcerpt(f, startLine, maxLines, maxChars, &a, &b);
        const QString block
            = QStringLiteral("ATTACHED_FILE path=\"%1\" (lines %2-%3 of %4%5)\n%6--- END FILE %1 ---\n\n")
                  .arg(f.relativePath)
                  .arg(a)
                  .arg(b)
                  .arg(f.content.split(QLatin1Char('\n')).size())
                  .arg(f.fromOpenBuffer ? (f.modifiedBuffer ? QStringLiteral(", unsaved Qt Creator buffer")
                                                           : QStringLiteral(", open buffer"))
                                        : QString())
                  .arg(body);
        if (text.size() + block.size() > maxTotalChars)
            return false;
        text += block;
        attachedKeys.insert(hk);
        bundle.attachedFiles.insert(hk);
        bundle.shownRanges[hk].append(qMakePair(a, b));
        return true;
    };

    if (!attachCoreExcerpt(*own,
                           curStart,
                           curSpan,
                           structuredEdit ? qMax(maxCharsPerFile, 14000)
                                          : qMax(maxCharsPerFile / 2, 4000))) {
        attachCoreExcerpt(*own, qMax(1, cursorLine - 5), 11, 2000);
    }

    // Auto-found hint files (local search results, not user-typed .ui bindings).
    for (const QString &hint : priorityHintPaths) {
        const IndexedFile *hf = fileForPath(hint);
        if (!hf || attachedKeys.contains(pathKey(hf->absolutePath)))
            continue;
        int center = cursorLine;
        for (auto it = focusLines.constBegin(); it != focusLines.constEnd(); ++it) {
            if (pathKey(it.key()) == pathKey(hf->absolutePath)
                || QFileInfo(it.key()).fileName().compare(QFileInfo(hf->absolutePath).fileName(), Qt::CaseInsensitive) == 0) {
                center = it.value();
                break;
            }
        }
        const int span = qMax(60, maxCharsPerFile / 50);
        attachCoreExcerpt(*hf, qMax(1, center - span / 3), span, qMax(maxCharsPerFile, 6000));
    }

    struct Scored { const IndexedFile *f; int score; };
    QVector<Scored> ranked;
    const QDir ownDir = QFileInfo(own->absolutePath).absoluteDir();
    const QString ownProjRoot = projectRootFor(own->absolutePath);
    for (const IndexedFile &f : m_files) {
        if (attachedKeys.contains(pathKey(f.absolutePath)))
            continue;
        int score = 0;
        const bool sameProject = pathKey(projectRootFor(f.absolutePath)) == pathKey(ownProjRoot);
        const QString uiRel = ui ? ui->relativePath : QString();
        if (ui && f.relativePath == uiRel)
            score += 800;
        if (QFileInfo(f.absolutePath).completeBaseName() == QFileInfo(own->absolutePath).completeBaseName())
            score += 500;
        if (own->content.contains(QFileInfo(f.absolutePath).fileName()))
            score += 250;
        if (f.content.contains(ownRel) && sameProject)
            score += 120;
        if (ui && f.suffix == QLatin1String("cpp") && f.content.contains(ui->uiClassName) && sameProject)
            score += 80;
        if (QFileInfo(f.absolutePath).absolutePath() == ownDir.absolutePath())
            score += 100;
        for (const QString &id : focusIds) {
            if (id.size() >= 4 && f.content.contains(id)) {
                score += sameProject ? 40 : 80;
                break;
            }
        }
        if (f.suffix == QLatin1String("cmake") || f.suffix == QLatin1String("pro"))
            score += sameProject ? 15 : 0;
        if (!sameProject)
            score -= 15;
        if (score > 0)
            ranked.append({&f, score});
    }
    std::sort(ranked.begin(), ranked.end(), [](const Scored &a, const Scored &b) {
        if (a.score != b.score)
            return a.score > b.score;
        return a.f->relativePath < b.f->relativePath;
    });

    int added = 0;
    const int maxCodeFiles = qMax(1, maxFiles);
    for (const Scored &item : ranked) {
        if (added >= maxCodeFiles)
            break;
        const IndexedFile &f = *item.f;
        if (attachedKeys.contains(pathKey(f.absolutePath)))
            continue;
        int firstHitLine = 1;
        QString anchorToken;
        if (ui && f.content.contains(ui->uiClassName) && !ui->uiClassName.isEmpty())
            anchorToken = ui->uiClassName;
        else {
            for (const QString &id : focusIds) {
                if (id.size() >= 4 && f.content.contains(id)) {
                    anchorToken = id;
                    break;
                }
            }
        }
        if (!anchorToken.isEmpty()) {
            const QStringList lines = f.content.split(QLatin1Char('\n'));
            for (int i = 0; i < lines.size(); ++i) {
                if (lines.at(i).contains(anchorToken)) {
                    firstHitLine = i + 1;
                    break;
                }
            }
        }
        const int perFileCap = structuredEdit ? qMax(maxCharsPerFile, 8000)
                                              : qMax(maxCharsPerFile / 2, 3200);
        if (attachCoreExcerpt(f, qMax(1, firstHitLine - 10),
                              qMax(25, perFileCap / 50), perFileCap))
            ++added;
        // Never 'break' on one oversized file: smaller related files may still fit.
    }

    // Summaries fill remaining budget AFTER real source excerpts are attached.
    section(symbolsSection);
    section(buildSection);
    section(exportsSection);
    section(refsSection);

    if (!bundle.missingNotes.isEmpty()) {
        const QString tail = QStringLiteral("\n=== KNOWN CONTEXT GAPS (resolve or ask; NEVER guess around them) ===\n- ")
                             + bundle.missingNotes.join(QStringLiteral("\n- ")) + QLatin1Char('\n');
        if (text.size() + tail.size() <= maxTotalChars + 2000)
            text += tail;
    }
    bundle.text = text;
    return bundle;
}

} // namespace QodeComplete
