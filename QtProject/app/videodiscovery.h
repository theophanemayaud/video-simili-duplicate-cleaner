#ifndef VIDEODISCOVERY_H
#define VIDEODISCOVERY_H

#include <QSet>
#include <QStringList>

#include <functional>

struct VideoDiscoveryResult {
    QSet<QString> videos;
    QStringList missingDirectories;
    bool cancelled = false;
};

using VideoDiscoveryProgress = std::function<bool(int videoCount, const QString& path)>;

// Apple Photos library paths are recognised from whole path components, never from a substring: a folder merely
// named like "Photos.photoslibrary-backup" is an ordinary folder. Matching ignores case so a renamed bundle is still
// protected, since deleting files inside a library corrupts it.
// Returns the path of the .photoslibrary bundle that contains filePath, or an empty string when there is none.
QString applePhotosLibraryOf(const QString& filePath);
// True only for files under the bundle's top-level originals/ folder, the one place Photos keeps real assets;
// anything else in a bundle is a derivative, thumbnail or cache Photos regenerates.
bool isApplePhotosOriginal(const QString& filePath);

// Loads the "*.ext" filters bundled in extensions.ini. Keeping parsing beside discovery gives the app and corpus
// tests one definition of which files are videos.
QStringList loadVideoExtensionFilters();

// extensionFilters holds the "*.ext" globs from extensions.ini; only the extension part is significant and it is
// matched case-insensitively. reportProgress is called for every entry seen and stops the walk when it returns false.
VideoDiscoveryResult discoverVideos(const QStringList& directories, const QStringList& extensionFilters,
                                    const VideoDiscoveryProgress& reportProgress = {});

#endif // VIDEODISCOVERY_H
