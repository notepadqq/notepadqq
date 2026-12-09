#include "include/EditorNS/editor.h"
#include "include/Sessions/backupservice.h"
#include "include/Sessions/persistentcache.h"
#include "include/Sessions/sessions.h"
#include "include/editoruicontroller.h"
#include "include/mainwindow.h"
#include "include/notepadqq.h"

#include <QCloseEvent>
#include <QDir>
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
    void saveSessionAbortsWhenTabClosesDuringEditorQuery();
    void backupSurvivesWindowDestroyedDuringEditorQuery();
    void nestedBackupPausesKeepTimerStoppedUntilOutermostResume();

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

// Returns the backup directory BackupService uses for a window (it is keyed by the window's address).
static QString backupDirForWindow(const MainWindow* window)
{
    return PersistentCache::backupDirPath() + QString("/window_%1").arg(reinterpret_cast<uintptr_t>(window));
}

// Runs @p action when @p editor receives the reply to @p message. The reply is processed inside the nested event
// loop of whoever is waiting for it, so this simulates the user acting while that caller is blocked on the editor.
static void onEditorReply(
    EditorNS::Editor* editor, const QString& message, QObject* context, std::function<void()> action)
{
    auto fired = std::make_shared<bool>(false);
    QObject::connect(editor,
        &EditorNS::Editor::asyncReplyReceived,
        context,
        [message, action = std::move(action), fired](unsigned int, const QString& msg, const QVariant&) {
            if (*fired || msg != message)
                return;
            *fired = true;
            action();
        });
}

// Regression: saving a session spins nested event loops while querying editors; closing a tab meanwhile
// destroyed the editor that saveSession() was still using.
void NotepadqqTest::saveSessionAbortsWhenTabClosesDuringEditorQuery()
{
    auto* window = new MainWindow(QStringList());
    window->setAttribute(Qt::WA_DeleteOnClose, false);
    EditorTabWidget* tabWidget = window->topEditorContainer()->currentTabWidget();
    tabWidget->addEditorTab(false, QStringLiteral("second"));
    QCOMPARE(tabWidget->count(), 2);

    QPointer<EditorNS::Editor> closingEditor = tabWidget->editor(0);
    onEditorReply(closingEditor, QStringLiteral("C_FUN_IS_CLEAN"), this, [tabWidget, closingEditor] {
        if (closingEditor)
            tabWidget->closeEditorTab(tabWidget->indexOf(closingEditor.data()));
    });

    QTemporaryDir cacheDir;
    QVERIFY(cacheDir.isValid());
    const bool saved = Sessions::saveSession(
        window->getDocEngine(), window->topEditorContainer(), cacheDir.filePath("session.xml"), cacheDir.path());

    QVERIFY(closingEditor.isNull());
    QVERIFY(!saved);
    QCOMPARE(tabWidget->count(), 1);

    delete window;
}

// Regression: the periodic backup crashed when a window was destroyed while the backup was waiting on its editors.
void NotepadqqTest::backupSurvivesWindowDestroyedDuringEditorQuery()
{
    auto* window = new MainWindow(QStringList());
    QPointer<MainWindow> windowGuard(window);
    const QString backupDir = backupDirForWindow(window);

    onEditorReply(window->currentEditor(), QStringLiteral("C_FUN_GET_HISTORY_GENERATION"), this, [windowGuard] {
        if (windowGuard)
            windowGuard->deleteLater();
    });

    BackupService::enableAutosave(1);
    QTRY_VERIFY_WITH_TIMEOUT(windowGuard.isNull(), 10000);
    // Let the interrupted backup finish unwinding.
    QTest::qWait(200);
    BackupService::disableAutosave();

    QVERIFY(!QDir(backupDir).exists());
}

// Regression: an inner BackupServicePauser restarted the backup timer while an outer one was still active.
void NotepadqqTest::nestedBackupPausesKeepTimerStoppedUntilOutermostResume()
{
    auto* window = new MainWindow(QStringList());
    window->setAttribute(Qt::WA_DeleteOnClose, false);
    const QString backupDir = backupDirForWindow(window);

    {
        BackupServicePauser outer;
        outer.pause();
        BackupService::enableAutosave(1);
        {
            BackupServicePauser inner;
            inner.pause();
        }
        {
            // A pauser that never paused must not resume the timer either.
            BackupServicePauser unused;
        }
        QTest::qWait(2500);
        QVERIFY(!QDir(backupDir).exists());
    }

    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(backupDir + "/window.xml"), 10000);

    BackupService::disableAutosave();
    QVERIFY(!QDir(backupDir).exists());
    delete window;
}

QTEST_MAIN(NotepadqqTest)

#include "tst_notepadqqtest.moc"
