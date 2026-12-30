// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "editops.h"
#include "projectindex.h"
#include "providerprofiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>

using namespace QodeComplete;

namespace {

bool writeUtf8(const QString &absPath, const QString &content)
{
    QDir().mkpath(QFileInfo(absPath).absolutePath());
    QFile f(absPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    f.write(content.toUtf8());
    return true;
}

int lineOf(const QString &content, const QString &needle)
{
    const QStringList lines = content.split(QLatin1Char('\n'));
    for (int i = 0; i < lines.size(); ++i) {
        if (lines.at(i).contains(needle))
            return i + 1;
    }
    return -1;
}

QString lineAt(const QString &content, int line1)
{
    const QStringList lines = content.split(QLatin1Char('\n'));
    if (line1 < 1 || line1 > lines.size())
        return {};
    return lines.at(line1 - 1);
}

QString lf(QString s)
{
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    return s;
}

QString readNormalized(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    QString s = QString::fromUtf8(f.readAll());
    if (s.startsWith(QChar(0xFEFF)))
        s.remove(0, 1);
    return lf(s);
}

struct Fixture
{
    QTemporaryDir temp;
    QString root;
    QString mainCpp;
    QString mainH;
    QString mainUi;
    QString otherCpp;
    QString qrcFile;
    QString qmldirFile;
    QString mainCppText;
    QString mainHText;
    QString mainUiText;

    bool build()
    {
        if (!temp.isValid())
            return false;
        root = temp.path();
        mainCpp = root + QStringLiteral("/mainwindow.cpp");
        mainH = root + QStringLiteral("/mainwindow.h");
        mainUi = root + QStringLiteral("/forms/mainwindow.ui");
        otherCpp = root + QStringLiteral("/worker.cpp");
        qrcFile = root + QStringLiteral("/resources.qrc");
        qmldirFile = root + QStringLiteral("/qml/qmldir");

        mainUiText = QStringLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<ui version=\"4.0\">\n"
            " <class>MainWindow</class>\n"
            " <widget class=\"QMainWindow\" name=\"MainWindow\">\n"
            "  <layout class=\"QVBoxLayout\" name=\"verticalLayout\">\n"
            "   <item><widget class=\"QLineEdit\" name=\"portle\"/></item>\n"
            "   <item><widget class=\"QPlainTextEdit\" name=\"recvtext\"/></item>\n"
            "   <item><widget class=\"QPushButton\" name=\"linkbt\"/></item>\n"
            "  </layout>\n"
            "  <action name=\"actionOpen\"/>\n"
            " </widget>\n"
            " <connections>\n"
            "  <connection>\n"
            "   <sender>linkbt</sender><signal>clicked()</signal>\n"
            "   <receiver>MainWindow</receiver><slot>onLinkbtClicked()</slot>\n"
            "  </connection>\n"
            " </connections>\n"
            "</ui>\n");

        mainHText = QStringLiteral(
            "#pragma once\n"
            "#include <QMainWindow>\n"
            "class QTcpServer;\n"
            "namespace Ui { class MainWindow; }\n"
            "class Q_DECL_EXPORT MainWindow : public QMainWindow\n"
            "{\n"
            "    Q_OBJECT\n"
            "public slots:\n"
            "    void onLinkbtClicked();\n"
            "    void onReadyRead();\n"
            "    void onOldSlot();\n"
            "signals:\n"
            "    void customSignal(int code);\n"
            "private:\n"
            "    Ui::MainWindow *ui;\n"
            "    QTcpServer *tcpserver;\n"
            "};\n");

        mainCppText = QStringLiteral(
            "#include \"mainwindow.h\"\n"
            "#include \"ui_mainwindow.h\"\n"
            "MainWindow::MainWindow()\n"
            "{\n"
            "    ui->setupUi(this);\n"
            "    connect(ui->linkbt, &QPushButton::clicked, this, &MainWindow::onLinkbtClicked);\n"
            "    connect(ui->linkbt, &QPushButton::clicked, this, &MainWindow::onOldSlot);\n"
            "}\n"
            "void MainWindow::onLinkbtClicked()\n"
            "{\n"
            "    QString s = ui->portle->text();\n"
            "}\n"
            "void MainWindow::onOldSlot()\n"
            "{\n"
            "    ui->recvtext->appendPlainText(QStringLiteral(\"old\"));\n"
            "}\n");

        return writeUtf8(mainUi, mainUiText)
               && writeUtf8(mainH, mainHText)
               && writeUtf8(mainCpp, mainCppText)
               && writeUtf8(otherCpp,
                            QStringLiteral("#include \"mainwindow.h\"\n"
                                           "void touch(MainWindow *w) { (void)w; }\n"))
               && writeUtf8(root + QStringLiteral("/CMakeLists.txt"),
                            QStringLiteral("cmake_minimum_required(VERSION 3.21)\n"
                                           "qt_add_executable(rtu main.cpp mainwindow.h mainwindow.cpp "
                                           "worker.cpp forms/mainwindow.ui resources.qrc)\n"
                                           "target_link_libraries(rtu PRIVATE Qt6::Widgets Qt6::Network)\n"))
               && writeUtf8(root + QStringLiteral("/main.cpp"),
                            QStringLiteral("#include \"mainwindow.h\"\nint main() { return 0; }\n"))
               && writeUtf8(qrcFile,
                            QStringLiteral("<RCC><qresource prefix=\"/\"><file alias=\"icon\">resources/icon.png</file></qresource></RCC>\n"))
               && writeUtf8(qmldirFile,
                            QStringLiteral("module RtLink\nRtButton 1.0 RtButton.qml\n"));
    }

    QHash<QString, QString> freshMap(const ProjectIndex &index) const
    {
        QHash<QString, QString> m;
        for (const IndexedFile &f : index.files())
            m.insert(ProjectIndex::pathKey(f.absolutePath), readNormalized(f.absolutePath));
        m.insert(ProjectIndex::pathKey(mainCpp), lf(mainCppText));
        m.insert(ProjectIndex::pathKey(mainH), lf(mainHText));
        m.insert(ProjectIndex::pathKey(mainUi), lf(mainUiText));
        m.insert(ProjectIndex::pathKey(otherCpp), readNormalized(otherCpp));
        return m;
    }

    ContextBundle bundleFor(const ProjectIndex &index, int maxChars = 60000) const
    {
        return index.buildContext(mainCpp,
                                  lineOf(mainCppText, QStringLiteral("ui->setupUi")),
                                  QStringLiteral("portle onLinkbtClicked ui->"),
                                  true,
                                  1,
                                  mainCppText.count(QLatin1Char('\n')),
                                  maxChars,
                                  12,
                                  8000);
    }

    ValidationInput validationInput(const ProjectIndex &index, const ContextBundle &bundle) const
    {
        ValidationInput vi;
        vi.index = &index;
        vi.currentFilePath = mainCpp;
        vi.allowedFiles = bundle.attachedFiles;
        vi.shownRanges = bundle.shownRanges;
        vi.freshContents = freshMap(index);
        vi.strictSymbols = true;
        return vi;
    }
};

EditOperation insertOp(const QString &file, int line, const QString &text, bool after = false)
{
    EditOperation op;
    op.kind = EditOpKind::Insert;
    op.fileRef = file;
    op.line = line;
    op.endLine = line;
    op.insertAfter = after;
    op.text = text;
    return op;
}

EditOperation replaceOp(const QString &file, int line, int endLine, const QString &expected, const QString &text)
{
    EditOperation op;
    op.kind = EditOpKind::Replace;
    op.fileRef = file;
    op.line = line;
    op.endLine = endLine;
    op.expected = expected;
    op.text = text;
    return op;
}

EditOperation deleteOp(const QString &file, int line, const QString &expected)
{
    EditOperation op;
    op.kind = EditOpKind::Delete;
    op.fileRef = file;
    op.line = line;
    op.endLine = line;
    op.expected = expected;
    op.text.clear();
    return op;
}

} // namespace

class ProjectEditTests : public QObject
{
    Q_OBJECT

private slots:
    void uiSymbolsExportsAndReferences();
    void fileUrlPathsResolveToIndexKeys();
    void workspaceProjectDiscoveryByCmakeName();
    void contextBudgetAttachesSourcesBeforeSummaries();
    void midLineBridgeDeduplicatesSurroundings();
    void unsavedBufferOverridesDisk();
    void ambiguousUiNeverGuesses();
    void insertReplaceDeleteAndExpectedSafety();
    void visibilityAndOverlapAreEnforced();
    void crossFileReferenceConsistency();
    void modelReplyParsingNeverLeaksBrokenJson();
    void providerLegacyMigrationPreservesExistingConfig();
    void providerBottomLeftPlacementAndPlusShift();
    void providerNineGridExpansionKeepsExistingSlotsFixed();
    void providerIndependentEditDeleteAndRoundTrip();
    void providerValidationAndSelectionParsing();
};

void ProjectEditTests::fileUrlPathsResolveToIndexKeys()
{
    Fixture fx;
    QVERIFY(fx.build());

    ProjectIndex index;
    QVERIFY(index.build(fx.mainCpp, {}, {}));

    const QString cppUrl = QUrl::fromLocalFile(fx.mainCpp).toString();
    QVERIFY(cppUrl.startsWith(QStringLiteral("file:")));
    QVERIFY(index.fileForPath(cppUrl) != nullptr);
    QVERIFY(ProjectIndex::pathKey(cppUrl) == ProjectIndex::pathKey(fx.mainCpp));

    const UiFileInfo *ui = index.uiForFile(cppUrl);
    QVERIFY(ui != nullptr);
    QVERIFY(ui->componentNames().contains(QStringLiteral("portle")));
    QVERIFY(!ui->componentNames().contains(QStringLiteral("retnumle")));

    const ContextBundle bundle = index.buildContext(cppUrl, 2, QString(), false, 0, 0, 14000, 8, 4000);
    QVERIFY(!bundle.text.isEmpty());
    QVERIFY(bundle.text.contains(QStringLiteral("CONFIRMED ui_file")));
    QVERIFY(bundle.attachedFiles.contains(ProjectIndex::pathKey(fx.mainCpp)));
}

void ProjectEditTests::midLineBridgeDeduplicatesSurroundings()
{
    // Exact reproduction of the QList<<QSerialPortInfo> port=... duplication screenshot:
    // existing line is "    QList<" + "<cursor>" + ">port=info.availablePorts();"
    // model returned "<QSerialPortInfo> port=info.availablePorts();".
    const QString left = QStringLiteral("    QList<");
    const QString right = QStringLiteral(">port=info.availablePorts();");
    const QString bridge = bridgeMidLineCompletion(
        QStringLiteral("<QSerialPortInfo> port=info.availablePorts();"), left, right);
    QCOMPARE(left + bridge + right, QStringLiteral("    QList<QSerialPortInfo>port=info.availablePorts();"));

    // Model re-emits whole right side without space after '>'; bridge must still cut cleanly.
    const QString b2 = bridgeMidLineCompletion(
        QStringLiteral("<QSerialPortInfo>port=info.availablePorts();"), left, right);
    QCOMPARE(left + b2 + right, QStringLiteral("    QList<QSerialPortInfo>port=info.availablePorts();"));

    // Clean short model answer that only fills the gap is left untouched.
    const QString b3 = bridgeMidLineCompletion(QStringLiteral("QSerialPortInfo"), left, right);
    QCOMPARE(b3, QStringLiteral("QSerialPortInfo"));

    // Model repeats an exact suffix ending: nothing new is inserted instead of doubling.
    const QString b4 = bridgeMidLineCompletion(QStringLiteral("->text()"),
                                               QStringLiteral("ui->portle"), QStringLiteral("->text()"));
    QCOMPARE(b4, QString());

    // Multi-line output attempted mid-line is cut to the single gap line.
    const QString b5 = bridgeMidLineCompletion(
        QStringLiteral("<QSerialPortInfo>\nui->portle->setText(\"x\");"), left, right);
    QCOMPARE(left + b5 + right, QStringLiteral("    QList<QSerialPortInfo>port=info.availablePorts();"));
}

void ProjectEditTests::workspaceProjectDiscoveryByCmakeName()
{
    QTemporaryDir ws;
    QVERIFY(ws.isValid());
    const QString wsRoot = ws.path();

    const auto createProj = [](const QString &dirPath, const QString &cmakeName, const QString &target,
                               const QString &widgetName, const QString &methodName) {
        QDir().mkpath(dirPath);
        const QString cm = QStringLiteral("cmake_minimum_required(VERSION 3.21)\nproject(")
                           + cmakeName + QStringLiteral(" LANGUAGES CXX)\nadd_executable(")
                           + target + QStringLiteral(" mainwindow.cpp mainwindow.h mainwindow.ui)\n");
        writeUtf8(dirPath + QStringLiteral("/CMakeLists.txt"), cm);
        writeUtf8(dirPath + QStringLiteral("/mainwindow.h"),
                  QStringLiteral("class QMainWindow;\nnamespace Ui { class MainWindow; }\nclass MainWindow {\npublic:\n    void %1();\nprivate:\n    Ui::MainWindow *ui;\n};\n")
                      .arg(methodName));
        writeUtf8(dirPath + QStringLiteral("/mainwindow.cpp"),
                  QStringLiteral("#include \"ui_mainwindow.h\"\nvoid MainWindow::%1() { ui->%2->setEnabled(true); }\n")
                      .arg(methodName, widgetName));
        writeUtf8(dirPath + QStringLiteral("/mainwindow.ui"),
                  QStringLiteral("<ui><class>MainWindow</class><widget class=\"QMainWindow\" name=\"MainWindow\">"
                                 "<widget class=\"QLineEdit\" name=\"%1\"/>"
                                 "<widget class=\"QPushButton\" name=\"%2\"/></widget></ui>")
                      .arg(widgetName, methodName));
    };

    const QString masterDir = wsRoot + QStringLiteral("/Modbusclient");
    // Folder name Modbusserver differs from CMake project() name ModbusSlave (mirrors D:/QT_work/Modbusserver).
    const QString slaveDir = wsRoot + QStringLiteral("/Modbusserver");
    const QString clientDir = wsRoot + QStringLiteral("/client");

    createProj(masterDir, QStringLiteral("Modbusclient"), QStringLiteral("Modbusclient"),
               QStringLiteral("timeoutle"), QStringLiteral("readRegisters"));
    createProj(slaveDir, QStringLiteral("ModbusSlave"), QStringLiteral("ModbusSlave"),
               QStringLiteral("btnStart"), QStringLiteral("startSlave"));
    createProj(clientDir, QStringLiteral("client"), QStringLiteral("client"),
               QStringLiteral("recvtext"), QStringLiteral("doRecv"));

    const QString masterCpp = masterDir + QStringLiteral("/mainwindow.cpp");
    ProjectIndex index;
    QVERIFY(index.build(masterCpp, {}, {}));

    // Project root is the project's own directory, workspace root is D:/QT_work equivalent.
    QCOMPARE(index.rootPath(), ProjectIndex::normalisedAbsolutePath(masterDir));
    QCOMPARE(index.workspaceRoot(), ProjectIndex::normalisedAbsolutePath(wsRoot));

    // Binding uses ONLY own project's .ui even though sibling projects also have MainWindow/mainwindow.ui.
    const UiFileInfo *bound = index.uiForFile(masterCpp);
    QVERIFY(bound != nullptr);
    QVERIFY(bound->componentNames().contains(QStringLiteral("timeoutle")));
    QVERIFY(!bound->componentNames().contains(QStringLiteral("recvtext")));
    QVERIFY(!bound->componentNames().contains(QStringLiteral("btnStart")));
    const QString boundPathBefore = bound->absolutePath;

    // Find project by CMake project() name ModbusSlave (folder is Modbusserver).
    const QStringList byCMakeName = index.findProjectDirs(QStringLiteral("ModbusSlave"));
    QCOMPARE(byCMakeName.size(), 1);
    QCOMPARE(byCMakeName.first(), ProjectIndex::normalisedAbsolutePath(slaveDir));
    QVERIFY(!index.findProjectDirs(QStringLiteral("client")).isEmpty());

    // Initially sibling sources are not loaded until mentioned or needed.
    QVERIFY(index.fileForPath(slaveDir + QStringLiteral("/mainwindow.cpp")) == nullptr);
    const int added = index.includeProjectsMentionedIn(
        QStringLiteral("请参考 ModbusSlave 工程的 startSlave 实现方式"), {});
    QVERIFY(added >= 1);
    QVERIFY(index.fileForPath(slaveDir + QStringLiteral("/mainwindow.cpp")) != nullptr);
    QVERIFY(!index.referenceLocations(QStringLiteral("startSlave"), 5).isEmpty());

    // Sibling .ui still never binds or competes with current project's .ui after loading.
    const UiFileInfo *boundAfter = index.uiForFile(masterCpp);
    QVERIFY(boundAfter != nullptr);
    QCOMPARE(boundAfter->absolutePath, boundPathBefore);

    // Context bundle contains cross-project ATTACHED_FILE source excerpts.
    ContextBundle bundle = index.buildContext(masterCpp, 2, QStringLiteral("startSlave"), false, 0, 0,
                                              32000, 12, 5000);
    QVERIFY(!bundle.text.isEmpty());
    QVERIFY(bundle.text.contains(QStringLiteral("ATTACHED_FILE")));
}

void ProjectEditTests::contextBudgetAttachesSourcesBeforeSummaries()
{
    Fixture fx;
    QVERIFY(fx.build());
    ProjectIndex index;
    QVERIFY(index.build(fx.mainCpp, {}, {}));

    const ContextBundle bundle = index.buildContext(fx.mainCpp, 5, QStringLiteral("portle linkbt"), false,
                                                    0, 0, 14000, 12, 5000);
    QVERIFY(!bundle.text.isEmpty());
    // Inline context must NOT contain structured-edit need_context bait.
    QVERIFY(!bundle.text.contains(QStringLiteral("Otherwise return need_context JSON")));
    QVERIFY(bundle.text.contains(QStringLiteral("ATTACHED_FILE")));
    // Current file + bound .ui + paired header / other project source files attached.
    QVERIFY(bundle.attachedFiles.size() >= 2);
    QVERIFY(bundle.attachedFiles.contains(ProjectIndex::pathKey(fx.mainCpp)));
    QVERIFY(!bundle.shownRanges.isEmpty());
}

void ProjectEditTests::uiSymbolsExportsAndReferences()
{
    Fixture fx;
    QVERIFY(fx.build());

    ProjectIndex index;
    QVERIFY(index.build(fx.mainCpp, {}, {}));
    QVERIFY(!index.rootIsFallback());
    QCOMPARE(index.rootPath(), ProjectIndex::normalisedAbsolutePath(fx.root));

    const UiFileInfo *ui = index.uiForFile(fx.mainCpp);
    QVERIFY(ui != nullptr);
    QCOMPARE(ui->relativePath, QStringLiteral("forms/mainwindow.ui"));
    QCOMPARE(ui->uiClassName, QStringLiteral("MainWindow"));

    QVERIFY(index.isVerifiedUiName(fx.mainCpp, QStringLiteral("portle")));
    QVERIFY(index.isVerifiedUiName(fx.mainCpp, QStringLiteral("verticalLayout")));
    QVERIFY(index.isVerifiedUiName(fx.mainCpp, QStringLiteral("actionOpen")));
    QVERIFY(!index.isVerifiedUiName(fx.mainCpp, QStringLiteral("portLeImagined")));

    QVERIFY(index.isKnownProjectClass(QStringLiteral("MainWindow")));
    QVERIFY(index.isKnownClassMember(QStringLiteral("MainWindow"), QStringLiteral("onLinkbtClicked")));
    QVERIFY(index.isKnownClassMember(QStringLiteral("MainWindow"), QStringLiteral("onReadyRead")));
    QVERIFY(index.isKnownClassMember(QStringLiteral("MainWindow"), QStringLiteral("customSignal")));
    QVERIFY(index.isKnownClassMember(QStringLiteral("MainWindow"), QStringLiteral("tcpserver")));
    QVERIFY(!index.isKnownClassMember(QStringLiteral("MainWindow"), QStringLiteral("onGhostSlot")));

    const QStringList refs = index.referenceLocations(QStringLiteral("onLinkbtClicked"), 10);
    QVERIFY(!refs.isEmpty());
    bool foundCppRef = false;
    for (const QString &r : refs) {
        if (r.contains(QStringLiteral("mainwindow.cpp")) && r.contains(QStringLiteral("connect")))
            foundCppRef = true;
    }
    QVERIFY(foundCppRef);

    // Header dependencies: ui_mainwindow.h resolves via forms/mainwindow.ui; fake_local.h does not.
    QVERIFY(index.resolvesLocalInclude(fx.mainCpp, QStringLiteral("ui_mainwindow.h")));
    QVERIFY(index.resolvesLocalInclude(fx.mainCpp, QStringLiteral("mainwindow.h")));
    QVERIFY(!index.resolvesLocalInclude(fx.mainCpp, QStringLiteral("fake_local.h")));

    const ContextBundle bundle = fx.bundleFor(index);
    QVERIFY(bundle.text.contains(QStringLiteral("CONFIRMED ui_file: forms/mainwindow.ui")));
    QVERIFY(bundle.text.contains(QStringLiteral("portle:QLineEdit")));
    QVERIFY(bundle.text.contains(QStringLiteral("Qt6::Network")));
    QVERIFY(bundle.text.contains(QStringLiteral("RtLink")));
    QVERIFY(bundle.text.contains(QStringLiteral("ATTACHED_FILE")));
    QVERIFY(bundle.attachedFiles.contains(ProjectIndex::pathKey(fx.mainCpp)));
    QVERIFY(bundle.attachedFiles.contains(ProjectIndex::pathKey(fx.mainUi)));
}

void ProjectEditTests::unsavedBufferOverridesDisk()
{
    Fixture fx;
    QVERIFY(fx.build());

    const QString editedUi = QString(fx.mainUiText).replace(QStringLiteral("name=\"portle\""),
                                                            QStringLiteral("name=\"unsavedPortEdit\""));
    QHash<QString, QString> buffers;
    buffers.insert(fx.mainUi, editedUi);

    ProjectIndex index;
    QVERIFY(index.build(fx.mainCpp, buffers, {}));
    QVERIFY(index.isVerifiedUiName(fx.mainCpp, QStringLiteral("unsavedPortEdit")));
    QVERIFY(!index.isVerifiedUiName(fx.mainCpp, QStringLiteral("portle")));

    bool foundBufferFlag = false;
    for (const IndexedFile &f : index.files()) {
        if (f.absolutePath == ProjectIndex::normalisedAbsolutePath(fx.mainUi))
            foundBufferFlag = f.fromOpenBuffer && f.modifiedBuffer;
    }
    QVERIFY(foundBufferFlag);
}

void ProjectEditTests::ambiguousUiNeverGuesses()
{
    Fixture fx;
    QVERIFY(fx.build());
    writeUtf8(fx.root + QStringLiteral("/forms/a_form.ui"),
              QStringLiteral("<ui><class>CustomPanel</class><widget class=\"QWidget\" name=\"CustomPanel\">"
                             "<widget class=\"QLineEdit\" name=\"alphaEdit\"/></widget></ui>"));
    writeUtf8(fx.root + QStringLiteral("/forms/b_form.ui"),
              QStringLiteral("<ui><class>CustomPanel</class><widget class=\"QWidget\" name=\"CustomPanel\">"
                             "<widget class=\"QLineEdit\" name=\"betaEdit\"/></widget></ui>"));
    const QString customCpp = fx.root + QStringLiteral("/custompanel.cpp");
    writeUtf8(customCpp,
              QStringLiteral("#include \"custompanel.h\"\nCustomPanel::CustomPanel() : ui(new Ui::CustomPanel)\n{\n    ui->setupUi(this);\n}\n"));

    ProjectIndex index;
    QVERIFY(index.build(customCpp, {}, {}));
    QVERIFY(index.uiForFile(customCpp) == nullptr);
    QVERIFY(index.uiCandidatesForFile(customCpp).size() >= 2);

    ContextBundle bundle = index.buildContext(customCpp, 4, QStringLiteral("ui->"), true, 0, 0, 60000, 12, 6000);
    ValidationInput vi;
    vi.index = &index;
    vi.currentFilePath = customCpp;
    vi.allowedFiles = bundle.attachedFiles;
    vi.shownRanges = bundle.shownRanges;
    vi.freshContents.insert(ProjectIndex::pathKey(customCpp), readNormalized(customCpp));
    for (const IndexedFile &f : index.files())
        vi.freshContents.insert(ProjectIndex::pathKey(f.absolutePath), readNormalized(f.absolutePath));
    vi.freshContents.insert(ProjectIndex::pathKey(customCpp), readNormalized(customCpp));

    EditOperation op = insertOp(customCpp, 4, QStringLiteral("    ui->alphaEdit->clear();"), true);
    const ValidationResult vr = validateEditOperations({op}, vi);
    QVERIFY(!vr.ok);
    QVERIFY(vr.needContext);
}

void ProjectEditTests::insertReplaceDeleteAndExpectedSafety()
{
    Fixture fx;
    QVERIFY(fx.build());
    ProjectIndex index;
    QVERIFY(index.build(fx.mainCpp, {}, {}));
    const ContextBundle bundle = fx.bundleFor(index);
    const ValidationInput vi = fx.validationInput(index, bundle);

    const int connectLine = lineOf(fx.mainCppText, QStringLiteral("connect(ui->linkbt"));
    const int textLine = lineOf(fx.mainCppText, QStringLiteral("QString s = ui->portle->text();"));
    const QString textLineContent = lineAt(fx.mainCppText, textLine);

    // 1. Verified insert before line.
    EditOperation ins = insertOp(QStringLiteral("mainwindow.cpp"),
                                 connectLine,
                                 QStringLiteral("    QString portText = ui->portle->text();"));
    ValidationResult r = validateEditOperations({ins}, vi);
    QVERIFY2(r.ok, qPrintable(r.error + r.missing.join(QStringLiteral("|"))));
    const QString key = ProjectIndex::pathKey(fx.mainCpp);
    const QString projectedIns = r.projectedContents.value(key);
    QVERIFY(projectedIns.contains(QStringLiteral("QString portText = ui->portle->text();\n    connect(ui->linkbt")));

    // 2. Nonexistent ui-> component is refused as missing/unverified context.
    EditOperation badUi = insertOp(QStringLiteral("mainwindow.cpp"),
                                   connectLine,
                                   QStringLiteral("    ui->inventedBox->clear();"));
    r = validateEditOperations({badUi}, vi);
    QVERIFY(!r.ok);
    QVERIFY(r.needContext);

    // 3. Nonexistent local header is refused.
    EditOperation badHeader = insertOp(QStringLiteral("mainwindow.cpp"),
                                       1,
                                       QStringLiteral("#include \"nonexistent_local_header.h\""));
    r = validateEditOperations({badHeader}, vi);
    QVERIFY(!r.ok);

    // 4. Exact replace and delete with expected text.
    r = validateEditOperations(
        {replaceOp(QStringLiteral("mainwindow.cpp"), textLine, textLine, textLineContent,
                   QStringLiteral("    const QString s = ui->portle->text().trimmed();"))},
        vi);
    QVERIFY2(r.ok, qPrintable(r.error + r.missing.join(QStringLiteral("|"))));
    QVERIFY(r.projectedContents.value(key).contains(QStringLiteral("const QString s = ui->portle->text().trimmed();")));

    r = validateEditOperations({deleteOp(QStringLiteral("mainwindow.cpp"), textLine, textLineContent)}, vi);
    QVERIFY2(r.ok, qPrintable(r.error + r.missing.join(QStringLiteral("|"))));
    QVERIFY(!r.projectedContents.value(key).contains(QStringLiteral("QString s = ui->portle->text();")));

    // 5. Blind delete/replace without expected is rejected (not even need_context).
    r = validateEditOperations({deleteOp(QStringLiteral("mainwindow.cpp"), textLine, QString())}, vi);
    QVERIFY(!r.ok);
    QVERIFY(!r.needContext);

    // 6. Non-matching expected with no unique match is never applied.
    r = validateEditOperations(
        {replaceOp(QStringLiteral("mainwindow.cpp"), textLine, textLine,
                   QStringLiteral("totally different non existing line"), QStringLiteral("int x = 0;"))},
        vi);
    QVERIFY(!r.ok);
    QVERIFY(r.edits.isEmpty());

    // 7. Unique expected elsewhere safely relocates a wrong line number.
    r = validateEditOperations(
        {replaceOp(QStringLiteral("mainwindow.cpp"), textLine + 4, textLine + 4, textLineContent,
                   QStringLiteral("    const QString s = ui->portle->text().trimmed();"))},
        vi);
    QVERIFY2(r.ok, qPrintable(r.error + r.missing.join(QStringLiteral("|"))));
    QVERIFY(!r.notes.isEmpty());
    QVERIFY(r.projectedContents.value(key).contains(QStringLiteral("const QString s = ui->portle->text().trimmed();")));
}

void ProjectEditTests::visibilityAndOverlapAreEnforced()
{
    Fixture fx;
    QVERIFY(fx.build());
    // Create a long extra file to prove operations outside shown ranges are refused.
    QString longLines;
    for (int i = 1; i <= 900; ++i)
        longLines += QStringLiteral("int line_%1 = %1;\n").arg(i);
    const QString longPath = fx.root + QStringLiteral("/longfile.cpp");
    writeUtf8(longPath, longLines);

    ProjectIndex index;
    QVERIFY(index.build(fx.mainCpp, {}, {longPath}));
    const QStringList priority{longPath};
    const ContextBundle bundle = index.buildContext(fx.mainCpp, 4, QStringLiteral("longfile"), true, 0, 0,
                                                     20000, 10, 2000, priority, {});
    QVERIFY(bundle.attachedFiles.contains(ProjectIndex::pathKey(longPath)));
    QVERIFY(bundle.shownRanges.value(ProjectIndex::pathKey(longPath)).size() > 0);
    const auto range = bundle.shownRanges.value(ProjectIndex::pathKey(longPath)).first();

    ValidationInput vi;
    vi.index = &index;
    vi.currentFilePath = fx.mainCpp;
    vi.allowedFiles = bundle.attachedFiles;
    vi.shownRanges = bundle.shownRanges;
    vi.freshContents = fx.freshMap(index);
    vi.freshContents.insert(ProjectIndex::pathKey(longPath), longLines);
    vi.strictSymbols = true;

    // Line 700 is outside the 2000-char excerpt.
    auto inShown = [](const QVector<QPair<int, int>> &ranges, int line) {
        for (const auto &r : ranges) {
            if (line >= r.first && line <= r.second)
                return true;
        }
        return false;
    };
    if (!inShown(bundle.shownRanges.value(ProjectIndex::pathKey(longPath)), 700)) {
        ValidationResult vr = validateEditOperations(
            {replaceOp(longPath, 700, 700, QStringLiteral("int line_700 = 700;"), QStringLiteral("int line_700 = 0;"))},
            vi);
        QVERIFY(!vr.ok);
        QVERIFY(vr.needContext);
    }

    // Overlapping operations on current file are rejected atomically.
    const ContextBundle full = fx.bundleFor(index);
    vi.allowedFiles = full.attachedFiles;
    vi.shownRanges = full.shownRanges;
    const int l1 = lineOf(fx.mainCppText, QStringLiteral("connect(ui->linkbt"));
    const QString a = lineAt(fx.mainCppText, l1);
    const QString b = lineAt(fx.mainCppText, l1 + 1);
    EditOperation opA = replaceOp(QStringLiteral("mainwindow.cpp"), l1, l1 + 1, a + QLatin1Char('\n') + b,
                                  QStringLiteral("    // replaced block"));
    EditOperation opB = deleteOp(QStringLiteral("mainwindow.cpp"), l1 + 1, b);
    const ValidationResult overlap = validateEditOperations({opA, opB}, vi);
    QVERIFY(!overlap.ok);
    QVERIFY(!overlap.needContext);
}

void ProjectEditTests::crossFileReferenceConsistency()
{
    Fixture fx;
    QVERIFY(fx.build());
    ProjectIndex index;
    QVERIFY(index.build(fx.mainCpp, {}, {}));
    const ContextBundle bundle = fx.bundleFor(index);
    const ValidationInput vi = fx.validationInput(index, bundle);

    // Slot rename in header + .cpp without updating connect() must be blocked with reference locations.
    const int declLine = lineOf(fx.mainHText, QStringLiteral("void onOldSlot();"));
    const int defLine = lineOf(fx.mainCppText, QStringLiteral("void MainWindow::onOldSlot()"));
    QVector<EditOperation> partial = {
        replaceOp(QStringLiteral("mainwindow.h"), declLine, declLine,
                  lineAt(fx.mainHText, declLine), QStringLiteral("    void onRenamedSlot();")),
        replaceOp(QStringLiteral("mainwindow.cpp"), defLine, defLine,
                  lineAt(fx.mainCppText, defLine), QStringLiteral("void MainWindow::onRenamedSlot()"))
    };
    ValidationResult r = validateEditOperations(partial, vi);
    QVERIFY(!r.ok);
    QVERIFY(r.needContext);
    QVERIFY(!r.missing.join(QStringLiteral(" ")).isEmpty());

    // Adding the connect() update in the same batch makes it consistent and valid.
    QVector<EditOperation> complete = partial;
    const int oldConnectLine = lineOf(fx.mainCppText, QStringLiteral("&MainWindow::onOldSlot"));
    complete.append(replaceOp(
        QStringLiteral("mainwindow.cpp"),
        oldConnectLine,
        oldConnectLine,
        lineAt(fx.mainCppText, oldConnectLine),
        QStringLiteral("    connect(ui->linkbt, &QPushButton::clicked, this, &MainWindow::onRenamedSlot);")));
    r = validateEditOperations(complete, vi);
    QVERIFY2(r.ok, qPrintable(r.error + r.missing.join(QStringLiteral("|"))));
    QVERIFY(r.previewText.contains(QStringLiteral("onRenamedSlot")));

    // .ui rename without updating ui->portle references is blocked with exact reference locations.
    const int widgetLine = lineOf(fx.mainUiText, QStringLiteral("name=\"portle\""));
    QVector<EditOperation> uiOnly = {
        replaceOp(QStringLiteral("forms/mainwindow.ui"), widgetLine, widgetLine,
                  lineAt(fx.mainUiText, widgetLine),
                  QStringLiteral("   <item><widget class=\"QLineEdit\" name=\"portLineEditNew\"/></item>"))
    };
    // Widget line in fixture has indentation before <item>, so use exact line text:
    uiOnly[0].expected = lineAt(fx.mainUiText, widgetLine);
    r = validateEditOperations(uiOnly, vi);
    QVERIFY(!r.ok);
    QVERIFY(r.needContext);
    QVERIFY(r.missing.join(QStringLiteral(" ")).contains(QStringLiteral("ui->")));

    // Synchronising the .cpp reference in the same batch succeeds.
    QVector<EditOperation> uiSync = uiOnly;
    const int useLine = lineOf(fx.mainCppText, QStringLiteral("ui->portle->text()"));
    uiSync.append(replaceOp(QStringLiteral("mainwindow.cpp"), useLine, useLine,
                            lineAt(fx.mainCppText, useLine),
                            QStringLiteral("    QString s = ui->portLineEditNew->text();")));
    r = validateEditOperations(uiSync, vi);
    QVERIFY2(r.ok, qPrintable(r.error + r.missing.join(QStringLiteral("|"))));

    // An unindexed/unknown target file is refused and never modified.
    r = validateEditOperations(
        {replaceOp(QStringLiteral("not_in_project.cpp"), 1, 1, QStringLiteral("x"), QStringLiteral("y"))},
        vi);
    QVERIFY(!r.ok);
}

void ProjectEditTests::modelReplyParsingNeverLeaksBrokenJson()
{
    ModelReply raw = parseModelReply(QStringLiteral("if (ok) {\n    doIt();\n}"), true);
    QCOMPARE(raw.kind, ModelReplyKind::RawInline);

    const QString needJson = QStringLiteral(
        "```json\n{\"status\":\"need_context\",\"missing\":[\"forms/x.ui\"],\"question\":\"哪个 ui？\"}\n```");
    ModelReply need = parseModelReply(needJson, true);
    QCOMPARE(need.kind, ModelReplyKind::NeedContext);
    QCOMPARE(need.missing.size(), 1);
    QCOMPARE(need.question, QStringLiteral("哪个 ui？"));

    ModelReply truncated = parseModelReply(
        QStringLiteral("{\"status\":\"ok\",\"operations\":[{\"op\":\"delete\",\"file\":\"a.cpp\",\"line\":3"),
        true);
    QCOMPARE(truncated.kind, ModelReplyKind::Invalid);

    const QString opsJson = QStringLiteral(
        "{\"status\":\"ok\",\"operations\":["
        "{\"op\":\"insert\",\"file\":\"a.cpp\",\"line\":4,\"position\":\"after\",\"text\":\"x();\"},"
        "{\"op\":\"replace\",\"file\":\"a.cpp\",\"line\":6,\"endLine\":7,\"oldText\":\"o1\\no2\",\"newText\":\"n1\"}"
        "]}");
    ModelReply ready = parseModelReply(opsJson, false);
    QCOMPARE(ready.kind, ModelReplyKind::Ready);
    QCOMPARE(ready.operations.size(), 2);
    QCOMPARE(ready.operations.at(0).kind, EditOpKind::Insert);
    QVERIFY(ready.operations.at(0).insertAfter);
    QCOMPARE(ready.operations.at(1).endLine, 7);
    QCOMPARE(ready.operations.at(1).expected, QStringLiteral("o1\no2"));
}

void ProjectEditTests::providerLegacyMigrationPreservesExistingConfig()
{
    QVariantMap legacy;
    legacy.insert(QStringLiteral("suggestedName"), QStringLiteral("maas-api.antdigital.com"));
    legacy.insert(QStringLiteral("apiStyle"), QStringLiteral("Chat Completions"));
    legacy.insert(QStringLiteral("baseUrl"), QStringLiteral("https://maas-api.antdigital.com/v1"));
    legacy.insert(QStringLiteral("apiKey"), QStringLiteral("sk-secret-legacy-123456"));
    legacy.insert(QStringLiteral("model"), QStringLiteral("deepseek-v4.1-flash-1214"));
    legacy.insert(QStringLiteral("extraHeadersJson"), QStringLiteral("{\"X-Tenant\":\"team-a\"}"));
    legacy.insert(QStringLiteral("thinkingMode"), 1);
    legacy.insert(QStringLiteral("reasoningEffort"), 1);

    ProviderProfilesStore store;
    QVERIFY(store.migrateAndLoad(QByteArray(), legacy));
    QCOMPARE(store.profiles().size(), 1);
    QCOMPARE(store.gridColumnCount(), 3); // initial 3x3 = 9 grid

    // First supplier sits at bottom-left slot 0 = grid (row 2, col 0).
    QCOMPARE(store.indexAtSlot(0), 0);
    int r = -1, c = -1;
    ProviderProfilesStore::slotToGridPos(0, &r, &c);
    QCOMPARE(r, 2);
    QCOMPARE(c, 0);
    QCOMPARE(ProviderProfilesStore::slotAtGridPos(2, 0), 0);

    // Existing config is active after migration, and Key was imported verbatim.
    const ProviderProfile p0 = store.profiles().at(0);
    QVERIFY(store.activeIndex() == 0);
    QCOMPARE(store.activeId(), p0.id);
    QCOMPARE(p0.name, QStringLiteral("maas-api.antdigital.com"));
    QCOMPARE(p0.apiStyle, 0);
    QCOMPARE(p0.baseUrl, QStringLiteral("https://maas-api.antdigital.com/v1"));
    QCOMPARE(p0.apiKey, QStringLiteral("sk-secret-legacy-123456"));
    QCOMPARE(p0.model, QStringLiteral("deepseek-v4.1-flash-1214"));
    QCOMPARE(p0.extraHeadersJson, QStringLiteral("{\"X-Tenant\":\"team-a\"}"));
    QCOMPARE(p0.reasoningEffort, 1);

    // Simulate restart: round-trip through persisted JSON restores active id & key.
    ProviderProfilesStore restored;
    QVERIFY(restored.migrateAndLoad(store.toJson(), legacy));
    QCOMPARE(restored.profiles().size(), 1);
    QCOMPARE(restored.activeId(), p0.id);
    QCOMPARE(restored.profiles().at(0), p0);

    // After user deletes the migrated supplier, restarting must NOT re-import INI legacy.
    QVERIFY(restored.removeProfileByIndex(0));
    QCOMPARE(restored.profiles().size(), 0);
    QCOMPARE(restored.activeId(), QString());
    ProviderProfilesStore afterDeleteRestart;
    QVERIFY(afterDeleteRestart.migrateAndLoad(restored.toJson(), legacy));
    QCOMPARE(afterDeleteRestart.profiles().size(), 0);
    QVERIFY(afterDeleteRestart.indexAtSlot(0) == -1); // "+" is now at slot 0 again

    // INI helper mapping handles integer and string ApiStyle values.
    const QVariantMap mapped = readLegacyFieldsFromIniKeys([](const QString &key) -> QVariant {
        if (key.endsWith(QStringLiteral("ApiStyle")))
            return 1;
        if (key.endsWith(QStringLiteral("BaseUrl")))
            return QStringLiteral("https://api.deepseek.com/v1");
        return QVariant();
    });
    QCOMPARE(mapped.value(QStringLiteral("apiStyle")).toInt(), 1);
    QCOMPARE(mapped.value(QStringLiteral("suggestedName")).toString(), QStringLiteral("api.deepseek.com"));
}

void ProjectEditTests::providerBottomLeftPlacementAndPlusShift()
{
    // Coordinate math: column-major, bottom-to-top, left-to-right, 3 rows.
    QCOMPARE(ProviderProfilesStore::slotAtGridPos(2, 0), 0); // bottom-left
    QCOMPARE(ProviderProfilesStore::slotAtGridPos(1, 0), 1);
    QCOMPARE(ProviderProfilesStore::slotAtGridPos(0, 0), 2); // top-left
    QCOMPARE(ProviderProfilesStore::slotAtGridPos(2, 1), 3); // bottom of 2nd col
    QCOMPARE(ProviderProfilesStore::slotAtGridPos(0, 2), 8); // top-right of 3x3

    ProviderProfilesStore store;
    QVERIFY(store.migrateAndLoad(QByteArray(), QVariantMap()));
    QCOMPARE(store.slotForId(store.activeId()), 0);
    QCOMPARE(store.firstFreeSlot(), 1); // "+" sits directly above first tile

    ProviderProfile p2;
    p2.name = QStringLiteral("DeepSeek");
    p2.baseUrl = QStringLiteral("https://api.deepseek.com/v1/");
    p2.apiKey = QStringLiteral("sk-ds");
    p2.model = QStringLiteral("deepseek-chat");
    QVERIFY(!store.upsertProfile(p2).isEmpty());
    QCOMPARE(store.profiles().size(), 2);
    QCOMPARE(store.firstFreeSlot(), 2); // "+" shifted to slot 2 (top-left)
    const int dsSlot = store.slotForId(store.profiles().at(1).id);
    QCOMPARE(dsSlot, 1);
    QCOMPARE(store.profiles().at(1).baseUrl, QStringLiteral("https://api.deepseek.com/v1")); // trailing slash trimmed

    // "+" advances sequentially through slots 0..8 as tiles fill the 3x3 grid.
    for (int i = 3; i <= 9; ++i) {
        QCOMPARE(store.firstFreeSlot(), i - 1);
        ProviderProfile p;
        p.name = QStringLiteral("Provider%1").arg(i);
        p.baseUrl = QStringLiteral("http://192.168.1.%1:8000/v1").arg(i);
        p.model = QStringLiteral("model-%1").arg(i);
        QVERIFY(!store.upsertProfile(p).isEmpty());
    }
    QCOMPARE(store.profiles().size(), 9);
    QCOMPARE(store.firstFreeSlot(), 9); // 3x3 full, "+" moved to 10th cell
    QCOMPARE(store.gridColumnCount(), 4); // grid expanded to 4 columns (12 cells)
}

void ProjectEditTests::providerNineGridExpansionKeepsExistingSlotsFixed()
{
    ProviderProfilesStore store;
    QVERIFY(store.migrateAndLoad(QByteArray(), QVariantMap()));

    QList<QString> idsBySlot;
    idsBySlot.append(store.activeId()); // slot 0 is occupied by migrated default profile
    for (int i = 0; i < 10; ++i) {
        ProviderProfile p;
        p.name = QStringLiteral("P%1").arg(i);
        p.baseUrl = QStringLiteral("https://p%1.example.com/v1").arg(i);
        p.model = QStringLiteral("m%1").arg(i);
        const QString savedId = store.upsertProfile(p, store.firstFreeSlot());
        QVERIFY(!savedId.isEmpty());
        idsBySlot.append(savedId);
    }
    // Migrated + 10 new = 11 providers occupying slots 0..10 -> 4 columns (12 cells).
    QCOMPARE(store.profiles().size(), 11);
    QCOMPARE(store.gridColumnCount(), 4);
    for (int s = 0; s < 11; ++s)
        QCOMPARE(store.idAtSlot(s), idsBySlot.at(s));
    int r = -1, c = -1;
    ProviderProfilesStore::slotToGridPos(9, &r, &c);
    QCOMPARE(r, 2);
    QCOMPARE(c, 3); // 10th cell is bottom of 4th column (expansion cell)

    // Deleting a middle provider leaves neighbours in place; "+" jumps to freed smallest slot.
    const QString idSlot2 = idsBySlot.at(2);
    const QString idSlot5 = idsBySlot.at(5);
    const int idx5 = store.indexOfId(idSlot5);
    QVERIFY(store.removeProfileByIndex(idx5));
    QCOMPARE(store.idAtSlot(2), idSlot2);
    QCOMPARE(store.idAtSlot(5), QString());
    QCOMPARE(store.firstFreeSlot(), 5);
    QCOMPARE(store.idAtSlot(6), idsBySlot.at(6)); // nothing shifted left!

    // Adding a new provider fills the freed slot 5; "+" is next smallest free slot (11).
    ProviderProfile extra;
    extra.name = QStringLiteral("NewInGap");
    extra.baseUrl = QStringLiteral("https://gap.example.com/v1");
    extra.model = QStringLiteral("m-gap");
    const QString extraId = store.upsertProfile(extra, store.firstFreeSlot());
    QVERIFY(!extraId.isEmpty());
    QCOMPARE(store.idAtSlot(5), extraId);
    QCOMPARE(store.firstFreeSlot(), 11);
}

void ProjectEditTests::providerIndependentEditDeleteAndRoundTrip()
{
    ProviderProfilesStore store;
    QVariantMap legacy;
    legacy.insert(QStringLiteral("suggestedName"), QStringLiteral("Primary"));
    legacy.insert(QStringLiteral("baseUrl"), QStringLiteral("https://primary.example.com/v1"));
    legacy.insert(QStringLiteral("apiKey"), QStringLiteral("key-primary"));
    legacy.insert(QStringLiteral("model"), QStringLiteral("model-primary"));
    QVERIFY(store.migrateAndLoad(QByteArray(), legacy));
    const ProviderProfile originalFirst = store.profiles().at(0);

    ProviderProfile second;
    second.name = QStringLiteral("Backup");
    second.baseUrl = QStringLiteral("https://backup.example.com/v1");
    second.apiKey = QStringLiteral("key-backup");
    second.model = QStringLiteral("model-backup");
    second.apiStyle = 1; // Responses
    second.thinkingMode = 0;
    second.reasoningEffort = 2;
    QVERIFY(!store.upsertProfile(second).isEmpty());

    // Adding a second profile never mutates the first profile.
    QCOMPARE(store.profiles().at(0), originalFirst);
    const QString secondId = store.profiles().at(1).id;
    QVERIFY(secondId != originalFirst.id);

    // Selecting a tile only changes selection candidate, not activeId, until applied.
    // Store models activeId explicitly (mirrors "已选中" vs "当前生效").
    QCOMPARE(store.activeId(), originalFirst.id);
    store.setActiveId(secondId);
    QCOMPARE(store.activeId(), secondId);
    QCOMPARE(store.profileById(secondId)->apiKey, QStringLiteral("key-backup"));
    QCOMPARE(store.profileById(originalFirst.id)->apiKey, QStringLiteral("key-primary"));

    // Editing preserves slot position and updates only edited fields.
    ProviderProfile edited = *store.profileById(secondId);
    edited.name = QStringLiteral("Backup-Edited");
    edited.apiKey = QStringLiteral("key-backup-rotated");
    const int slotBefore = store.slotForId(secondId);
    QVERIFY(!store.upsertProfile(edited).isEmpty());
    QCOMPARE(store.slotForId(secondId), slotBefore);
    QCOMPARE(store.profileById(secondId)->name, QStringLiteral("Backup-Edited"));
    QCOMPARE(store.profileById(secondId)->apiKey, QStringLiteral("key-backup-rotated"));
    // Unchanged profile 0 still intact.
    QCOMPARE(store.profiles().at(0), originalFirst);

    // Round-trip JSON persistence keeps profiles, slots and activeId.
    ProviderProfilesStore reloaded;
    QVERIFY(reloaded.migrateAndLoad(store.toJson(), QVariantMap()));
    QCOMPARE(reloaded.profiles().size(), 2);
    QCOMPARE(reloaded.activeId(), secondId);
    QCOMPARE(reloaded.profiles().at(0), originalFirst);
    QCOMPARE(reloaded.profileById(secondId)->apiKey, QStringLiteral("key-backup-rotated"));

    // Deleting the currently active profile clears activeId without touching the other.
    const int secondIndex = reloaded.indexOfId(secondId);
    ProviderProfile removed;
    QVERIFY(reloaded.removeProfileByIndex(secondIndex, &removed));
    QCOMPARE(removed.id, secondId);
    QCOMPARE(reloaded.activeId(), QString());
    QCOMPARE(reloaded.profiles().size(), 1);
    QCOMPARE(reloaded.profiles().at(0), originalFirst);
}

void ProjectEditTests::providerValidationAndSelectionParsing()
{
    ProviderProfilesStore store;
    ProviderProfile bad;
    bad.name = QStringLiteral("   ");
    bad.baseUrl = QStringLiteral("not-a-url");
    bad.model = QString();
    bad.extraHeadersJson = QStringLiteral("{broken");
    QVERIFY(store.upsertProfile(bad).isEmpty());
    QVERIFY(bad.missingRequiredFields().size() >= 3);
    QCOMPARE(store.profiles().size(), 0);

    // Boundary checks for slot mapping.
    QCOMPARE(ProviderProfilesStore::slotAtGridPos(-1, 0), -1);
    QCOMPARE(ProviderProfilesStore::slotAtGridPos(3, 0), -1);
    QVERIFY(store.slotAtGridPos(2, 0) == 0);
    QVERIFY(store.indexAtSlot(-1) == -1);
    QVERIFY(store.indexAtSlot(999) == -1);
}

QTEST_APPLESS_MAIN(ProjectEditTests)

#include "project_edit_tests.moc"
