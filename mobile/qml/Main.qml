import QtQuick
import QtQuick.Controls
import Mentis.Mobile

// FEAT-097: Home (maps of the Mentis folder, open from the system picker or from another app) and the map. The map's
// changes are written when the app leaves the screen, where Android may end it without notice.
ApplicationWindow {
    id: window
    width: 412
    height: 915
    visible: true
    title: "Mentis"
    color: Theme.darkSunken

    MapLibrary { id: library }
    MobileMap { id: mobileMap }

    Connections {
        target: Qt.application
        function onStateChanged() {
            if (Qt.application.state !== Qt.ApplicationActive) mobileMap.save()
            else storageAccess.recheck()  // the folder's permission may have been revoked meanwhile
        }
    }

    // FEAT-136: the Mentis folder is chosen with the system folder picker, asked on the Home until
    // a folder is chosen or the modal is closed ("not now"). Once chosen, the maps kept so far in
    // the app's own folder move there; a revoked permission brings them back there and asks again.
    StorageAccess {
        id: storageAccess
        onGranted: {
            library.reload()
            home.showError(library.lastError)
            storageAccess.releasePrevious()  // only now: the old folder's maps had to be read
        }
        onLost: {
            library.reload()
            home.showError(library.lastError)
            if (!storageAccess.declined) folderAccess.open()
        }
    }
    Component.onCompleted: if (storageAccess.needed && !storageAccess.declined) folderAccess.open()

    function openMap(url) {
        if (mobileMap.openUrl(url, library)) stack.push(mapPage)
        else home.showError(mobileMap.lastError)
    }
    function openEntry(path) {
        if (mobileMap.openEntry(path, library)) stack.push(mapPage)
        else home.showError(mobileMap.lastError)
    }

    // FEAT-123: the Home's New map, written in the folder shown and opened.
    function createMap(folder, name, variant) {
        const ok = mobileMap.create(folder, name, variant)
        library.refresh()
        if (ok) stack.push(mapPage)
        else home.showError(mobileMap.lastError)
    }

    // FEAT-105: a map given by another app ("Open with", "Share") is copied into the Mentis folder
    // and opened; the open map is saved and closed first. A failed save keeps it open and asks.
    function openIncoming(url) {
        if (stack.depth > 1) {
            if (!mobileMap.close()) { saveFailed.open(); return }
            backHome()
        }
        openMap(url)
    }

    IncomingMaps {
        onReceived: url => window.openIncoming(url)
    }

    StackView {
        id: stack
        objectName: "stack"
        anchors.fill: parent
        initialItem: HomePage {
            id: home
            library: library
            onOpenRequested: url => window.openMap(url)
            onEntryOpenRequested: path => window.openEntry(path)
            onCreateRequested: (folder, name, variant) => window.createMap(folder, name, variant)
            onSettingsRequested: stack.push(settingsPage)
        }
    }

    Component {
        id: settingsPage
        SettingsPage {
            objectName: "settingsPage"
            mapLibrary: library
            folderPicker: storageAccess
            onBackRequested: stack.pop()
        }
    }

    Component {
        id: mapPage
        MapPage {
            objectName: "mapPage"
            map: mobileMap
            // A failed save keeps the map open until the user chooses to close it.
            onBackRequested: {
                if (mobileMap.close()) window.backHome()
                else saveFailed.open()
            }
        }
    }

    // FEAT-136: a map of a picked folder is written back from its working copy once closed.
    function backHome() {
        stack.pop()
        home.showError(library.writeBackPending())
        library.refresh()
    }

    ModalDialog {
        id: folderAccess
        objectName: "folderAccessDialog"
        title: qsTr("Mentis folder")
        anchors.centerIn: parent
        width: Math.min(window.width - 8 * Theme.grid, 400)
        // The X means "not now": the Home does not ask again (the Settings can still choose one).
        onCloseClicked: storageAccess.decline()
        Label {
            width: folderAccess.availableWidth
            text: qsTr("Mentis keeps your maps in a folder you choose, where every file manager finds them. Choose the Mentis folder, or create it.")
            wrapMode: Text.Wrap
            color: Theme.darkText
            font.pixelSize: Theme.bodySize
        }
        buttons: [
            DarkButton {
                objectName: "folderAccessChooseButton"
                text: qsTr("Choose folder")
                primary: true
                onClicked: { folderAccess.close(); storageAccess.request() }
            }
        ]
    }

    // As the desktop's closing (MainWindow::closeEvent): a failed save asks before closing.
    ModalDialog {
        id: saveFailed
        objectName: "saveFailedDialog"
        title: qsTr("Save failed")
        anchors.centerIn: parent
        width: Math.min(window.width - 8 * Theme.grid, 400)
        onAccepted: { mobileMap.closeWithoutSaving(); window.backHome() }
        Label {
            width: saveFailed.availableWidth  // not parent.width: a binding loop on the dialog's implicit height
            text: qsTr("The latest changes have not been saved. Close anyway?") + "\n\n" + mobileMap.lastError
            wrapMode: Text.Wrap
            color: Theme.darkText
            font.pixelSize: Theme.bodySize
        }
        buttons: [
            DarkButton {
                objectName: "closeAnywayButton"
                text: qsTr("Close")
                primary: true
                onClicked: saveFailed.accept()
            }
        ]
    }
}
