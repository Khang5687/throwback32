// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.pm.PackageManager.COMPONENT_ENABLED_STATE_DEFAULT
import android.net.Uri
import java.io.File
import java.io.IOException

/**
 * What one archive switched on and off among its own components
 * (PackageManager.setComponentEnabledSetting). The platform keeps this for an
 * installed package through every restart and for all its processes, so each
 * component that is not at its manifest's default has a small file in [folder].
 * Two processes that switch different components never write the same file.
 */
internal class GuestComponentStates(private val folder: File) {

    operator fun get(className: String): Int {
        val file = file(className)
        if (!file.isFile) {
            return COMPONENT_ENABLED_STATE_DEFAULT
        }
        return try {
            file.readText().toIntOrNull() ?: COMPONENT_ENABLED_STATE_DEFAULT
        } catch (_: IOException) {
            // Another process put it back to the default just now.
            COMPONENT_ENABLED_STATE_DEFAULT
        }
    }

    @Synchronized
    operator fun set(className: String, state: Int) {
        val file = file(className)
        if (state == COMPONENT_ENABLED_STATE_DEFAULT) {
            file.delete()
            return
        }
        try {
            folder.mkdirs()
            // No component's file has a # in its name. The rename keeps a reader from half a file.
            val next = File(folder, "#${android.os.Process.myPid()}")
            next.writeText(state.toString())
            if (!next.renameTo(file)) {
                ArmbatLog.w("Armbat", "components: cannot save the state of $className")
            }
        } catch (error: IOException) {
            ArmbatLog.w("Armbat", "components: cannot save the state of $className", error)
        }
    }

    private fun file(className: String) = File(folder, Uri.encode(className))
}
