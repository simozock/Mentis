#include "workingcopies.h"

#include "mapfolder.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QSettings>
#include <QStandardPaths>

#include <optional>

namespace {

const QString kGroup = QStringLiteral("workingCopies");
const QString kPartial = QStringLiteral(".part");
// The write-back's temporary name in the folder. Not ".part": MapFolder removes those as cut copies,
// and once the old file is removed this one may be the folder's only copy of the map.
const QString kSaving = QStringLiteral(".saving");

struct Entry {
    QString id;  // the copy's folder under baseDirectory, and its settings group
    QString original;
    QString working;
    bool pending = false;
};

QString baseDirectory() {
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/working-copies");
}

QList<Entry> entries() {
    QSettings settings;
    settings.beginGroup(kGroup);
    QList<Entry> all;
    for (const QString &id : settings.childGroups()) {
        settings.beginGroup(id);
        all.append({id, settings.value(QStringLiteral("original")).toString(), settings.value(QStringLiteral("working")).toString(),
                    settings.value(QStringLiteral("pending")).toBool()});
        settings.endGroup();
    }
    return all;
}

void store(const Entry &entry) {
    QSettings settings;
    settings.beginGroup(kGroup + QLatin1Char('/') + entry.id);
    settings.setValue(QStringLiteral("original"), entry.original);
    settings.setValue(QStringLiteral("working"), entry.working);
    settings.setValue(QStringLiteral("pending"), entry.pending);
}

std::optional<Entry> byOriginal(const QString &original) {
    const QString clean = MapFolder::cleanPath(original);
    for (const Entry &entry : entries())
        if (entry.original == clean) return entry;
    return std::nullopt;
}

std::optional<Entry> byWorking(const QString &working) {
    const QString clean = QDir::cleanPath(QFileInfo(working).absoluteFilePath());
    for (const Entry &entry : entries())
        if (entry.working == clean) return entry;
    return std::nullopt;
}

// The copy's own folder goes with it: SQLite's journal and the lock are beside it.
void drop(const Entry &entry) {
    QDir(QDir(baseDirectory()).filePath(entry.id)).removeRecursively();
    QSettings().remove(kGroup + QLatin1Char('/') + entry.id);
}

Entry newEntry(const QString &original) {
    const QString clean = MapFolder::cleanPath(original);
    if (const auto old = byOriginal(clean)) drop(*old);
    // A folder of its own per copy: the map keeps its file name (its title on the phone).
    const QByteArray seed = clean.toUtf8() + QByteArray::number(QDateTime::currentMSecsSinceEpoch());
    const QString id = QString::fromLatin1(QCryptographicHash::hash(seed, QCryptographicHash::Sha1).toHex().left(16));
    const QString directory = QDir(baseDirectory()).filePath(id);
    QDir().mkpath(directory);
    return {id, clean, QDir::cleanPath(QDir(directory).filePath(MapFolder::fileNameOf(clean))), false};
}

QString notWrittenBack(const Entry &entry, const QString &reason) {
    return WorkingCopies::tr("The map %1 is not in the Mentis folder yet: %2").arg(MapFolder::fileNameOf(entry.original), reason);
}

}  // namespace

WorkingCopies::Checkout WorkingCopies::open(const QString &original) {
    Checkout checkout;
    if (const auto known = byOriginal(original); known && QFileInfo(known->working).isFile()) {
        // Newer than the folder's file; one open elsewhere is opened again (the lock then refuses it).
        if (known->pending || MapFolder::isOpen(known->working)) { checkout.path = known->working; return checkout; }
    }
    const Entry entry = newEntry(original);
    const QString partial = entry.working + kPartial;
    QFile source(entry.original);
    if (!source.copy(partial) || !QFile::rename(partial, entry.working)) {
        checkout.error = tr("The map cannot be read: %1").arg(source.errorString());
        drop(entry);
        return checkout;
    }
    store(entry);
    checkout.path = entry.working;
    return checkout;
}

WorkingCopies::Checkout WorkingCopies::create(const QString &original) {
    Entry entry = newEntry(original);
    entry.pending = true;
    store(entry);
    return {entry.working, QString()};
}

QString WorkingCopies::originalOf(const QString &working) {
    const auto entry = byWorking(working);
    return entry ? entry->original : QString();
}

QString WorkingCopies::workingFor(const QString &original) {
    const auto entry = byOriginal(original);
    return entry ? entry->working : QString();
}

void WorkingCopies::markChanged(const QString &working) {
    auto entry = byWorking(working);
    if (!entry || entry->pending) return;
    entry->pending = true;
    store(*entry);
}

bool WorkingCopies::writeBack(const QString &working, QString *error) {
    auto entry = byWorking(working);
    if (!entry || !entry->pending) return true;  // nothing new: the folder's file is left as it is
    const QString saving = entry->original + kSaving;
    bool originalRemoved = false;
    const auto failed = [&](const QString &reason) {
        // Once the old file is gone the complete copy stays, under its temporary name.
        if (!originalRemoved) QFile::remove(saving);
        if (error) *error = notWrittenBack(*entry, reason);
        return false;
    };
    QFile::remove(saving);  // left by a cut write-back; the working copy is newer
    QFile source(entry->working);
    if (!source.copy(saving)) return failed(source.errorString());
    if (QFileInfo(saving).size() != QFileInfo(entry->working).size()) return failed(tr("the copy is incomplete"));
    if (QFileInfo::exists(entry->original) && !QFile::remove(entry->original)) return failed(tr("the old file cannot be replaced"));
    // From here the folder holds the map under its temporary name until the rename; the working copy
    // stays pending, so a crash now is repaired by the next retryPending.
    originalRemoved = true;
    if (!QFile::rename(saving, entry->original) || !QFileInfo::exists(entry->original)) return failed(tr("the file cannot be renamed"));
    entry->pending = false;
    store(*entry);
    return true;
}

void WorkingCopies::release(const QString &working) {
    const auto entry = byWorking(working);
    // Still open elsewhere (open() hands out the same copy): its holder releases it.
    if (entry && !entry->pending && !MapFolder::isOpen(entry->working)) drop(*entry);
}

void WorkingCopies::forget(const QString &working) {
    if (const auto entry = byWorking(working)) drop(*entry);
}

void WorkingCopies::forgetOriginal(const QString &original) {
    if (const auto entry = byOriginal(original)) drop(*entry);
}

QStringList WorkingCopies::retryPending() {
    QStringList errors;
    for (const Entry &entry : entries()) {
        if (!QFileInfo(entry.working).isFile()) {
            if (!entry.pending || !MapFolder::isOpen(entry.working)) drop(entry);  // a new map not saved yet keeps its entry while open
            continue;
        }
        if (MapFolder::isOpen(entry.working)) continue;
        QString error;
        if (entry.pending && !writeBack(entry.working, &error)) { errors.append(error); continue; }
        drop(entry);
    }
    return errors;
}

void WorkingCopies::followMove(const QString &from, const QString &to) {
    for (Entry entry : entries()) {
        const QString now = MapFolder::moved(entry.original, from, to);
        if (now == entry.original) continue;
        entry.original = now;
        store(entry);
    }
}
