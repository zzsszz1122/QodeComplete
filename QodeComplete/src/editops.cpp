// Copyright (C) 2026 QodeComplete contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "editops.h"

#include "projectindex.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QRegularExpressionMatchIterator>

#include <algorithm>
#include <memory>

namespace QodeComplete {

namespace {

bool isCppFileSuffix(const QString &suffix)
{
    static const QSet<QString> s = {QStringLiteral("c"),   QStringLiteral("cc"),
                                    QStringLiteral("cpp"), QStringLiteral("cxx"),
                                    QStringLiteral("h"),   QStringLiteral("hh"),
                                    QStringLiteral("hpp"), QStringLiteral("hxx")};
    return s.contains(suffix);
}

QString normalizeLf(QString s)
{
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    s.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return s;
}

QString withNewlines(QString text, bool crlfFile)
{
    text = normalizeLf(text);
    if (crlfFile)
        text.replace(QLatin1Char('\n'), QStringLiteral("\r\n"));
    return text;
}

bool extractJsonObject(const QString &raw, QJsonObject *obj)
{
    QString s = raw.trimmed();
    // Strip a single enclosing markdown code fence if present.
    static const QRegularExpression fence(
        QStringLiteral("^```[A-Za-z0-9_+-]*\\s*\\n([\\s\\S]*?)\\n?```\\s*$"));
    const QRegularExpressionMatch fm = fence.match(s);
    if (fm.hasMatch())
        s = fm.captured(1).trimmed();

    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(s.toUtf8(), &err);
    if (!doc.isObject()) {
        const int first = s.indexOf(QLatin1Char('{'));
        const int last = s.lastIndexOf(QLatin1Char('}'));
        if (first >= 0 && last > first)
            doc = QJsonDocument::fromJson(s.mid(first, last - first + 1).toUtf8(), &err);
    }
    if (!doc.isObject())
        return false;
    *obj = doc.object();
    return true;
}

QString stripLineNumberPrefixes(const QString &block)
{
    static const QRegularExpression prefix(QStringLiteral("^\\s*\\d+\\|\\s?"));
    const QStringList lines = normalizeLf(block).split(QLatin1Char('\n'));
    QStringList cleaned;
    for (const QString &line : lines)
        cleaned.append(QString(line).remove(prefix));
    return cleaned.join(QLatin1Char('\n'));
}

struct Row
{
    int start = 0;
    int contentEnd = 0;
    int nextStart = 0;
};

class LineTable
{
public:
    explicit LineTable(const QString &content)
    {
        const int size = content.size();
        int pos = 0;
        while (true) {
            const int nl = content.indexOf(QLatin1Char('\n'), pos);
            if (nl < 0) {
                m_rows.append({pos, size, size});
                break;
            }
            int contentEnd = nl;
            if (contentEnd > pos && content.at(contentEnd - 1) == QLatin1Char('\r'))
                --contentEnd;
            m_rows.append({pos, contentEnd, nl + 1});
            pos = nl + 1;
        }
    }

    int count() const { return m_rows.size(); }
    const Row &row(int line1) const { return m_rows.at(line1 - 1); }

    QString blockLines(const QString &content, int from1, int to1) const
    {
        QStringList parts;
        for (int l = from1; l <= to1; ++l) {
            const Row &r = row(l);
            parts.append(content.mid(r.start, r.contentEnd - r.start));
        }
        return parts.join(QLatin1Char('\n'));
    }

private:
    QVector<Row> m_rows;
};

QVector<int> findMatchingBlockStarts(const LineTable &table,
                                     const QString &content,
                                     int spanLines,
                                     const QString &expectedNorm)
{
    QVector<int> starts;
    const int lastStart = table.count() - spanLines + 1;
    for (int l = 1; l <= lastStart; ++l) {
        if (table.blockLines(content, l, l + spanLines - 1) == expectedNorm)
            starts.append(l);
    }
    return starts;
}

bool rangeInShown(const QVector<QPair<int, int>> &ranges, int from1, int to1)
{
    for (const auto &r : ranges) {
        if (from1 >= r.first && to1 <= r.second)
            return true;
    }
    return false;
}

QString rangesDescription(const QVector<QPair<int, int>> &ranges)
{
    QStringList parts;
    for (const auto &r : ranges)
        parts.append(QStringLiteral("%1-%2").arg(r.first).arg(r.second));
    return parts.join(QStringLiteral(", "));
}

QString formatReferenceLine(const QString &rel, int lineNo, const QString &line)
{
    QString t = line.trimmed();
    if (t.size() > 140)
        t = t.left(137) + QStringLiteral("...");
    return QStringLiteral("%1:%2: %3").arg(rel).arg(lineNo).arg(t);
}

QStringList findRemainingReferences(const QVector<IndexedFile> &files,
                                    const QHash<QString, QString> &projectedByKey,
                                    const QString &pattern)
{
    QStringList hits;
    const QRegularExpression re(pattern);
    for (const IndexedFile &f : files) {
        const QString content = projectedByKey.value(ProjectIndex::pathKey(f.absolutePath), f.content);
        if (content.isEmpty())
            continue;
        const QStringList lines = content.split(QLatin1Char('\n'));
        for (int i = 0; i < lines.size(); ++i) {
            if (re.match(lines.at(i)).hasMatch()) {
                hits.append(formatReferenceLine(f.relativePath, i + 1, lines.at(i)));
                if (hits.size() >= 15)
                    return hits;
            }
        }
    }
    return hits;
}

QString previewDiffLines(const QString &block, QChar prefix, int maxLines = 25)
{
    if (block.isEmpty())
        return {};
    const QStringList lines = normalizeLf(block).split(QLatin1Char('\n'));
    QStringList out;
    for (int i = 0; i < lines.size() && i < maxLines; ++i)
        out.append(QString(prefix + QLatin1Char(' ') + lines.at(i)));
    if (lines.size() > maxLines)
        out.append(QString(prefix + QStringLiteral(" ... (其余 %1 行省略预览，但仍会完整应用)").arg(lines.size() - maxLines)));
    return out.join(QLatin1Char('\n'));
}

} // namespace

ModelReply parseModelReply(const QString &raw, bool allowRawInline)
{
    ModelReply reply;
    QJsonObject obj;
    const bool parsed = extractJsonObject(raw, &obj);

    static const QRegularExpression statusNeedRe(
        QStringLiteral("\"status\"\\s*:\\s*\"need_context\""));
    static const QRegularExpression opsFieldRe(QStringLiteral("\"operations\"\\s*:"));

    if (parsed && (obj.contains("operations")
                   || obj.value(QStringLiteral("status")).toString() == QLatin1String("need_context"))) {
        const QString status = obj.value(QStringLiteral("status")).toString().trimmed().toLower();
        if (status == QLatin1String("need_context")) {
            reply.kind = ModelReplyKind::NeedContext;
            const QJsonValue missingVal = obj.value(QStringLiteral("missing"));
            if (missingVal.isArray()) {
                for (const QJsonValue &v : missingVal.toArray()) {
                    if (v.isString())
                        reply.missing.append(v.toString());
                }
            } else if (missingVal.isString()) {
                reply.missing.append(missingVal.toString());
            }
            reply.question = obj.value(QStringLiteral("question")).toString();
            if (reply.missing.isEmpty() && reply.question.isEmpty())
                reply.missing.append(QStringLiteral("模型判断跨文件上下文不足，但未列出具体项；请确认要引用的文件或组件名称。"));
            return reply;
        }

        reply.kind = ModelReplyKind::Invalid;
        const QJsonValue opsVal = obj.value(QStringLiteral("operations"));
        if (!opsVal.isArray()) {
            reply.error = QStringLiteral("编辑响应中的 operations 不是数组，未执行任何修改。");
            return reply;
        }
        const QJsonArray arr = opsVal.toArray();
        if (arr.isEmpty()) {
            reply.error = QStringLiteral("模型返回了空的 operations，没有可应用的修改。");
            return reply;
        }

        for (const QJsonValue &itemVal : arr) {
            if (!itemVal.isObject()) {
                reply.error = QStringLiteral("operations 包含非对象条目，未执行任何修改。");
                reply.operations.clear();
                return reply;
            }
            const QJsonObject o = itemVal.toObject();
            const QString opName = o.value(QStringLiteral("op"))
                                       .toString(o.value(QStringLiteral("type"))
                                                     .toString(o.value(QStringLiteral("action")).toString()))
                                       .trimmed()
                                       .toLower();
            EditOperation op;
            if (opName == QLatin1String("insert") || opName == QLatin1String("add"))
                op.kind = EditOpKind::Insert;
            else if (opName == QLatin1String("delete") || opName == QLatin1String("remove"))
                op.kind = EditOpKind::Delete;
            else if (opName == QLatin1String("replace") || opName == QLatin1String("update")
                     || opName == QLatin1String("modify"))
                op.kind = EditOpKind::Replace;
            else {
                reply.error = QStringLiteral("未知操作类型 \"%1\"，仅支持 insert / delete / replace。").arg(opName);
                reply.operations.clear();
                return reply;
            }

            op.fileRef = o.value(QStringLiteral("file"))
                             .toString(o.value(QStringLiteral("filePath"))
                                           .toString(o.value(QStringLiteral("path")).toString()))
                             .trimmed();
            const QJsonValue lineVal = o.contains(QStringLiteral("line"))
                                           ? o.value(QStringLiteral("line"))
                                           : o.value(QStringLiteral("startLine"));
            if (lineVal.isDouble())
                op.line = lineVal.toInt();
            else
                op.line = lineVal.toString().toInt();
            const QJsonValue endVal = o.value(QStringLiteral("endLine"));
            if (endVal.isDouble())
                op.endLine = endVal.toInt();
            else if (endVal.isString())
                op.endLine = endVal.toString().toInt();
            else
                op.endLine = op.line;

            const QString pos = o.value(QStringLiteral("position"))
                                    .toString(o.value(QStringLiteral("anchor")).toString())
                                    .trimmed()
                                    .toLower();
            op.insertAfter = (pos == QLatin1String("after"));
            op.expected = o.contains(QStringLiteral("expected"))
                              ? o.value(QStringLiteral("expected")).toString()
                              : o.value(QStringLiteral("oldText")).toString();
            if (o.contains(QStringLiteral("text")))
                op.text = o.value(QStringLiteral("text")).toString();
            else if (o.contains(QStringLiteral("replacement")))
                op.text = o.value(QStringLiteral("replacement")).toString();
            else if (o.contains(QStringLiteral("newText")))
                op.text = o.value(QStringLiteral("newText")).toString();
            else
                op.text = o.value(QStringLiteral("code")).toString();
            op.reason = o.value(QStringLiteral("reason")).toString();

            if (op.fileRef.isEmpty()) {
                reply.error = QStringLiteral("存在缺少 file 字段的操作，未执行任何修改。");
                reply.operations.clear();
                return reply;
            }
            reply.operations.append(op);
        }
        reply.kind = ModelReplyKind::Ready;
        return reply;
    }

    // Never treat malformed or truncated JSON edit envelopes as C++ code to insert.
    const QString trimmed = raw.trimmed();
    if ((!trimmed.startsWith(QLatin1Char('{')) && !trimmed.startsWith(QStringLiteral("```json")))
        && statusNeedRe.match(raw).hasMatch()) {
        reply.kind = ModelReplyKind::Invalid;
        reply.error = QStringLiteral("模型输出的 need_context 内容格式损坏，已拒绝插入。");
        return reply;
    }
    if (statusNeedRe.match(raw).hasMatch()
        || (trimmed.startsWith(QLatin1Char('{')) && opsFieldRe.match(raw).hasMatch())) {
        reply.kind = ModelReplyKind::Invalid;
        reply.error = QStringLiteral("模型输出的 JSON 不完整或被截断（可能超出最大输出 Token）。已拒绝把残缺 JSON 当作代码插入。");
        return reply;
    }

    if (allowRawInline) {
        reply.kind = ModelReplyKind::RawInline;
        reply.rawText = raw;
        return reply;
    }

    reply.kind = ModelReplyKind::Invalid;
    reply.error = QStringLiteral("编辑模式要求返回结构化 JSON（insert/delete/replace 或 need_context），模型却返回了纯文本，已拒绝写入。");
    return reply;
}

QString applyPlannedEditsToString(const QString &original,
                                  const QVector<PlannedEdit> &fileEdits)
{
    QVector<const PlannedEdit *> ordered;
    for (const PlannedEdit &e : fileEdits)
        ordered.append(&e);
    std::sort(ordered.begin(), ordered.end(), [](const PlannedEdit *a, const PlannedEdit *b) {
        return a->startOffset > b->startOffset;
    });

    QString result = original;
    for (const PlannedEdit *e : ordered) {
        result.replace(e->startOffset, e->endOffset - e->startOffset, e->insertedText);
    }
    return result;
}

ValidationResult validateEditOperations(const QVector<EditOperation> &operations,
                                        const ValidationInput &input)
{
    ValidationResult result;
    if (!input.index) {
        result.error = QStringLiteral("内部错误：缺少项目索引。");
        return result;
    }
    if (operations.isEmpty()) {
        result.error = QStringLiteral("没有可应用的编辑操作。");
        return result;
    }
    if (operations.size() > qMax(1, input.maxOps)) {
        result.error = QStringLiteral("单次操作数 %1 超过安全上限 %2。请缩小修改范围或分批确认。")
                           .arg(operations.size())
                           .arg(input.maxOps);
        return result;
    }

    // Resolve files and prepare per-op spans.
    QVector<PlannedEdit> planned;
    QHash<QString, QString> absPathByKey;

    struct FileTable { QString content; LineTable table; explicit FileTable(const QString &c) : content(c), table(c) {} };
    QHash<QString, std::shared_ptr<FileTable>> tables;

    const auto failContext = [&](const QString &missingItem, const QString &question) {
        result.ok = false;
        result.needContext = true;
        result.missing.append(missingItem);
        result.missing.removeDuplicates();
        if (result.question.isEmpty())
            result.question = question;
    };

    for (int idx = 0; idx < operations.size(); ++idx) {
        const EditOperation &opIn = operations.at(idx);
        QString resolveErr;
        const QString fileAbs = input.index->resolveProjectFile(opIn.fileRef, input.currentFilePath, &resolveErr);
        if (fileAbs.isEmpty()) {
            failContext(resolveErr,
                        QStringLiteral("请确认要修改的文件相对路径。你可以直接输入该路径，我会读取文件后再试。"));
            return result;
        }
        const QString key = ProjectIndex::pathKey(fileAbs);
        absPathByKey.insert(key, fileAbs);
        if (!input.allowedFiles.contains(key)) {
            const QString rel = input.index->relativePath(fileAbs);
            failContext(QStringLiteral("文件 %1 的原文本次未附带在上下文中（模型只看到了符号摘要或目录名）。").arg(rel),
                        QStringLiteral("需要修改 %1。是否把该文件内容读入上下文并重新生成修改方案？").arg(rel));
            return result;
        }
        if (!input.freshContents.contains(key)) {
            failContext(QStringLiteral("无法读取目标文件当前内容：%1").arg(input.index->relativePath(fileAbs)),
                        QStringLiteral("请确认该文件仍然存在且可读取。"));
            return result;
        }
        if (!tables.contains(key))
            tables.insert(key, std::make_shared<FileTable>(input.freshContents.value(key)));
        const FileTable &ft = *tables.value(key);
        const QString &content = ft.content;
        const LineTable &table = ft.table;
        const int totalLines = table.count();
        const bool crlf = content.contains(QStringLiteral("\r\n"));
        const QString rel = input.index->relativePath(fileAbs);

        EditOperation op = opIn;
        op.fileRef = rel;
        if (op.endLine <= 0)
            op.endLine = op.line;

        // Line visibility & bounds checks.
        const QVector<QPair<int, int>> shown = input.shownRanges.value(key);
        int line = op.line;
        int endLine = op.endLine;

        if (op.kind == EditOpKind::Insert) {
            const bool appendAtEof = (!op.insertAfter && line == totalLines + 1 && totalLines >= 1
                                      && rangeInShown(shown, totalLines, totalLines));
            const int anchorLine = appendAtEof ? totalLines : line;
            if (anchorLine < 1 || anchorLine > totalLines) {
                failContext(QStringLiteral("%1 的插入行号 %2 超出文件行数范围（1-%3）。").arg(rel).arg(line).arg(totalLines),
                            QStringLiteral("请确认插入位置，或补充说明希望插入到哪个函数/语句前后。"));
                return result;
            }
            if (!rangeInShown(shown, anchorLine, anchorLine)) {
                failContext(QStringLiteral("%1 第 %2 行未在本次上下文中展示（已展示行区间：%3）。")
                                .arg(rel).arg(anchorLine).arg(rangesDescription(shown)),
                            QStringLiteral("是否读取第 %1 行附近的真实代码并重新生成插入操作？").arg(anchorLine));
                return result;
            }
        } else {
            if (line < 1 || endLine < line || endLine > totalLines) {
                failContext(QStringLiteral("%1 的行区间 %2-%3 超出文件行数（共 %4 行）。")
                                .arg(rel).arg(line).arg(endLine).arg(totalLines),
                            QStringLiteral("请确认要%1的真实行号范围。").arg(op.kind == EditOpKind::Delete ? QStringLiteral("删除") : QStringLiteral("替换")));
                return result;
            }
            if (!rangeInShown(shown, line, endLine)) {
                failContext(QStringLiteral("%1 第 %2-%3 行未在本次上下文中完整展示（已展示行区间：%4）。")
                                .arg(rel).arg(line).arg(endLine).arg(rangesDescription(shown)),
                            QStringLiteral("是否读取第 %1-%2 行原文并重新生成修改？").arg(line).arg(endLine));
                return result;
            }
        }

        PlannedEdit pe;
        pe.fileAbs = fileAbs;
        pe.op = op;

        if (op.kind == EditOpKind::Insert) {
            if (op.text.isEmpty()) {
                result.error = QStringLiteral("%1 的 insert 操作 text 为空，已拒绝。").arg(rel);
                return result;
            }
            QString insertBody = withNewlines(op.text, crlf);
            const QString nl = crlf ? QStringLiteral("\r\n") : QStringLiteral("\n");
            if (line == totalLines + 1 && !op.insertAfter) {
                pe.startOffset = content.size();
                pe.endOffset = content.size();
                if (!insertBody.endsWith(nl))
                    insertBody += nl;
            } else if (!op.insertAfter) {
                pe.startOffset = table.row(line).start;
                pe.endOffset = pe.startOffset;
                if (!insertBody.endsWith(nl))
                    insertBody += nl;
            } else {
                if (line < totalLines) {
                    pe.startOffset = table.row(line).nextStart;
                    pe.endOffset = pe.startOffset;
                    if (!insertBody.endsWith(nl))
                        insertBody += nl;
                } else {
                    pe.startOffset = content.size();
                    pe.endOffset = content.size();
                    if (!content.isEmpty() && !content.endsWith(QLatin1Char('\n')) && !insertBody.startsWith(nl))
                        insertBody = nl + insertBody;
                }
            }
            pe.insertedText = insertBody;
            pe.removedText.clear();
            pe.displayOldLines.clear();
            pe.op.text = op.text;
        } else {
            if (op.expected.isEmpty()) {
                result.error = QStringLiteral("%1 第 %2-%3 行要求%4，但 expected 原文为空。为防止盲改，已拒绝整批操作。")
                                   .arg(rel)
                                   .arg(line)
                                   .arg(endLine)
                                   .arg(op.kind == EditOpKind::Delete ? QStringLiteral("删除") : QStringLiteral("替换"));
                return result;
            }
            if (op.kind == EditOpKind::Replace && normalizeLf(op.text).trimmed().isEmpty()) {
                result.error = QStringLiteral("%1 的 replace 操作替换文本为空（若想删除请显式使用 delete 并确认），已拒绝。").arg(rel);
                return result;
            }

            QString expectedNorm = normalizeLf(op.expected);
            if (expectedNorm.endsWith(QLatin1Char('\n')))
                expectedNorm.chop(1);

            int spanCount = endLine - line + 1;
            QString actualBlock = table.blockLines(content, line, endLine);
            QVector<int> exactStarts;
            if (actualBlock != expectedNorm) {
                exactStarts = findMatchingBlockStarts(table, content, spanCount, expectedNorm);
                if (exactStarts.size() == 1) {
                    const int oldLine = line;
                    line = exactStarts.first();
                    endLine = line + spanCount - 1;
                    actualBlock = table.blockLines(content, line, endLine);
                    result.notes.append(
                        QStringLiteral("%1：模型标注行 %2 与原文不符，已按全文件唯一的 expected 原文精确匹配到行 %3（未模糊猜测）。")
                            .arg(rel).arg(oldLine).arg(line));
                } else {
                    // Fallback only for models that copied "  12| " prefixes into expected.
                    const QString strippedExpected = stripLineNumberPrefixes(expectedNorm);
                    const QVector<int> strippedHits = findMatchingBlockStarts(table, content, spanCount, strippedExpected);
                    if (strippedExpected != expectedNorm && strippedHits.size() == 1) {
                        line = strippedHits.first();
                        endLine = line + spanCount - 1;
                        actualBlock = table.blockLines(content, line, endLine);
                        result.notes.append(QStringLiteral("%1：已剥离 expected 中误复制的行号前缀并精确匹配到行 %2。").arg(rel).arg(line));
                    } else {
                        failContext(
                            QStringLiteral("%1 第 %2-%3 行的模型 expected 与当前真实代码不一致（候选匹配数 %4）。实际内容是：\n%5")
                                .arg(rel).arg(line).arg(endLine)
                                .arg(exactStarts.size())
                                .arg(actualBlock.left(1200)),
                            QStringLiteral("目标文件可能已被修改或行号判断有误。是否以当前编辑器真实代码重新生成这段修改？"));
                        return result;
                    }
                }
            }

            // Also ensure the final (possibly relocated) range is shown.
            if (!rangeInShown(shown, line, endLine)) {
                failContext(QStringLiteral("%1 精确匹配到的行 %2-%3 不在本次已展示区间内。").arg(rel).arg(line).arg(endLine),
                            QStringLiteral("是否附带该区间原文后再执行修改？"));
                return result;
            }

            if (op.kind == EditOpKind::Replace) {
                pe.startOffset = table.row(line).start;
                pe.endOffset = table.row(endLine).contentEnd;
                QString newBody = normalizeLf(op.text);
                while (newBody.endsWith(QLatin1Char('\n')))
                    newBody.chop(1);
                pe.insertedText = withNewlines(newBody, crlf);
            } else {
                // Delete complete lines including the appropriate line break.
                int s = table.row(line).start;
                int e = 0;
                if (endLine < totalLines) {
                    e = table.row(endLine).nextStart;
                } else if (line == totalLines && table.row(line).start == content.size()
                           && totalLines > 1 && content.endsWith(QLatin1Char('\n'))) {
                    s = table.row(totalLines - 1).contentEnd;
                    e = content.size();
                } else {
                    e = table.row(endLine).contentEnd;
                    if (line > 1)
                        s = table.row(line - 1).contentEnd;
                }
                pe.startOffset = s;
                pe.endOffset = e;
                pe.insertedText.clear();
            }
            pe.removedText = content.mid(pe.startOffset, pe.endOffset - pe.startOffset);
            pe.displayOldLines = table.blockLines(content, line, endLine);
        }
        pe.op.line = line;
        pe.op.endLine = endLine;
        planned.append(pe);
    }

    // Reject overlapping spans / ambiguous duplicate insertion points.
    for (int i = 0; i < planned.size(); ++i) {
        for (int j = i + 1; j < planned.size(); ++j) {
            const PlannedEdit &a = planned.at(i);
            const PlannedEdit &b = planned.at(j);
            if (ProjectIndex::pathKey(a.fileAbs) != ProjectIndex::pathKey(b.fileAbs))
                continue;
            const bool sameZeroPoint = a.startOffset == a.endOffset && b.startOffset == b.endOffset
                                       && a.startOffset == b.startOffset;
            const bool overlap = std::max(a.startOffset, b.startOffset) < std::min(a.endOffset, b.endOffset);
            if (sameZeroPoint || overlap) {
                result.error = QStringLiteral("同一文件 %1 中存在重叠或同点冲突的操作（行 %2 与行 %3）。已将整批操作全部拒绝。")
                                   .arg(input.index->relativePath(a.fileAbs))
                                   .arg(a.op.line)
                                   .arg(b.op.line);
                return result;
            }
        }
    }

    // Simulate projected file contents atomically.
    QHash<QString, QString> projected = input.freshContents;
    QStringList affectedKeys;
    for (const PlannedEdit &pe : planned) {
        const QString key = ProjectIndex::pathKey(pe.fileAbs);
        if (!affectedKeys.contains(key))
            affectedKeys.append(key);
    }
    for (const QString &key : affectedKeys) {
        QVector<PlannedEdit> fileEdits;
        for (const PlannedEdit &pe : planned) {
            if (ProjectIndex::pathKey(pe.fileAbs) == key)
                fileEdits.append(pe);
        }
        projected.insert(key, applyPlannedEditsToString(input.freshContents.value(key), fileEdits));
    }
    result.projectedContents = projected;

    // New-code symbol, header and ui-> verification.
    QString allNewText;
    for (const PlannedEdit &pe : planned)
        allNewText += QLatin1Char('\n') + pe.op.text;

    static const QRegularExpression uiRefRe(QStringLiteral("\\bui\\s*->\\s*([A-Za-z_]\\w*)"));
    static const QRegularExpression memberPtrRe(
        QStringLiteral("&\\s*([A-Za-z_]\\w*)\\s*::\\s*([A-Za-z_]\\w*)"));
    // Widget/layout/action names introduced in .ui files by THIS batch of operations.
    QSet<QString> batchAddedUiNames;
    static const QRegularExpression xmlNameRe(QStringLiteral("name\\s*=\\s*\"([A-Za-z_]\\w*)\""));
    for (const PlannedEdit &pe : planned) {
        const IndexedFile *fi = input.index->fileForPath(pe.fileAbs);
        if (fi && fi->suffix == QLatin1String("ui")) {
            QRegularExpressionMatchIterator nit = xmlNameRe.globalMatch(pe.op.text);
            while (nit.hasNext())
                batchAddedUiNames.insert(nit.next().captured(1));
        }
    }

    if (input.strictSymbols) {
        for (const PlannedEdit &pe : planned) {
            const IndexedFile *finfo = input.index->fileForPath(pe.fileAbs);
            const QString suffix = finfo ? finfo->suffix : QFileInfo(pe.fileAbs).suffix().toLower();
            if (!isCppFileSuffix(suffix))
                continue;

            QSet<QString> unknownUiNames;
            QRegularExpressionMatchIterator uit = uiRefRe.globalMatch(pe.op.text);
            while (uit.hasNext())
                unknownUiNames.insert(uit.next().captured(1));

            if (!unknownUiNames.isEmpty()) {
                const UiFileInfo *ui = input.index->uiForFile(pe.fileAbs);
                if (!ui) {
                    QStringList u;
                    for (const QString &n : unknownUiNames)
                        u.append(QStringLiteral("ui->") + n);
                    failContext(
                        QStringLiteral("文件 %1 中无法唯一确认对应的 .ui 文件，不能验证这些引用：%2")
                            .arg(input.index->relativePath(pe.fileAbs), u.join(QStringLiteral(", "))),
                        QStringLiteral("请确认该文件对应的 .ui 文件相对路径（例如 forms/mainwindow.ui），确认后我会重新核对组件名。"));
                    return result;
                }
                const QSet<QString> valid = ui->componentNames();
                QStringList bad;
                for (const QString &n : unknownUiNames) {
                    if (!valid.contains(n) && !batchAddedUiNames.contains(n))
                        bad.append(QStringLiteral("ui->") + n);
                }
                if (!bad.isEmpty()) {
                    QStringList allowed;
                    for (const UiComponent &c : ui->components)
                        allowed.append(c.name + QLatin1Char(':') + c.className);
                    failContext(
                        QStringLiteral("生成的代码使用了 .ui 中不存在的组件：%1。%2 的真实组件清单为：%3")
                            .arg(bad.join(QStringLiteral(", ")), ui->relativePath, allowed.join(QStringLiteral(", "))),
                        QStringLiteral("上面列出了真实组件名。请确认想使用哪一个（或确认是否需要先修改 .ui 增加组件），我再重新生成。"));
                    return result;
                }
            }

            // Verify local quoted #include dependencies introduced by the model.
            const QStringList missingHeaders = input.index->unresolvedLocalIncludes(pe.fileAbs, pe.op.text);
            if (!missingHeaders.isEmpty()) {
                failContext(
                    QStringLiteral("%1 的新代码引用了项目中不存在的本地头文件：%2")
                        .arg(input.index->relativePath(pe.fileAbs), missingHeaders.join(QStringLiteral(", "))),
                    QStringLiteral("这些头文件不在项目索引中。请确认正确头文件路径（或是否使用系统头文件 <...> 形式），不要直接猜测。"));
                return result;
            }

            // Verify connect() member pointers for project classes.
            if (pe.op.text.contains(QLatin1String("connect")) || memberPtrRe.match(pe.op.text).hasMatch()) {
                QRegularExpressionMatchIterator mit = memberPtrRe.globalMatch(pe.op.text);
                while (mit.hasNext()) {
                    const QRegularExpressionMatch m = mit.next();
                    const QString cls = m.captured(1);
                    const QString member = m.captured(2);
                    if (!input.index->isKnownProjectClass(cls))
                        continue; // Qt framework class or external class not indexed
                    if (input.index->isKnownClassMember(cls, member))
                        continue;
                    // Allow a member that this very batch declares/defines in code.
                    static const QString declPrefix =
                        QStringLiteral("(?:void|bool|int|qint64|QString|QVariant|float|double|auto)\\s+");
                    const QRegularExpression newDeclRe(
                        QStringLiteral("\\b") + declPrefix + QRegularExpression::escape(member) + QStringLiteral("\\s*\\("));
                    const bool inBatchDecl = newDeclRe.match(allNewText).hasMatch()
                                             || allNewText.contains(cls + QStringLiteral("::") + member + QLatin1Char('('));
                    if (inBatchDecl)
                        continue;

                    failContext(
                        QStringLiteral("生成的 connect/成员指针引用了项目中不存在的成员：&%1::%2。%1 现有成员签名示例：%3")
                            .arg(cls, member, input.index->classMemberSignatures(cls, 15).join(QStringLiteral(" | "))),
                        QStringLiteral("该成员未在项目声明中找到。请确认真实槽函数/信号名，或确认是否需要先用编辑功能添加该槽函数。"));
                    return result;
                }
            }
        }
    }

    // Cross-file reference consistency after deletions/renames: block if references remain dangling.
    // 1) Renamed/deleted .ui component names -> ui->oldName or <sender>oldName</sender>.
    QSet<QString> removedUiNames;
    for (const QString &key : affectedKeys) {
        const IndexedFile *byPath = input.index->fileForPath(absPathByKey.value(key));
        if (!byPath || byPath->suffix != QLatin1String("ui"))
            continue;
        QSet<QString> beforeNames;
        QSet<QString> afterNames;
        ProjectIndex::extractUiComponentNames(input.freshContents.value(key), &beforeNames);
        ProjectIndex::extractUiComponentNames(projected.value(key), &afterNames);
        for (const QString &n : beforeNames) {
            if (!afterNames.contains(n))
                removedUiNames.insert(n);
        }
    }
    QStringList danglingRefs;
    for (const QString &name : removedUiNames) {
        const QString esc = QRegularExpression::escape(name);
        danglingRefs += findRemainingReferences(
            input.index->files(), projected,
            QStringLiteral("\\bui\\s*->\\s*") + esc + QStringLiteral("(?![A-Za-z0-9_])"));
        danglingRefs += findRemainingReferences(
            input.index->files(), projected,
            QStringLiteral("<(?:sender|receiver)>") + esc + QStringLiteral("</(?:sender|receiver)>"));
    }
    danglingRefs.removeDuplicates();
    if (!danglingRefs.isEmpty()) {
        for (const QString &r : danglingRefs)
            result.missing.append(QStringLiteral("残留 UI 组件引用 ") + r);
        result.question = QStringLiteral("删除/重命名组件后仍有代码或 .ui 引用旧名称（见上方列表）。"
                                         "是否把这些引用所在文件一并读入上下文，让模型同步修改这些引用？");
        result.needContext = true;
        result.ok = false;
        return result;
    }

    // 2) Removed slot/method declarations: remaining &Class::method pointer references.
    static const QRegularExpression nameBeforeParen(QStringLiteral("([A-Za-z_]\\w*)\\s*$"));
    QSet<QString> candidateRemovedMethods;
    for (const PlannedEdit &pe : planned) {
        if (pe.op.kind == EditOpKind::Insert)
            continue;
        const QStringList oldLines = normalizeLf(pe.op.expected).split(QLatin1Char('\n'));
        for (const QString &line : oldLines) {
            const QString trimmed = line.trimmed();
            if (!trimmed.contains(QLatin1Char('(')))
                continue;
            const bool declLike = trimmed.endsWith(QLatin1Char(';')) || trimmed.endsWith(QLatin1Char('{'))
                                  || trimmed.contains(QStringLiteral("::"));
            const QString beforeParen = trimmed.section(QLatin1Char('('), 0, 0);
            if (!declLike || beforeParen.contains(QLatin1Char('=')))
                continue;
            const QRegularExpressionMatch m = nameBeforeParen.match(beforeParen);
            if (m.hasMatch()) {
                const QString name = m.captured(1);
                static const QSet<QString> ignore = {QStringLiteral("if"), QStringLiteral("for"),
                                                     QStringLiteral("while"), QStringLiteral("switch"),
                                                     QStringLiteral("return"), QStringLiteral("connect"),
                                                     QStringLiteral("emit")};
                if (!ignore.contains(name) && name.size() >= 3)
                    candidateRemovedMethods.insert(name);
            }
        }
    }
    QStringList danglingSlotRefs;
    for (const QString &method : candidateRemovedMethods) {
        // Skip methods still declared/defined in projected new text (e.g. pure signature reformat).
        if (QRegularExpression(QStringLiteral("\\b") + QRegularExpression::escape(method) + QStringLiteral("\\s*\\("))
                .match(allNewText)
                .hasMatch()) {
            continue;
        }
        const QString pattern = QStringLiteral("&\\s*([A-Za-z_]\\w*)\\s*::\\s*")
                                + QRegularExpression::escape(method) + QStringLiteral("\\b");
        const QStringList refs = findRemainingReferences(input.index->files(), projected, pattern);
        for (const QString &r : refs)
            danglingSlotRefs.append(r);
    }
    danglingSlotRefs.removeDuplicates();
    if (!danglingSlotRefs.isEmpty()) {
        for (const QString &r : danglingSlotRefs)
            result.missing.append(QStringLiteral("残留槽函数/成员引用 ") + r);
        result.question = QStringLiteral("删除/重命名函数后，以下 connect 等位置仍引用旧函数名。是否把这些引用位置加入上下文并同步修改？");
        result.needContext = true;
        result.ok = false;
        return result;
    }

    // Build human-readable preview (ascending per file for readability).
    QVector<PlannedEdit> sortedForPreview = planned;
    std::sort(sortedForPreview.begin(), sortedForPreview.end(), [](const PlannedEdit &a, const PlannedEdit &b) {
        if (a.fileAbs != b.fileAbs)
            return a.fileAbs < b.fileAbs;
        return a.startOffset < b.startOffset;
    });

    QStringList relFiles;
    for (const PlannedEdit &pe : sortedForPreview) {
        const QString rel = input.index->relativePath(pe.fileAbs);
        if (!relFiles.contains(rel))
            relFiles.append(rel);
    }
    QString preview = QStringLiteral("共修改 %1 个文件、%2 项操作。修改只写入 Qt Creator 编辑器缓冲区（不自动保存磁盘），可 Ctrl+Z 撤销。\n")
                          .arg(relFiles.size())
                          .arg(sortedForPreview.size());
    if (!result.notes.isEmpty())
        preview += QStringLiteral("\n安全校正说明：\n  - %1\n").arg(result.notes.join(QStringLiteral("\n  - ")));

    for (const PlannedEdit &pe : sortedForPreview) {
        const QString rel = input.index->relativePath(pe.fileAbs);
        QString actionLabel;
        if (pe.op.kind == EditOpKind::Insert) {
            actionLabel = QStringLiteral("插入（在第 %1 行%2）")
                              .arg(pe.op.line)
                              .arg(pe.op.insertAfter ? QStringLiteral("之后") : QStringLiteral("之前"));
        } else if (pe.op.kind == EditOpKind::Delete) {
            actionLabel = pe.op.line == pe.op.endLine
                              ? QStringLiteral("删除第 %1 行").arg(pe.op.line)
                              : QStringLiteral("删除第 %1-%2 行").arg(pe.op.line).arg(pe.op.endLine);
        } else {
            actionLabel = pe.op.line == pe.op.endLine
                              ? QStringLiteral("替换第 %1 行").arg(pe.op.line)
                              : QStringLiteral("替换第 %1-%2 行").arg(pe.op.line).arg(pe.op.endLine);
        }
        preview += QStringLiteral("\n========================================\n文件: %1   操作: %2\n")
                       .arg(rel, actionLabel);
        if (!pe.op.reason.trimmed().isEmpty())
            preview += QStringLiteral("说明: %1\n").arg(pe.op.reason.trimmed());
        if (pe.op.kind != EditOpKind::Insert)
            preview += previewDiffLines(pe.displayOldLines, QLatin1Char('-')) + QLatin1Char('\n');
        if (pe.op.kind != EditOpKind::Delete)
            preview += previewDiffLines(pe.op.text, QLatin1Char('+')) + QLatin1Char('\n');
    }

    result.edits = planned; // original order kept; callers sort/group by file
    result.ok = true;
    result.previewText = preview;
    return result;
}

QString structuredEditSystemPrompt()
{
    return QStringLiteral(
        "You are a precise IDE code-editing engine. You receive a VERIFIED PROJECT CONTEXT block built from real project files, "
        ".ui XML, and build manifests, plus line-numbered ATTACHED_FILE blocks.\n"
        "Output ONLY a single valid JSON object. No markdown fences, no prose before or after.\n\n"
        "Schema for edits:\n"
        "{\"status\":\"ok\",\"operations\":["
        "{\"op\":\"insert\",\"file\":\"relative/path.cpp\",\"line\":12,\"position\":\"before\",\"text\":\"code\",\"reason\":\"why\"},"
        "{\"op\":\"delete\",\"file\":\"relative/path.cpp\",\"line\":20,\"endLine\":21,\"expected\":\"exact lines\",\"reason\":\"why\"},"
        "{\"op\":\"replace\",\"file\":\"relative/path.cpp\",\"line\":5,\"endLine\":5,\"expected\":\"exact old line\",\"text\":\"new line\",\"reason\":\"why\"}"
        "]}\n\n"
        "Hard rules:\n"
        "1. Supported ops are ONLY insert, delete and replace.\n"
        "2. file MUST be the exact relative path shown in an ATTACHED_FILE path=\"...\" header in this request. Never edit files that are only mentioned in symbol lists, never edit generated ui_*.h or moc_*.cpp files (edit the .ui or .h/.cpp source instead).\n"
        "3. Line numbers are 1-based integers referring to the line numbers before '|' in ATTACHED_FILE blocks (never include the 'N| ' prefix in expected or text).\n"
        "4. For delete and replace: line..endLine is an inclusive line range (default endLine=line). expected MUST be copied VERBATIM from those exact lines joined by '\\n', including indentation and punctuation. Never omit expected.\n"
        "5. For insert: line is the anchor line and position is \"before\" (default) or \"after\". text must not start with the line-number prefix. Do not emit an operation that duplicates code already present.\n"
        "6. NEVER invent a ui-> component, widget class, member variable, signal/slot, member function or quoted local #include. Use ui->NAME only when NAME appears in the confirmed ui_file component list for that target file. Use only classes/members present in verified context, or declarations/definitions you add in the same operations array.\n"
        "7. If you add a new slot/method definition on a class in a .cpp file and use it in connect(), also add a replace/insert operation updating its header declaration (.h), and update all reference locations reported by the context.\n"
        "8. If a rename or deletion affects references elsewhere in the project, include operations for those reference locations. Never leave dangling references to old names.\n"
        "9. Preserve the file's existing structure, indentation, naming conventions, Qt idioms and encoding. Keep lambdas to a single statement on one line; for multi-statement handlers use a named slot.\n"
        "10. When information needed for a correct edit is missing, ambiguous, outside the attached line ranges, or the .ui binding is ambiguous, DO NOT output operations and DO NOT guess. Output instead:\n"
        "{\"status\":\"need_context\",\"missing\":[\"exact missing item or file:line range\"],\"question\":\"one concise question asking the user to confirm\"}\n"
        "This need_context JSON is the only allowed alternative to status=\"ok\".");
}

QString inlineIntegrityPromptSuffix()
{
    return QStringLiteral(
        "\n\nMandatory symbol-integrity rules (override any conflicting rule above):\n"
        "- The VERIFIED PROJECT CONTEXT section is ground truth parsed from real project files, .ui XML and build scripts. "
        "Use exact ui-> names, class names, slot/member signatures, headers and relative paths from it.\n"
        "- Never invent a ui-> component, widget class, member function/slot, member variable or quoted local #include. "
        "Only emit ui->NAME when a CONFIRMED ui_file section lists NAME. If no CONFIRMED ui_file is listed, do not emit ui->.\n"
        "- Widget/member examples inside user prompt rules (such as sample ui->recvtext or sample variable names) are "
        "ILLUSTRATIVE EXAMPLES ONLY, never ground truth: never copy an example widget or variable name unless it is "
        "explicitly listed in the CONFIRMED ui_file list, declared in the code, or visible in VERIFIED PROJECT CONTEXT.\n"
        "- In connect(..., &Class::member), Class::member must already exist in the verified class member list.\n"
        "- EXCEPTION to any raw-code-only formatting rule: if a needed symbol, .ui binding or cross-file relationship is missing, "
        "ambiguous or unresolved in VERIFIED PROJECT CONTEXT, do NOT guess and do NOT insert placeholder code. Instead output ONLY:\n"
        "{\"status\":\"need_context\",\"missing\":[\"exact missing item\"],\"question\":\"concise question to confirm with the user\"}");
}

QString recommendedInlineSystemPrompt()
{
    return QStringLiteral(
        "You are a code completion engine running inside Qt Creator. The code below contains a <cursor> marker.\n"
        "Output rules:\n"
        "1. For ordinary cursor continuation, emit ONLY the raw code to insert at <cursor>. No markdown fences, no prose.\n"
        "2. Never repeat code before or after <cursor>. Never emit the <cursor> marker.\n"
        "3. Keep completions short and directly insertable (usually the missing part of the current statement or one line).\n"
        "4. Match existing indentation, naming and style. Use only ui-> components, member variables, slots/signals and headers that are listed in VERIFIED PROJECT CONTEXT or visible in the code around <cursor>. Never invent names.\n"
        "5. In Qt/C++ code use an anonymous function (lambda) only for a single-statement one-line body; for multi-statement handlers prefer an existing declared slot or keep code simple. Do not emit connect(..., &Class::slot) unless that slot exists in the verified class members.\n"
        "6. Never write TODO or placeholder comments. Comments, if any, must be brief trailing comments matching surrounding language.\n"
        "7. If you need an unverified cross-file symbol, an unknown widget name, or an ambiguous .ui binding, do NOT guess: output ONLY {\"status\":\"need_context\",\"missing\":[\"what is missing\"],\"question\":\"what to confirm\"}.");
}

QString bridgeMidLineCompletion(const QString &completion,
                                const QString &lineBeforeCursor,
                                const QString &lineAfterCursor)
{
    QString s = completion;
    s.replace(QLatin1String("\r\n"), QStringLiteral("\n"));
    const int nl = s.indexOf(QLatin1Char('\n'));
    if (nl >= 0)
        s = s.left(nl); // cursor has real code to its right: never push multi-line into that tail
    while (s.endsWith(QLatin1Char(' ')) || s.endsWith(QLatin1Char('\t')))
        s.chop(1);

    // 1. Strip long prefix echo (model repeated what is already before the cursor).
    const int maxLead = std::min({int(s.size()), int(lineBeforeCursor.size()), 80});
    for (int len = maxLead; len >= 2; --len) {
        if (s.left(len) == lineBeforeCursor.right(len)) {
            s = s.mid(len);
            break;
        }
    }
    if (!s.isEmpty() && !lineBeforeCursor.isEmpty()) {
        const QChar ch = lineBeforeCursor.at(lineBeforeCursor.size() - 1);
        if ((ch == QLatin1Char('<') || ch == QLatin1Char('(')) && s.at(0) == ch
            && s.size() >= 2 && (s.at(1).isLetter() || s.at(1) == QLatin1Char('_'))) {
            s = s.mid(1);
        }
        if (!lineBeforeCursor.at(lineBeforeCursor.size() - 1).isSpace()) {
            while (!s.isEmpty() && (s.at(0) == QLatin1Char(' ') || s.at(0) == QLatin1Char('\t')))
                s = s.mid(1);
        }
    }

    if (lineAfterCursor.trimmed().isEmpty())
        return s;

    // 2. Cut model output at the point where it starts re-typing existing right-of-cursor text.
    const QString rightTrimmed = lineAfterCursor.trimmed();
    QStringList anchors;
    for (int pos = 0; pos < rightTrimmed.size(); ++pos) {
        const bool atStart = (pos == 0);
        const bool atIdent = rightTrimmed.at(pos).isLetter() || rightTrimmed.at(pos) == QLatin1Char('_');
        const bool prevNotIdent = pos == 0 || !(rightTrimmed.at(pos - 1).isLetterOrNumber()
                                               || rightTrimmed.at(pos - 1) == QLatin1Char('_'));
        if (atStart || (atIdent && prevNotIdent)) {
            const QString cand = rightTrimmed.mid(pos).trimmed();
            if (cand.size() >= 8 && !anchors.contains(cand))
                anchors.append(cand);
        }
    }
    std::sort(anchors.begin(), anchors.end(), [](const QString &a, const QString &b) {
        return a.size() > b.size();
    });
    for (const QString &anchor : anchors) {
        const int idx = s.indexOf(anchor);
        if (idx >= 0) {
            s = s.left(idx);
            break;
        }
    }

    // 3. Remove trailing characters of the remaining bridge that duplicate the start of lineAfterCursor.
    while (!s.isEmpty() && (s.endsWith(QLatin1Char(' ')) || s.endsWith(QLatin1Char('\t'))))
        s.chop(1);
    const QString rightLead = lineAfterCursor.trimmed();
    const int maxTail = std::min({int(s.size()), int(rightLead.size()), 80});
    for (int len = maxTail; len >= 1; --len) {
        const QString tail = s.right(len);
        if (!rightLead.startsWith(tail))
            continue;
        bool hasIdent = false;
        for (const QChar &c : tail) {
            if (c.isLetterOrNumber() || c == QLatin1Char('_')) {
                hasIdent = true;
                break;
            }
        }
        if (len >= 2 || !hasIdent) {
            s.chop(len);
            while (!s.isEmpty() && (s.endsWith(QLatin1Char(' ')) || s.endsWith(QLatin1Char('\t'))))
                s.chop(1);
            break;
        }
    }
    return s;
}

} // namespace QodeComplete
