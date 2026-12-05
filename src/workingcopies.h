#pragma once

#include <QCoreApplication>
#include <QString>
#include <QStringList>

// FEAT-136: a map of a content folder (Android's Mentis folder chosen with the system picker) is
// opened from a working copy in the app's own storage, because SQLite needs a real path and writes
// its journal beside the database. The copy is written back to the folder after the saves; until
// then it is "pending", and a pending copy is never replaced by the folder's older file. Widget-free
// and path-agnostic: the desktop tests use a local folder as the original.
class WorkingCopies {
    Q_DECLARE_TR_FUNCTIONS(WorkingCopies)

public:
    struct Checkout {
        QString path;  // the working copy to open, empty on failure
        QString error;
    };
    // The working copy of original, copied from it now; a pending copy (changes not written back,
    // the app killed before) is reused as it is.
    static Checkout open(const QString &original);
    // A new map to be written at original: the working copy's path (no file yet), pending.
    static Checkout create(const QString &original);

    // Empty when the path is not a working copy / the original has none.
    static QString originalOf(const QString &working);
    static QString workingFor(const QString &original);

    // The working copy changed: it is pending until written back.
    static void markChanged(const QString &working);
    // Writes a pending working copy over its original (one not pending is left alone: no new file
    // time, no gap in the folder): original.saving written and checked, the old file removed, the
    // copy renamed; failing after the removal, original.saving stays as the folder's copy. A content
    // provider gives another name when renaming onto an existing file and does not truncate a
    // document opened for writing (FEAT-136 stage 1), so nothing is rewritten in place. On failure the copy stays pending and error says so for the user. True for
    // a path that is not a working copy.
    static bool writeBack(const QString &working, QString *error);
    // The map was closed: a copy written back is removed; a pending one waits for retryPending, one
    // still open elsewhere stays.
    static void release(const QString &working);
    // Removed without writing back (a map the user deleted, a copy that turned out not to be a map).
    static void forget(const QString &working);
    static void forgetOriginal(const QString &original);
    // The pending copies not open are written back and removed, the others left over are removed.
    // The messages of those that failed.
    static QStringList retryPending();
    // An original moved or renamed inside the Mentis folder (MapFolder::moved).
    static void followMove(const QString &from, const QString &to);
};
