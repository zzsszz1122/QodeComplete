// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <QHash>
#include <QMap>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace QodeComplete {

struct UiComponent
{
    QString name;
    QString className;
    QString kind; // widget, layout, action
    QString parentName;
    int line = 1;
};

struct UiConnection
{
    QString sender;
    QString signal;
    QString receiver;
    QString slot;
    int line = 1;
};

struct UiFileInfo
{
    QString absolutePath;
    QString relativePath;
    QString uiClassName;
    QString formClassName;
    QVector<UiComponent> components;
    QVector<UiConnection> connections;
    QStringList customWidgetClasses;
    QStringList customWidgetHeaders;
    QStringList missingCustomHeaders;

    QSet<QString> componentNames() const;
};

struct SymbolInfo
{
    QString name;
    QString className;
    QString kind; // class, method, slot, signal, member, function
    QString signature;
    int line = 1;
    bool isExported = false;
};

struct BuildTargetInfo
{
    QString name;
    QString buildSystem; // CMake or qmake
    QString manifestDirAbs;
    QString manifestRelativePath;
    QStringList files; // relative paths resolved against the index where possible
    QStringList linkLibraries;
};

struct IndexedFile
{
    QString absolutePath;
    QString relativePath;
    QString suffix; // lower-case extension, or "cmake" for CMakeLists.txt
    QString content;
    bool fromOpenBuffer = false;
    bool modifiedBuffer = false;
    qint64 lastModifiedMs = 0;
};

struct WorkspaceProjectInfo
{
    QString dirPath; // normalised absolute project directory (e.g. D:/QT_work/Modbusserver)
    QString dirName; // folder name (e.g. Modbusserver)
    QStringList names; // dirName + CMake project() names + target names + qmake TARGET
};

// Everything handed to the model for one request. Only files in attachedFiles and
// line ranges listed in shownRanges may be edited by structured operations.
struct ContextBundle
{
    QString text;
    QSet<QString> attachedFiles; // normalised absolute paths (pathKey)
    QHash<QString, QVector<QPair<int, int>>> shownRanges; // pathKey -> inclusive line ranges
    QStringList missingNotes;
};

class ProjectIndex
{
public:
    struct BuildOptions
    {
        int maxFiles = 600;
        qint64 maxFileBytes = 1024 * 1024;
    };

    bool build(const QString &startFilePath,
               const QHash<QString, QString> &openBuffers,
               const QStringList &hintPaths = {},
               const BuildOptions &options = BuildOptions());

    QString rootPath() const { return m_rootPath; }
    bool rootIsFallback() const { return m_rootIsFallback; }

    static QString pathKey(const QString &path);
    static QString normalisedAbsolutePath(const QString &path);
    QString relativePath(const QString &path) const;

    const IndexedFile *fileForPath(const QString &path) const;
    const QVector<IndexedFile> &files() const { return m_files; }
    const QVector<UiFileInfo> &uiFiles() const { return m_uiFiles; }
    const QVector<BuildTargetInfo> &targets() const { return m_targets; }

    // Unique .ui association (never guesses when two candidates tie).
    const UiFileInfo *uiForFile(const QString &filePath) const;
    QStringList uiCandidatesForFile(const QString &filePath) const;
    bool expectsUiPointer(const QString &filePath) const;
    QStringList verifiedUiNames(const QString &filePath) const;
    bool isVerifiedUiName(const QString &filePath, const QString &name) const;

    bool isKnownProjectClass(const QString &className) const;
    bool isKnownClassMember(const QString &className, const QString &member) const;
    QStringList classMemberSignatures(const QString &className, int limit = 30) const;
    QStringList referenceLocations(const QString &identifier, int limit = 5) const;

    bool resolvesLocalInclude(const QString &fromFilePath, const QString &includeName) const;
    QStringList unresolvedLocalIncludes(const QString &fromFilePath,
                                        const QString &text) const;

    // Resolves a model-supplied file reference ONLY to an indexed file.
    // Ambiguous basenames or unknown paths return an empty string and set error.
    QString resolveProjectFile(const QString &fileRef,
                               const QString &currentFilePath,
                               QString *error) const;

    ContextBundle buildContext(const QString &currentFilePath,
                               int cursorLine,
                               const QString &focusText,
                               bool structuredEdit,
                               int selectionStartLine,
                               int selectionEndLine,
                               int maxTotalChars,
                               int maxFiles,
                               int maxCharsPerFile,
                               const QStringList &priorityHintPaths = {},
                               const QHash<QString, int> &focusLines = {}) const;

    static bool extractUiComponentNames(const QString &xml, QSet<QString> *names);

    // Workspace awareness (e.g. D:/QT_work holding sibling Qt projects).
    QString workspaceRoot() const { return m_workspaceRoot; }
    QVector<WorkspaceProjectInfo> workspaceProjects() const { return m_workspaceProjects; }
    QString projectRootFor(const QString &filePath) const;
    QStringList findProjectDirs(const QString &nameOrPath) const;
    bool includeProjectDirectory(const QString &dirPath,
                                 const QHash<QString, QString> &openBuffers = {},
                                 int maxFilesToAdd = 250);
    int includeProjectsMentionedIn(const QString &text,
                                  const QHash<QString, QString> &openBuffers = {});
    QStringList findWorkspaceFiles(const QString &fileNameOrStem) const;
    QString headerForClass(const QString &className) const { return m_classHeaders.value(className); }

private:
    int scoreUiCandidate(const QString &filePath, const UiFileInfo &ui) const;
    QStringList pairedContents(const QString &filePath) const;
    QString contentFor(const QString &filePath) const;

    QString m_rootPath;
    bool m_rootIsFallback = false;
    QVector<IndexedFile> m_files;
    QHash<QString, int> m_indexByKey;
    QVector<UiFileInfo> m_uiFiles;
    QMap<QString, QVector<SymbolInfo>> m_classSymbols;
    QMap<QString, QStringList> m_classBases;
    QMap<QString, QString> m_classHeaders;
    QVector<BuildTargetInfo> m_targets;
    QStringList m_qrcResources;
    QStringList m_qmlExports;
    QSet<QString> m_explicitUiHintKeys;
    int m_skippedByCap = 0;
    QString m_workspaceRoot;
    QVector<WorkspaceProjectInfo> m_workspaceProjects;
    QStringList m_extraRoots;
    mutable QHash<QString, QString> m_projectRootCache;

    void reparseMetadata();
    void scanWorkspaceProjects();
};

} // namespace QodeComplete
