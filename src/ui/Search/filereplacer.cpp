#include "include/Search/filereplacer.h"

#include "include/docengine.h"

#include <QFile>
#include <QStringRef>
#include <QTextStream>

FileReplacer::FileReplacer(const SearchResult& results, const QString& replacement)
    : m_searchResult(results)
    , m_replacement(replacement)
{
}

void FileReplacer::replaceAll(const DocResult& doc, QString& content, const QString& replacement)
{
    struct BackReference {
        int pos;
        int num;
    };

    if (doc.results.isEmpty())
        return;

    QVector<BackReference> backReferences;

    // Search the replacement string for occurrences of back references.
    // Leave any references to non-existing capture groups alone.
    // Only supports numbered references of up to 9. No named or relative references.
    if (doc.regexCaptureGroupCount > 0) {
        const int alen = replacement.length();
        int idx = 0;
        while ((idx = replacement.indexOf('\\', idx)) != -1) {
            if (idx == alen - 1)
                break;

            const auto val = replacement.at(idx + 1).digitValue();

            if (val > 0 && val <= doc.regexCaptureGroupCount) {
                BackReference ref;
                ref.pos = idx;
                ref.num = val;
                backReferences.append(ref);
            }

            idx += 2;
        }
    }

    // Similar to QString::replace(...): build a new string from
    // - the part of the content before each match
    // - the replacement string, with the proper replacements for the backreferences
    // - the part of the content after the last match
    // The views only point into 'content', 'replacement' and the regex matches, none of which
    // change before the result is assigned back to 'content'.
    const QStringView source(content);
    const QStringView replacementView(replacement);
    const auto appendSlice = [](QString& target, QStringView text, qsizetype from, qsizetype length) {
        if (length > 0)
            target.append(text.mid(from, length));
    };

    QString result;
    result.reserve(content.size());
    qsizetype lastEnd = 0;

    for (const auto& match : doc.results) {
        appendSlice(result, source, lastEnd, match.positionInFile - lastEnd);

        qsizetype replacementEnd = 0;
        for (const BackReference& backReference : backReferences) {
            appendSlice(result, replacementView, replacementEnd, backReference.pos - replacementEnd);
            result.append(match.regexMatch.capturedView(backReference.num));
            replacementEnd = backReference.pos + 2; // Back reference is length 2 (e.g. "\\1")
        }
        appendSlice(result, replacementView, replacementEnd, replacementView.size() - replacementEnd);

        lastEnd = match.positionInFile + match.matchLength;
    }

    appendSlice(result, source, lastEnd, source.size() - lastEnd);
    content = result;
}

void FileReplacer::run()
{
    int count = 0;

    for (const DocResult& docResult : m_searchResult.results) {
        if (m_wantToStop)
            return;

        if (++count % 10 == 0)
            emit resultProgress(count, m_searchResult.results.size());

        if (docResult.results.isEmpty())
            continue;

        QFile f(docResult.fileName);
        DocEngine::DecodedText decodedText;

        decodedText = DocEngine::readToString(&f);
        if (decodedText.error) {
            m_failedFiles.push_back(docResult.fileName);
            continue;
        }

        replaceAll(docResult, decodedText.text, m_replacement);

        if (!DocEngine::writeFromString(&f, decodedText)) {
            m_failedFiles.push_back(docResult.fileName);
            continue;
        }
    }

    emit resultReady();
}
