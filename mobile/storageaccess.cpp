#include "storageaccess.h"

#include "mapfolder.h"

#include <QSettings>

#ifdef Q_OS_ANDROID
#include <QCoreApplication>
#include <QJniEnvironment>
#include <QJniObject>
#include <QPointer>
#include <QtCore/private/qandroidextras_p.h>
#endif

namespace {

const QString kDeclinedKey = QStringLiteral("mentisFolderAccessDeclined");

}  // namespace

StorageAccess::StorageAccess(QObject *parent) : QObject(parent) {
#ifdef Q_OS_ANDROID
    m_needed = MapFolder::chosenTree().isEmpty();
#endif
}

bool StorageAccess::declined() const { return QSettings().value(kDeclinedKey, false).toBool(); }

void StorageAccess::decline() {
    QSettings().setValue(kDeclinedKey, true);
    emit changed();
}

void StorageAccess::recheck() {
#ifdef Q_OS_ANDROID
    const bool needed = MapFolder::chosenTree().isEmpty();
    if (needed == m_needed) return;
    m_needed = needed;
    emit changed();
    if (needed) emit lost();
    else emit granted();
#endif
}

void StorageAccess::chosen(const QString &uri) {
    if (uri.isEmpty()) return;  // the picker cancelled
    const QString previous = MapFolder::chosenTree();
    if (!previous.isEmpty() && previous != uri) m_previous = previous;
    MapFolder::setChosenTree(uri);
    QSettings().remove(kDeclinedKey);
    m_needed = MapFolder::chosenTree().isEmpty();
    emit changed();
    if (!m_needed) emit granted();
}

#ifdef Q_OS_ANDROID

namespace {

constexpr int kRequestCode = 0x4d46;  // "MF"
constexpr jint kResultOk = -1;        // Activity.RESULT_OK
// Intent.FLAG_GRANT_READ_URI_PERMISSION | FLAG_GRANT_WRITE_URI_PERMISSION
constexpr jint kReadWrite = 0x1 | 0x2;
constexpr jint kPersistable = 0x40;  // Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION

QJniObject contentResolver() {
    const QJniObject context(QNativeInterface::QAndroidApplication::context().object());
    return context.callObjectMethod("getContentResolver", "()Landroid/content/ContentResolver;");
}

QJniObject parseUri(const QString &uri) {
    return QJniObject::callStaticObjectMethod("android/net/Uri", "parse", "(Ljava/lang/String;)Landroid/net/Uri;",
                                              QJniObject::fromString(uri).object<jstring>());
}

}  // namespace

void StorageAccess::request() {
    QJniObject intent("android/content/Intent", "(Ljava/lang/String;)V",
                      QJniObject::fromString(QStringLiteral("android.intent.action.OPEN_DOCUMENT_TREE")).object<jstring>());
    intent.callObjectMethod("addFlags", "(I)Landroid/content/Intent;", kReadWrite | kPersistable);
    // The picker opens on the internal storage's Mentis, where Mentis 1.1.0 kept the maps
    // (DocumentsContract.EXTRA_INITIAL_URI, Android 8 and later; a missing folder shows the storage).
    // The root itself cannot be chosen (FEAT-136 stage 1); the picker offers "Create new folder".
    const QJniObject initial = QJniObject::callStaticObjectMethod(
        "android/provider/DocumentsContract", "buildDocumentUri", "(Ljava/lang/String;Ljava/lang/String;)Landroid/net/Uri;",
        QJniObject::fromString(QStringLiteral("com.android.externalstorage.documents")).object<jstring>(),
        QJniObject::fromString(QStringLiteral("primary:Mentis")).object<jstring>());
    if (initial.isValid())
        intent.callObjectMethod("putExtra", "(Ljava/lang/String;Landroid/os/Parcelable;)Landroid/content/Intent;",
                                QJniObject::fromString(QStringLiteral("android.provider.extra.INITIAL_URI")).object<jstring>(), initial.object());
    QPointer<StorageAccess> self(this);
    QtAndroidPrivate::startActivity(intent, kRequestCode, [self](int, int resultCode, const QJniObject &data) {
        QString uri;
        if (resultCode == kResultOk && data.isValid()) {
            const QJniObject tree = data.callObjectMethod("getData", "()Landroid/net/Uri;");
            if (tree.isValid()) {
                // Kept across restarts; without it the folder is readable only until the app ends.
                // https://developer.android.com/reference/android/content/ContentResolver#takePersistableUriPermission(android.net.Uri,%20int)
                const QJniObject resolver = contentResolver();
                resolver.callMethod<void>("takePersistableUriPermission", "(Landroid/net/Uri;I)V", tree.object(), kReadWrite);
                if (!QJniEnvironment().checkAndClearExceptions()) uri = tree.toString();
            }
        }
        QMetaObject::invokeMethod(QCoreApplication::instance(), [self, uri] { if (self) self->chosen(uri); }, Qt::QueuedConnection);
    });
}

// An app holds a limited number of persisted permissions:
// https://developer.android.com/training/data-storage/shared/documents-files#persist-permissions
void StorageAccess::releasePrevious() {
    if (m_previous.isEmpty()) return;
    contentResolver().callMethod<void>("releasePersistableUriPermission", "(Landroid/net/Uri;I)V", parseUri(m_previous).object(), kReadWrite);
    QJniEnvironment().checkAndClearExceptions();
    m_previous.clear();
}

#else

void StorageAccess::request() {}
void StorageAccess::releasePrevious() {}

#endif
