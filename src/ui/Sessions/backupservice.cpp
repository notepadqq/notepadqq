#include "include/Sessions/backupservice.h"

#include "include/Sessions/persistentcache.h"
#include "include/Sessions/sessions.h"
#include "include/mainwindow.h"

#include <QApplication>
#include <QPointer>
#include <QScopeGuard>

#include <map>
#include <set>

QTimer BackupService::s_autosaveTimer;
bool BackupService::s_autosaveEnabled = false;
bool BackupService::s_backupInProgress = false;
int BackupService::s_pauseDepth = 0;
std::set<BackupService::WindowData> BackupService::s_backupWindowData;

QString BackupService::backupDirForWindow(const MainWindow* wnd)
{
    // MainWindow's address is used to have a unique path name.
    const auto ptrToInt = reinterpret_cast<uintptr_t>(wnd);
    return PersistentCache::backupDirPath() + QString("/window_%1").arg(ptrToInt);
}

void BackupService::executeBackup()
{
    // Querying editors spins nested event loops, in which this timer slot could otherwise be entered again.
    if (s_backupInProgress)
        return;
    s_backupInProgress = true;
    const auto resetInProgress = qScopeGuard([] { s_backupInProgress = false; });

    std::set<WindowData> newData, savedData, temp;

    // Every editor query below waits for JavaScript by spinning a nested event loop that also processes
    // deferred deletions, so windows and editors can be destroyed while a backup is running. They are
    // therefore only accessed through QPointers that are re-checked after each wait.
    std::map<MainWindow*, QPointer<MainWindow>> liveWindows;
    for (MainWindow* window : MainWindow::instances())
        liveWindows.emplace(window, QPointer<MainWindow>(window));

    // Fill newData with up-to-date window data
    for (const auto& [ptr, wnd] : liveWindows) {
        if (wnd.isNull())
            continue;

        std::vector<QPointer<Editor>> editors;
        for (Editor* ed : wnd->topEditorContainer()->getOpenEditors())
            editors.emplace_back(ed);

        WindowData wd;
        wd.ptr = ptr;
        for (const auto& ed : editors) {
            if (ed.isNull())
                continue;

            int gen = -1;
            ed->getHistoryGeneration().tap([&gen](int value) { gen = value; }).wait();

            if (wnd.isNull())
                break;
            if (!ed.isNull())
                wd.editors.push_back(std::make_pair(ed.data(), gen));
        }

        if (!wnd.isNull())
            newData.insert(std::move(wd));
    }

    // Removes the backup of a window that has been closed, including one destroyed while it was being inspected.
    const auto removeBackupOfClosedWindow = [](MainWindow* ptr) { QDir(backupDirForWindow(ptr)).removeRecursively(); };

    for (const auto& [ptr, wnd] : liveWindows) {
        if (wnd.isNull())
            removeBackupOfClosedWindow(ptr);
    }

    // Find all closed windows and remove their backups
    std::set_difference(s_backupWindowData.begin(),
        s_backupWindowData.end(),
        newData.begin(),
        newData.end(),
        std::inserter(temp, temp.end()));

    for (const auto& item : temp)
        removeBackupOfClosedWindow(item.ptr);

    // Saves one window's backup. If the window is destroyed while it is being saved, the partial
    // backup is removed; otherwise, on failure, another attempt is made the next time executeBackup() runs.
    const auto backUpWindow = [&](const WindowData& item) {
        const QPointer<MainWindow>& wnd = liveWindows.at(item.ptr);
        const bool saved = writeBackup(wnd);
        if (wnd.isNull()) {
            removeBackupOfClosedWindow(item.ptr);
            return;
        }
        if (saved)
            savedData.insert(item);
    };

    // Find all newly created windows and create their backups
    temp.clear();
    std::set_difference(newData.begin(),
        newData.end(),
        s_backupWindowData.begin(),
        s_backupWindowData.end(),
        std::inserter(temp, temp.end()));

    for (const auto& item : temp)
        backUpWindow(item);

    // Find all persisting windows and re-check whether to save them
    temp.clear();
    std::set_intersection(s_backupWindowData.begin(),
        s_backupWindowData.end(),
        newData.begin(),
        newData.end(),
        std::inserter(temp, temp.end()));

    for (const auto& oldItem : temp) { // oldItem is always from the first set (s_backupWindowData)
        const auto& newItem = *newData.find(oldItem);

        if (liveWindows.at(newItem.ptr).isNull()) {
            removeBackupOfClosedWindow(newItem.ptr);
            continue;
        }

        // If oldItem and newItem are fully equal, their contents haven't changed and need not be backed up...
        if (oldItem.isFullyEqual(newItem)) {
            savedData.insert(newItem);
            continue;
        }

        // ...otherwise we attempt saving the backup
        backUpWindow(newItem);
    }

    s_backupWindowData = savedData;
}

bool BackupService::writeBackup(const QPointer<MainWindow>& wnd)
{
    if (wnd.isNull()) {
        return false;
    }

    // Save this MainWindow as a session inside the autosave path.
    const QString cachePath = backupDirForWindow(wnd);
    const QString sessPath = cachePath + "/window.xml";

    TopEditorContainer* topEdCon = wnd->topEditorContainer();
    if (topEdCon == nullptr) {
        return false;
    }

    return Sessions::saveSession(wnd->getDocEngine(), topEdCon, sessPath, cachePath);
}

bool BackupService::restoreFromBackup()
{
    const auto& backupPath = PersistentCache::backupDirPath();

    // Each window is saved as a separate session inside a subdirectory.
    // Grab all subdirs and load the session files inside.
    QDir autosaveDir(backupPath);
    autosaveDir.setFilter(QDir::Dirs | QDir::NoDotAndDotDot);
    const auto& dirs = autosaveDir.entryInfoList();

    if (dirs.isEmpty())
        return false;

    auto ret = QMessageBox::question(nullptr,
        "",
        QObject::tr("Notepadqq was not closed properly. Do you want to recover unsaved changes?"),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::Yes);

    if (ret == QMessageBox::No)
        return false;

    for (const auto& dirInfo : dirs) {
        const auto sessPath = dirInfo.filePath() + "/window.xml";

        MainWindow* wnd = new MainWindow(QStringList(), nullptr);
        Sessions::loadSession(wnd->getDocEngine(), wnd->topEditorContainer(), sessPath);
        wnd->show();
    }

    return true;
}

bool BackupService::detectImproperShutdown()
{ return QDir(PersistentCache::backupDirPath()).exists(); }

void BackupService::enableAutosave(int intervalInSeconds)
{
    if (s_autosaveEnabled)
        return;

    static bool initializer = false;
    if (!initializer) {
        // Only create this connection once. Since we're connecting to a plain old function we can't use
        // Qt::UniqueConnection or QObject::disconnect() to make things easier.
        initializer = true;
        QObject::connect(&BackupService::s_autosaveTimer, &QTimer::timeout, &BackupService::executeBackup);

        // Disable the autosave timer when the application goes out of focus.
        QObject::connect(qApp, &QGuiApplication::applicationStateChanged, [](Qt::ApplicationState state) {
            if (!s_autosaveEnabled)
                return;

            switch (state) {
            case Qt::ApplicationInactive:
                s_autosaveTimer.stop();
                break;
            case Qt::ApplicationActive:
                if (s_pauseDepth == 0)
                    s_autosaveTimer.start();
                break;
            default:
                break;
            }
        });
    }

    s_autosaveEnabled = true;
    s_autosaveTimer.setTimerType(Qt::VeryCoarseTimer);
    s_autosaveTimer.setInterval(intervalInSeconds * 1000);
    if (s_pauseDepth == 0)
        s_autosaveTimer.start();
}

void BackupService::disableAutosave()
{
    if (!s_autosaveEnabled)
        return;

    s_autosaveEnabled = false;
    s_autosaveTimer.stop();
    clearBackupData();
}

void BackupService::clearBackupData()
{
    const auto& backupPath = PersistentCache::backupDirPath();
    QDir backupDir(backupPath);

    if (backupDir.exists())
        backupDir.removeRecursively();

    s_backupWindowData.clear();
}

void BackupService::pause()
{
    ++s_pauseDepth;
    s_autosaveTimer.stop();
}

void BackupService::resume()
{
    if (s_pauseDepth == 0)
        return;

    // Pauses can nest (e.g. a paused operation that calls another paused operation):
    // only the outermost resume() restarts the timer.
    if (--s_pauseDepth == 0 && s_autosaveEnabled) {
        // The previous interval is persisted in s_autosaveTimer.interval()
        s_autosaveTimer.start();
    }
}
