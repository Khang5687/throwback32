// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.IntentSender
import android.content.pm.ShortcutInfo
import android.content.pm.ShortcutManager

/**
 * Where a guest's launcher shortcuts land.
 *
 * A ShortcutInfo carries the package of the context it was built with, the
 * archive's, and the shortcut service refuses one whose package is not the
 * caller's ("Shortcut package name mismatch", a SecurityException a phone
 * never throws). Published under the container's name instead they would sit
 * on the container's own icon and open components no installed package has.
 *
 * So the archive's shortcuts are kept here for as long as it runs: it reads
 * back what it published, as on a launcher that shows none, and pinning is
 * answered "not supported", as such a launcher does. The limits
 * (getMaxShortcutCountPerActivity and the rest) stay the platform's.
 *
 * [GuestDex] redirects the archive's call sites here, the receiver first.
 */
@Suppress("UNUSED_PARAMETER")
object GuestShortcuts {
    // By id, in the order published.
    private val dynamic = LinkedHashMap<String, ShortcutInfo>()

    @JvmStatic
    fun setDynamicShortcuts(manager: ShortcutManager, shortcuts: List<ShortcutInfo>): Boolean = synchronized(dynamic) {
        dynamic.clear()
        shortcuts.associateByTo(dynamic) { it.id }
        true
    }

    @JvmStatic
    fun addDynamicShortcuts(manager: ShortcutManager, shortcuts: List<ShortcutInfo>): Boolean = synchronized(dynamic) {
        shortcuts.associateByTo(dynamic) { it.id }
        true
    }

    @JvmStatic
    fun pushDynamicShortcut(manager: ShortcutManager, shortcut: ShortcutInfo) {
        addDynamicShortcuts(manager, listOf(shortcut))
    }

    /** Changes the published ones among [shortcuts]; the others are ignored, as on a phone. */
    @JvmStatic
    fun updateShortcuts(manager: ShortcutManager, shortcuts: List<ShortcutInfo>): Boolean = synchronized(dynamic) {
        shortcuts.filter { it.id in dynamic }.associateByTo(dynamic) { it.id }
        true
    }

    @JvmStatic
    fun removeDynamicShortcuts(manager: ShortcutManager, ids: List<String>) {
        synchronized(dynamic) { dynamic.keys.removeAll(ids.toSet()) }
    }

    @JvmStatic
    fun removeAllDynamicShortcuts(manager: ShortcutManager) = synchronized(dynamic) { dynamic.clear() }

    @JvmStatic
    fun getDynamicShortcuts(manager: ShortcutManager): List<ShortcutInfo> =
        synchronized(dynamic) { ArrayList(dynamic.values) }

    @JvmStatic
    fun isRequestPinShortcutSupported(manager: ShortcutManager): Boolean = false

    @JvmStatic
    fun requestPinShortcut(manager: ShortcutManager, shortcut: ShortcutInfo, result: IntentSender?): Boolean = false
}
