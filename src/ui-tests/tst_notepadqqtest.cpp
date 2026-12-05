#include "include/EditorNS/editor.h"
#include "include/Search/filereplacer.h"
#include "include/Search/filesearcher.h"
#include "include/editoruicontroller.h"
#include "include/mainwindow.h"
#include "include/notepadqq.h"

#include <QCloseEvent>
#include <QFile>
#include <QPointer>
#include <QSettings>
#include <QString>
#include <QTemporaryDir>
#include <QtTest>

class NotepadqqTest : public QObject {
    Q_OBJECT

public:
    NotepadqqTest();

private Q_SLOTS:
    void initTestCase();
    void cleanupTestCase();
    void editorPathIsHtml();
    void acceptedCloseDisconnectsEditorUiController();
    void directWindowDeletionDestroysEditorUiControllerFirst();
    void replaceAllReplacesEveryMatch_data();
    void replaceAllReplacesEveryMatch();
    void replaceAllResolvesBackReferences_data();
    void replaceAllResolvesBackReferences();
    void replaceInFilesWritesReplacedContent();

private:
    QTemporaryDir m_settingsDirectory;
};

NotepadqqTest::NotepadqqTest() {}

void NotepadqqTest::initTestCase()
{
    QVERIFY(m_settingsDirectory.isValid());
    QCoreApplication::setOrganizationName("Notepadqq-tests");
    QCoreApplication::setApplicationName("Notepadqq-tests");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDirectory.path());
}

void NotepadqqTest::cleanupTestCase()
{
    EditorNS::Editor::invalidateEditorBuffer();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
}

void NotepadqqTest::editorPathIsHtml()
{ QVERIFY(Notepadqq::editorPath().endsWith(".html")); }

// Returns the real editor UI controller owned directly by the window.
static EditorUiController* editorUiController(MainWindow* window)
{
    for (QObject* child : window->children()) {
        if (auto* controller = dynamic_cast<EditorUiController*>(child))
            return controller;
    }
    return nullptr;
}

// Ensures accepted close disconnects container and direct-editor callbacks before deferred deletion.
void NotepadqqTest::acceptedCloseDisconnectsEditorUiController()
{
    auto* window = new MainWindow(QStringList());
    window->setAttribute(Qt::WA_DeleteOnClose, false);

    QPointer<EditorUiController> controller = editorUiController(window);
    QVERIFY(controller);
    EditorNS::Editor* editor = window->currentEditor();
    EditorTabWidget* tabWidget = window->topEditorContainer()->currentTabWidget();
    const int tab = tabWidget->currentIndex();
    QCloseEvent closeEvent;
    QCoreApplication::sendEvent(window, &closeEvent);
    QVERIFY(closeEvent.isAccepted());
    QVERIFY(controller);

    const QString sentinelTitle("closed-window-sentinel");
    window->setWindowTitle(sentinelTitle);
    QVERIFY(QMetaObject::invokeMethod(window->topEditorContainer(),
        "currentEditorChanged",
        Qt::DirectConnection,
        Q_ARG(EditorTabWidget*, tabWidget),
        Q_ARG(int, tab)));
    QCOMPARE(window->windowTitle(), sentinelTitle);

    QVERIFY(QMetaObject::invokeMethod(editor,
        "currentLanguageChanged",
        Qt::DirectConnection,
        Q_ARG(QString, QStringLiteral("plaintext")),
        Q_ARG(QString, QStringLiteral("Plain Text"))));
    QCOMPARE(window->windowTitle(), sentinelTitle);

    delete window;
}

// Ensures direct deletion tears down the controller before MainWindow's QObject destruction phase.
void NotepadqqTest::directWindowDeletionDestroysEditorUiControllerFirst()
{
    auto* window = new MainWindow(QStringList());
    EditorUiController* controller = editorUiController(window);
    QVERIFY(controller);

    QStringList destructionOrder;
    connect(controller, &QObject::destroyed, this, [&destructionOrder] { destructionOrder.append("controller"); });
    connect(window, &QObject::destroyed, this, [&destructionOrder] { destructionOrder.append("window"); });

    delete window;

    QCOMPARE(destructionOrder, QStringList({"controller", "window"}));
}

void NotepadqqTest::replaceAllReplacesEveryMatch_data()
{
    QTest::addColumn<QString>("content");
    QTest::addColumn<QString>("search");
    QTest::addColumn<QString>("replacement");
    QTest::addColumn<QString>("expected");

    // Shorter, equal and longer replacements shift the text after each match differently; the longer one
    // also makes the result outgrow the original buffer.
    QTest::newRow("same length") << "foo bar foo" << "foo" << "baz" << "baz bar baz";
    QTest::newRow("shorter") << "foo bar foo" << "foo" << "x" << "x bar x";
    QTest::newRow("longer") << "foo bar foo" << "foo" << "longer" << "longer bar longer";
    QTest::newRow("empty replacement") << "foo bar foo" << "foo" << "" << " bar ";
    QTest::newRow("adjacent matches") << "foofoo" << "foo" << "x" << "xx";
    QTest::newRow("match is whole content") << "foo" << "foo" << "bar" << "bar";
    QTest::newRow("no match") << "foo bar" << "baz" << "x" << "foo bar";
    // Characters outside ASCII take more than one byte in UTF-8, which the old code copied into UTF-16.
    QTest::newRow("umlauts") << QString::fromUtf8("Grüße foo Straße") << "foo" << QString::fromUtf8("Maß")
                             << QString::fromUtf8("Grüße Maß Straße");
}

// Ensures that replacing plain-text matches only changes the matched text.
void NotepadqqTest::replaceAllReplacesEveryMatch()
{
    QFETCH(QString, content);
    QFETCH(QString, search);
    QFETCH(QString, replacement);
    QFETCH(QString, expected);

    SearchConfig config;
    config.searchString = search;
    config.searchMode = SearchConfig::ModePlainText;
    config.matchCase = true;
    const DocResult matches = FileSearcher::searchPlainText(config, content);

    FileReplacer::replaceAll(matches, content, replacement);

    QCOMPARE(content, expected);
}

void NotepadqqTest::replaceAllResolvesBackReferences_data()
{
    QTest::addColumn<QString>("content");
    QTest::addColumn<QString>("pattern");
    QTest::addColumn<QString>("replacement");
    QTest::addColumn<QString>("expected");

    QTest::newRow("swapped groups") << "mail alice@example and bob@host" << R"((\w+)@(\w+))" << R"(\2 at \1)"
                                    << "mail example at alice and host at bob";
    // A reference to a group the pattern does not have stays in the text unchanged.
    QTest::newRow("unknown group") << "ab" << "(a)(b)" << R"(\3-\1)" << R"(\3-a)";
    // A group that did not take part in the match inserts nothing.
    QTest::newRow("optional group") << "ac" << "(a)(b)?(c)" << R"([\2]\3)" << "[]c";
}

// Ensures that \1 to \9 in the replacement insert the matching capture group of every regex match.
void NotepadqqTest::replaceAllResolvesBackReferences()
{
    QFETCH(QString, content);
    QFETCH(QString, pattern);
    QFETCH(QString, replacement);
    QFETCH(QString, expected);

    const DocResult matches = FileSearcher::searchRegExp(QRegularExpression(pattern), content);

    FileReplacer::replaceAll(matches, content, replacement);

    QCOMPARE(content, expected);
}

// Ensures that "Replace in files" writes the replaced text to disk instead of corrupting the file.
void NotepadqqTest::replaceInFilesWritesReplacedContent()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString filePath = directory.filePath("replace.txt");
    const QByteArray original("foo bar\nfoo baz\n");
    {
        QFile file(filePath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(original), original.size());
    }

    // Build the search result the same way the advanced search dock does for a file system search.
    SearchConfig config;
    config.searchString = "foo";
    config.searchMode = SearchConfig::ModePlainText;
    config.matchCase = true;
    DocResult matches = FileSearcher::searchPlainText(config, QString::fromUtf8(original));
    matches.docType = DocResult::TypeFile;
    matches.fileName = filePath;
    SearchResult searchResult;
    searchResult.results.append(matches);

    FileReplacer replacer(searchResult, "replaced");
    replacer.start();
    QVERIFY(replacer.wait(10000));
    QVERIFY(!replacer.hasErrors());

    QFile file(filePath);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), QByteArray("replaced bar\nreplaced baz\n"));
}

QTEST_MAIN(NotepadqqTest)

#include "tst_notepadqqtest.moc"
