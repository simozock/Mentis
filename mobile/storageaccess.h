#pragma once

#include <QObject>
#include <QtQml/qqmlregistration.h>

// FEAT-136: the Mentis folder on Android is chosen with the system folder picker
// (ACTION_OPEN_DOCUMENT_TREE) and Mentis keeps its permission (takePersistableUriPermission), as
// Google Play allows the access to all files only to file managers and similar apps.
// https://developer.android.com/training/data-storage/shared/documents-files#grant-access-directory
// https://support.google.com/googleplay/android-developer/answer/10467955
// Elsewhere nothing is needed.
class StorageAccess : public QObject {
    Q_OBJECT
    QML_ELEMENT
    // True on Android while no folder is chosen, or its permission was revoked.
    Q_PROPERTY(bool needed READ needed NOTIFY changed)
    // The user closed the modal ("not now"): the Home does not ask again.
    Q_PROPERTY(bool declined READ declined NOTIFY changed)

public:
    explicit StorageAccess(QObject *parent = nullptr);

    bool needed() const { return m_needed; }
    bool declined() const;

    // Opens the picker; granted() follows when the user chose a folder.
    Q_INVOKABLE void request();
    Q_INVOKABLE void decline();
    // Reads the permission again (the user may revoke it in the system settings at any time).
    Q_INVOKABLE void recheck();
    // Another folder was chosen and its maps moved (MapLibrary::reload): the old one's permission
    // is given back (an app holds a limited number).
    Q_INVOKABLE void releasePrevious();

signals:
    void changed();
    // A folder was chosen (also another one, from the Settings).
    void granted();
    // The folder's permission is gone: the maps go to the app's own folder until one is chosen.
    void lost();

private:
    void chosen(const QString &uri);

    bool m_needed = false;
    QString m_previous;  // the tree chosen before, kept readable until its maps moved
};
