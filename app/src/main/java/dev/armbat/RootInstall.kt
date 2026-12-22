// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.os.Build
import android.os.Process
import java.io.File
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/**
 * "Add game" in root mode. A game comes in the shapes [GameImport] takes; it
 * is unpacked into a private folder and installed into Android from there,
 * its expansion files with it.
 *
 * Android's own installer can't do this for old games: it takes one plain APK,
 * and since Android 14 it refuses an app made for Android 5.1 or older (since
 * Android 15: 6.0 or older). Only root and the shell may lift that
 * (PackageInstallerService, INSTALL_BYPASS_LOW_TARGET_SDK_BLOCK).
 */
internal object RootInstall {
    private const val TAG = "Armbat"
    private const val FAILED = "tb32.failed="
    private const val TIMEOUT_SECONDS = 900L

    /** AID_EXT_OBB_RW: the group vold gives every app's obb folder. */
    private const val OBB_GROUP = 1079

    /** Held by the import that runs: there is one folder. */
    private val installing = ReentrantLock()

    /** Installs the games in [files]. Blocking; [check] and [progress] as in [GameImport]. */
    fun import(
        context: Context,
        files: List<PickedFile>,
        check: () -> Unit,
        progress: (Long, Long) -> Unit,
    ): List<ImportResult> = installing.withLock {
        val root = folder(context)
        val library = Library(context)
        val shelf = object : GameImport.Shelf {
            override fun inspect(path: String) = library.inspect(path)

            // Android compares versions and signatures itself.
            override fun installed(packageName: String) = emptyList<ApkInfo>()
            override fun expansionFolder(packageName: String) = expansions(root, packageName)
            override fun prepare(packageName: String) = Unit
        }
        try {
            root.deleteRecursively()
            root.mkdirs()
            GameImport(root, Build.VERSION.SDK_INT, shelf, check = check, progress = progress).run(files)
                .map { result ->
                    check()
                    val done = install(root, result, Process.myUid() / 100_000)
                    if (done is ImportResult.Expansions) done.copy(app = installed(context, done.packageName)) else done
                }
        } finally {
            root.deleteRecursively()
        }
    }

    /** Deletes what an import that was killed left behind. */
    fun clean(context: Context) {
        if (installing.tryLock()) {
            try {
                folder(context).deleteRecursively()
            } finally {
                installing.unlock()
            }
        }
    }

    private fun folder(context: Context) = File(context.noBackupFilesDir, "root-install")

    private fun installed(context: Context, packageName: String): ApkInfo? = runCatching {
        RootApps.describe(context, context.packageManager.getPackageInfo(packageName, 0))
    }.getOrNull()

    /** What became of [result], a game [GameImport] put into [root], once Android has it. */
    fun install(
        root: File,
        result: ImportResult,
        user: Int,
        free: Long = root.usableSpace,
        shell: (String) -> String? = { RootShell.run(it, TIMEOUT_SECONDS) },
    ): ImportResult {
        val app = (result as? ImportResult.Added)?.app
        val game = app?.packageName ?: (result as? ImportResult.Expansions)?.packageName ?: return result
        val name = app?.label ?: game
        val apks = app?.let { ApkSplits.all(it.path) }.orEmpty().map(::File)
        val obb = expansions(root, game)
        // Android keeps a copy of its own.
        val needed = apks.sumOf { it.length() } + obb.walk().filter { it.isFile }.sumOf { it.length() } + GameImport.RESERVE
        if (free < needed) {
            return ImportResult.Refused(name, ImportProblem.NoRoom(needed, free))
        }
        val output = shell(script(game, apks, obb.takeIf { it.isDirectory }, user))
        val failure = when {
            output == null -> "no answer from su"
            else -> output.lineSequence().firstOrNull { it.startsWith(FAILED) }?.removePrefix(FAILED)
        }
        ArmbatLog.i(TAG, "root install: $game, ${apks.size} APK(s), ${failure ?: "installed"}")
        return if (failure == null) result else ImportResult.Refused(name, ImportProblem.NotInstalled(failure))
    }

    private fun expansions(root: File, packageName: String) = File(root, "obb/$packageName")

    /**
     * The root script. The names in it are safe to quote: GameImport took the
     * package and split names only as identifiers. The APKs go through a pipe,
     * since the system server may not open files of this app; everything else
     * has its input closed, because the script itself comes from `su`'s.
     */
    private fun script(game: String, apks: List<File>, obb: File?, user: Int): String = buildString {
        appendLine("s=")
        appendLine("fail() { [ -z \"\$s\" ] || pm install-abandon \$s </dev/null >/dev/null 2>&1; echo \"$FAILED\$*\"; exit 0; }")
        if (apks.isNotEmpty()) {
            appendLine("o=\$(pm install-create -r --bypass-low-target-sdk-block --user $user </dev/null 2>&1)")
            appendLine("s=\$(echo \"\$o\" | sed -n 's/^Success.*\\[\\([0-9]*\\)\\].*/\\1/p')")
            appendLine("[ -n \"\$s\" ] || fail \$o")
            for ((index, apk) in apks.withIndex()) {
                appendLine("o=\$(cat '${apk.path}' | pm install-write -S ${apk.length()} \$s $index.apk - 2>&1)")
                appendLine("case \"\$o\" in Success*) ;; *) fail \$o ;; esac")
            }
            appendLine("o=\$(pm install-commit \$s </dev/null 2>&1)")
            appendLine("case \"\$o\" in Success*) s= ;; *) fail \$o ;; esac")
        }
        if (obb != null) {
            val target = "/data/media/$user/Android/obb/$game"
            appendLine("u=\$(stat -c %u '/data/user/$user/$game' 2>/dev/null)")
            appendLine("[ -n \"\$u\" ] || fail $NO_GAME")
            // As vold makes the folder: the app's own, its group handed down.
            appendLine("mkdir -p '$target' && cp -R '${obb.path}/.' '$target/' || fail expansion files not copied")
            appendLine("chown -R \$u:$OBB_GROUP '$target'")
            appendLine("find '$target' -type d -exec chmod 2770 {} +")
            appendLine("find '$target' -type f -exec chmod 660 {} +")
            appendLine("restorecon -R '$target'")
        }
        append("true")
    }

    /** The reason for expansion files whose game is not installed. */
    const val NO_GAME = "NO_GAME"
}
