// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.net.Uri

/**
 * The files of an import that waits for "All files access", which the player
 * gives on a screen of the system's: they are imported on the way back, or
 * forgotten when the answer was no.
 */
internal class WaitingPick {
    var files: List<Uri> = emptyList()
        private set
    private var left = false

    /** The system's screen comes next. */
    fun keep(files: List<Uri>) {
        this.files = files
        left = false
    }

    /** The app went off the screen. */
    fun left() {
        left = true
    }

    /**
     * The app is in front, with [access] or without. The files to import now,
     * once; else nothing. Android may also bring the app to the front on the
     * way from the file picker to its access screen: no answer yet.
     */
    fun back(access: Boolean): List<Uri> {
        if (!access && !left) {
            return emptyList()
        }
        return files.takeIf { access }.orEmpty().also { files = emptyList() }
    }
}
