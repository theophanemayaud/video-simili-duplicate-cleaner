#include "mainwindow.h"
#include "prefs.h"
#include <QElapsedTimer>
#include <QProgressDialog>
#include <QPromise>

#include <limits>

MainWindow::MainWindow() : ui(new Ui::MainWindow)
{
    ui->setupUi(this);
    _prefs._mainwPtr = this;

    connect(Message::Get(), &Message::statusMessage, this, &MainWindow::addStatusMessage);
    connect(&_videoDiscoveryWatcher, &QFutureWatcher<VideoDiscoveryResult>::progressTextChanged, this,
            [this](const QString& message) { ui->statusBar->showMessage(message); });
    connect(&_videoDiscoveryWatcher, &QFutureWatcher<VideoDiscoveryResult>::finished, this,
            &MainWindow::videoDiscoveryFinished);

    QFile file(":/version.txt");
    if (file.open(QIODevice::ReadOnly))
        _prefs.appVersion = file.readLine();
    file.close();

    Message::Get()->add(QStringLiteral("%1 v%2").arg(APP_NAME, _prefs.appVersion));

#ifdef Q_OS_MACOS
    // Check mac app store receipt
    QString receiptLocation = QString("%1/../_MASReceipt/receipt").arg(QCoreApplication::applicationDirPath());
    bool foundReceipt = QFile::exists(receiptLocation);
#ifdef QT_DEBUG
    QString boolText = foundReceipt ? "true" : "false";
    addStatusMessage("Receipt is found : " + boolText);
    addStatusMessage("At location : " + receiptLocation);
    addStatusMessage("   ");
#else
    if (foundReceipt == false) {
        exit(
            173); // error code as per apple guideline https://developer.apple.com/library/archive/releasenotes/General/ValidateAppStoreReceipt/Chapters/ValidateLocally.html#//apple_ref/doc/uid/TP40010573-CH1-SW21
    }
#endif
#elif defined(Q_OS_WIN)
    //Might want to so something here, maybe with Qt purchasing library with "app" keyword... ?
    // https://doc.qt.io/qt-5/qtpurchasing-windowsstore.html
#endif

    deleteTemporaryFiles();
    loadExtensions();
    setMatchSimilarityThreshold(this->_prefs.matchSimilarityThreshold());

    ui->blocksizeCombo->addItems({QStringLiteral("2"), QStringLiteral("4"), QStringLiteral("8"), QStringLiteral("16")});
    ui->blocksizeCombo->setCurrentIndex(3);
    Thumbnail thumb;
    for (int i = 0; i < thumb.countModes(); i++)
        ui->selectThumbnails->addItem(thumb.modeName(i));

    for (int i = 0; i <= 5; i++) {
        ui->differentDurationCombo->addItem(QStringLiteral("%1").arg(i));
        ui->sameDurationCombo->addItem(QStringLiteral("%1").arg(i));
    }
    ui->differentDurationCombo->setCurrentIndex(4);
    ui->sameDurationCombo->setCurrentIndex(1);

    ui->directoryBox->setFocus();
    ui->browseFolders->setIcon(ui->browseFolders->style()->standardIcon(QStyle::SP_DirOpenIcon));
#ifndef Q_OS_MACOS
    ui->browseApplePhotos->hide();
#endif
    ui->processedFiles->setVisible(false);
    ui->progressBar->setVisible(false);
    ui->mainToolBar->setVisible(false);

    if (Db::initDbAndCacheLocation(_prefs))
        addStatusMessage("\nCache located at: " + _prefs.cacheFilePathName() + "\n");
    else
        addStatusMessage("\nError accessing cache, will not use any.\n");

    // load saved/default settings
    if (this->_prefs.isVerbose())
        ui->verboseCheckbox->setCheckState(Qt::Checked);
    ui->detectRotatedCopiesCheckbox->setChecked(this->_prefs.detectRotatedCopies());
    QStringList selectedFolders = _prefs.scanLocations();
    selectedFolders.removeAll(QString());
    ui->directoryBox->setText(QDir::toNativeSeparators(selectedFolders.join(QStringLiteral(";"))));

    on_selectThumbnails_activated(this->_prefs.thumbnailsMode());

    setComparisonMode(this->_prefs.comparisonMode());

    setUseCacheOption(this->_prefs.useCacheOption());
    restoreCustomTrashFolder();
    updateErrorVideoActions();

    // Add Cmd+W to quit, default cmd+q already handled by qt on mainwindow
    connect(new QShortcut(QKeySequence::Close, this), &QShortcut::activated, this, &QApplication::quit);
}

MainWindow::~MainWindow()
{
    // The discovery callback reads _cancelVideoDiscovery, so keep this object alive until the worker has observed
    // cancellation and returned its partial result.
    _cancelVideoDiscovery = true;
    _videoDiscoveryWatcher.waitForFinished();
    deleteTemporaryFiles();
    delete ui;
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    _windowClosing = true;
    _stopVideoProcessing = true;
    _cancelVideoDiscovery = true;
    QMainWindow::closeEvent(event);
}

void MainWindow::deleteTemporaryFiles() const
{
    QDir tempDir = QDir::tempPath(); //QTemporaryDir remains if program force quit
    tempDir.setFilter(QDir::Dirs | QDir::NoDotAndDotDot);
    QDirIterator iter(tempDir);
    while (iter.hasNext()) {
        QDir dir = iter.next();
        if (dir.dirName().compare(QStringLiteral("DupVids-")) == 1) //TODO : temporary vids have new identifier...
            dir.removeRecursively();
    }
}

void MainWindow::loadExtensions()
{
    _extensionList = loadVideoExtensionFilters();
    if (_extensionList.isEmpty()) {
        addStatusMessage(QStringLiteral("Error: extensions.ini not found. No video file will be searched."));
        return;
    }

    addStatusMessage(QStringLiteral("Currently supported file extensions:"));
    QStringList displayExtensions = _extensionList;
    for (QString& extension : displayExtensions)
        extension.remove(u'*');
    addStatusMessage(displayExtensions.join(u' '));
}

// ---------------------------------------------------------------------------------------------
// -----------------------START: add scan locations  -------------------------------------------
void MainWindow::on_browseFolders_clicked()
{
    QString dir = this->_prefs.browseFoldersLastPath();
    if (dir.isEmpty())
        dir = QStandardPaths::standardLocations(QStandardPaths::MoviesLocation).first();

    dir = QFileDialog::getExistingDirectory(ui->browseFolders, QByteArrayLiteral("Open folder"),
                                            dir /*defines where the chooser opens at*/,
                                            QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (dir.isEmpty()) { //empty because error or none chosen in dialog
        return;
    }
    ui->directoryBox->insert(QStringLiteral(";%1").arg(QDir::toNativeSeparators(dir)));
    ui->directoryBox->setFocus();
    this->_prefs.browseFoldersLastPath(dir);
}

void MainWindow::dropEvent(QDropEvent* event)
{
    const QString fileName = event->mimeData()->urls().first().toLocalFile();
    const QFileInfo file(fileName);
    if (file.isDir())
        ui->directoryBox->insert(QStringLiteral(";%1").arg(QDir::toNativeSeparators(fileName)));
}

void MainWindow::on_browseApplePhotos_clicked()
{
    QString dir = this->_prefs.browseApplePhotosLastPath();
    if (dir.isEmpty())
        dir = QStandardPaths::standardLocations(QStandardPaths::PicturesLocation).first();

    const QString path = QFileDialog::getOpenFileName(
        ui->browseFolders, QByteArrayLiteral("Select Apple Photos Library"), dir /*defines where the chooser opens at*/,
        tr("Apple Photos Library (*.photoslibrary)"));
    if (path.isEmpty()) { //empty because error or none chosen in dialog
        return;
    }
    ui->directoryBox->insert(QStringLiteral(";%1").arg(QDir::toNativeSeparators(path)));
    ui->directoryBox->setFocus();
    this->_prefs.browseApplePhotosLastPath(QFileInfo(path).absolutePath());
}
// ----------------------- END: add scan locations ---------------------------------------------
// ---------------------------------------------------------------------------------------------

void MainWindow::on_directoryBox_textChanged(const QString& arg1)
{
    this->shouldScan = true; // reset to true, as we are changing directories
    // Qt persists the native picker grants separately; these settings only store the selection.
    this->_prefs.scanLocations(arg1.split(QStringLiteral(";"), Qt::SkipEmptyParts));
}

void MainWindow::on_findDuplicates_clicked()
{
    if (ui->findDuplicates->text() == "Stop") //pressing "find duplicates" button will morph into a
    {                                         //stop button. a lengthy search can thus be stopped.
        if (_videoDiscoveryWatcher.isRunning())
            _cancelVideoDiscovery = true;
        else
            _stopVideoProcessing = true;
        return;
    }
    if (_extensionList.isEmpty()) {
        addStatusMessage(
            QStringLiteral("Error: No extensions found in extensions.ini. No video file will be searched."));
        return;
    }
    ui->findDuplicates->setText(QStringLiteral("Stop"));
    _stopVideoProcessing = false;

    if (_videoList.count() == 0)
        this->shouldScan = true;

    if (this->shouldScan == false) {
        auto question = QMessageBox(this);
        question.setWindowTitle("Rescan?");
        question.setText(
            QStringLiteral("Do you want to rescan the videos or reopen the results of the last %1 scanned videos?")
                .arg(_videoList.count()));
        // display Rescan button as default and Reopen as escape button
        question.addButton("Rescan", QMessageBox::YesRole);
        question.addButton("Reopen", QMessageBox::NoRole);
        question.exec();
        if (question.clickedButton()->text() == "Rescan")
            this->shouldScan = true;
    }

    if (this->shouldScan) {
        addStatusMessage(QStringLiteral("\n\rSearching for videos..."));
        ui->statusBar->showMessage(QStringLiteral("Searching for videos..."));
        ui->statusBar->setVisible(true);

        for (const auto& video : _videoList) //new search: delete videos from previous search
            delete video;
        _videoList.clear();
        _everyVideo.clear();

        const QString foldersToSearch = ui->directoryBox->text();
        const QStringList directories = foldersToSearch.split(QStringLiteral(";"));
#ifdef Q_OS_MACOS
        for (const QString& directory : directories) {
            if (directory.isEmpty() || !QFileInfo(directory).isDir())
                continue;
            const QString accessError = _sourceDirectoryAccess.retainDirectory(directory);
            if (!accessError.isEmpty()) {
                addStatusMessage(QStringLiteral("Cannot access folder %1: %2. Select it again using the folder button.")
                                     .arg(directory, accessError));
                finishFindDuplicates();
                return;
            }
        }
#endif
        Message::Get()->add(QStringLiteral("Re scanning: %1").arg(directories.join(", ")));
        if (this->_prefs.useCacheOption() != Prefs::CACHE_ONLY) {
            startVideoDiscovery(directories);
            return;
        }
        else
            _everyVideo = Db(_prefs.cacheFilePathName()).getCachedVideoPathnamesInFolders(directories);

        processVideos();
    }

    finishFindDuplicates();
}

void MainWindow::finishFindDuplicates()
{
    if (_videoList.count() > 1) {
        this->_comparison = new Comparison(this->_videoList, this->_prefs, this->geometry());
        this->_comparison->hide();
        if (this->shouldScan) {
            this->_comparison
                ->reportMatchingVideos(); // used to be done in background to speedup, but disabled as it was not easy to report on and was causing problems with comparison window (non const function)
            this->_comparison->exec();
        }
        else
            _comparison->exec();

        delete _comparison;
        _comparison = nullptr;
    }

    ui->findDuplicates->setText(QStringLiteral("Find duplicates"));
    ui->findDuplicates->setDisabled(false);
    ui->directoryBox->setDisabled(false);
    ui->browseFolders->setDisabled(false);
    ui->browseApplePhotos->setDisabled(false);
    this->shouldScan = false; //set to false, as we are done scanning
}

void MainWindow::startVideoDiscovery(const QStringList& directories)
{
    ui->directoryBox->setDisabled(true);
    ui->browseFolders->setDisabled(true);
    ui->browseApplePhotos->setDisabled(true);

    _cancelVideoDiscovery = false;
    const QStringList extensionFilters = _extensionList;

    _videoDiscoveryWatcher.setFuture(QtConcurrent::run([this, directories,
                                                        extensionFilters](QPromise<VideoDiscoveryResult>& promise) {
        promise.setProgressRange(0, std::numeric_limits<int>::max());
        QElapsedTimer progressTimer;
        progressTimer.start();
        int progressSequence = 0;

        VideoDiscoveryResult result =
            discoverVideos(directories, extensionFilters, [&](int videoCount, const QString& path) {
                if (_cancelVideoDiscovery)
                    return false;

                // Human-readable progress does not benefit from repainting at display refresh rate. Ten updates per
                // second stay responsive while avoiding timer churn and event processing for every discovered video.
                if (progressTimer.elapsed() >= 100) {
                    promise.setProgressValueAndText(
                        ++progressSequence,
                        QStringLiteral("Found %1 videos | %2").arg(videoCount).arg(QDir::toNativeSeparators(path)));
                    progressTimer.restart();
                }
                return true;
            });
        promise.addResult(std::move(result));
    }));
}

void MainWindow::videoDiscoveryFinished()
{
    if (_windowClosing)
        return;

    VideoDiscoveryResult result = _videoDiscoveryWatcher.result();
    _everyVideo = std::move(result.videos);
    const QStringList missingDirectories = std::move(result.missingDirectories);

    for (const QString& missingDirectory : missingDirectories)
        addStatusMessage(QStringLiteral("Cannot find folder: %1").arg(missingDirectory));
    if (!missingDirectories.isEmpty())
        ui->statusBar->showMessage(
            QStringLiteral("Cannot find folder: %1").arg(missingDirectories.join(QStringLiteral(" "))));

    // Preserve the existing Stop behavior: process and compare videos found before directory discovery stopped.
    processVideos();
    finishFindDuplicates();
}

void MainWindow::processVideos()
{
    _prefs._numberOfVideos = _everyVideo.count();
    if (this->_prefs.useCacheOption() != Prefs::CACHE_ONLY)
        addStatusMessage(QStringLiteral("\nFound %1 video file(s):\n").arg(_prefs._numberOfVideos));
    else
        addStatusMessage(QStringLiteral("\nFound %1 cached video file(s):\n").arg(_prefs._numberOfVideos));
    if (_prefs._numberOfVideos > 0) {
        ui->selectThumbnails->setDisabled(true);
        ui->detectRotatedCopiesCheckbox->setDisabled(true);
        ui->processedFiles->setVisible(true);
        if (this->_prefs.useCacheOption() != Prefs::CACHE_ONLY)
            ui->processedFiles->setText(QStringLiteral("0/%1").arg(_prefs._numberOfVideos));
        else
            ui->processedFiles->setText(QStringLiteral("Loading cache 0/%1").arg(_prefs._numberOfVideos));
        if (ui->statusBar->currentMessage().indexOf(QStringLiteral("Cannot find folder")) == -1)
            ui->statusBar->setVisible(false);
        ui->progressBar->setVisible(true);
        ui->progressBar->setValue(0);
        ui->progressBar->setMaximum(_prefs._numberOfVideos);
        ui->statusBox->verticalScrollBar()->triggerAction(QScrollBar::SliderToMaximum);
    }
    else {
        // Nothing to process, so "Searching for videos..." has to go: leaving it up makes an idle window look like it
        // is still scanning. A missing-folder warning is the one message worth keeping on screen.
        if (ui->statusBar->currentMessage().indexOf(QStringLiteral("Cannot find folder")) == -1) {
            ui->statusBar->clearMessage();
            ui->statusBar->setVisible(false);
        }
        return;
    }

    // Process videos using QtConcurrent
    // for reproduceability and easier user experience, we want to process videos in alphabetical order
    QStringList sortedVids = QStringList(_everyVideo.begin(), _everyVideo.end());
    sortedVids.sort(Qt::CaseInsensitive);

    QVector<QFuture<Video::ProcessingResult>> activeFutures;

    // Submit videos to QtConcurrent which uses global thread pool, by default threads set to number of cores
    int maxParallelTasks = QThreadPool::globalInstance()->maxThreadCount();
    if (maxParallelTasks <= 1) { // if set to 1, qt was probably unable to detect the number of cores
        maxParallelTasks = 4;
        addStatusMessage(QString("Warning: No ideal thread count found, using %1 threads.").arg(maxParallelTasks));
    }
    else
        addStatusMessage(QString("Using %1 threads for video processing.").arg(maxParallelTasks));
    // maxParallelTasks = 1; // for local debugging if parallelism is causing issues

    for (auto& vidIter : sortedVids) {
        // Wait if we have too many active tasks
        while (activeFutures.size() >= 2 * maxParallelTasks)
        { // double to schedule some tasks in advance so QT can immediately run them when a thread frees up
            if (this->_stopVideoProcessing)
                break;
            // Check completed futures and process their results
            for (int i = activeFutures.size() - 1; i >= 0; --i) { // reverse iteration as we remove in place from list
                if (activeFutures[i].isFinished()) {
                    Video::ProcessingResult result = activeFutures.takeAt(i).result();
                    if (result.success)
                        addVideo(result.video);
                    else
                        removeVideo(result.video, result.errorMsg);
                }
            }
            QApplication::processEvents();
            QThread::msleep(10); // Small sleep to avoid busy-waiting
        }

        if (this->_stopVideoProcessing)
            break;

        // Create video and submit for processing
        Video* video = new Video(_prefs, vidIter);
        QFuture<Video::ProcessingResult> future = QtConcurrent::run([video]() { return video->process(); });
        activeFutures.append(future);

        QApplication::processEvents();
    }

    // Wait for all remaining futures to complete
    QProgressDialog progress("Waiting for video(s) still processing", QString(), 0, activeFutures.size(), this);
    progress.setWindowModality(Qt::WindowModal);

    // Process remaining futures
    // Start timer so that if it takes too long, we simply ignore the remaining ones
    // Leading to a small memory leak, but it's not a big deal as it's only a few videos.
    QElapsedTimer timer;
    timer.start();
    while (!activeFutures.isEmpty()) {
        if (this->_stopVideoProcessing && this->ui->findDuplicates->isEnabled()) {
            this->ui->findDuplicates->setText(QStringLiteral("Stopping..."));
            this->ui->findDuplicates->setDisabled(true);
        }

        for (int i = activeFutures.size() - 1; i >= 0; --i) { // reverse iteration as we remove in place from list
            if (activeFutures[i].isFinished()) {
                Video::ProcessingResult result = activeFutures.takeAt(i).result();
                if (result.success)
                    addVideo(result.video);
                else
                    removeVideo(result.video, result.errorMsg);
            }
        }
        progress.setValue(progress.maximum() - activeFutures.size());
        QApplication::processEvents();
        if (this->_stopVideoProcessing && timer.elapsed() > 60000) { // 60 seconds
            // Memory leak occurs here but that's small enough to not be a big deal.
            addStatusMessage(QString("Warning: Video processing took too long after user pressed stop (more than 60 "
                                     "seconds), ignoring remaining ones."));
            break;
        }
        QThread::msleep(10); // Small sleep to avoid busy-waiting
    }

    QApplication::processEvents(); // process any remaining signals

    ui->selectThumbnails->setDisabled(false);
    ui->detectRotatedCopiesCheckbox->setDisabled(false);
    ui->processedFiles->setVisible(false);
    ui->progressBar->setVisible(false);
    ui->statusBar->setVisible(false);
    _prefs._numberOfVideos = _videoList.count(); //minus rejected ones now
    videoSummary();
}

void MainWindow::videoSummary()
{
    if (_rejectedVideos.empty())
        addStatusMessage(QStringLiteral("\n\r%1 intact video(s) found").arg(_prefs._numberOfVideos));
    else {
        addStatusMessage(QStringLiteral("\n\r%1 intact video(s) out of %2 total")
                             .arg(_prefs._numberOfVideos)
                             .arg(_everyVideo.count()));
        //Following prints are not necessary as it already prints each error as it happens.
        //        addStatusMessage(QStringLiteral("\nThe following %1 video(s) could not be added due to errors:")
        //                         .arg(_rejectedVideos.count()));
        //        for(const auto &filename : _rejectedVideos)
        //            addStatusMessage(filename);
    }
    _rejectedVideos.clear();
}

void MainWindow::addStatusMessage(const QString& message) const
{
    ui->statusBox->append(message);

    if (this->_prefs.isVerbose()) {
        QDir cacheFolder = QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
        if (!cacheFolder.exists())
            QDir().mkpath(cacheFolder.path());
        static QFile logFile(QStringLiteral("%1/%2_%3.vsdc.logs.txt")
                                 .arg(cacheFolder.path(), this->_prefs.appVersion.trimmed(),
                                      QDateTime::currentDateTime().toString("yyyy-MM-dd hh_mm")));
        static QTextStream logStream;
        if (!logFile.isOpen()) {
            // Open the file in Append mode and keep it open
            if (!logFile.open(QIODevice::Append | QIODevice::Text)) {
                ui->statusBox->append("Failed to open log file");
            }
            else {
                // Initialize the QTextStream using the open file
                logStream.setDevice(&logFile);
            }
        }
        else {
            logStream << QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss.zzz") << "->" << message
                      << Qt::endl;
        }
    }

    ui->statusBox->repaint();
#ifdef VID_SIMILI_IN_TESTS
    qDebug() << message;
#endif
}

void MainWindow::addVideo(Video* addMe)
{
    if (this->_prefs.isVerbose()) {
        addStatusMessage(QStringLiteral("[%1] SUCCESS %2")
                             .arg(QTime::currentTime().toString(), QDir::toNativeSeparators(addMe->_filePathName)));
    }
    ui->progressBar->setValue(ui->progressBar->value() + 1);
    if (this->_prefs.useCacheOption() != Prefs::CACHE_ONLY)
        ui->processedFiles->setText(
            QStringLiteral("%1/%2").arg(ui->progressBar->value()).arg(ui->progressBar->maximum()));
    else
        ui->processedFiles->setText(
            QStringLiteral("Loading cache %1/%2").arg(ui->progressBar->value()).arg(ui->progressBar->maximum()));

    _videoList << addMe;
}

void MainWindow::removeVideo(Video* deleteMe, QString errorMsg)
{
    if (deleteMe != nullptr) {
        addStatusMessage(QStringLiteral("[%1] ERROR with %2 : %3")
                             .arg(QTime::currentTime().toString())
                             .arg(QDir::toNativeSeparators(deleteMe->_filePathName))
                             .arg(errorMsg));
        ui->progressBar->setValue(ui->progressBar->value() + 1);
        ui->processedFiles->setText(
            QStringLiteral("%1/%2").arg(ui->progressBar->value()).arg(ui->progressBar->maximum()));
        _rejectedVideos << QDir::toNativeSeparators(deleteMe->_filePathName);
        if (_prefs.errorVideoMode() == Prefs::MOVE_ERROR_VIDEOS)
            moveErrorVideoToSelectedFolder(deleteMe->_filePathName);
        delete deleteMe;
    }
    else {
        qCritical() << Q_FUNC_INFO << ": attempted to delete deleteMe but is already null";
    }
}

void MainWindow::on_actionAbout_triggered()
{
    QDesktopServices::openUrl(QUrl("https://theophanemayaud.github.io/video-simili-duplicate-cleaner/"));
}

void MainWindow::on_actionEmpty_cache_triggered()
{
    if (Db::emptyAllDb(_prefs))
        addStatusMessage(QString("\nEmptied cache at:  %1\n").arg(_prefs.cacheFilePathName()));
    else
        addStatusMessage(QString("\nFailed to empty cache at:  %1\n").arg(_prefs.cacheFilePathName()));
}

void MainWindow::on_actionSet_custom_cache_location_triggered()
{
    if (Db::initCustomDbAndCacheLocation(_prefs))
        addStatusMessage(QString("\nCache now used:  %1\n").arg(_prefs.cacheFilePathName()));
    else
        addStatusMessage(QString("\nError selecting custom cache. Probably no cache now.\n"));
}

void MainWindow::on_actionRestore_all_settings_triggered()
{
    addStatusMessage("\nRestoring all settings...");

    this->_prefs.resetSettings();

    on_actionRestore_default_cache_location_triggered();

    on_actionRestoreMoveToTrash_triggered();
    on_actionRestore_simple_skip_of_error_videos_triggered();
    ui->verboseCheckbox->setCheckState(Qt::Unchecked);
    ui->detectRotatedCopiesCheckbox->setChecked(false);

    this->ui->directoryBox->clear();

    on_selectThumbnails_activated(cutEnds);

    setComparisonMode(this->_prefs.comparisonMode());

    setMatchSimilarityThreshold(this->_prefs.matchSimilarityThreshold());

    setUseCacheOption(this->_prefs.useCacheOption());

    addStatusMessage(""); // empty new line after all settings cleared messages
}

void MainWindow::on_actionRestore_default_cache_location_triggered()
{
    _prefs.cacheFilePathName("");
    if (Db::initDbAndCacheLocation(_prefs))
        addStatusMessage("Cache restored to: " + _prefs.cacheFilePathName());
    else
        addStatusMessage("Error restoring default cache. Probably no cache now.");
}

void MainWindow::on_actionCredits_triggered()
{
    QFile file(":/CREDITS.md");
    QString credits = "undefined";
    if (file.open(QIODevice::ReadOnly))
        credits = file.readAll();
    file.close();

    QWidget* ui_credits = new QWidget;
    ui_credits->setWindowTitle("Credits");
    QVBoxLayout* layout = new QVBoxLayout(ui_credits);
    layout->setContentsMargins(0, 0, 0, 0);
    QTextEdit* label = new QTextEdit(ui_credits);
    label->setDisabled(true);
    label->setMarkdown(credits);
    label->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    label->setMinimumSize(ui->centralWidget->size());
    layout->addWidget(label);

    ui_credits->setLayout(layout);
    ui_credits->show();
}

void MainWindow::on_actionContact_triggered()
{
    QDesktopServices::openUrl(QUrl("https://github.com/theophanemayaud/video-simili-duplicate-cleaner/discussions"));
}

// ----------------------------------------------------------------------------
// ------------------- BEGIN: File deletion configuration methods -----------
void MainWindow::on_actionChange_trash_folder_triggered()
{
    // initially, files will be moved to trash. With this button, another folder can be selected
    // into which to move files upon removal, instead of trash.
    const auto standardVideosFolders = QStandardPaths::standardLocations(QStandardPaths::MoviesLocation);
    QString dir = QFileDialog::getExistingDirectory(
        ui->browseFolders, QByteArrayLiteral("Open folder"),
        standardVideosFolders.isEmpty() ? QDir::homePath()
                                        : standardVideosFolders.first() /*defines where the chooser opens at*/,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (dir.isEmpty()) { //empty because error or none chosen in dialog
        QMessageBox::information(this, "", "The folder selected seems not defined, try another one");
        return;
    }
    if (!QDir(dir).exists()) { // we must make sure it exists, or we fail and reset to default root (signals trash)
        QMessageBox::information(this, "", "The folder selected doesn't seem to exist, please create it first");
        return;
    }
    _prefs.customTrashFolder(QDir(dir));
    // we successfully set custom trash location
    _prefs.delMode = Prefs::CUSTOM_TRASH;
    updateTrashActions();
}

void MainWindow::on_actionEnable_direct_deletion_instead_of_trash_triggered()
{
    _prefs.delMode = Prefs::DIRECT_DELETION;
    _prefs.clearCustomTrashFolder();
    updateTrashActions();
}

void MainWindow::on_actionRestoreMoveToTrash_triggered()
{
    // A  click on this button restores the default "trash" as "move to trash" destination
    // here we must restore the default "move to trash" behavior
    _prefs.delMode = Prefs::STANDARD_TRASH;
    _prefs.clearCustomTrashFolder();
    updateTrashActions();
    addStatusMessage(QString("Removed files will be moved to trash"));
}

void MainWindow::updateTrashActions()
{
    ui->actionChange_trash_folder->setEnabled(_prefs.delMode != Prefs::CUSTOM_TRASH);
    ui->actionEnable_direct_deletion_instead_of_trash->setEnabled(_prefs.delMode != Prefs::DIRECT_DELETION);
    ui->actionRestoreMoveToTrash->setEnabled(_prefs.delMode != Prefs::STANDARD_TRASH);
    if (_prefs.delMode == Prefs::CUSTOM_TRASH) {
        addStatusMessage(QString("Removed files will be moved to %1 folder instead of trash")
                             .arg(_prefs.customTrashFolder().absolutePath()));
    }
    else if (_prefs.delMode == Prefs::DIRECT_DELETION) {
        addStatusMessage("Removed files will be deleted directly and completely. Be extra careful what you do !");
    }
}

void MainWindow::restoreCustomTrashFolder()
{
    if (!_prefs.hasCustomTrashFolder())
        return;

    _prefs.delMode = Prefs::CUSTOM_TRASH;
    updateTrashActions();
}
// ------------------- END: File deletion configuration methods -----------
// ------------------------------------------------------------------------

// ----------------------------------------------------------------------------
// ------------------- BEGIN: Error video handling configuration methods ------
void MainWindow::updateErrorVideoActions()
{
    const bool moveErrorVideos = _prefs.errorVideoMode() == Prefs::MOVE_ERROR_VIDEOS;
    ui->actionSelect_folder_to_move_error_videos->setEnabled(!moveErrorVideos);
    ui->actionRestore_simple_skip_of_error_videos->setEnabled(moveErrorVideos);

    if (moveErrorVideos) {
        addStatusMessage(
            QString("Error videos will be moved to %1").arg(_prefs.moveErrorVideosToFolder().absolutePath()));
    }
}

void MainWindow::on_actionSelect_folder_to_move_error_videos_triggered()
{
    const auto standardVideosFolders = QStandardPaths::standardLocations(QStandardPaths::MoviesLocation);
    QString dir = QFileDialog::getExistingDirectory(
        ui->browseFolders, QByteArrayLiteral("Open folder"),
        standardVideosFolders.isEmpty() ? QDir::homePath()
                                        : standardVideosFolders.first() /*defines where the chooser opens at*/,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (dir.isEmpty()) { //empty because error or none chosen in dialog
        QMessageBox::information(this, "", "The folder selected seems not defined, try another one");
        return;
    }
    if (!QDir(dir).exists()) {
        QMessageBox::information(this, "", "The folder selected doesn't seem to exist, please create it first");
        return;
    }

    _prefs.moveErrorVideosToFolder(QDir(dir));
    updateErrorVideoActions();
}

void MainWindow::on_actionRestore_simple_skip_of_error_videos_triggered()
{
    _prefs.clearErrorVideosFolder();
    updateErrorVideoActions();
    addStatusMessage(QString("Error videos will now be skipped and left untouched"));
}

void MainWindow::moveErrorVideoToSelectedFolder(const QString& filePathName)
{
#ifdef Q_OS_MACOS
    if (!applePhotosLibraryOf(filePathName).isEmpty()) {
        addStatusMessage(
            QString("Skipped moving Apple Photos Library error video %1").arg(QDir::toNativeSeparators(filePathName)));
        return;
    }
#endif
    if (_prefs.errorVideoMode() == Prefs::SKIP_ERROR_VIDEOS) {
        addStatusMessage(
            QString("Error moving %1: no error videos folder is selected").arg(QDir::toNativeSeparators(filePathName)));
        return;
    }
    const QDir moveErrorVideosToFolder = _prefs.moveErrorVideosToFolder();
    if (!moveErrorVideosToFolder.exists()) {
        addStatusMessage(QString("Error moving %1: selected error videos folder does not exist")
                             .arg(QDir::toNativeSeparators(filePathName)));
        return;
    }

    const QFileInfo fileInfo(filePathName);
    if (!fileInfo.exists()) {
        addStatusMessage(QString("Error moving %1: file does not exist").arg(QDir::toNativeSeparators(filePathName)));
        return;
    }

    QFileInfo newFileInfo(moveErrorVideosToFolder, fileInfo.fileName());
    if (newFileInfo.exists()) {
        bool foundAvailableName = false;
        for (int suffix = 1; suffix <= 100; suffix++) {
            QString replacementName = QStringLiteral("%1-%2").arg(fileInfo.completeBaseName()).arg(suffix);
            if (!fileInfo.suffix().isEmpty())
                replacementName += "." + fileInfo.suffix();
            newFileInfo.setFile(moveErrorVideosToFolder, replacementName);
            if (!newFileInfo.exists()) {
                foundAvailableName = true;
                break;
            }
        }
        if (!foundAvailableName) {
            addStatusMessage(
                QString("Error moving %1: could not find an available filename in selected error videos folder")
                    .arg(QDir::toNativeSeparators(filePathName)));
            return;
        }
    }
    QFile sourceFile(filePathName);
    if (!sourceFile.rename(newFileInfo.absoluteFilePath())) {
        addStatusMessage(QString("Error moving %1 to selected error videos folder: %2")
                             .arg(QDir::toNativeSeparators(filePathName), sourceFile.errorString()));
        return;
    }

    Db(_prefs.cacheFilePathName()).removeVideo(filePathName);
    addStatusMessage(
        QString("Moved error video %1 to %2")
            .arg(QDir::toNativeSeparators(filePathName), QDir::toNativeSeparators(newFileInfo.absoluteFilePath())));
}
// ------------------- END: Error video configuration methods -----------
// ----------------------------------------------------------------------------

void MainWindow::on_actionDelete_log_files_triggered()
{
    QDir logsFolder = QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
    // Check if the directory exists
    if (!logsFolder.exists()) {
        addStatusMessage(QString("Logs folder does not exist: %1").arg(logsFolder.absolutePath()));
        return;
    }

    // List all .txt files in the cache folder
    QStringList txtFiles = logsFolder.entryList(QStringList() << "*.vsdc.logs.txt", QDir::Files);

    if (txtFiles.isEmpty())
        addStatusMessage(QString("No log files found in logs folder: %1").arg(logsFolder.absolutePath()));

    // Loop through the list of .txt files and delete them
    for (const QString& fileName : txtFiles) {
        QString filePath = logsFolder.absoluteFilePath(fileName); // Get the full file path
        if (QFile::remove(filePath))
            addStatusMessage(QString("Deleted log file: %1").arg(filePath));
        else
            addStatusMessage(QString("Failed to delete log file: %1").arg(filePath));
    }
}

void MainWindow::on_actionOpen_logs_folder_triggered()
{
    QDir logsFolder = QDir(QStandardPaths::writableLocation(QStandardPaths::CacheLocation));
    if (!logsFolder.exists()) {
        addStatusMessage(QString("Logs folder does not exist: %1").arg(logsFolder.absolutePath()));
        return;
    }

#ifdef Q_OS_WIN
    QProcess::startDetached("explorer", {"/select,", logsFolder.absolutePath()});
#elif defined(Q_OS_MACOS)
    QProcess::startDetached("open", QStringList() << logsFolder.absolutePath());
#elif defined(Q_OS_LINUX)
    // Qt 6 defines Q_OS_LINUX, not Q_OS_X11. QDesktopServices opens the folder in
    // the desktop file manager without treating a quoted xdg-open string as the program name.
    QDesktopServices::openUrl(QUrl::fromLocalFile(logsFolder.absolutePath()));
#endif
}

// ----------------------------------------------------------------------------
// ------------------- BEGIN: Scan settings -----------------------------------
void MainWindow::setComparisonMode(const int& mode)
{ // slot used from comparison.cpp to stay in sync
    this->_prefs.comparisonMode(static_cast<Prefs::VisualComparisonModes>(mode));
    if (mode == Prefs::_PHASH)
        ui->selectPhash->setChecked(true);
    else
        ui->selectSSIM->setChecked(true);
    ui->directoryBox->setFocus();
}
void MainWindow::on_selectThumbnails_activated(const int& index)
{
    this->shouldScan = true; // reset to true, as we are changing the mode
    this->_prefs.thumbnailsMode(index);
    this->ui->directoryBox->setFocus();
    this->ui->selectThumbnails->setCurrentIndex(
        index); // set even if was just selected as function is also called in code
    if (index == cutEnds)
        this->ui->differentDurationCombo->setCurrentIndex(
            0); // cutends already implicitely raises bar for duration, so no need to adjust threshold higher
}
void MainWindow::on_selectPhash_clicked(const bool& checked)
{
    if (checked)
        setComparisonMode(Prefs::_PHASH);
}
void MainWindow::on_selectSSIM_clicked(const bool& checked)
{
    if (checked)
        setComparisonMode(_prefs._SSIM);
}
void MainWindow::on_blocksizeCombo_activated(const int& index)
{
    _prefs._ssimBlockSize = static_cast<int>(pow(2, index + 1));
    ui->directoryBox->setFocus();
}
void MainWindow::on_differentDurationCombo_activated(const int& index)
{
    _prefs._differentDurationModifier = index;
    ui->directoryBox->setFocus();
}
void MainWindow::on_sameDurationCombo_activated(const int& index)
{
    _prefs._sameDurationModifier = index;
    ui->directoryBox->setFocus();
}
void MainWindow::on_thresholdSlider_valueChanged(const int& value)
{
    setMatchSimilarityThreshold(value);
    ui->directoryBox->setFocus();
}
void MainWindow::setMatchSimilarityThreshold(const int& value)
{
    this->_prefs.matchSimilarityThreshold(value);

    _prefs._thresholdSSIM = value / 100.0;
    const int matchingBitsOf64 = static_cast<int>(round(64 * _prefs._thresholdSSIM));
    _prefs._thresholdPhash = matchingBitsOf64;

    this->ui->thresholdSlider->setValue(value);
    this->ui->threshPercent->setNum(value);
    const QString thresholdMessage =
        QStringLiteral("Threshold: %1% (%2/64 bits = match)   Default: %3%\n"
                       "Smaller: less strict, can match different videos (false positive)\n"
                       "Larger: more strict, can miss identical videos (false negative)")
            .arg(value)
            .arg(matchingBitsOf64)
            .arg((int)(100 * Prefs::DEFAULT_SSIM_THRESHOLD + 0.5));
    ui->thresholdSlider->setToolTip(thresholdMessage);
}
void MainWindow::setUseCacheOption(Prefs::USE_CACHE_OPTION opt)
{
    this->_prefs.useCacheOption(opt);
    switch (opt) {
    case Prefs::NO_CACHE:
        this->ui->radio_UseCacheNo->setChecked(true);
        break;
    case Prefs::CACHE_ONLY:
        this->ui->radio_UseCacheOnly->setChecked(true);
        break;
    default:
        this->ui->radio_UseCacheYes->setChecked(true);
        break;
    }
}
// ------------------- END: Scan settings -------------------------------------
// ----------------------------------------------------------------------------
