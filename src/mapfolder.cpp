#include "mapfolder.h"

#include "workingcopies.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QVariantMap>

#include <functional>

#ifdef Q_OS_ANDROID
#include <QJniObject>
#endif
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

const QString kExtension = QStringLiteral(".mentis");
const QString kPartial = QStringLiteral(".part");
const QString kSettingsKey = QStringLiteral("mentisFolder");
const QString kTreeKey = QStringLiteral("mentisFolderTree");  // FEAT-136: the picker's tree URI
const QString kPendingMovesKey = QStringLiteral("mentisFolderPendingMoves");  // map -> target folder
const QString kCopiesGroup = QStringLiteral("mentisFolderCopies/");  // original's SHA-256 -> its copy
const QString kFolderFile = QStringLiteral(".mentis-folder");  // FEAT-107: the folder's colour

#ifdef Q_OS_WIN
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseInsensitive;
#else
constexpr Qt::CaseSensitivity kPathCase = Qt::CaseSensitive;
#endif

QByteArray sha256Of(QFile &file) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    return hash.addData(&file) ? hash.result() : QByteArray();
}

QString absolutePath(const QString &path) {
    if (MapFolder::isContentPath(path)) return MapFolder::cleanPath(path);
    return QDir::cleanPath(QFileInfo(path).absoluteFilePath());
}

// A folder for the user: its name for a content folder (its URI says nothing to a person).
QString shown(const QString &path) {
    return MapFolder::isContentPath(path) ? MapFolder::displayName(path) : QDir::toNativeSeparators(path);
}

// Writing a file is the only reliable test: QFileInfo::isWritable ignores the Windows ACLs unless
// qt_ntfs_permission_lookup is on (https://doc.qt.io/qt-6/qfileinfo.html#ntfs-permissions).
bool writableDirectory(const QString &path) {
    QTemporaryFile probe(QDir(path).filePath(QStringLiteral(".mentis-write-test-XXXXXX")));
    return probe.open();
}

bool usable(const QString &path, QString *warning) {
    if (MapFolder::isContentPath(path)) {
        // The picker's folder is never made again: gone or no longer allowed, the user chooses anew.
        // Its permission is a write permission (chosenTree), so no write test.
        if (QFileInfo(path).isDir()) return true;
        *warning = MapFolder::tr("The Mentis folder %1 cannot be reached.").arg(shown(path));
        return false;
    }
    const QFileInfo info(path);
    if (!info.exists()) {
        // A missing folder is made again only when its parent is there (not on a removed disk).
        if (!info.absoluteDir().exists() || !QDir().mkdir(info.absoluteFilePath())) {
            *warning = MapFolder::tr("The Mentis folder %1 cannot be reached.").arg(shown(path));
            return false;
        }
    } else if (!info.isDir() || !writableDirectory(path)) {
        *warning = MapFolder::tr("The Mentis folder %1 cannot be written.").arg(shown(path));
        return false;
    }
    return true;
}

// Characters not allowed in Windows file names (the strictest of the three systems), control
// characters included, replaced; no trailing dots (Windows drops them); at most 120 characters.
QString cleanName(const QString &name) {
    static const QRegularExpression notAllowed(QStringLiteral("[<>:\"/\\\\|?*\\x00-\\x1f]"));
    QString cleaned = name.simplified().replace(notAllowed, QStringLiteral("-")).trimmed();
    while (cleaned.endsWith(QLatin1Char('.'))) cleaned.chop(1);
    if (cleaned.size() > 120) cleaned = cleaned.left(120).trimmed();  // well below the 255 of a file name
    return cleaned;
}

bool exists(const QString &directory, const QString &name) { return QFileInfo::exists(MapFolder::joinPath(directory, name)); }

QString freeFolderName(const QString &parent, const QString &name) {
    if (!exists(parent, name)) return name;
    for (int number = 2;; ++number) {
        const QString candidate = QStringLiteral("%1 (%2)").arg(name).arg(number);
        if (!exists(parent, candidate)) return candidate;
    }
}

// The folder or file renamed or moved. A content path is passed whole to the engine (QFile::rename
// does no path joining); QDir::rename would join it to the current folder if it took it as relative.
bool renameEntry(const QString &from, const QString &to) {
    if (MapFolder::isContentPath(from) || MapFolder::isContentPath(to)) return QFile::rename(from, to);
    return QDir().rename(from, to);
}

// Made with its missing parents. A content path from its deepest existing folder, with relative
// names (QDir(root).mkpath("a/b"), FEAT-136 stage 1).
bool makePath(const QString &path) {
    if (!MapFolder::isContentPath(path)) return QDir().mkpath(path);
    QString base = MapFolder::cleanPath(path);
    QStringList missing;
    while (!QFileInfo(base).isDir()) {
        const QString parent = MapFolder::parentPath(base);
        if (parent.isEmpty() || parent == base || !parent.contains(QLatin1String("/tree/"))) return false;
        missing.prepend(MapFolder::fileNameOf(base));
        base = parent;
    }
    return missing.isEmpty() || QDir(base).mkpath(missing.join(QLatin1Char('/')));
}

// Removes an empty folder; QDir::rmdir on a content folder removes one that is not empty too
// (FEAT-136 stage 1), so every caller checks first.
bool removeEmptyFolder(const QString &path) {
    if (MapFolder::isContentPath(path)) return QDir(MapFolder::parentPath(path)).rmdir(MapFolder::fileNameOf(path));
    return QDir().rmdir(path);
}

}  // namespace

bool MapFolder::isContentPath(const QString &path) { return path.startsWith(QLatin1String("content:"), Qt::CaseInsensitive); }

QString MapFolder::cleanPath(const QString &path) {
    if (!isContentPath(path)) return QDir::cleanPath(path);
    QString clean = path;
    while (clean.endsWith(QLatin1Char('/'))) clean.chop(1);
    return clean;
}

QString MapFolder::parentPath(const QString &path) {
    if (!isContentPath(path)) return QDir::cleanPath(QFileInfo(path).absolutePath());
    const QString clean = cleanPath(path);
    return clean.left(clean.lastIndexOf(QLatin1Char('/')));
}

QString MapFolder::fileNameOf(const QString &path) {
    if (!isContentPath(path)) return QFileInfo(path).fileName();
    const QString clean = cleanPath(path);
    return clean.mid(clean.lastIndexOf(QLatin1Char('/')) + 1);
}

QString MapFolder::joinPath(const QString &directory, const QString &name) {
    if (!isContentPath(directory)) return QDir::cleanPath(QDir(directory).filePath(name));
    return cleanPath(directory) + QLatin1Char('/') + name;
}

QString MapFolder::displayName(const QString &folderPath) {
    const QString clean = cleanPath(folderPath);
    const QString name = fileNameOf(clean);
    if (!isContentPath(clean)) return name;
    // The tree's own segment is a document id, percent-encoded ("primary%3ADocuments%2FMentis");
    // the names after it are the folders' own and are left as they are.
    const qsizetype tree = clean.indexOf(QLatin1String("/tree/"));
    if (tree < 0 || clean.indexOf(QLatin1Char('/'), tree + 6) != -1) return name;
    QString id = QUrl::fromPercentEncoding(name.toUtf8());
    id = id.mid(id.lastIndexOf(QLatin1Char(':')) + 1);
    id = id.mid(id.lastIndexOf(QLatin1Char('/')) + 1);
    return id.isEmpty() ? name : id;
}

QString MapFolder::moved(const QString &path, const QString &from, const QString &to) {
    const QString clean = cleanPath(path);
    const QString source = cleanPath(from);
    if (clean.compare(source, kPathCase) == 0) return cleanPath(to);
    if (clean.startsWith(source + QLatin1Char('/'), kPathCase)) return cleanPath(to) + clean.mid(source.size());
    return path;
}

namespace {

bool samePathOrInside(const QString &path, const QString &place) {
    const QString clean = MapFolder::cleanPath(path);
    const QString root = MapFolder::cleanPath(place);
    return clean.compare(root, kPathCase) == 0 || clean.startsWith(root + QLatin1Char('/'), kPathCase);
}

// The subfolders of a folder, links and junctions left out (one back up the tree would loop).
QStringList subfolders(const QString &folder, QDir::Filters extra = {}) {
    QStringList paths;
    for (const QFileInfo &info : QDir(folder).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks | extra))
        if (!info.isSymLink() && !info.isJunction()) paths.append(MapFolder::joinPath(folder, info.fileName()));
    return paths;
}

// A map inside the folder (at any depth) open in a Mentis window. Listed one level at a time: the
// listing holds no directory handle on return (on Windows one would block a rename of the folder),
// and a content folder is walked as the Home walks it.
bool holdsOpenMap(const QString &folder) {
    for (const QFileInfo &map : QDir(folder).entryInfoList({QLatin1Char('*') + kExtension}, QDir::Files))
        if (MapFolder::isOpen(MapFolder::joinPath(folder, map.fileName()))) return true;
    for (const QString &sub : subfolders(folder))
        if (holdsOpenMap(sub)) return true;
    return false;
}

// Index entries pointing at place or inside it: stale once something new is written there (a copy
// deleted, then its name taken by another map, would be opened for the original otherwise).
void forgetCopiesAt(const QString &place) {
    QSettings settings;
    settings.beginGroup(kCopiesGroup.chopped(1));
    for (const QString &key : settings.childKeys())
        if (samePathOrInside(settings.value(key).toString(), place)) settings.remove(key);
}

// The copies brought in, the working copies and the deferred moves follow a map or folder moved
// inside the Mentis folder.
void followMove(const QString &from, const QString &to) {
    forgetCopiesAt(to);  // to was free: whatever the index still says about it is stale
    WorkingCopies::followMove(from, to);
    QSettings settings;
    settings.beginGroup(kCopiesGroup.chopped(1));
    for (const QString &key : settings.childKeys()) {
        const QString copy = settings.value(key).toString();
        const QString now = MapFolder::moved(copy, from, to);
        if (now != copy) settings.setValue(key, now);
    }
    settings.endGroup();
    const QVariantMap pending = settings.value(kPendingMovesKey).toMap();
    if (pending.isEmpty()) return;
    QVariantMap followed;  // a renamed folder keeps the moves waiting for it
    for (auto entry = pending.cbegin(); entry != pending.cend(); ++entry)
        followed.insert(MapFolder::moved(entry.key(), from, to), MapFolder::moved(entry.value().toString(), from, to));
    if (followed != pending) settings.setValue(kPendingMovesKey, followed);
}

const QStringList kSqliteSuffixes{QStringLiteral("-journal"), QStringLiteral("-wal"), QStringLiteral("-shm")};

// A map and the SQLite files beside it: a journal left by a crash is the map's rollback data
// (https://www.sqlite.org/tempfiles.html), separated from the map it would be lost.
bool renameMap(const QString &from, const QString &to) {
    if (!QFile::rename(from, to)) return false;
    for (const QString &suffix : kSqliteSuffixes) {
        if (QFileInfo::exists(from + suffix) && !QFile::rename(from + suffix, to + suffix)) {
            QFile::rename(to, from);  // together or not at all
            return false;
        }
    }
    return true;
}

// The store a path belongs to: a content path's tree URI, empty for the file system. A rename does
// not cross stores (a provider renames inside its tree).
QString storeOf(const QString &path) {
    if (!MapFolder::isContentPath(path)) return {};
    const qsizetype tree = path.indexOf(QLatin1String("/tree/"));
    if (tree < 0) return path;
    const qsizetype end = path.indexOf(QLatin1Char('/'), tree + 6);
    return end < 0 ? path : path.left(end);
}

// FEAT-136: a map moved between the app's storage and a content folder, or between two trees, cannot be renamed:
// copied to a .part name, checked, renamed, and only then the old one removed. A map with a journal
// is refused (its rollback data would stay behind).
bool relocateMap(const QString &from, const QString &to) {
    if (storeOf(from) == storeOf(to)) return renameMap(from, to);
    for (const QString &suffix : kSqliteSuffixes)
        if (QFileInfo::exists(from + suffix)) return false;
    const QString partial = to + kPartial;
    QFile::remove(partial);
    if (!QFile::copy(from, partial) || QFileInfo(partial).size() != QFileInfo(from).size() || !QFile::rename(partial, to)
        || !QFileInfo::exists(to)) {
        QFile::remove(partial);
        return false;
    }
    if (!QFile::remove(from)) {
        QFile::remove(to);  // never two maps where there was one
        return false;
    }
    return true;
}

// One level only: the folder may be a large tree the user chose (Documents); each level is cleaned
// when it is listed (maps()).
void removePartials(const QString &folder) {
    for (const QFileInfo &partial : QDir(folder).entryInfoList({QLatin1Char('*') + kExtension + kPartial}, QDir::Files | QDir::Hidden))
        QFile::remove(MapFolder::joinPath(folder, partial.fileName()));
}

}  // namespace

QString MapFolder::configuredPath() { return QSettings().value(kSettingsKey).toString(); }

void MapFolder::setConfiguredPath(const QString &path) {
    QSettings settings;
    if (path.isEmpty() || cleanPath(path) == cleanPath(defaultPath())) settings.remove(kSettingsKey);
    else settings.setValue(kSettingsKey, cleanPath(path));
}

#ifdef Q_OS_ANDROID
namespace {

QString mentisIn(const QJniObject &directory) {
    if (!directory.isValid()) return {};
    return directory.callObjectMethod("getAbsolutePath", "()Ljava/lang/String;").toString() + QStringLiteral("/Mentis");
}

// Mentis in the app's own folder on the shared storage (Context.getExternalFilesDir): no permission;
// empty when there is no shared storage (getExternalFilesDir returns null).
// https://developer.android.com/training/data-storage/app-specific#external
QString appFolderPath() {
    const QJniObject context(QNativeInterface::QAndroidApplication::context().object());
    return mentisIn(context.callObjectMethod("getExternalFilesDir", "(Ljava/lang/String;)Ljava/io/File;", static_cast<jstring>(nullptr)));
}

QString internalPath() { return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/Mentis"); }

// The permission taken with takePersistableUriPermission is still held, with writing: the user can
// revoke it (clearing the app's data, removing the folder). ContentResolver.getPersistedUriPermissions,
// https://developer.android.com/reference/android/content/ContentResolver#getPersistedUriPermissions()
bool treePermissionHeld(const QString &uri) {
    const QJniObject context(QNativeInterface::QAndroidApplication::context().object());
    const QJniObject resolver = context.callObjectMethod("getContentResolver", "()Landroid/content/ContentResolver;");
    const QJniObject permissions = resolver.callObjectMethod("getPersistedUriPermissions", "()Ljava/util/List;");
    if (!permissions.isValid()) return false;
    const jint count = permissions.callMethod<jint>("size");
    for (jint i = 0; i < count; ++i) {
        const QJniObject permission = permissions.callObjectMethod("get", "(I)Ljava/lang/Object;", i);
        if (permission.callObjectMethod("getUri", "()Landroid/net/Uri;").toString() == uri)
            return permission.callMethod<jboolean>("isWritePermission");
    }
    return false;
}

}  // namespace
#endif

QString MapFolder::chosenTree() {
#ifdef Q_OS_ANDROID
    const QString uri = QSettings().value(kTreeKey).toString();
    return !uri.isEmpty() && treePermissionHeld(uri) ? uri : QString();
#else
    return {};
#endif
}

void MapFolder::setChosenTree(const QString &uri) {
    QSettings settings;
    if (uri.isEmpty()) settings.remove(kTreeKey);
    else settings.setValue(kTreeKey, uri);
}

QString MapFolder::defaultPath() {
#ifdef Q_OS_ANDROID
    // FEAT-136 (user, 2026-11-26): the folder chosen with the system picker, seen by every file
    // manager and kept when the app is removed; asked on the Home. Until it is chosen, the app's
    // own folder.
    if (const QString tree = chosenTree(); !tree.isEmpty()) return tree;
    const QString app = appFolderPath();
    return app.isEmpty() ? internalPath() : app;
#else
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/Mentis");
#endif
}

QString MapFolder::fallbackPath() {
#ifdef Q_OS_ANDROID
    const QString app = chosenTree().isEmpty() ? QString() : appFolderPath();
    return app.isEmpty() ? internalPath() : app;
#else
    return defaultPath();
#endif
}

MapFolder MapFolder::current() {
    const QString configured = configuredPath();
    if (configured.isEmpty()) return MapFolder(defaultPath(), fallbackPath());
    return MapFolder(configured, defaultPath());
}

MapFolder::MapFolder(const QString &folder, const QString &fallback)
    : m_folder(absolutePath(folder.isEmpty() ? fallback : folder)), m_fallback(fallback.isEmpty() ? QString() : absolutePath(fallback)) {}

MapFolder::Ready MapFolder::ensure() const {
    Ready ready;
    QString warning;
    if (usable(m_folder, &warning)) {
        ready.path = m_folder;
    } else if (!m_fallback.isEmpty() && m_fallback.compare(m_folder, kPathCase) != 0) {
        QString fallbackWarning;
        if (makePath(m_fallback) && usable(m_fallback, &fallbackWarning)) {
            ready.path = m_fallback;
            warning += QLatin1Char(' ') + tr("Maps go to %1 for now.").arg(shown(m_fallback));
        }
    } else if (!isContentPath(m_folder) && QDir().mkpath(m_folder) && usable(m_folder, &warning)) {
        ready.path = m_folder;  // the default location with missing parents (first start)
        warning.clear();
    }
    ready.warning = warning;
    if (!ready.path.isEmpty()) removePartials(ready.path);
    return ready;
}

bool MapFolder::contains(const QString &filePath) const {
    if (filePath.isEmpty()) return false;
    if (isContentPath(m_folder) || isContentPath(filePath))  // no links in a content folder
        return cleanPath(filePath).startsWith(cleanPath(m_folder) + QLatin1Char('/'), kPathCase);
    // Through links and "..": the real places are compared.
    const QString folder = QFileInfo(m_folder).canonicalFilePath();
    const QString file = QFileInfo(filePath).canonicalFilePath();
    if (folder.isEmpty() || file.isEmpty()) return false;
    return file.startsWith(folder + QLatin1Char('/'), kPathCase);
}

MapFolder::BringIn MapFolder::bringIn(const QUrl &url, const QString &targetDirectory) const {
    BringIn result;
    // A content:// URI is opened by its whole text (Qt's Android content file engine); a file URL by its path.
    const QString source = url.isLocalFile() ? url.toLocalFile() : url.toString();
    if (source.isEmpty()) { result.error = tr("No file was chosen."); return result; }
    const QFileInfo sourceInfo(source);
    if (url.isLocalFile() && contains(sourceInfo.absoluteFilePath())) { result.path = sourceInfo.absoluteFilePath(); return result; }

    const QString directory = targetDirectory.isEmpty() ? m_folder : targetDirectory;
    if (!QFileInfo(directory).isDir() && !makePath(directory)) {
        result.error = tr("The copy cannot be written: %1").arg(tr("the folder %1 cannot be made").arg(shown(directory)));
        return result;
    }
    QFile input(source);
    if (!input.open(QIODevice::ReadOnly)) { result.error = tr("The file cannot be read: %1").arg(input.errorString()); return result; }
    QString fileName = sourceInfo.fileName();
    if (!fileName.endsWith(kExtension, Qt::CaseInsensitive))
        fileName = (fileName.isEmpty() ? tr("Map") : QFileInfo(fileName).completeBaseName()) + kExtension;

    // The same map brought in again: its copy is reused. The copy changes once it is opened (Mentis
    // writes into it), so the copy is found by the original's hash, kept in the settings, and not
    // by comparing it with the original. A content:// stream cannot seek back: hashed, then opened again.
    const QByteArray sourceHash = sha256Of(input).toHex();
    input.close();
    const QString copyKey = kCopiesGroup + QString::fromLatin1(sourceHash);
    if (!sourceHash.isEmpty()) {
        const QString known = QSettings().value(copyKey).toString();
        if (!known.isEmpty() && QFileInfo(known).isFile() && contains(known)) { result.path = absolutePath(known); return result; }
        if (!known.isEmpty()) QSettings().remove(copyKey);  // the copy is gone
    }
    if (!input.open(QIODevice::ReadOnly)) { result.error = tr("The file cannot be read: %1").arg(input.errorString()); return result; }

    const QString target = joinPath(directory, freeName(directory, fileName));
    const QString partial = target + kPartial;
    // An old .part first: a content document opened for writing is not truncated (FEAT-136 stage 1).
    QFile::remove(partial);
    QFile output(partial);
    if (!output.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        result.error = tr("The copy cannot be written: %1").arg(output.errorString());
        return result;
    }
    constexpr qint64 kChunkBytes = 1 << 20;  // streamed: a large map is never held whole in memory
    while (!input.atEnd()) {
        const QByteArray chunk = input.read(kChunkBytes);
        // Nothing read before the end: a read error, or a stream that stopped (never wait on it).
        if (chunk.isEmpty() || output.write(chunk) != chunk.size()) break;
    }
    // A sequential stream has no size: its end is the empty read (a cut copy fails to open as a map).
    const bool complete = (input.atEnd() || input.isSequential()) && input.error() == QFileDevice::NoError
                          && output.error() == QFileDevice::NoError && output.flush();
    output.close();
    if (!complete || !QFile::rename(partial, target)) {
        const QString error = output.error() != QFileDevice::NoError ? output.errorString() : input.errorString();
        QFile::remove(partial);
        result.error = tr("The copy cannot be written: %1").arg(error);
        return result;
    }
    result.path = absolutePath(target);
    result.created = true;
    forgetCopiesAt(result.path);
    if (!sourceHash.isEmpty()) QSettings().setValue(copyKey, result.path);
    return result;
}

void MapFolder::forgetCopy(const QString &path) { forgetCopiesAt(absolutePath(path)); }

QList<MapFolder::Map> MapFolder::maps(const QString &directory) const {
    QList<Map> maps;
    const QString dir = directory.isEmpty() ? m_folder : directory;
    removePartials(dir);
    const QFileInfoList files = QDir(dir).entryInfoList({QLatin1Char('*') + kExtension}, QDir::Files, QDir::Time);
    for (const QFileInfo &file : files) maps.append({file.completeBaseName(), joinPath(dir, file.fileName()), file.lastModified()});
    return maps;
}

QString MapFolder::fileNameFor(const QString &title) {
    const QString name = cleanName(title);
    return (name.isEmpty() ? tr("Map") : name) + kExtension;
}

QList<MapFolder::Folder> MapFolder::folders(const QString &directory) const {
    QList<Folder> folders;
    const QString dirPath = directory.isEmpty() ? m_folder : directory;
    QDir dir(dirPath);
    dir.setSorting(QDir::Name | QDir::IgnoreCase | QDir::LocaleAware);
    // Links and junctions are not followed: one back up the tree would loop, one elsewhere would take
    // maps that are not in the folder.
    for (const QFileInfo &info : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        if (info.isSymLink() || info.isJunction()) continue;
        const QString path = joinPath(dirPath, info.fileName());
        folders.append({info.fileName(), path, folderColor(path)});
    }
    return folders;
}

QStringList MapFolder::allFolders() const {
    QStringList all{m_folder};
    for (const Folder &folder : folders()) all += MapFolder(folder.path).allFolders();
    return all;
}

QString MapFolder::createFolder(const QString &parent, const QString &name, QString *error) const {
    const QString cleaned = cleanName(name);
    if (cleaned.isEmpty()) { if (error) *error = tr("The folder needs a name."); return {}; }
    const QString parentPath = parent.isEmpty() ? m_folder : absolutePath(parent);
    const QString chosen = freeFolderName(parentPath, cleaned);
    if (!QDir(parentPath).mkdir(chosen)) { if (error) *error = tr("The folder %1 cannot be made.").arg(chosen); return {}; }
    return joinPath(parentPath, chosen);
}

QString MapFolder::renameFolder(const QString &path, const QString &name, QString *error) const {
    const QString cleaned = cleanName(name);
    if (cleaned.isEmpty()) { if (error) *error = tr("The folder needs a name."); return {}; }
    const QString source = absolutePath(path);
    const QString parent = parentPath(source);
    const QString oldName = fileNameOf(source);
    if (cleaned == oldName) return source;
    // A map open from the folder would lose its file. Windows refuses the rename anyway (the lock file
    // is held); macOS and Linux would allow it, so it is checked here for every system.
    if (holdsOpenMap(source)) {
        if (error) *error = tr("The folder cannot be renamed. Close the maps open from it and try again.");
        return {};
    }
    // Only the case changed: on Windows and macOS the same entry, renamed through a free temporary name.
    const bool sameEntry = cleaned.compare(oldName, Qt::CaseInsensitive) == 0 && exists(parent, cleaned);
    const QString chosen = sameEntry ? cleaned : freeFolderName(parent, cleaned);
    bool renamed = false;
    if (sameEntry) {
        const QString step = joinPath(parent, freeFolderName(parent, cleaned + QStringLiteral(".renaming")));
        renamed = renameEntry(source, step) && renameEntry(step, joinPath(parent, chosen));
    } else {
        renamed = renameEntry(source, joinPath(parent, chosen));
    }
    // The provider may pick a name of its own (FEAT-136 stage 1): only the name asked for counts.
    if (!renamed || !QFileInfo(joinPath(parent, chosen)).isDir()) {
        // Windows keeps a folder from being renamed while a map in it is open (its lock file is held).
        if (error) *error = tr("The folder cannot be renamed. Close the maps open from it and try again.");
        return {};
    }
    const QString renamedPath = joinPath(parent, chosen);
    followMove(source, renamedPath);
    return renamedPath;
}

QString MapFolder::moveFolder(const QString &path, const QString &targetDirectory, QString *error) const {
    // From the cleaned path: a trailing slash would leave no name to move.
    const QString source = absolutePath(path);
    const QString name = fileNameOf(source);
    const QString target = absolutePath(targetDirectory);
    // Only the folder's subfolders move, and only inside it.
    if (source.compare(m_folder, kPathCase) == 0 || !samePathOrInside(source, m_folder) || !samePathOrInside(target, m_folder)) {
        if (error) *error = tr("The folder %1 cannot be moved.").arg(name);
        return {};
    }
    if (!QFileInfo(source).isDir()) { if (error) *error = tr("The folder %1 is not there any more.").arg(name); return {}; }
    if (!QFileInfo(target).isDir()) {
        if (error) *error = tr("The folder %1 is not there any more.").arg(shown(target));
        return {};
    }
    if (parentPath(source).compare(target, kPathCase) == 0) return source;  // already there
    if (samePathOrInside(target, source)) {
        if (error) *error = tr("A folder cannot be moved into itself.");
        return {};
    }
    if (holdsOpenMap(source)) {
        if (error) *error = tr("The folder cannot be moved. Close the maps open from it and try again.");
        return {};
    }
    const QString destination = joinPath(target, freeFolderName(target, name));
    // A rename on one disk: the folder, its colour file and its maps move at once or not at all.
    if (!renameEntry(source, destination) || !QFileInfo(destination).isDir()) {
        if (error) *error = tr("The folder %1 cannot be moved.").arg(name);
        return {};
    }
    followMove(source, destination);
    return destination;
}

bool MapFolder::isEmptyFolder(const QString &path) {
    const QStringList entries = QDir(path).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    return entries.isEmpty() || entries == QStringList{kFolderFile};
}

bool MapFolder::removeFolder(const QString &path, QString *error) const {
    if (!isEmptyFolder(path)) {
        if (error) *error = tr("Only an empty folder can be deleted.");
        return false;
    }
    const QString color = folderColor(path);
    QFile::remove(joinPath(path, kFolderFile));
    if (!removeEmptyFolder(absolutePath(path))) {
        if (!color.isEmpty()) setFolderColor(path, color, nullptr);  // still there: its colour too
        if (error) *error = tr("The folder cannot be deleted.");
        return false;
    }
    return true;
}

QStringList MapFolder::folderColors() {
    // Twelve of the colour picker's grid (ui-foundations.md), each readable on the light and the dark
    // Home: red, orange, amber, yellow, green, teal, cyan, blue, indigo, purple, pink, grey.
    return {QStringLiteral("#ff5252"), QStringLiteral("#ff6f00"), QStringLiteral("#ffc009"), QStringLiteral("#fdd834"),
            QStringLiteral("#2cd551"), QStringLiteral("#00a99d"), QStringLiteral("#2abee0"), QStringLiteral("#05a8f4"),
            QStringLiteral("#7986cb"), QStringLiteral("#ba69c8"), QStringLiteral("#ea8aba"), QStringLiteral("#999999")};
}

QStringList MapFolder::folderColorNames() {
    return {tr("Red"), tr("Orange"), tr("Amber"), tr("Yellow"), tr("Green"), tr("Teal"),
            tr("Cyan"), tr("Blue"), tr("Indigo"), tr("Purple"), tr("Pink"), tr("Gray")};
}

QString MapFolder::folderColor(const QString &folderPath) {
    QFile file(joinPath(folderPath, kFolderFile));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 4096) return {};  // ours is a few bytes
    const QString color = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("color")).toString().toLower();
    return folderColors().contains(color) ? color : QString();
}

bool MapFolder::setFolderColor(const QString &folderPath, const QString &color, QString *error) {
    const QString file = joinPath(folderPath, kFolderFile);
    const QString chosen = color.toLower();
    const auto failed = [&] {
        if (error) *error = tr("The color of the folder %1 cannot be changed.").arg(fileNameOf(folderPath));
        return false;
    };
    if (!chosen.isEmpty() && !folderColors().contains(chosen)) { if (error) *error = tr("The color is not one of the folders' colors."); return false; }
    if (chosen.isEmpty()) {
        if (QFileInfo::exists(file) && !QFile::remove(file)) return failed();
        return true;
    }
    const QByteArray bytes = QJsonDocument(QJsonObject{{QStringLiteral("color"), chosen}}).toJson(QJsonDocument::Compact);
    if (isContentPath(file)) {
        // QSaveFile ends with a rename onto the old file, which a content provider turns into another
        // name, and a document opened for writing is not truncated (FEAT-136 stage 1): the old file
        // goes first. A colour lost halfway is only a colour.
        if (QFileInfo::exists(file) && !QFile::remove(file)) return failed();
        QFile out(file);
        if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size()) return failed();
        return true;
    }
#ifdef Q_OS_WIN
    // Windows refuses to replace a hidden file: the attribute goes first, the replace stays atomic.
    if (QFileInfo::exists(file)) {
        const std::wstring old = QDir::toNativeSeparators(file).toStdWString();
        SetFileAttributesW(old.c_str(), GetFileAttributesW(old.c_str()) & ~DWORD(FILE_ATTRIBUTE_HIDDEN));
    }
#endif
    QSaveFile out(file);
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) < 0 || !out.commit()) return failed();
#ifdef Q_OS_WIN
    // A dot file is hidden on macOS, Linux and Android, not in Windows Explorer.
    const std::wstring native = QDir::toNativeSeparators(file).toStdWString();
    SetFileAttributesW(native.c_str(), GetFileAttributesW(native.c_str()) | FILE_ATTRIBUTE_HIDDEN);
#endif
    return true;
}

bool MapFolder::isOpen(const QString &mapPath) {
    // FEAT-136: a map of a content folder is open through its working copy, which holds the lock.
    QString lockedPath = mapPath;
    if (isContentPath(mapPath)) {
        lockedPath = WorkingCopies::workingFor(mapPath);
        if (lockedPath.isEmpty()) return false;
    }
    QLockFile lock(lockedPath + QStringLiteral(".lock"));
    lock.setStaleLockTime(0);  // as Document::acquireLock: stale only when its process is gone
    if (lock.tryLock(0)) { lock.unlock(); return false; }
    return lock.error() == QLockFile::LockFailedError;
}

MapFolder::Move MapFolder::moveMap(const QString &mapPath, const QString &targetDirectory) const {
    Move move;
    const QString map = absolutePath(mapPath);
    const QString name = fileNameOf(map);
    const QString target = absolutePath(targetDirectory);
    if (!QFileInfo(map).isFile()) { move.error = tr("The map %1 is not there any more.").arg(name); return move; }
    if (!QFileInfo(target).isDir()) {
        move.error = tr("The folder %1 is not there any more.").arg(shown(target));
        return move;
    }
    if (parentPath(map).compare(target, kPathCase) == 0) { move.path = map; return move; }
    if (isOpen(map)) {
        QSettings settings;
        QVariantMap pending = settings.value(kPendingMovesKey).toMap();
        pending.insert(map, target);
        settings.setValue(kPendingMovesKey, pending);
        move.path = joinPath(target, name);
        move.deferred = true;
        return move;
    }
    const QString destination = joinPath(target, freeName(target, name));
    // A rename on one disk: the whole file moves at once or not at all.
    if (!relocateMap(map, destination)) {
        move.error = tr("The map %1 cannot be moved.").arg(name);
        return move;
    }
    move.path = destination;
    followMove(map, move.path);
    return move;
}

bool MapFolder::removeMap(const QString &mapPath, QString *error) const {
    const QString map = absolutePath(mapPath);
    const QString name = fileNameOf(map);
    if (!QFileInfo(map).isFile() || !name.endsWith(kExtension) || !contains(map)) {
        if (error) *error = tr("The map %1 is not there any more.").arg(name);
        return false;
    }
    if (isOpen(map)) {
        if (error) *error = tr("The map %1 is open and cannot be deleted.").arg(name);
        return false;
    }
    if (!QFile::remove(map)) {
        if (error) *error = tr("The map %1 cannot be deleted.").arg(name);
        return false;
    }
    // Leftovers of the deleted map: a journal kept would be played back into a new map of that name.
    for (const QString &suffix : {QStringLiteral("-journal"), QStringLiteral("-wal"), QStringLiteral("-shm"), QStringLiteral(".lock")})
        QFile::remove(map + suffix);
    forgetCopy(map);
    WorkingCopies::forgetOriginal(map);  // changes not written back go with the map the user deleted
    return true;
}

QString MapFolder::renameMapFile(const QString &mapPath, const QString &name, QString *error) const {
    const QString from = absolutePath(mapPath);
    const QString fileName = fileNameOf(from);
    if (!QFileInfo(from).isFile() || !fileName.endsWith(kExtension) || !contains(from)) {
        if (error) *error = tr("The map %1 is not there any more.").arg(fileName);
        return {};
    }
    const QString cleaned = cleanName(name);
    if (cleaned.isEmpty()) { if (error) *error = tr("The map needs a name."); return {}; }
    const QString baseName = fileName.chopped(kExtension.size());
    if (cleaned == baseName) return from;
    if (isOpen(from)) {
        if (error) *error = tr("The map %1 is open and cannot be renamed.").arg(fileName);
        return {};
    }
    const QString directory = parentPath(from);
    const bool caseOnly = cleaned.compare(baseName, Qt::CaseInsensitive) == 0;
    const QString chosen = caseOnly ? cleaned + kExtension : freeName(directory, cleaned + kExtension);
    const QString to = joinPath(directory, chosen);
    bool renamed = false;
    if (caseOnly) {
        const QString step = joinPath(directory, freeName(directory, cleaned + QStringLiteral(".renaming") + kExtension));
        renamed = renameMap(from, step);
        if (renamed && !renameMap(step, to)) {
            renameMap(step, from);  // back to the old name
            renamed = false;
        }
    } else {
        renamed = renameMap(from, to);
    }
    if (!renamed || !QFileInfo::exists(to)) {
        if (error) *error = tr("The map %1 cannot be renamed.").arg(fileName);
        return {};
    }
    followMove(from, to);
    return to;
}

QList<QPair<QString, QString>> MapFolder::runPendingMoves() {
    QSettings settings;
    QVariantMap pending = settings.value(kPendingMovesKey).toMap();
    if (pending.isEmpty()) return {};
    QList<QPair<QString, QString>> moved;
    for (auto entry = pending.begin(); entry != pending.end();) {
        const QString map = entry.key();
        if (QFileInfo(map).isFile() && isOpen(map)) { ++entry; continue; }
        const QString target = entry.value().toString();
        if (QFileInfo(map).isFile() && QFileInfo(target).isDir()) {
            const QString destination = joinPath(target, freeName(target, fileNameOf(map)));
            if (relocateMap(map, destination)) {
                moved.append({map, destination});
                followMove(map, destination);
            }
        }
        entry = pending.erase(entry);  // done, or the map or its target is gone: nothing more to do
    }
    if (pending.isEmpty()) settings.remove(kPendingMovesKey);
    else settings.setValue(kPendingMovesKey, pending);
    return moved;
}

MapFolder::MoveAll MapFolder::moveAllTo(const QString &target) const {
    MoveAll result;
    const QString destination = absolutePath(target);
    if (destination.compare(m_folder, kPathCase) == 0) return result;
    const auto insideDestination = [&destination](const QString &dir) { return samePathOrInside(dir, destination); };
    const QStringList dirs = allFolders();
    // The folders holding a map somewhere below: only those, and the empty ones (decision 5), move.
    // A folder of other files only (the user chose Documents) is neither copied nor touched.
    QSet<QString> withMaps{m_folder};
    for (const QString &dir : dirs)
        if (!QDir(dir).entryList({QLatin1Char('*') + kExtension}, QDir::Files).isEmpty())
            for (QString up = dir; samePathOrInside(up, m_folder) && !withMaps.contains(up); up = parentPath(up))
                withMaps.insert(up);
    // Nothing below but folders and their colours (empty folders the user made, decision 5).
    const std::function<bool(const QString &)> onlyFolders = [&onlyFolders](const QString &top) {
        for (const QString &file : QDir(top).entryList(QDir::Files | QDir::Hidden | QDir::System))
            if (file != kFolderFile) return false;
        for (const QString &sub : subfolders(top, QDir::Hidden))
            if (!onlyFolders(sub)) return false;
        return true;
    };
    QStringList walked;
    for (const QString &dir : dirs) {
        if (insideDestination(dir)) continue;  // the new folder chosen inside the old one
        if (!withMaps.contains(dir) && !onlyFolders(dir)) continue;
        walked.append(dir);
        const QString relative = dir.compare(m_folder, kPathCase) == 0 ? QString() : dir.mid(m_folder.size() + 1);
        const QString targetDir = relative.isEmpty() ? destination : joinPath(destination, relative);
        if (!QFileInfo(targetDir).isDir() && !makePath(targetDir)) {
            result.errors.append(tr("The folder %1 cannot be made.").arg(shown(targetDir)));
            continue;
        }
        // The colour goes with its folder (FEAT-107); a folder already coloured there keeps its own.
        const QString color = folderColor(dir);
        if (!color.isEmpty() && dir.compare(m_folder, kPathCase) != 0) {
            QString error;
            if (!folderColor(targetDir).isEmpty() || setFolderColor(targetDir, color, &error)) QFile::remove(joinPath(dir, kFolderFile));
            else result.errors.append(error);
        }
        for (const Map &map : maps(dir)) {
            const Move move = moveMap(map.path, targetDir);
            if (!move.error.isEmpty()) result.errors.append(move.error);
            else if (move.deferred) ++result.deferred;
            else result.moved.append({map.path, move.path});
        }
    }
    // Deepest first; only folders left empty (a deferred map or other files keep theirs).
    for (auto dir = walked.crbegin(); dir != walked.crend(); ++dir)
        if (dir->compare(m_folder, kPathCase) != 0 && QDir(*dir).isEmpty(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System))
            removeEmptyFolder(*dir);
    return result;
}

QString MapFolder::freeName(const QString &directory, const QString &fileName) {
    // A name is taken also by the files SQLite and the lock leave beside a map: an orphan journal next
    // to a new map would be played back into it as a hot journal (https://www.sqlite.org/tempfiles.html).
    const auto taken = [&directory](const QString &name) {
        for (const QString &suffix : {QString(), QStringLiteral("-journal"), QStringLiteral("-wal"), QStringLiteral("-shm"), QStringLiteral(".lock")})
            if (exists(directory, name + suffix)) return true;
        return false;
    };
    if (!taken(fileName)) return fileName;
    const QString base = QFileInfo(fileName).completeBaseName();
    for (int number = 2;; ++number) {
        const QString candidate = QStringLiteral("%1 (%2)%3").arg(base).arg(number).arg(kExtension);
        if (!taken(candidate)) return candidate;
    }
}
