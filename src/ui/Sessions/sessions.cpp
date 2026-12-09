#include "include/Sessions/sessions.h"

#include "include/Sessions/persistentcache.h"
#include "include/docengine.h"
#include "include/topeditorcontainer.h"

#include <QDateTime>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QLatin1StringView>
#include <QPointer>
#include <QTextCodec>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#include <stdexcept>
#include <vector>

/* Session XML structure:
 *
 * <Notepadqq>
 *      <View>
 *          <Tab filePath="xxx" .../>
 *          <Tab filePath="xxx" .../>
 *      </View>
 *      <View>
 *          ...
 *      </View>
 *      ...
 * <Notepadqq>
 *
 *
 * All currently available attributes for <Tab>:
 * -> string filePath - path to the file if it exists
 * -> string cacheFilePath - path to the cache file if it exists
 * -> int scrollX - horizontal scroll position
 * -> int scrollY - vertical scroll position
 * -> string language - the display language of the document.
 * -> long int lastModified - optional, last modification date (in msecs since epoch) of the file point to in filePath
 * -> int active - optional, value is "1" if this tab is the open one in the tabview, otherwise "0".
 *
 * */

// Some shorthand names
constexpr int ALL_MAXIMUM_PRIORITY = DocEngine::DocumentLoader::ALL_MAXIMUM_PRIORITY;
constexpr int ALL_MINIMUM_PRIORITY = DocEngine::DocumentLoader::ALL_MINIMUM_PRIORITY;

struct TabData {
    QString filePath;
    QString cacheFilePath;
    int cursorX = 0;
    int cursorY = 0;
    int scrollX = 0;
    int scrollY = 0;
    bool active = false;
    QString language;
    qint64 lastModified = 0;
    bool customIndent = false;
    bool useTabs = false;
    int tabSize = 0;
};

struct ViewData {
    std::vector<TabData> tabs;
};

/**
 * @brief Provides a convenience class to read session .xml files.
 */
class SessionReader {
public:
    SessionReader(QFile& input)
        : m_reader(&input)
    {
    }

    /**
     * @brief Completely read the session data
     * @param outSuccess pass a pointer to bool here to be informed about whether
     *        the reading process has encountered any errors.
     * @return The data read from the session file.
     */
    std::vector<ViewData> readData(bool* outSuccess = nullptr);

    QString getError();

private:
    /**
     * @brief Helper functions to read specific parts of the xml structure
     */
    std::vector<ViewData> readViewData();
    std::vector<TabData> readTabData();

    QXmlStreamReader m_reader;
};

/**
 * @brief Provides a convenience class to write session .xml files.
 *
 * Note that a SessionWriter object must be successfully destroyed
 * in order to complete the writing process. (Aka the destructor must
 * be called)
 */
class SessionWriter {
public:
    SessionWriter(QFile& destination);

    ~SessionWriter();

    /**
     * @brief Write ViewData to the session file. ViewData is the representation of a
     *        TabWidget and its tabs.
     *
     * @param The ViewData to be written.
     */
    void addViewData(const ViewData& vd);

private:
    /**
     * @brief Helper function to write specific parts of the xml structure
     */
    void addTabData(const TabData& td);

    QXmlStreamWriter m_writer;
};

std::vector<ViewData> SessionReader::readData(bool* outSuccess)
{
    std::vector<ViewData> result;

    if (m_reader.readNextStartElement()) {
        if (m_reader.name() == QLatin1StringView("Notepadqq")) {
            result = readViewData();
        } else
            m_reader.raiseError(QObject::tr("Error reading session file"));
    };

    if (outSuccess != nullptr)
        *outSuccess = !m_reader.error();

    return result;
}

QString SessionReader::getError()
{ return m_reader.errorString(); }

std::vector<ViewData> SessionReader::readViewData()
{
    std::vector<ViewData> result;

    while (m_reader.readNextStartElement()) {
        if (m_reader.name() == QLatin1StringView("View")) {
            ViewData vd;
            vd.tabs = readTabData();
            result.push_back(vd);
        } else
            m_reader.skipCurrentElement();
    }

    return result;
}

std::vector<TabData> SessionReader::readTabData()
{
    std::vector<TabData> result;

    while (m_reader.readNextStartElement()) {
        if (m_reader.name() == QLatin1StringView("Tab")) {
            const QXmlStreamAttributes& attrs = m_reader.attributes();

            TabData td;
            td.filePath = attrs.value("filePath").toString();
            td.cacheFilePath = attrs.value("cacheFilePath").toString();
            td.cursorX = attrs.value("cursorX").toInt();
            td.cursorY = attrs.value("cursorY").toInt();
            td.scrollX = attrs.value("scrollX").toInt();
            td.scrollY = attrs.value("scrollY").toInt();
            td.language = attrs.value("language").toString();
            td.lastModified = attrs.value("lastModified").toLongLong();
            td.active = attrs.value("active").toInt() != 0;
            td.customIndent = attrs.value("customIndent").toInt() != 0;
            td.useTabs = attrs.value("useTabs").toInt() != 0;
            td.tabSize = attrs.value("tabSize").toInt();

            result.push_back(td);

            m_reader.readElementText();
        } else
            m_reader.skipCurrentElement();
    }

    return result;
}

SessionWriter::SessionWriter(QFile& destination)
    : m_writer(&destination)
{
    m_writer.setAutoFormatting(true);

    m_writer.writeStartDocument();
    m_writer.writeStartElement("Notepadqq");
}

SessionWriter::~SessionWriter()
{
    m_writer.writeEndElement();
    m_writer.writeEndDocument();
}

void SessionWriter::addViewData(const ViewData& vd)
{
    if (vd.tabs.empty())
        return;

    m_writer.writeStartElement("View");

    for (auto&& tab : vd.tabs)
        addTabData(tab);

    m_writer.writeEndElement();
}

void SessionWriter::addTabData(const TabData& td)
{
    m_writer.writeStartElement("Tab");

    QXmlStreamAttributes attrs;
    attrs.push_back(QXmlStreamAttribute("filePath", td.filePath));
    attrs.push_back(QXmlStreamAttribute("cacheFilePath", td.cacheFilePath));
    attrs.push_back(QXmlStreamAttribute("cursorX", QString::number(td.cursorX)));
    attrs.push_back(QXmlStreamAttribute("cursorY", QString::number(td.cursorY)));
    attrs.push_back(QXmlStreamAttribute("scrollX", QString::number(td.scrollX)));
    attrs.push_back(QXmlStreamAttribute("scrollY", QString::number(td.scrollY)));

    // A few attributes aren't often used, so we'll only write them into the file if they're
    // set to a non-default value as to not clutter up the xml file.
    if (!td.language.isEmpty())
        attrs.push_back(QXmlStreamAttribute("language", td.language));

    if (td.lastModified != 0)
        attrs.push_back(QXmlStreamAttribute("lastModified", QString::number(td.lastModified)));

    if (td.active)
        attrs.push_back(QXmlStreamAttribute("active", "1"));

    if (td.customIndent) {
        attrs.push_back(QXmlStreamAttribute("customIndent", "1"));
        attrs.push_back(QXmlStreamAttribute("useTabs", td.useTabs ? "1" : "0"));
        attrs.push_back(QXmlStreamAttribute("tabSize", QString::number(td.tabSize)));
    }

    m_writer.writeAttributes(attrs);

    m_writer.writeEndElement();
}

namespace Sessions {

bool saveSession(DocEngine* docEngine, TopEditorContainer* editorContainer, QString sessionPath, QString cacheDirPath)
{
    if (editorContainer == nullptr) {
        return false;
    }

    const bool cacheModifiedFiles = !cacheDirPath.isEmpty();

    QDir cacheDir;

    // Clear the cache directory by deleting and recreating it.
    if (cacheModifiedFiles) {
        cacheDir = QDir(cacheDirPath);

        bool success = false;

        if (cacheDir.exists())
            success = cacheDir.removeRecursively();

        success |= cacheDir.mkpath(cacheDirPath);

        if (!success)
            return false;
    }

    // Snapshot the views and tabs before querying any editor. Every editor query below waits for a reply from
    // JavaScript by spinning a nested event loop, which also runs deferred deletions. Tabs, views or the whole
    // window can therefore be closed and destroyed in the middle of this function (e.g. when it runs from the
    // periodic BackupService timer), so all objects are tracked through QPointer and re-checked after each query.
    struct ViewSnapshot {
        QPointer<EditorTabWidget> tabWidget;
        std::vector<QPointer<Editor>> editors;
    };

    std::vector<ViewSnapshot> views;
    const int tabWidgetsCount = editorContainer->count();
    for (int i = 0; i < tabWidgetsCount; i++) {
        EditorTabWidget* tabWidget = editorContainer->tabWidget(i);

        if (tabWidget == nullptr) {
            continue;
        }

        ViewSnapshot snapshot;
        snapshot.tabWidget = tabWidget;
        const int tabCount = tabWidget->count();
        for (int j = 0; j < tabCount; j++)
            snapshot.editors.emplace_back(tabWidget->editor(j));
        views.push_back(std::move(snapshot));
    }

    const QPointer<TopEditorContainer> containerGuard(editorContainer);
    const QPointer<DocEngine> docEngineGuard(docEngine);

    std::vector<ViewData> viewData;

    try {
        for (const auto& view : views) {
            viewData.push_back(ViewData());
            ViewData& currentViewData = viewData.back();

            for (const auto& editorGuard : view.editors) {
                // Returns true if anything this iteration relies on was destroyed or moved while waiting for
                // the editor. The session would then be incomplete, so the save is aborted.
                const auto invalidated = [&] {
                    return containerGuard.isNull() || docEngineGuard.isNull() || view.tabWidget.isNull() ||
                           editorGuard.isNull() || view.tabWidget->indexOf(editorGuard.data()) < 0;
                };

                if (invalidated())
                    return false;

                Editor* editor = editorGuard.data();
                // If the editor does not answer, assume it is dirty so that its contents are cached rather than lost.
                bool isClean = false;
                // tap() must come before wait(): callbacks on an already-settled promise run asynchronously.
                editor->isCleanP().tap([&](bool _isClean) { isClean = _isClean; }).wait();
                if (invalidated())
                    return false;

                const bool isOrphan = editor->filePath().isEmpty();
                if (isOrphan && !cacheModifiedFiles)
                    continue; // Don't save temporary files if we're not caching tabs

                const IndentationMode indentInfo = editor->indentationMode();
                if (invalidated())
                    return false;

                TabData td;

                if (!isClean && cacheModifiedFiles) {
                    // Tab is dirty, meaning it needs to be cached.
                    QUrl cacheFilePath =
                        PersistentCache::createValidCacheName(cacheDir, view.tabWidget->tabText(editor));

                    td.cacheFilePath = cacheFilePath.toLocalFile();

                    const bool written = docEngine->write(cacheFilePath, editor);
                    if (invalidated() || !written)
                        return false;
                } else if (isOrphan) {
                    // Since we didn't cache the file and it is an orphan, we won't save it in the session.
                    continue;
                }
                // Else tab is an opened unmodified file, we don't have to do anything special.

                td.filePath = !isOrphan ? editor->filePath().toLocalFile() : "";

                // Finally save other misc information about the tab.
                const auto cursorPos = editor->cursorPosition();
                if (invalidated())
                    return false;
                const auto scrollPos = editor->scrollPosition();
                if (invalidated())
                    return false;

                td.cursorX = cursorPos.first;
                td.cursorY = cursorPos.second;
                td.scrollX = scrollPos.first;
                td.scrollY = scrollPos.second;
                td.active = view.tabWidget->currentEditor() == editor;
                td.language = editor->getLanguage()->id;

                // Cache the custom indentation state of the file
                if (editor->isUsingCustomIndentationMode()) {
                    td.customIndent = true;
                    td.useTabs = indentInfo.useTabs;
                    td.tabSize = indentInfo.size;
                }
                // If we're caching and there's a file opened in the tab we want to inform the
                // user whether the file's contents have changed since Nqq was last opened.
                // For this we save and later compare the modification date.
                if (!isOrphan && cacheModifiedFiles) {
                    // As a special case, if the file has *already* changed we set the modification
                    // time to 1 so we always trigger the warning.
                    if (editor->fileOnDiskChanged())
                        td.lastModified = 1;
                    else
                        td.lastModified = QFileInfo(td.filePath).lastModified().toMSecsSinceEpoch();
                }

                currentViewData.tabs.push_back(td);

            } // end for
        } // end for
    } catch (const std::runtime_error& error) {
        // A legacy editor query timed out. Letting the exception escape would terminate the
        // application when this runs from a timer or other Qt slot.
        qWarning() << "Unable to save session:" << error.what();
        return false;
    }

    // Write all information to a session file
    QFile file(sessionPath);
    if (!file.open(QIODevice::WriteOnly))
        return false;

    SessionWriter sessionWriter(file);

    for (const auto& view : viewData)
        sessionWriter.addViewData(view);

    return true;
}

void loadSession(DocEngine* docEngine, TopEditorContainer* editorContainer, QString sessionPath)
{
    QFile file(sessionPath);
    if (!file.open(QIODevice::ReadOnly))
        return;

    SessionReader reader(file);

    bool success = false;
    const auto& views = reader.readData(&success);

    if (!success || views.empty()) {
        return;
    }

    int viewCounter = 0;
    for (const auto& view : views) {
        // Each new view must be created if it does not yet exist.
        EditorTabWidget* tabW = editorContainer->tabWidget(viewCounter);
        Editor* activeEditor = nullptr;

        if (!tabW)
            tabW = editorContainer->addTabWidget();

        viewCounter++;

        for (const TabData& tab : view.tabs) {
            const QFileInfo fileInfo(tab.filePath);
            const bool fileExists = fileInfo.exists();
            const bool cacheFileExists = QFileInfo(tab.cacheFilePath).exists();

            const QUrl fileUrl = QUrl::fromLocalFile(tab.filePath);
            const QUrl cacheFileUrl = QUrl::fromLocalFile(tab.cacheFilePath);

            // This is the file to load the document from
            const QUrl& loadUrl = cacheFileExists ? cacheFileUrl : fileUrl;

            if (!fileExists && !cacheFileExists)
                continue;

            auto loader = docEngine->getDocumentLoader()
                              .setUrl(loadUrl)
                              .setTabWidget(tabW)
                              .setRememberLastDir(false)
                              .setFileSizeWarning(DocEngine::FileSizeActionYesToAll)
                              .setPriorityIdx(tab.active ? ALL_MAXIMUM_PRIORITY : ALL_MINIMUM_PRIORITY)
                              .setManualEditorInitialization([=](Editor* editor, const QUrl& /*url*/) {
                                  int idx = tabW->indexOf(editor);

                                  editor->setCursorPosition(tab.cursorX, tab.cursorY);
                                  editor->setScrollPosition(tab.scrollX, tab.scrollY);

                                  if (tab.customIndent) {
                                      editor->setCustomIndentationMode(tab.useTabs, tab.tabSize);
                                  }

                                  // DocEngine sets the editor's fileName to loadUrl since this is where the file
                                  // was loaded from. Since loadUrl could point to a cached file we reset it here.
                                  if (cacheFileExists) {
                                      editor->markDirty();
                                      editor->setLanguageFromFilePath();
                                  }

                                  // Set the correct dirty/clean icon immediately based on what we already know,
                                  // without waiting for JS round-trips through QWebChannel.
                                  tabW->setSavedIcon(idx, !cacheFileExists);

                                  if (tab.filePath.isEmpty()) {
                                      QString tabText = tabW->tabText(idx);
                                      editor->setFilePath(QUrl());
                                      tabW->setTabText(idx, tabText);
                                  } else {
                                      editor->setFilePath(fileUrl);
                                      if (fileExists)
                                          docEngine->monitorDocument(editor);
                                  }

                                  // If we're loading an existing file from cache we want to inform the user whether
                                  // the file has changed since Nqq was last closed. For this we can compare the
                                  // file's last modification date.
                                  if (fileExists && cacheFileExists && tab.lastModified != 0) {
                                      auto lastModified = fileInfo.lastModified().toMSecsSinceEpoch();

                                      if (lastModified > tab.lastModified) {
                                          editor->setFileOnDiskChanged(true);
                                      }
                                  }

                                  // If the orig. file does not exist but *should* exist, we inform the user of its
                                  // removal.
                                  if (!fileExists && !fileUrl.isEmpty()) {
                                      editor->setFileOnDiskChanged(true);
                                      emit docEngine->fileOnDiskChanged(tabW, idx, true);
                                  }

                                  if (!tab.language.isEmpty())
                                      editor->setLanguage(tab.language);

                                  // loadDocuments() explicitly calls setFocus() so we'll have to undo that.
                                  editor->clearFocus();

                                  if (tab.active) {
                                      // We need to trigger a final call to MainWindow::refreshEditorUiInfo to display
                                      // the correct info on start-up. The easiest way is to emit a cleanChanged()
                                      // event. We already know the state from cacheFileExists — no need for a JS
                                      // round-trip.
                                      emit editor->cleanChanged(!cacheFileExists);
                                  }
                              });

            if (tab.filePath.isEmpty()) {
                loader.setTextCodec(QTextCodec::codecForName("UTF-8")).setBOM(false);
            }

            auto loadedDocs = loader.executeInBackground();

            if (loadedDocs.length() == 0) {
                // For some reason it hasn't been loaded
                continue;
            }

            // We need to set the correct title as soon as possible, otherwise
            // the UI will jump around changing the width of the tabs while they
            // are loading.
            auto loadingEditor = loadedDocs.first().first;
            // Reserve the real document URL before the asynchronous load finishes so a
            // command-line request can reuse this loading tab instead of opening a duplicate.
            if (!tab.filePath.isEmpty()) {
                loadingEditor->setFilePath(fileUrl);
            }
            QString tabText;
            if (tab.filePath.isEmpty()) {
                tabText = docEngine->getNewDocumentName();
            } else {
                tabText = tabW->generateTabTitleForUrl(QUrl(tab.filePath));
            }
            tabW->setTabText(loadingEditor, tabText);

            if (tab.active) {
                activeEditor = loadingEditor;
            }

        } // end for

        // In case a new tabwidget was created but no tabs were actually added to it,
        // we'll attempt to re-use the widget for the next view.
        if (tabW->count() == 0) {
            viewCounter--;
        } else { // Otherwise we finish by making the right tab the currently open one.
            const int activeIndex = tabW->indexOf(activeEditor);
            tabW->setCurrentIndex(activeIndex >= 0 ? activeIndex : 0);
        }

    } // end for

    // Stop if we haven't added any views at all, otherwise we have to clean up after ourselves.
    if (viewCounter <= 0)
        return;

    // Give focus to the first tab widget
    EditorTabWidget* firstTabW = editorContainer->tabWidget(0);
    auto currEd = firstTabW->currentEditor();
    currEd->setFocus();

    // If the last tabwidget still has no tabs in it at this point, we'll have to delete it.
    EditorTabWidget* lastTabW = editorContainer->tabWidget(editorContainer->count() - 1);
    lastTabW->deleteIfEmpty();
}

} // namespace Sessions
