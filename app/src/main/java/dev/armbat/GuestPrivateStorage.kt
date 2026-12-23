// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.content.ContextWrapper
import java.io.File

/**
 * A guest's private storage: what the platform keeps in /data/data/<package>
 * (shared_prefs, databases, files, app_<name>, no_backup, code_cache).
 *
 * It lives in the guest's own tree, [GuestStorage.dataDir], the same folder the
 * native side maps /data/data/<package>/ and /data/user/0/<package>/ to, so a
 * game whose Java half writes a file its native half reads (or the other way
 * round) sees one set of files. The platform would put the Java half's files
 * in the container's private directory instead, one directory for every
 * guest: two games that both keep "Cocos2dxPrefsFile" read each other's saves.
 *
 * Earlier builds did exactly that, so a guest's old files may still sit in the
 * container's directory ([legacyRoot]). Each one moves into the guest tree the
 * first time a guest asks for it by name, and only if that guest has no file
 * of the name yet. The move is per name and on demand because the old
 * directory does not say which guest wrote what: moving everything into the
 * first guest started would give it every other guest's saves too.
 */
internal class GuestPrivateStorage(private val guestPackage: String, private val legacyRoot: File?) {

    val root: File get() = GuestStorage.dataDir(guestPackage)

    /** A folder of the tree, created on demand as the platform does. */
    fun dir(name: String): File {
        val dir = File(root, name)
        if (!dir.isDirectory) {
            GuestStorage.ensure(guestPackage)
            dir.mkdirs()
        }
        return dir
    }

    /** files/<name>, for openFileInput, openFileOutput and their kin. */
    fun file(name: String): File {
        val file = File(dir(FILES), plainName(name))
        if (name !in CONTAINER_FILES) {
            adopt(FILES, name, emptyList())
        }
        return file
    }

    /** databases/<name>; an absolute name is taken as is, like the platform. */
    fun database(name: String): File {
        if (name.startsWith(File.separatorChar)) {
            return File(name)
        }
        val file = File(dir(DATABASES), plainName(name))
        // Asked for by a journal's name, the database it belongs to comes with it.
        val main = DATABASE_COMPANIONS.firstOrNull(name::endsWith)?.let(name::removeSuffix) ?: name
        adopt(DATABASES, main, DATABASE_COMPANIONS.map { main + it })
        return file
    }

    /** shared_prefs, with <name>.xml moved over from the container first. */
    fun preferences(name: String?): File {
        val dir = dir(SHARED_PREFS)
        // The platform files a null name as "null".
        val file = "$name.xml"
        // A name with a path in it moves nothing: the platform refuses it next.
        if (name == null || (File.separatorChar !in name && !isContainerPreferences(name))) {
            adopt(SHARED_PREFS, file, listOf("$file.bak"))
        }
        return dir
    }

    /** app_<name>, for Context.getDir. */
    fun appDir(name: String): File {
        val folder = APP_PREFIX + plainName(name)
        val dir = File(root, folder)
        if (name !in CONTAINER_APP_DIRS) {
            adoptFolder(folder)
        }
        if (!dir.isDirectory) {
            dir.mkdirs()
        }
        return dir
    }

    /**
     * Moves <folder>/<name> and its companions (a database's journal, the
     * backup copy of a preferences file) from the container's directory, all
     * or none: the guest's own file of that name wins, and an old journal must
     * not end up beside a database it does not belong to.
     */
    private fun adopt(folder: String, name: String, companions: List<String>) {
        val legacy = legacyRoot ?: return
        synchronized(LOCK) {
            val old = File(legacy, "$folder/$name")
            val new = File(root, "$folder/$name")
            if (!old.isFile || new.exists() || companions.any { File(root, "$folder/$it").exists() }) {
                return
            }
            for (each in listOf(name) + companions) {
                val from = File(legacy, "$folder/$each")
                if (from.isFile) {
                    move(from, File(root, "$folder/$each"))
                }
            }
        }
    }

    private fun adoptFolder(folder: String) {
        val legacy = legacyRoot ?: return
        synchronized(LOCK) {
            val old = File(legacy, folder)
            val new = File(root, folder)
            if (!old.isDirectory || new.exists()) {
                return
            }
            move(old, new)
        }
    }

    /**
     * /data and the shared storage are different file systems, so a rename
     * mostly fails and the file is copied. The copy goes to a temporary name
     * first: a guest that dies halfway must not find half a save under the
     * real name next time.
     */
    private fun move(from: File, to: File) {
        to.parentFile?.mkdirs()
        if (from.renameTo(to)) {
            ArmbatLog.i(TAG, "storage: moved ${from.path} to ${to.path}")
            return
        }
        val temporary = File(to.parentFile, ".${to.name}.move-${android.os.Process.myPid()}")
        val copied = runCatching {
            temporary.deleteRecursively()
            from.copyRecursively(temporary, overwrite = true)
            temporary.renameTo(to)
        }.getOrDefault(false)
        if (copied) {
            from.deleteRecursively()
            ArmbatLog.i(TAG, "storage: moved ${from.path} to ${to.path}")
        } else {
            temporary.deleteRecursively()
            ArmbatLog.w(TAG, "storage: could not move ${from.path} to ${to.path}")
        }
    }

    companion object {
        private const val TAG = "Armbat"
        private const val FILES = "files"
        private const val DATABASES = "databases"
        private const val SHARED_PREFS = "shared_prefs"
        private const val APP_PREFIX = "app_"
        private val LOCK = Any()

        /** What SQLite keeps beside a database of the same name. */
        private val DATABASE_COMPANIONS = listOf("-journal", "-wal", "-shm")

        /**
         * The container's own files in its directory. They stay where they
         * are whatever a guest asks for: preferences named armbat*
         * (AppLocale, ArmbatLog, GuestScreen) and WebView's, the APK being
         * imported, WebView's app_ folders.
         */
        private val CONTAINER_FILES = setOf("import.apk")
        private val CONTAINER_APP_DIRS = setOf("webview", "textures")

        private fun isContainerPreferences(name: String): Boolean =
            name.startsWith("armbat") || name == "WebViewChromiumPrefs"

        /** The platform refuses a name with a path in it the same way. */
        private fun plainName(name: String): String {
            require(name.indexOf(File.separatorChar) < 0) { "File $name contains a path separator" }
            return name
        }

        /**
         * A context whose preferences live in [dir]. The platform has no
         * public way to move them: getSharedPreferences(File, int) and
         * getSharedPreferencesPath are hidden and blocked, but the folder they
         * resolve names against is ContextImpl.mPreferencesDir, which apps may
         * still set (unsupported-app-usage list). A configuration context is a
         * ContextImpl of its own, so setting the field moves nothing else.
         * Null when the platform refuses; the caller then keeps the
         * platform's folder.
         */
        fun preferencesContext(base: Context, dir: File): Context? = runCatching {
            var impl: Context = base.createConfigurationContext(base.resources.configuration)
            while (impl is ContextWrapper) {
                impl = impl.baseContext
            }
            val field = impl.javaClass.getDeclaredField("mPreferencesDir")
            field.isAccessible = true
            field.set(impl, dir)
            impl
        }.onFailure {
            ArmbatLog.w(TAG, "storage: guest preferences stay in the container's folder: $it")
        }.getOrNull()
    }
}
