#include "maplibrary.h"

#include "mapfolder.h"
#include "workingcopies.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QVariantMap>

MapLibrary::MapLibrary(const QString &folder, QObject *parent) : QObject(parent), m_followsSettings(folder.isEmpty()) {
    const MapFolder chosen = folder.isEmpty() ? MapFolder::current() : MapFolder(folder);
    m_folder = chosen.path();
    if (!MapFolder::isContentPath(m_folder)) QDir().mkpath(m_folder);  // a picked folder is never made (ensure)
    // Also removes the .part file of a copy cut short (the app killed while copying).
    const MapFolder::Ready ready = chosen.ensure();
    if (!ready.path.isEmpty()) m_folder = ready.path;
    // The shared storage missing: the maps go to the fallback for now. FEAT-136: the changes a
    // killed app left in working copies go to the folder first.
    QStringList problems;
    if (!ready.warning.isEmpty()) problems.append(ready.warning);
    problems.append(WorkingCopies::retryPending());
    m_lastError = problems.join(QLatin1Char('\n'));
    refresh();
}

int MapLibrary::reload() {
    if (!m_followsSettings) return 0;
    const MapFolder::Ready ready = MapFolder::current().ensure();
    if (ready.path.isEmpty() || MapFolder::cleanPath(ready.path) == MapFolder::cleanPath(m_folder)) return 0;
    const MapFolder::MoveAll moved = MapFolder(m_folder).moveAllTo(ready.path);
    m_folder = ready.path;
    m_shown.clear();  // back at the top of the new folder
    emit folderChanged();
    QStringList problems;
    if (!ready.warning.isEmpty()) problems.append(ready.warning);
    problems.append(moved.errors);
    problems.append(WorkingCopies::retryPending());
    setError(problems.join(QLatin1Char('\n')));
    refresh();
    return int(moved.moved.size());
}

void MapLibrary::refresh() {
    if (m_followsSettings) MapFolder::runPendingMoves();
    const MapFolder root(m_folder);
    const QString before = m_shown;
    if (m_shown.isEmpty() || !QFileInfo(m_shown).isDir() || (MapFolder::cleanPath(m_shown) != MapFolder::cleanPath(m_folder) && !root.contains(m_shown)))
        m_shown = MapFolder::cleanPath(m_folder);
    if (m_shown != before) emit shownChanged();
    QVariantList folders;
    for (const MapFolder::Folder &folder : root.folders(m_shown))
        folders.append(QVariantMap{{QStringLiteral("name"), folder.name},
                                   {QStringLiteral("path"), folder.path},
                                   {QStringLiteral("color"), folder.color}});
    QVariantList maps;
    for (const MapFolder::Map &map : root.maps(m_shown))
        maps.append(QVariantMap{{QStringLiteral("name"), map.name},
                                {QStringLiteral("path"), map.path},
                                {QStringLiteral("modified"), map.modified}});
    if (maps == m_maps && folders == m_folders) return;
    m_maps = maps;
    m_folders = folders;
    emit mapsChanged();
}

QString MapLibrary::shownName() const { return MapFolder::displayName(m_shown); }

QString MapLibrary::folderName() const { return MapFolder::displayName(m_folder); }

bool MapLibrary::atRoot() const { return MapFolder::cleanPath(m_shown) == MapFolder::cleanPath(m_folder); }

QVariantList MapLibrary::folderColors() {
    QVariantList colors{QVariantMap{{QStringLiteral("color"), QString()}, {QStringLiteral("name"), tr("No color")}}};
    const QStringList values = MapFolder::folderColors();
    const QStringList names = MapFolder::folderColorNames();
    for (qsizetype i = 0; i < values.size(); ++i)
        colors.append(QVariantMap{{QStringLiteral("color"), values[i]}, {QStringLiteral("name"), names.value(i)}});
    return colors;
}

void MapLibrary::enter(const QString &folder) {
    const QString before = m_shown;
    m_shown = MapFolder::cleanPath(folder);
    refresh();  // a path outside the folder falls back to the folder
    if (m_shown != before) emit shownChanged();
}

void MapLibrary::up() {
    if (!atRoot()) enter(MapFolder::parentPath(m_shown));
}

bool MapLibrary::createFolder(const QString &name) {
    QString error;
    const bool made = !MapFolder(m_folder).createFolder(m_shown, name, &error).isEmpty();
    setError(error);
    refresh();
    return made;
}

bool MapLibrary::renameFolder(const QString &folder, const QString &name) {
    QString error;
    const bool renamed = !MapFolder(m_folder).renameFolder(folder, name, &error).isEmpty();
    setError(error);
    refresh();
    return renamed;
}

bool MapLibrary::setFolderColor(const QString &folder, const QString &color) {
    QString error;
    const bool set = MapFolder::setFolderColor(folder, color, &error);
    setError(error);
    refresh();
    return set;
}

bool MapLibrary::removeFolder(const QString &folder) {
    QString error;
    const bool removed = MapFolder(m_folder).removeFolder(folder, &error);
    setError(error);
    refresh();
    return removed;
}

bool MapLibrary::isEmptyFolder(const QString &folder) { return MapFolder::isEmptyFolder(folder); }

QString MapLibrary::folderColor(const QString &folder) { return MapFolder::folderColor(folder); }

QVariantList MapLibrary::moveTargets(const QString &entry) const {
    const MapFolder root(m_folder);
    const QString rootName = MapFolder::displayName(m_folder);
    const QString mapDir = MapFolder::parentPath(entry);
    const QString self = QFileInfo(entry).isDir() ? MapFolder::cleanPath(entry) : QString();
    // With the system's path case (MapFolder::moved): moved to "" leaves nothing for the same path,
    // only the rest for a path inside.
    const auto samePath = [](const QString &path, const QString &place) { return MapFolder::moved(path, place, QString()).isEmpty(); };
    const auto insideOrSame = [](const QString &path, const QString &place) { return MapFolder::moved(path, place, QString()) != path; };
    QVariantList targets;
    for (const QString &folder : root.allFolders()) {
        if (!self.isEmpty() && insideOrSame(folder, self)) continue;
        const QString relative = folder == m_folder ? QString() : folder.mid(m_folder.size() + 1);
        QString label = rootName;
        if (!relative.isEmpty()) label += QStringLiteral(" › ") + relative.split(QLatin1Char('/')).join(QStringLiteral(" › "));
        targets.append(QVariantMap{{QStringLiteral("label"), label},
                                   {QStringLiteral("path"), folder},
                                   {QStringLiteral("here"), samePath(folder, mapDir)}});
    }
    return targets;
}

bool MapLibrary::moveMap(const QString &map, const QString &folder) {
    const MapFolder::Move move = MapFolder(m_folder).moveMap(map, folder);
    setError(move.error);
    refresh();
    return move.error.isEmpty();
}

bool MapLibrary::removeMap(const QString &map) {
    QString error;
    const bool removed = MapFolder(m_folder).removeMap(map, &error);
    setError(error);
    refresh();
    return removed;
}

bool MapLibrary::renameMap(const QString &map, const QString &name) {
    QString error;
    const bool renamed = !MapFolder(m_folder).renameMapFile(map, name, &error).isEmpty();
    setError(error);
    refresh();
    return renamed;
}

bool MapLibrary::moveFolder(const QString &folder, const QString &target) {
    QString error;
    const bool moved = !MapFolder(m_folder).moveFolder(folder, target, &error).isEmpty();
    setError(error);
    refresh();
    return moved;
}

QString MapLibrary::localCopy(const QUrl &url, bool *created) {
    const MapFolder::BringIn copy = MapFolder(m_folder).bringIn(url);
    if (created) *created = copy.created;
    setError(copy.error);
    if (copy.created) refresh();
    if (copy.path.isEmpty()) return {};
    const QString opened = openable(copy.path);
    if (opened.isEmpty() && copy.created) discard(copy.path);
    return opened;
}

QString MapLibrary::openable(const QString &map) {
    if (!MapFolder::isContentPath(map)) return map;
    const WorkingCopies::Checkout checkout = WorkingCopies::open(map);
    if (!checkout.error.isEmpty()) setError(checkout.error);
    return checkout.path;
}

QString MapLibrary::writeBackPending() {
    const QString errors = WorkingCopies::retryPending().join(QLatin1Char('\n'));
    if (!errors.isEmpty()) setError(errors);
    return errors;
}

bool MapLibrary::discard(const QString &path) {
    // A working copy: its original in the folder goes with it (FEAT-136).
    const QString original = WorkingCopies::originalOf(path);
    const QString target = !original.isEmpty() ? original : MapFolder::isContentPath(path) ? path : QFileInfo(path).absoluteFilePath();
    if (!MapFolder(m_folder).contains(target)) return false;  // only the storage's own files
    if (!original.isEmpty()) WorkingCopies::forget(path);
    const bool removed = QFile::remove(target);
    if (removed) MapFolder::forgetCopy(target);
    refresh();
    return removed;
}

void MapLibrary::setError(const QString &error) {
    if (error == m_lastError) return;
    m_lastError = error;
    emit lastErrorChanged();
}
