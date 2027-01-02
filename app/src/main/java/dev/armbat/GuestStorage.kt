// Modified for Throwback32: debug builds keep the tree in the app's own external files dir while all files access is missing; the data and obb folders use the platform's `Android/` spelling (an older lower-case `android/` folder moves over); the debug tree is checked before the all-files grant; a tagged build (BuildConfig.BUILD_TAG) keeps its shared tree in its own armbat-<tag> folder; clear() empties one guest's data, as "clear data" does; a guest added new has its private folders apart from Android/data/<package>, which is its external folder then, as on a device.
package dev.armbat

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Environment
import android.provider.Settings
import java.io.File
import java.io.IOException
import java.nio.file.FileVisitResult
import java.nio.file.Files
import java.nio.file.Path
import java.nio.file.SimpleFileVisitor
import java.nio.file.attribute.BasicFileAttributes
import java.util.concurrent.ConcurrentHashMap
import androidx.core.net.toUri

/**
 * The shared tree the container keeps its guests in.
 *
 * Everything a guest owns lives under one folder on the shared storage instead
 * of the container's private directory: the archives themselves, a game's
 * internal data and its expansion files. The user can then put an APK or a
 * downloaded obb there with a file manager or adb, and back a save up by
 * copying it out. The layout mirrors what an installed application has, one
 * level below the container's own folder:
 *
 *     armbat/<name>.apk
 *     armbat/Android/data/<package>/{files,cache}
 *     armbat/Android/obb/<package>
 *     armbat/Android/private/<package>/{files,cache,databases,shared_prefs}
 *
 * The last one stands for /data/data/<package>. Earlier builds had it at
 * Android/data/<package> and the external folders in `external` below it. A
 * guest with files from then keeps that layout for good, also when they are
 * copied in after it was added: they are its saves ([isApart]).
 *
 * `Android` is spelled as on a device because guests compose these paths
 * themselves: the APK expansion library, Halfbrick's Mortar, PopCap's and
 * Unreal 3's launchers all build `getExternalStorageDirectory() +
 * "/Android/obb/" + package`, and that root is this folder
 * ([GuestEnvironment]). Whether the storage under it folds case depends on the
 * device's file system, so the folders carry the exact name instead.
 *
 * The shared storage is only reachable with "all files access": since Android
 * 11 an application cannot read an arbitrary folder on /sdcard without it.
 * While it is missing the tree is unusable, so the launcher asks for it before
 * anything else and the library stays empty until the answer is yes.
 *
 * Debug builds have a second home for the tree that needs no permission: an
 * `armbat` folder inside the container's own external files directory
 * (/sdcard/Android/data/<container>/files/armbat), so a test run on a phone
 * where the grant cannot be scripted still works. The folder's existence is
 * the opt-in, and the shared tree wins whenever all files access is granted.
 * The container creates the folder itself ([usePrivateTree], on every debug
 * launch without the grant): on a OnePlus 13 a folder made there by adb shell
 * counted as present but showed an empty library and took no log file.
 */
object GuestStorage {

    /**
     * The folder under the shared storage root. A tagged debug build (see
     * app/build.gradle.kts) is a second install of the container, and the
     * tree holds the guests' private data: two installs sharing one folder
     * would run the same game's saves from two builds at once. Each tag gets
     * its own folder; the debug-only tree is inside the install already.
     */
    private val FOLDER = sharedFolder(BuildConfig.BUILD_TAG)

    internal fun sharedFolder(tag: String): String = if (tag.isEmpty()) "armbat" else "armbat-$tag"

    /** The debug-only tree's folder name inside the install's own files dir. */
    private const val PRIVATE_FOLDER = "armbat"

    /** The debug-only tree in the container's external files dir, see [init]. */
    @Volatile
    private var privateTree: File? = null

    /**
     * Records where the debug-only tree would be. Called once at process start,
     * before anything asks for [root].
     */
    fun init(context: Context) {
        if (!BuildConfig.DEBUG) {
            return
        }
        privateTree = runCatching { context.getExternalFilesDir(null) }.getOrNull()?.let { File(it, PRIVATE_FOLDER) }
    }

    /**
     * Debug only: creates the private tree, so it is the root from now on
     * unless all files access is granted. False when there is no such tree.
     */
    fun usePrivateTree(): Boolean {
        val tree = privateTree ?: return false
        return tree.isDirectory || tree.mkdirs()
    }

    /**
     * The debug-only tree when it is in use: the folder exists, and no grant.
     * The folder is checked first: it is absent in release builds and in unit
     * tests, and the grant query costs an app-ops call on every path asked for.
     */
    private fun privateRoot(): File? =
        privateTree?.takeIf { it.isDirectory && !Environment.isExternalStorageManager() }

    /** Shared storage root, e.g. /storage/emulated/0, or the debug-only tree. */
    @Suppress("DEPRECATION")
    fun root(): File = privateRoot() ?: File(Environment.getExternalStorageDirectory(), FOLDER)

    fun isAvailable(): Boolean = Environment.isExternalStorageManager() || privateRoot() != null

    /** The guest's private folder, the stand-in for /data/data/<package>. */
    fun dataDir(packageName: String): File =
        if (isApart(packageName)) privateDir(packageName) else sharedDir(packageName)

    /**
     * What a guest reaches that builds its external folder's path itself, from
     * the root of the shared storage or from "/sdcard", in Java or in native
     * code. In the earlier layout that is its private folder: Zombiewood
     * deletes it when it is empty, and lost getFilesDir().
     */
    fun sharedDir(packageName: String): File = File(root(), "Android/data/$packageName")

    private fun privateDir(packageName: String): File = File(root(), "$PRIVATE/$packageName")

    /**
     * Whether the guest's private and external folders lie apart, as on a
     * device, or in the earlier layout, one inside the other. This is the one
     * place that decides it: a folder with files in it at Android/data/<package>
     * before the first answer is from an earlier build (or a save put there for
     * one), and stays the private one. The answer is a file beside the private
     * folders, made before any folder is, so nothing a guest or "clear data"
     * deletes can change it, and neither can a process that ends in between.
     *
     * "Together" is for good. "Apart" is once the guest has a private file; the
     * answer's file is empty until then. Up to there an earlier build's save may
     * still be copied in, on a new phone after the game was added
     * ([holdsEarlierSaves]), and makes it "together".
     *
     * Without access to the storage nothing there can be known, and nothing is
     * decided.
     */
    private fun isApart(packageName: String): Boolean {
        if (packageName.isEmpty()) {
            return false
        }
        val private = privateDir(packageName)
        playing[private]?.let { return it }
        decided(packageName)?.let { return it }
        val apartAnswer = answer(packageName, APART)
        val open = apartAnswer.exists()
        if (!isAvailable()) {
            return open
        }
        val hasPrivate = private.exists()
        val played = holdsFiles(private)
        val apart = played || !holdsEarlierSaves(packageName) &&
            (open || hasPrivate || !holdsFiles(sharedDir(packageName)) && !holdsFiles(File(root(), "android/data/$packageName")))
        // The folder just seen may be from another process of the container that
        // decided in between.
        decided(packageName)?.let { return it }
        if (apart && open && !played) {
            return true
        }
        val written = runCatching {
            apartAnswer.parentFile?.mkdirs()
            when {
                played -> apartAnswer.writeText("1\n")
                apart -> apartAnswer.createNewFile()
                else -> {
                    // It counts more than the other, which may stay behind when the process ends here.
                    answer(packageName, TOGETHER).createNewFile()
                    apartAnswer.delete()
                }
            }
        }
        if (written.isFailure) {
            ArmbatLog.w("Armbat", "storage: could not write the answer for $packageName: ${written.exceptionOrNull()}")
            // The earlier layout needs no answer: the guest's files tell it.
            return apart && (open || hasPrivate)
        }
        if (!open || !apart) {
            ArmbatLog.i("Armbat", "storage: $packageName keeps its private files in ${if (apart) PRIVATE else "Android/data"}")
        }
        return apart
    }

    /** What only an earlier build had below Android/data/<package>, with a file in it. */
    private fun holdsEarlierSaves(packageName: String): Boolean =
        EARLIER_FOLDERS.any { holdsFiles(File(sharedDir(packageName), it)) }

    /** The answers for guests that run in this process: a save copied in now must not move their folders. */
    private val playing = ConcurrentHashMap<File, Boolean>()

    /** [ensure] for a guest that is about to run in this process. */
    fun start(packageName: String) {
        val private = privateDir(packageName)
        playing.remove(private)
        ensure(packageName)
        if (isAvailable()) {
            playing[private] = isApart(packageName)
        }
    }

    /** Whether anything but empty folders is there. A folder that cannot be read may hold a save. */
    private fun holdsFiles(file: File): Boolean = when {
        Files.isSymbolicLink(file.toPath()) -> true
        // Another process of the container may make the folder between two looks; an empty one is no save.
        !file.isDirectory -> file.exists() && !file.isDirectory
        else -> file.listFiles()?.any(::holdsFiles) ?: true
    }

    /** The answer once it is for good. */
    private fun decided(packageName: String): Boolean? = when {
        answer(packageName, TOGETHER).exists() -> false
        answer(packageName, APART).length() > 0 -> true
        else -> null
    }

    private fun answer(packageName: String, kind: String) = File(root(), "$PRIVATE/$packageName$kind")

    private const val PRIVATE = "Android/private"

    // No package name has a dash in it.
    private const val APART = "-apart"
    private const val TOGETHER = "-together"

    /** No guest gets a folder of these names below Android/data/<package> any more. */
    val EARLIER_FOLDERS = listOf("shared_prefs", "databases", "external")

    /**
     * The external files directory of a guest. It is deliberately not the same
     * directory as the internal one (see GuestLauncher.getExternalFilesDir):
     * the platform separates them because an application may wipe the external
     * tree, and a guest that does so must not lose its private files.
     */
    fun externalFilesDir(packageName: String): File = File(externalDir(packageName), "files")

    fun externalCacheDir(packageName: String): File = File(externalDir(packageName), "cache")

    /** The guest's external folder, what Android/data/<package> is on a device. */
    fun externalDir(packageName: String): File =
        if (isApart(packageName)) sharedDir(packageName) else File(sharedDir(packageName), "external")

    /** The guest's expansion files, the stand-in for Android/obb. */
    fun obbDir(packageName: String): File = File(root(), "Android/obb/$packageName")

    private val DATA_FOLDERS = listOf("files", "cache", "databases", "shared_prefs")

    /**
     * Creates the directories an application expects to exist before it writes
     * into them, so a user can drop an obb or a save in place before the game
     * has ever been started.
     */
    fun ensure(packageName: String) {
        if (packageName.isEmpty()) {
            return
        }
        if (!isApart(packageName)) {
            moveLowerCase("data", packageName)
        }
        moveLowerCase("obb", packageName)
        val data = dataDir(packageName)
        for (name in DATA_FOLDERS) {
            File(data, name).mkdirs()
        }
        externalFilesDir(packageName).mkdirs()
        externalCacheDir(packageName).mkdirs()
        obbDir(packageName).mkdirs()
    }

    /**
     * What "clear data" does to an installed application: its private and
     * external files go, its expansion files stay. Links are removed, never
     * followed. False when something could not be deleted.
     */
    fun clear(packageName: String): Boolean {
        if (packageName.isEmpty()) {
            return false
        }
        val folders = setOf(dataDir(packageName), sharedDir(packageName)).filter { it.isDirectory }
        var complete = folders.isNotEmpty()
        val deletion = object : SimpleFileVisitor<Path>() {
            override fun visitFile(file: Path, attributes: BasicFileAttributes) = delete(file)

            override fun visitFileFailed(file: Path, error: IOException) = delete(file)

            override fun postVisitDirectory(folder: Path, error: IOException?) = delete(folder)

            private fun delete(path: Path): FileVisitResult {
                if (runCatching { Files.delete(path) }.isFailure) {
                    complete = false
                }
                return FileVisitResult.CONTINUE
            }
        }
        folders.forEach { Files.walkFileTree(it.toPath(), deletion) }
        return complete
    }

    /**
     * Earlier builds kept a guest's folders under `android/` in lower case. On
     * a file system that folds case that is already the new folder and nothing
     * moves; on one that does not, the guest's saves and expansion files move
     * to the spelling it composes. Both present means the guest has already
     * written to the new one, which then wins and the old one is left alone.
     */
    private fun moveLowerCase(kind: String, packageName: String) {
        val old = File(root(), "android/$kind/$packageName")
        val new = File(root(), "Android/$kind/$packageName")
        if (!old.isDirectory || new.exists()) {
            return
        }
        new.parentFile?.mkdirs()
        if (!old.renameTo(new)) {
            ArmbatLog.w("Armbat", "storage: could not move ${old.path} to ${new.path}")
        }
    }

    /**
     * The system screen that grants the shared storage. The per-application
     * one is the only way to ask; the general list is the fallback for a
     * platform that does not answer the first intent.
     */
    fun request(context: Context) {
        val perApp = Intent(
            Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
            "package:${context.packageName}".toUri(),
        )
        runCatching { context.startActivity(perApp) }.onFailure {
            runCatching {
                context.startActivity(Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION))
            }
        }
    }
}
