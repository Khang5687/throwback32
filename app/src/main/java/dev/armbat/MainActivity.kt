// Modified for Throwback32: the `launch` dev hook forwards its other extras to the guest and asks no permissions, and its data URI too; debug `import` and `import-obb` extras (`import` replaces a same-version archive whose bytes differ, and takes a split install as ':'-separated files or a folder; `import-obb` leaves a same-size file in place); launch steps logged; a debug build without all files access starts in its private tree instead of opening the grant screen; answers to the guest's permission requests go back to the guest; the guest's starts of other applications for a result (activities and IntentSenders) are answered back to it, across a recreated process too; the shell's test tags show as view ids in a uiautomator dump; getTheme answers a guest activity's theme application with that activity's own theme (GuestLauncher.childTheme).
// Also: the shell is Material 3 inside AppTheme (light or dark as the system is, or as Settings > Theme picks: AppNightMode) with the platform's own navigation bar; the system bars are hidden only while a guest runs; a game's start and its normal end tell the crash watcher (CrashWatch), and Settings holds the crash-report choice; the notification permission is asked when a crash report needs it, never at start; with the root module installed and root allowed, home is the root mode home (RootHomeScreen: status card and switch, installed 32-bit apps, waiting reports), the module's kept crashes are imported on every resume, and the shared storage is not asked for; with the module there and root not allowed, the shell's home carries a banner that says how to allow it (RootAccessBanner); a game's page and each root mode app row open the "Does this game work?" sheet (WorksSheet); a game's page clears the game's saved translations (SavedTranslations, after ending leftover slot processes), and deleting a game deletes them too. Imports run in ImportModel, take several files at once in every shape GameImport reads, show progress with a cancel button, and say why a file was refused; the `import` extra takes archives too. The bar icons follow a dark-mode switch without a restart.
// Also: a game that is alive stays so behind the library: a plain start of the container (its icon) shows the library over it, its tile offers Resume and Close, and `launch` for it brings it back; another game, or Close, starts the container in a new process (RestartActivity).
package dev.armbat

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.IntentSender
import android.content.res.Configuration
import android.content.res.Resources
import android.net.Uri
import android.os.Bundle
import android.os.Environment
import android.view.InputDevice
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.ViewGroup
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import androidx.activity.ComponentActivity
import androidx.activity.OnBackPressedCallback
import androidx.activity.SystemBarStyle
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.activity.viewModels
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.runtime.withFrameNanos
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.ComposeView
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.testTagsAsResourceId
import androidx.core.os.BundleCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * The shell: the imported games in a list, their details, Settings and
 * About. A guest started from here runs inside this activity.
 */
class MainActivity : ComponentActivity() {

    private data class Notice(val title: String, val text: String? = null)

    private sealed interface Screen {
        data object Home : Screen
        data class Details(val app: ApkInfo) : Screen
        data object Settings : Screen
        data object About : Screen
    }

    private lateinit var guest: GuestLauncher
    private lateinit var library: Library
    private val importer: ImportModel by viewModels()

    /** A back key of the guest's that this activity took and must finish. */
    private var backKeyDelivered = false

    /**
     * Work the shell wants repeated when this activity comes back into view --
     * returning from the platform's install-permission screen is the one case.
     * Set while the shell is composed and cleared with it.
     */
    private var onResumed: (() -> Unit)? = null

    /** Files the player picked, or another application handed over, consumed by [Shell]. */
    private var pendingImport by mutableStateOf<List<Uri>>(emptyList())

    /** The same, while the player is asked for the access they need. */
    private val waitingPick = WaitingPick()

    /** Where the boot screen is while [GuestLauncher] prepares an archive. */
    private var launchStage by mutableStateOf(LaunchStage.PREPARE)

    /**
     * Whether the shared tree the guests live in can be read. The permission is
     * granted on a system screen outside this activity, so the answer is read
     * again on every resume rather than once at start.
     */
    private var storageReady by mutableStateOf(false)

    /** Counts resumes, so the shell can read again what may have changed while it was away (root mode). */
    private var resumes by mutableStateOf(0)

    /** Extras of a dev-hook start, handed to the guest's own start intent once. */
    private var devLaunchExtras: Bundle? = null

    /**
     * Debug only: an archive path from the dev hook's `import` extra, copied
     * into the library before the `launch` extra is looked up. A file the
     * container can read, e.g. one placed in its files dir with `run-as`.
     */
    private var devImport: String? = null

    /**
     * Debug only: an expansion file to copy into a guest's obb folder before
     * any launch (`am start -e import-obb <path>`), from a path the container
     * can read. The file name says which package it belongs to
     * (`main.<version>.<package>.obb`), as the platform's own naming does.
     */
    private var devImportObb: String? = null

    /**
     * The archive a recreated process has to start again because one of its
     * activities waits for another application's answer
     * ([GuestLauncher.restoreExternalRequests]).
     */
    private var restoreApk: String? = null

    /** The archive the player tapped while another one held the last process ([EXTRA_PLAY]). */
    private var playApk: String? = null

    /** Counts `launch` requests that reach the shell after its start. */
    private var launchRequests by mutableStateOf(0)

    /** A tap on a fix notice, or on its line on home: the game whose page to open, and how it runs. */
    private var fixAsked by mutableStateOf<Pair<String, WorksReport.Mode>?>(null)

    /** The shell while it lies over an archive that is alive. */
    private var overlay: ComposeView? = null

    /** The archive behind the shell that can be resumed, by its path. */
    private var alive by mutableStateOf<String?>(null)

    /** The file picker is open: its answer comes to this process. */
    private var picking = false

    /** This process ends with its archive once it is covered, and [RestartActivity] starts the next one. */
    private var leaving = false

    override fun attachBaseContext(newBase: Context) {
        super.attachBaseContext(AppLocale.wrap(newBase))
    }

    // A guest activity is this activity's child, and the platform builds a
    // child's theme from its parent's getTheme(); see GuestLauncher.childTheme.
    override fun getTheme(): Resources.Theme =
        (if (::guest.isInitialized) guest.childTheme() else null) ?: super.getTheme()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        CrashWatch.recover(applicationContext)
        guest = GuestLauncher(this)
        guest.onFinished = {
            CrashWatch.end(applicationContext)
            showLibrary()
        }
        guest.onHeld = ::showLibrary
        guest.onWanted = ::resumeGame
        // Only for the start it was sent with: a process Android ended comes
        // back to the library.
        playApk = intent?.getStringExtra(EXTRA_PLAY)?.takeIf { savedInstanceState == null }
        intent?.removeExtra(EXTRA_PLAY)
        // Recents repeats the task's first intent, with what is removed above
        // still in it: the player opens the container, not that game or file.
        if ((intent?.flags ?: 0) and Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY != 0) {
            playApk = null
            intent = ownStart()
        }
        if (savedInstanceState == null) {
            intent?.let(::takeFix)
        }
        // A guest activity waited for another application's answer when the
        // platform ended this process; it is brought back once the shell has
        // the library (see the storage effect in Shell).
        restoreApk = guest.restoreExternalRequests(savedInstanceState)
        guest.onStage = { stage -> launchStage = stage }
        // Back belongs to the archive while it runs: it is the game's own pause
        // screen or its own way out, not the container's. The platform turns
        // the gesture into a back invocation on this activity (the application
        // targets a current SDK, so it no longer arrives as a key event), and
        // that invocation is handed to the guest; a guest with nothing to do
        // about it ends itself, and the launcher comes back. The callback is
        // added before the shell is composed, so every screen of the shell
        // keeps priority over it.
        onBackPressedDispatcher.addCallback(
            this,
            object : OnBackPressedCallback(true) {
                override fun handleOnBackPressed() {
                    if (guest.pressBack()) {
                        return
                    }
                    if (guest.isRunning()) {
                        // The library over a live archive: finishing this
                        // activity would end the archive.
                        moveTaskToBack(true)
                        return
                    }
                    // No archive on screen: behave exactly as before, with the
                    // shell's own handlers and then the platform's default.
                    isEnabled = false
                    onBackPressedDispatcher.onBackPressed()
                    isEnabled = true
                }
            },
        )
        library = Library(this)
        if (BuildConfig.DEBUG && savedInstanceState == null) {
            devImport = intent?.getStringExtra("import")
            devImportObb = intent?.getStringExtra("import-obb")
            // Debug builds start in their own tree (see GuestStorage) instead of
            // opening the all files access screen: after a fresh install a plain
            // `am start` sat on that screen and blocked every scripted run. The
            // library has to be a folder this process made.
            if (!Environment.isExternalStorageManager() && !GuestStorage.usePrivateTree()) {
                ArmbatLog.w("Armbat", "debug launch: no private library folder")
            }
        }
        storageReady = GuestStorage.isAvailable()
        styleBars()
        // A close request that reaches a process with no guest is the remains of
        // an earlier one: the shell simply comes up, and the archive the activity
        // was started for is dropped with the request.
        intent?.let { request ->
            if (request.action == ACTION_CLOSE) {
                request.removeExtra("launch")
                request.action = null
            }
        }
        // The view intent only on a fresh start: after a recreation it is still
        // attached, and importing the same archive twice is exactly what the
        // library refuses. What was not imported yet was saved; the read grants
        // last as long as the activity's place in recents.
        pendingImport = if (savedInstanceState == null) {
            viewArchive(intent)
        } else {
            BundleCompat.getParcelableArrayList(savedInstanceState, STATE_IMPORT, Uri::class.java).orEmpty()
        }
        setContent { Shell() }
    }

    /**
     * The bar colours follow the shell's light or dark theme; a running guest
     * hides both bars itself (GuestLauncher) and onResume keeps them hidden
     * while it runs.
     */
    private fun styleBars() {
        enableEdgeToEdge(
            statusBarStyle = SystemBarStyle.auto(android.graphics.Color.TRANSPARENT, android.graphics.Color.TRANSPARENT),
            navigationBarStyle = SystemBarStyle.auto(android.graphics.Color.TRANSPARENT, android.graphics.Color.TRANSPARENT),
        )
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        takeFix(intent)
        if (intent.action == ACTION_CLOSE) {
            closeGuest()
            return
        }
        val target = intent.getStringExtra("launch")
        when {
            target == null -> {
                viewArchive(intent).takeIf { it.isNotEmpty() }?.let { pendingImport = it }
                // The container's own icon, or a file for its library: the
                // library, whatever runs. Recents brings no intent and goes
                // back to what was there.
                if (guest.isRunning() && guest.libraryFits()) {
                    showLibrary()
                }
            }
            target == guest.alivePackage -> guest.wanted()
            guest.isRunning() -> restartWith(Intent(intent))
            else -> launchRequests++
        }
    }

    private fun takeFix(intent: Intent) {
        val game = intent.getStringExtra(FixNotices.EXTRA_PACKAGE) ?: return
        val wire = intent.getStringExtra(FixNotices.EXTRA_MODE)
        fixAsked = game to (WorksReport.Mode.entries.firstOrNull { it.wire == wire } ?: WorksReport.Mode.APP)
        intent.removeExtra(FixNotices.EXTRA_PACKAGE)
    }

    /** Back to the archive this copy of the activity holds (see [GuestLauncher.wanted]). Posted: the tap that asks for it comes from the view this removes. */
    private fun resumeGame() {
        guest.ask()
        window.decorView.post {
            if (leaving || !guest.isRunning()) {
                return@post
            }
            overlay?.let { (it.parent as? ViewGroup)?.removeView(it) }
            overlay = null
            alive = null
            guest.bringBack()
            keepScreenOn()
        }
    }

    /**
     * Ends the archive and this process, and has [next] started in a new one:
     * a process holds one guest world and can not build a second. The archive
     * ends in [onStop], after its own onPause and onStop.
     */
    private fun restartWith(next: Intent) {
        if (leaving) {
            return
        }
        leaving = true
        ArmbatLog.i("Armbat", "launch: ${guest.alivePackage} ends, a new process takes over")
        ArmbatLog.flush()
        // An end the player asked for is no crash.
        CrashWatch.end(applicationContext)
        startActivity(RestartActivity.intent(this, next))
    }

    /** A start of this activity as from its icon: Android then leaves it in memory on back. */
    private fun ownStart(): Intent =
        Intent(this, MainActivity::class.java).setAction(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER)

    /**
     * Debug only: copies one expansion file into the guest's obb folder under
     * the container's own tree ([GuestStorage.obbDir]); the phone's real
     * Android/obb is never written. A file of the same name and size is left
     * alone: the name carries the version, and a sweep re-imports every row's
     * expansion files, some of them 650 MB. Returns the line the log gets.
     */
    private fun importObb(source: java.io.File): String {
        val match = OBB_NAME.matchEntire(source.name)
            ?: return "refused: name is not (main|patch).<version>.<package>.obb"
        val packageName = match.groupValues[1]
        if (!source.canRead()) {
            return "unreadable (exists=${source.exists()})"
        }
        val folder = GuestStorage.obbDir(packageName)
        val real = java.io.File(android.os.Environment.getExternalStorageDirectory(), "Android/obb")
        if (folder.canonicalPath.startsWith(real.canonicalPath + "/")) {
            return "refused: ${folder.path} is the phone's own obb folder"
        }
        val target = java.io.File(folder, source.name)
        if (target.isFile && target.length() == source.length()) {
            return "already there: ${target.length()} bytes at ${target.path}"
        }
        return runCatching {
            // Also moves an older lower-case folder into place first.
            GuestStorage.ensure(packageName)
            val partial = java.io.File(folder, source.name + ".part")
            source.inputStream().use { input ->
                partial.outputStream().use { output -> input.copyTo(output, 1 shl 20) }
            }
            check(partial.length() == source.length()) {
                "copied ${partial.length()} of ${source.length()} bytes"
            }
            check(partial.renameTo(target)) { "rename to ${target.name} failed" }
            "copied ${target.length()} bytes to ${target.path}"
        }.getOrElse { error ->
            ArmbatLog.e("Armbat", "dev import-obb ${source.path} failed", error)
            "failed: $error"
        }
    }

    /** The URI of an APK handed over by a file manager; empty for a normal start. */
    private fun viewArchive(intent: Intent?): List<Uri> {
        when (intent?.action) {
            Intent.ACTION_VIEW, Intent.ACTION_INSTALL_PACKAGE -> Unit
            else -> return emptyList()
        }
        // Most managers put the archive in the data URI, a few older ones in the
        // stream extra of the same intent.
        @Suppress("DEPRECATION")
        return listOfNotNull(intent.data ?: intent.getParcelableExtra(Intent.EXTRA_STREAM))
    }

    override fun onStart() {
        super.onStart()
        guest.hostStarted()
    }

    override fun onResume() {
        super.onResume()
        storageReady = GuestStorage.isAvailable()
        waitingPick.back(storageReady).takeIf { it.isNotEmpty() }?.let { pendingImport = it }
        guest.resume()
        keepScreenOn()
        if (guest.isShown()) {
            hideSystemNav()
        } else {
            alive = guest.alivePath
            FirstStart.of(this).libraryInFront(true)
        }
        onResumed?.invoke()
        resumes++
    }

    /**
     * A guest that draws its own frames expects the display to stay awake while
     * it runs, but it asks through its own window, and that window is a window
     * inside this one: the flag never reaches the real display. A display
     * timeout would pause the guest mid-load, so the container holds the flag
     * for as long as a guest is running here.
     */
    private fun keepScreenOn() {
        if (guest.isShown()) {
            window.addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
    }

    /**
     * A guest draws full screen: its activity hid the bars when it started
     * (GuestLauncher), and coming back from another application must not
     * bring them back over it. They return with a swipe from the edge.
     */
    private fun hideSystemNav() {
        val controller = WindowCompat.getInsetsController(window, window.decorView)
        controller.systemBarsBehavior =
            WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        controller.hide(WindowInsetsCompat.Type.navigationBars())
    }

    override fun onPause() {
        guest.pause()
        FirstStart.of(this).libraryInFront(false)
        super.onPause()
    }

    override fun onStop() {
        if (leaving) {
            guest.endProcess()
        } else {
            guest.stop(busy = importer.running || picking)
        }
        waitingPick.left()
        super.onStop()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        guest.hideLateWindows()
    }

    // An archive activity is this activity's child: the platform sends its
    // orientation requests and questions here.
    override fun setRequestedOrientation(requestedOrientation: Int) {
        if (!guest.askOrientation(requestedOrientation)) {
            super.setRequestedOrientation(requestedOrientation)
        }
    }

    override fun getRequestedOrientation(): Int = guest.heldOrientation ?: super.getRequestedOrientation()

    /**
     * The window was rotated, or the phone turned dark or light. The guest's
     * canvas is the shape of the window it draws into, so it has to follow; the
     * shell's own layout and colours follow on their own, its bar icons do not.
     */
    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        guest.onConfigurationChanged(newConfig)
        if (!guest.isShown()) {
            styleBars()
        }
    }

    /**
     * A back key from a keyboard or a remote reaches the activity this way
     * rather than through the dispatcher. It is the archive's back all the
     * same, so it is offered to the guest first and never treated as the
     * container's own; the key up of a press the guest already got is
     * swallowed with it, or the platform's key tracking would turn the same
     * press into a second back.
     */
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.keyCode == KeyEvent.KEYCODE_BACK) {
            if (event.action == KeyEvent.ACTION_DOWN) {
                backKeyDelivered = guest.pressBack()
                if (backKeyDelivered) {
                    return true
                }
            } else if (backKeyDelivered) {
                backKeyDelivered = false
                return true
            }
        } else if (guest.key(event)) {
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        val taken = if (event.isFromSource(InputDevice.SOURCE_CLASS_JOYSTICK)) guest.stick(event) else null
        return taken ?: super.dispatchGenericMotionEvent(event)
    }

    override fun onDestroy() {
        guest.destroy()
        super.onDestroy()
    }

    /**
     * An archive activity is a child of this activity (see GuestLauncher), so
     * the platform hands its finish() and its startActivityForResult() here.
     * Both belong to the guest: the container ends the archive's activity and
     * resumes the one under it, and a request for another of its activities
     * stays inside the session. Anything else is the platform's business, as
     * before.
     */
    @Suppress("DEPRECATION")
    override fun finishFromChild(child: Activity) {
        if (guest.finishGuestActivity(child)) {
            return
        }
        super.finishFromChild(child)
    }

    @Suppress("DEPRECATION")
    override fun startActivityFromChild(child: Activity, intent: Intent, requestCode: Int) {
        startActivityFromChild(child, intent, requestCode, null)
    }

    /**
     * Anything the archive does not own leaves through [GuestLauncher.startExternal],
     * which exports the archive's content URIs and, for a start that wants a
     * result, starts it under a code of this activity's so the answer can be
     * handed back to the guest activity (see [onActivityResult]).
     */
    @Suppress("DEPRECATION")
    override fun startActivityFromChild(
        child: Activity,
        intent: Intent,
        requestCode: Int,
        options: Bundle?,
    ) {
        if (guest.startGuestActivity(intent, requestCode)) {
            return
        }
        guest.startExternal(child, null, intent, requestCode, options)
    }

    /**
     * A guest activity's startIntentSenderForResult comes to its parent the
     * same way; a PendingIntent of another application (a sign-in or a
     * resolution screen) answers through [onActivityResult] like any other.
     */
    @Deprecated("Activity's own child callback, which the guest's IntentSender starts use")
    override fun startIntentSenderFromChild(
        child: Activity,
        intent: IntentSender,
        requestCode: Int,
        fillInIntent: Intent?,
        flagsMask: Int,
        flagsValues: Int,
        extraFlags: Int,
    ) {
        guest.startExternalSender(child, intent, requestCode, fillInIntent, flagsMask, flagsValues, extraFlags, null)
    }

    @Deprecated("Activity's own child callback, which the guest's IntentSender starts use")
    override fun startIntentSenderFromChild(
        child: Activity,
        intent: IntentSender,
        requestCode: Int,
        fillInIntent: Intent?,
        flagsMask: Int,
        flagsValues: Int,
        extraFlags: Int,
        options: Bundle?,
    ) {
        guest.startExternalSender(child, intent, requestCode, fillInIntent, flagsMask, flagsValues, extraFlags, options)
    }

    /**
     * Answers to the guest's starts of other applications arrive here under
     * the codes [GuestLauncher.startExternal] chose; the container's own
     * requests (AndroidX's registry) go on as before.
     */
    @Deprecated("Activity's own result callback, which the guest's requests use")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        if (guest.deliverExternalResult(requestCode, resultCode, data)) {
            return
        }
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
    }

    /**
     * While another application is in front for a guest's result, the
     * platform may end this process; what a new one needs to bring the
     * waiting guest activity back goes into this activity's saved state.
     */
    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        val files = pendingImport.ifEmpty { waitingPick.files }
        if (files.isNotEmpty()) {
            outState.putParcelableArrayList(STATE_IMPORT, ArrayList(files))
        }
        if (guest.isRunning()) {
            // The window's view state is the guest's views then, and their
            // saved states are classes of the archive: a recreated process
            // reads this bundle with the container's class loader before any
            // guest exists, and would fail on them. The guest's own state is
            // saved with the guest (saveExternalRequests).
            outState.remove("android:viewHierarchyState")
        }
        // A player who went to the library starts there again.
        if (guest.isShown()) {
            guest.saveExternalRequests(outState)
        }
    }

    /**
     * The guest's permission requests are asked through this activity (see
     * GuestLauncher.requestGuestPermissions), so their answers arrive here and
     * go back to the guest activity that asked.
     */
    @Deprecated("Activity's own permission callback, which the guest's requests use")
    override fun onRequestPermissionsResult(
        requestCode: Int,
        permissions: Array<String>,
        grantResults: IntArray,
    ) {
        if (guest.deliverGuestPermissions(requestCode, permissions, grantResults)) {
            return
        }
        @Suppress("DEPRECATION")
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
    }

    /**
     * The archive has no activity left: its session is over, so the launcher
     * comes back instead of leaving the last frame of a finished game on
     * screen. The dev hook's extra is dropped first, or the shell would start
     * the same archive again the moment it is composed.
     *
     * An archive that is alive stays under it, paused and stopped; its tile
     * brings it back.
     */
    private fun showLibrary() {
        intent?.removeExtra("launch")
        guest.cover()
        alive = guest.alivePath
        window.clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        styleBars()
        // The guest hid the system bars; the shell lays itself out around them.
        WindowCompat.getInsetsController(window, window.decorView).show(WindowInsetsCompat.Type.systemBars())
        if (!guest.isRunning()) {
            overlay = null
            setContent { Shell() }
        } else if (overlay == null) {
            // Added, not set: setContentView would take the archive's views
            // out of the window, and a GLSurfaceView loses its context then.
            overlay = ComposeView(this).also { view ->
                view.setContent { Shell() }
                addContentView(view, ViewGroup.LayoutParams(MATCH_PARENT, MATCH_PARENT))
            }
        }
    }

    /**
     * Ends the running application when the player closes it from the shade.
     *
     * The guest world cannot outlive its process: its JIT, its guest heap and
     * one class loader per archive stay mapped, and ART refuses to map the same
     * libraries into a second one, so [GuestLauncher.destroy] ends the process
     * with the world.
     *
     * A player who is in the library stays there: the shell comes back in a new
     * process (see [restartWith]). From anywhere else it is not brought back. The platform only allows an
     * activity start from a PendingIntent if its creator or its sender is
     * currently entitled to start activities from the background, and neither
     * is: the container is gone by the time the request is delivered, and the
     * alarm service that delivers it has no such privilege of its own. An exact
     * alarm cannot outrace that either -- it needs a permission this container
     * does not hold. So closing from the shade is closing the application, and
     * the library is what the next start shows.
     */
    private fun closeGuest() {
        intent?.removeExtra("launch")
        if (!guest.isRunning() && guest.alivePackage != null) {
            // Behind another copy of this activity.
            restartWith(ownStart())
            return
        }
        if (!guest.isRunning()) {
            // The notification outlived its guest only if the session was already
            // gone; there is nothing to close.
            showLibrary()
            return
        }
        ArmbatLog.i("Armbat", "guest closed by the player")
        if (guest.isBehindLibrary()) {
            restartWith(ownStart())
            return
        }
        ArmbatLog.flush()
        // A close the player asked for is no crash.
        CrashWatch.end(applicationContext)
        // The process ends here once a world was loaded; the shell below is what
        // a session that never got that far falls back to.
        guest.destroy()
        showLibrary()
    }

    @Composable
    private fun Shell() {
        val context = LocalContext.current
        val scope = rememberCoroutineScope()
        var apps by remember { mutableStateOf<List<ApkInfo>>(emptyList()) }
        var screen by remember { mutableStateOf<Screen>(Screen.Home) }
        var query by remember { mutableStateOf("") }
        var busy by remember { mutableStateOf(false) }
        var running by remember { mutableStateOf<String?>(null) }
        var notice by remember { mutableStateOf<Notice?>(null) }
        var launchError by remember { mutableStateOf("") }
        var waitingForPermission by remember { mutableStateOf<ApkInfo?>(null) }
        var localeTag by remember { mutableStateOf(AppLocale.current(context)) }
        var nightMode by remember { mutableStateOf(AppNightMode.current(context)) }
        var logLevel by remember { mutableStateOf(ArmbatLog.level()) }
        var widescreen by remember { mutableStateOf(GuestScreen.widescreen(context)) }
        var crashMode by remember { mutableStateOf(CrashReports.mode(context)) }
        // Root mode: the module's state once `su` answered (null: the shell's own home).
        val rootLikely = remember { RootModule.likely(context) }
        var root by remember { mutableStateOf<RootModule.State?>(null) }
        // The module is there but root is not allowed: the shell's home says how to allow it.
        var rootRefused by remember { mutableStateOf(false) }
        // The root manager (KernelSU, Magisk or APatch) the banner and the module notice open (null: no button).
        var rootManager by remember { mutableStateOf<RootModule.Manager?>(null) }
        // The game the "Does this game work?" sheet is open for, or null.
        var works by remember { mutableStateOf<WorksTarget?>(null) }
        // The launch checks of the app and of the root module (Settings, on by default).
        var autoUpdates by remember { mutableStateOf(Updates.auto(context)) }
        // Releases that install without a tap, and Android's leave for it (given on a system screen).
        var selfUpdates by remember { mutableStateOf(SelfUpdate.on(context)) }
        val installAllowed = remember(resumes) { Updates.canInstall(context) }
        LaunchedEffect(autoUpdates, selfUpdates, installAllowed) {
            withContext(Dispatchers.IO) { SelfUpdate.sync(applicationContext) }
        }
        val updated = remember { SelfUpdate.arrived(context) }
        // Fix notices: what the screens show, read again when [fixChanges] moves, and the game a notice asked for.
        var fixes by remember { mutableStateOf(FixBoard.EMPTY) }
        var fixHomeLines by remember { mutableStateOf<List<FixHomeLine>>(emptyList()) }
        var fixChanges by remember { mutableStateOf(0) }
        var askedFix by remember { mutableStateOf<Pair<String, WorksReport.Mode>?>(null) }
        LaunchedEffect(Unit) {
            withContext(Dispatchers.IO) { FixCheck.sync(applicationContext) }
        }
        // A newer root module than the installed one (root home notice), or null.
        var moduleUpdate by remember { mutableStateOf<ModuleUpdates.Info?>(null) }
        var rootChecked by remember { mutableStateOf(!rootLikely) }
        var rootApps by remember { mutableStateOf<List<RootApps.App>?>(null) }
        var waitingReports by remember { mutableStateOf<List<CrashReport>>(emptyList()) }
        var rootSwitching by remember { mutableStateOf(false) }
        var rootMessage by remember { mutableStateOf("") }
        // The app whose rate is being picked, and the rate it has.
        var rateFor by remember { mutableStateOf<Pair<RootApps.App, Float>?>(null) }
        // Read again on every return: the user may have changed the resolution.
        val rates = remember(resumes) { runCatching { FrameRates.choices(context.display) }.getOrDefault(emptyList()) }
        var updateStatus by remember { mutableStateOf<Updates.Status>(Updates.Status.Idle) }
        var updateOffer by remember { mutableStateOf<Updates.Update?>(null) }
        // -1 when nothing is being fetched; the dialog reads it as a percentage.
        var updateDownload by remember { mutableStateOf(-1) }
        // The offer whose file is already in the cache and only waits for the
        // platform's install permission.
        var pendingInstall by remember { mutableStateOf<Updates.Update?>(null) }
        val version = remember(context) {
            runCatching {
                context.packageManager.getPackageInfo(context.packageName, 0).versionName
            }.getOrNull().orEmpty()
        }

        suspend fun refresh() {
            apps = withContext(Dispatchers.IO) { library.read() }
            ArmbatLog.i("Armbat", "library: ${apps.size} apk")
            withContext(Dispatchers.IO) { library.prepare(apps) }
        }

        /**
         * Asks the channel this build came from whether something newer exists.
         *
         * The launch check runs only while Settings lets it, asks GitHub at
         * most once a day (Updates.check keeps the answer), and opens nothing:
         * a found update shows as a card on top of home, whose tap opens the
         * offer. The settings row shows the answer either way and its tap
         * always asks now and opens the offer, so a tap that finds nothing
         * still says so.
         */
        suspend fun checkUpdates(manual: Boolean) {
            if (!Updates.enabled || (!manual && !Updates.auto(context))) {
                return
            }
            updateStatus = Updates.Status.Checking
            val result = Updates.check(context, fresh = manual)
            updateStatus = result
            val found = (result as? Updates.Status.Available)?.update
            // A fix in a release the player can take now is told of (FixList.find).
            found?.code?.let { code ->
                withContext(Dispatchers.IO) { FixStore.setReleased(context, WorksReport.Mode.APP, code) }
                fixChanges++
            }
            if (found == null) {
                return
            }
            if (manual) {
                updateOffer = found
            }
        }

        /** The fix is in an update: offers it, asking GitHub again when the kept answer has none. */
        suspend fun offerUpdate() {
            if (!Updates.enabled) {
                return
            }
            var status = Updates.check(context, fresh = false)
            if (status !is Updates.Status.Available) {
                status = Updates.check(context, fresh = true)
            }
            updateStatus = status
            updateOffer = (status as? Updates.Status.Available)?.update
        }

        fun closeFix(packageName: String, mode: WorksReport.Mode, code: Int) {
            scope.launch {
                withContext(Dispatchers.IO) { FixNotices.close(context, packageName, mode, code) }
                fixChanges++
            }
        }

        fun played(app: ApkInfo, mode: WorksReport.Mode) {
            scope.launch {
                withContext(Dispatchers.IO) { FixNotices.played(context, app.packageName, app.version, mode) }
                fixChanges++
            }
        }

        suspend fun deliverUpdate(update: Updates.Update) {
            val file = try {
                Updates.download(this@MainActivity, update) { percent ->
                    updateDownload = percent
                }
            } catch (cancelled: kotlinx.coroutines.CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                updateDownload = -1
                notice = Notice(
                    context.getString(R.string.update_failed),
                    error.message ?: error.javaClass.simpleName,
                )
                return
            }
            updateDownload = -1
            if (Updates.install(this@MainActivity, file)) {
                pendingInstall = null
                updateOffer = null
                return
            }
            // The platform wants its own switch flipped before it opens the
            // installer. The verified file stays in the cache, so coming back
            // from that screen installs it instead of fetching it again.
            pendingInstall = update
            notice = Notice(
                context.getString(R.string.install_permission_title),
                context.getString(R.string.install_permission_detail),
            )
            Updates.requestInstallPermission(this@MainActivity)
        }

        /** Fetches the offered build and hands it to the platform installer. */
        fun installUpdate(update: Updates.Update) {
            if (updateDownload >= 0) {
                return
            }
            updateDownload = 0
            scope.launch { deliverUpdate(update) }
        }

        /** Called when the activity comes back, e.g. from the install permission screen. */
        suspend fun resumeInstall() {
            val update = pendingInstall ?: return
            if (updateDownload >= 0) {
                return
            }
            updateDownload = 0
            deliverUpdate(update)
        }

        lateinit var permission: androidx.activity.result.ActivityResultLauncher<Array<String>>

        /**
         * The runtime permissions the archive declares that the platform has
         * not granted yet.
         *
         * The guest cannot ask for one itself: the dialog belongs to a real
         * activity and the answer is delivered to a real ActivityThread, so a
         * guest that waits for it waits forever. The container asks here,
         * before the guest starts, and the guest then reads the platform's
         * answer through its own checks.
         */
        fun missingPermissions(apkPath: String): List<String> =
            guest.requestablePermissions(apkPath)
                .filter { name ->
                    runCatching {
                        this@MainActivity.packageManager.getPermissionInfo(name, 0)
                            .protectionLevel and
                            android.content.pm.PermissionInfo.PROTECTION_DANGEROUS != 0
                    }.getOrDefault(false)
                }
                .filter {
                    androidx.core.content.ContextCompat.checkSelfPermission(
                        this@MainActivity,
                        it,
                    ) != android.content.pm.PackageManager.PERMISSION_GRANTED
                }

        fun startGuest(app: ApkInfo) {
            // Preparing an archive rewrites the extracted dex and rebinds its
            // JNI entry points in the shared native world, so a second prepare
            // does not just waste a launch: it leaves the first guest's native
            // methods unresolved. The dev hook and the launcher can both reach
            // here for the same start (a recomposition restarts the effect), and
            // a tap during a start is the same story.
            if (running != null) {
                ArmbatLog.i("Armbat", "launch: ${app.packageName} ignored, $running is still starting")
                return
            }
            ArmbatLog.i("Armbat", "launch: start ${app.packageName} from ${app.path}")
            launchError = ""
            launchStage = LaunchStage.PREPARE
            running = app.path
            played(app, WorksReport.Mode.APP)
            FirstStart.of(this@MainActivity).starting(app.packageName)
            // From here on a death of this process is the game's: the watcher
            // in ":report" turns it into a crash report (CrashWatchService).
            CrashWatch.begin(applicationContext, app)
            // The native world is built on a worker thread: booting the guest
            // userland and mapping the archive's libraries takes seconds, and
            // this thread is the one the platform watches.
            val extras = devLaunchExtras
            devLaunchExtras = null
            guest.launch(app.path, extras) { error ->
                running = null
                launchError = error ?: ""
                if (error != null) {
                    CrashWatch.end(applicationContext)
                    FirstStart.of(this@MainActivity).failed()
                }
                keepScreenOn()
            }
        }

        /**
         * The shared tree is the only place a guest can work in, so nothing is
         * imported or started until the platform grants access to it.
         */
        fun requireStorage(): Boolean {
            if (GuestStorage.isAvailable()) {
                return true
            }
            notice = Notice(
                title = context.getString(R.string.storage_access_title),
                text = context.getString(R.string.storage_access_detail),
            )
            GuestStorage.request(this@MainActivity)
            return false
        }

        /** Close, from the library: the process ends with the game, and an import with it, so that goes first. */
        fun close() {
            if (importer.running) launchError = getString(R.string.import_title) else closeGuest()
        }

        /**
         * [ask] is false for the adb dev hook: a permission dialog waits for a
         * tap nobody makes (turn 4 on the OnePlus 13 stopped on the
         * notification prompt for an archive that never asked for it, a split
         * permission the platform adds for old target SDKs). The guest then reads
         * the platform's answer for those as denied; `pm grant` before the run
         * gives a test one it needs.
         */
        fun run(app: ApkInfo, ask: Boolean = true) {
            if (!requireStorage()) {
                return
            }
            // A game that is alive has its files open; any other has to find them.
            if (guest.choose(app.path) != GuestPresence.Choice.RESUME) {
                library.hindrance(app)?.let { note ->
                    launchError = gameNoteText(context, note)
                    return
                }
            }
            if (running == null) {
                when (guest.choose(app.path)) {
                    GuestPresence.Choice.RESUME -> {
                        // The copy ends with this activity, when the game is behind another one.
                        if (importer.running && !guest.isRunning()) {
                            launchError = getString(R.string.import_title)
                            return
                        }
                        guest.wanted()
                        return
                    }
                    GuestPresence.Choice.SWITCH -> {
                        // The copy lives in this process.
                        if (importer.running) {
                            launchError = getString(R.string.import_title)
                            return
                        }
                        restartWith(ownStart().putExtra(EXTRA_PLAY, app.path))
                        return
                    }
                    GuestPresence.Choice.START -> Unit
                }
            }
            val missing = missingPermissions(app.path)
            val asking = if (ask) PermissionBoxes.left(context, app.packageName, missing) else emptyList()
            if (asking.size < missing.size) {
                ArmbatLog.i("Armbat", "launch: not asking for ${missing - asking.toSet()}")
            }
            if (asking.isEmpty()) {
                startGuest(app)
            } else {
                ArmbatLog.i("Armbat", "launch: asking for $asking")
                waitingForPermission = app
                PermissionBoxes.opened(context, app.packageName, asking)
                permission.launch(asking.toTypedArray())
            }
        }

        permission = rememberLauncherForActivityResult(
            ActivityResultContracts.RequestMultiplePermissions(),
        ) { granted ->
            val app = waitingForPermission ?: return@rememberLauncherForActivityResult
            waitingForPermission = null
            // The guest starts whether or not every answer was "allow": the
            // platform's answer is the truth the guest reads through its own
            // checks, and an application that needs a permission it did not get
            // says so in its own words. Refusing to start here turned one
            // denied optional permission into an application that never runs.
            val denied = granted.filterValues { !it }.keys
            ArmbatLog.i("Armbat", "permissions answered: ${granted.size - denied.size} granted, denied $denied")
            startGuest(app)
        }

        // Crash reports reach the user as a notification. The permission is
        // asked when it matters, never at start: when a report was kept
        // while notifications were off (below), or when the user turns crash
        // reports on in Settings. A yes shows the report that waited.
        val notifications = rememberLauncherForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            ArmbatLog.i("CrashReport", "notification permission ${if (granted) "granted" else "denied"}")
            val waiting = CrashReports.takePending(context) ?: return@rememberLauncherForActivityResult
            if (granted) {
                CrashReports.load(context, waiting)?.let { CrashReports.notify(context, it) }
            }
        }

        fun askForNotifications(): Boolean {
            if (android.os.Build.VERSION.SDK_INT < android.os.Build.VERSION_CODES.TIRAMISU ||
                checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) ==
                android.content.pm.PackageManager.PERMISSION_GRANTED
            ) {
                return false
            }
            notifications.launch(android.Manifest.permission.POST_NOTIFICATIONS)
            return true
        }

        // A crash report waits that the user could not be told about. Not
        // for the dev hook: its runs have nobody to answer a dialog.
        fun askForPendingReport() {
            if (CrashReports.hasPending(context) && intent?.getStringExtra("launch") == null) {
                // Notifications switched off in the system's settings, with
                // the permission held, are the user's answer already.
                if (!askForNotifications()) {
                    CrashReports.takePending(context)
                }
            }
        }

        // Root mode (RootModule): known before the shell asks for the shared
        // storage, which root mode has no use for. Read again on every resume:
        // the review screen may have sent a report, the switch may have moved.
        suspend fun refreshRoot() {
            val probe = withContext(Dispatchers.IO) { RootModule.probe(context) }
            val state = (probe as? RootModule.Probe.Found)?.state
            root = state
            rootRefused = probe == RootModule.Probe.NoRoot
            if (rootRefused && rootManager == null) {
                rootManager = withContext(Dispatchers.IO) { RootModule.manager(context, RootModule.lastTool(context)) }
            }
            rootChecked = true
            if (state == null) {
                return
            }
            val reports = withContext(Dispatchers.IO) {
                FixStore.setModule(context, state.versionCode)
                runCatching { RootCrashes.collect(context) }
                    .onFailure { ArmbatLog.w("CrashReport", "root crash import failed: $it") }
                CrashReports.all(context)
            }
            waitingReports = reports.filter { it.sent == null }
            rootApps = withContext(Dispatchers.IO) {
                RootInstall.clean(context)
                RootApps.installed(context, reports)
            }
            val versions = rootApps.orEmpty().associate { it.info.packageName to it.info.versionCode }
            if (withContext(Dispatchers.IO) { RootTested.apply(context, state, versions) }) {
                root = (withContext(Dispatchers.IO) { RootModule.probe(context) } as? RootModule.Probe.Found)?.state ?: root
            }
            // The module's update notice: asked at most once a day; its tap
            // opens the root manager, which installs modules.
            moduleUpdate = if (Updates.auto(context)) withContext(Dispatchers.IO) { ModuleUpdates.check(context, state) } else null
            moduleUpdate?.let { module ->
                withContext(Dispatchers.IO) { FixStore.setReleased(context, WorksReport.Mode.MODULE, module.versionCode) }
                fixChanges++
            }
            if (moduleUpdate != null && rootManager == null) {
                rootManager = withContext(Dispatchers.IO) { RootModule.manager(context, state.tool) }
            }
        }

        LaunchedEffect(resumes) { refreshRoot() }

        // What could not be copied into the library is tried again: the user
        // may have made room, or put the card back in.
        LaunchedEffect(resumes) {
            if (GuestStorage.isAvailable()) {
                withContext(Dispatchers.IO) { library.retry() }
            }
        }

        // A copy behind the library is done, or failed.
        LaunchedEffect(Library.changes) {
            if (Library.changes > 0) {
                refresh()
            }
        }

        fun switchRoot(on: Boolean) {
            val state = root ?: return
            rootMessage = ""
            // As module/phone/toggle.sh: on needs tango32 off (same OnePlus service).
            if (on && state.tango32On) {
                rootMessage = context.getString(R.string.root_tango32_on, state.tool?.label ?: context.getString(R.string.root_manager_any))
                return
            }
            rootSwitching = true
            scope.launch {
                val done = withContext(Dispatchers.IO) { RootModule.setOn(state.tool, on) }
                if (!done) {
                    rootMessage = context.getString(R.string.root_switch_failed)
                }
                val probe = withContext(Dispatchers.IO) { RootModule.probe(context) }
                root = (probe as? RootModule.Probe.Found)?.state ?: root
                rootSwitching = false
            }
        }

        fun playOffline(packageName: String, on: Boolean) {
            rootMessage = ""
            scope.launch {
                val done = withContext(Dispatchers.IO) { RootModule.setOffline(packageName, on) }
                if (done) {
                    RootTested.picked(context, TestedSetting.OFFLINE, packageName)
                } else {
                    rootMessage = context.getString(R.string.root_offline_failed)
                }
                val probe = withContext(Dispatchers.IO) { RootModule.probe(context) }
                root = (probe as? RootModule.Probe.Found)?.state ?: root
            }
        }

        fun sixtyFps(on: Boolean) {
            rootMessage = ""
            scope.launch {
                val done = withContext(Dispatchers.IO) { RootModule.setSixtyFps(on) }
                if (done) {
                    RootTested.picked(context, TestedSetting.SIXTY_FPS, FpsLimit.PACKAGE)
                } else {
                    rootMessage = context.getString(R.string.root_sixty_fps_failed)
                }
                val probe = withContext(Dispatchers.IO) { RootModule.probe(context) }
                root = (probe as? RootModule.Probe.Found)?.state ?: root
            }
        }

        LaunchedEffect(storageReady, rootChecked, launchRequests) {
            if (!rootChecked) {
                return@LaunchedEffect
            }
            if (!storageReady) {
                if (root == null) {
                    // Asked once the shell exists, so the answer comes back to a
                    // resumed activity rather than to a window still being built.
                    // Files that wait to be imported ask by themselves (below).
                    if (pendingImport.isEmpty()) {
                        GuestStorage.request(this@MainActivity)
                    }
                } else {
                    askForPendingReport()
                }
                return@LaunchedEffect
            }
            devImport?.let { path ->
                devImport = null
                val start = android.os.SystemClock.elapsedRealtime()
                val results = withContext(Dispatchers.IO) {
                    // A rebuilt test archive keeps its version: replace it
                    // when the bytes differ, or the old build keeps running.
                    // A split install is several ':'-separated files or a
                    // folder that holds them.
                    val named = path.split(':').filter { it.isNotEmpty() }.map { java.io.File(it) }
                    val files = named.singleOrNull()?.takeIf { it.isDirectory }
                        ?.listFiles { file -> file.isFile && file.extension.lowercase() in GameImport.EXTENSIONS }
                        ?.sortedBy { it.name }
                        ?: named
                    // `--ez import-pick true` adds them as the picker does:
                    // linked first, so they have to stay until they are copied.
                    val pick = intent?.getBooleanExtra("import-pick", false) == true
                    library.import(files.map(PickedFile::of), replaceChanged = !pick)
                }
                ArmbatLog.i("Armbat", "import times: dev import ${android.os.SystemClock.elapsedRealtime() - start} ms")
                for (result in results) {
                    val outcome = when (result) {
                        is ImportResult.Added -> (if (result.replaced) "replaced same-version file" else "added") +
                            " ${result.app.packageName} ${result.app.version} at ${result.app.path}"
                        is ImportResult.Duplicate -> "already there: ${result.app.packageName} ${result.app.version}"
                        is ImportResult.Expansions -> "expansion files in place for ${result.packageName}"
                        is ImportResult.Refused -> "refused: ${result.name}: ${result.problem}"
                    }
                    ArmbatLog.i("Armbat", "dev import $path: $outcome (library ${GuestStorage.root()})")
                }
            }
            devImportObb?.let { paths ->
                devImportObb = null
                // Several files (a main and a patch) are one extra, ':'-separated.
                for (path in paths.split(':').filter { it.isNotEmpty() }) {
                    val outcome = withContext(Dispatchers.IO) { importObb(java.io.File(path)) }
                    ArmbatLog.i("Armbat", "dev import-obb $path: $outcome")
                }
            }
            refresh()
            restoreApk?.let { path ->
                restoreApk = null
                val app = apps.firstOrNull { it.path == path }
                if (app != null) {
                    ArmbatLog.i("Armbat", "launch: ${app.packageName} comes back for a result")
                    startGuest(app)
                    return@LaunchedEffect
                }
                ArmbatLog.w("Armbat", "launch: $path to restore is not in the library")
                guest.dropRestore()
            }
            playApk?.let { path ->
                playApk = null
                apps.firstOrNull { it.path == path }?.let { app ->
                    run(app)
                    return@LaunchedEffect
                }
            }
            askForPendingReport()
            // Dev hook: `am start -e launch <package>` starts an application
            // without a tap, which is how the launcher is checked over adb.
            // Every other extra of that intent reaches the archive's activity,
            // e.g. `--ez autorun_exit true`, and so does its data URI (`-d`,
            // VLC's file to play), carried as an extra to the guest's intent.
            val target = intent?.getStringExtra("launch") ?: return@LaunchedEffect
            val app = apps.firstOrNull { it.packageName == target } ?: run {
                ArmbatLog.w("Armbat", "dev launch: $target is not in the library (${apps.size} apk)")
                return@LaunchedEffect
            }
            ArmbatLog.i("Armbat", "dev launch: $target")
            devLaunchExtras = intent?.extras?.let {
                Bundle(it).apply { remove("launch"); remove("import"); remove("import-obb") }
            }
            intent?.data?.let { data ->
                devLaunchExtras = (devLaunchExtras ?: Bundle()).apply {
                    putParcelable(GuestLauncher.DEV_DATA_EXTRA, data)
                }
            }
            run(app, ask = false)
        }

        LaunchedEffect(resumes, fixChanges, root, works) {
            val read = withContext(Dispatchers.IO) {
                FixNotices.tell(context)
                val board = FixNotices.load(context)
                board to FixNotices.homeLines(context, board)
            }
            fixes = read.first
            fixHomeLines = read.second
        }

        // A fix notice was tapped: the game's page, or root mode's home, asks
        // whether it works now.
        LaunchedEffect(fixAsked, apps, rootChecked, root != null) {
            val asked = fixAsked ?: return@LaunchedEffect
            if (!rootChecked) {
                return@LaunchedEffect
            }
            var app: ApkInfo? = null
            if (root == null || alive != null) {
                // The library is still being read.
                if (apps.isEmpty()) {
                    return@LaunchedEffect
                }
                app = apps.firstOrNull { it.packageName == asked.first }
            }
            screen = app?.let { Screen.Details(it) } ?: Screen.Home
            askedFix = asked
            fixAsked = null
            val game = app ?: return@LaunchedEffect
            scope.launch {
                // Read now: the app may have been updated since the notice.
                val found = withContext(Dispatchers.IO) {
                    FixNotices.load(context).find(game.packageName, game.version, WorksReport.Mode.APP)
                }
                if (found != null && !found.ready) {
                    offerUpdate()
                }
            }
        }

        // The launcher is the only place the container is shown, so a start of
        // it is the moment to ask whether a newer build exists.
        LaunchedEffect(Unit) {
            checkUpdates(manual = false)
        }

        // The install permission is granted on a system screen, so the only
        // thing that tells this activity the answer changed is its own resume.
        DisposableEffect(Unit) {
            onResumed = {
                if (pendingInstall != null && Updates.canInstall(this@MainActivity)) {
                    scope.launch { resumeInstall() }
                }
            }
            onDispose { onResumed = null }
        }

        // One import path for both the file picker and an archive opened from
        // outside the container, so a tap on one behaves the same way wherever
        // it happens. Several files are one pick: a base with its splits, a
        // game with its expansion files.
        fun importFiles(uris: List<Uri>) {
            if (root != null) {
                importer.start(uris, install = true)
            } else if (GuestStorage.isAvailable()) {
                if (notice?.title == context.getString(R.string.storage_access_title)) {
                    notice = null
                }
                importer.start(uris)
            } else {
                waitingPick.keep(uris)
                requireStorage()
            }
        }

        val picker = rememberLauncherForActivityResult(ActivityResultContracts.OpenMultipleDocuments()) { uris ->
            picking = false
            if (uris.isNotEmpty()) {
                pendingImport = uris
            }
        }

        // Cleared last: clearing changes this effect's key and would cancel
        // the refresh.
        LaunchedEffect(importer.results) {
            val results = importer.results ?: return@LaunchedEffect
            notice = importNotice(context, results)?.let { (title, text) -> Notice(title, text) }
            val added = results.any { it is ImportResult.Added }
            if (added) {
                screen = Screen.Home
            }
            // A cancelled import does not say which games it had finished.
            if (added || results.isEmpty()) {
                if (root != null) refreshRoot() else refresh()
            }
            if (added) {
                // The first frame draws the new tile; the second comes when that one is on its way out.
                repeat(2) { withFrameNanos {} }
                val spent = android.os.SystemClock.elapsedRealtime() - importer.pickedAt
                ArmbatLog.i("Armbat", "import times: pick to tile $spent ms")
            }
            importer.taken()
        }

        // The picker's files, or an archive opened from a file manager, which
        // arrives as a VIEW intent with a read grant for its content URI. They
        // wait for an import that still runs, and are cleared so a recreation
        // does not import them again.
        val incoming = pendingImport
        LaunchedEffect(incoming, importer.running, rootChecked) {
            // Which home it is decides where the game goes.
            if (incoming.isNotEmpty() && !importer.running && rootChecked) {
                importFiles(incoming)
                pendingImport = emptyList()
            }
        }

        val visible = remember(apps, query) {
            if (query.isBlank()) {
                apps
            } else {
                apps.filter {
                    it.label.contains(query, ignoreCase = true) ||
                        it.packageName.contains(query, ignoreCase = true)
                }
            }
        }

        // About is reached from Settings, so back from it returns there.
        fun back() {
            askedFix = null
            screen = if (screen == Screen.About) Screen.Settings else Screen.Home
        }

        BackHandler(enabled = screen != Screen.Home) { back() }
        BackHandler(enabled = notice != null) { notice = null }

        AppTheme {
            // Test tags as view ids: the phone sweep reads the launch error
            // (LAUNCH_ERROR_TAG) from a uiautomator dump.
            Box(
                Modifier
                    .fillMaxSize()
                    .background(MaterialTheme.colorScheme.background)
                    .semantics { testTagsAsResourceId = true },
            ) {
                // The update the homes' card offers: whatever the last check found.
                val appUpdate = remember(updateStatus, autoUpdates, selfUpdates, installAllowed) {
                    (updateStatus as? Updates.Status.Available)?.update?.takeIf { SelfUpdate.byTap(context, it) }
                }
                val updatedLine: @Composable () -> Unit = {
                    if (updated) {
                        LaunchedEffect(Unit) { SelfUpdate.setSeen(context) }
                        UpdatedLine(version) {
                            runCatching { startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(Updates.NOTES))) }
                        }
                    }
                }
                // Home's lines for players whom no notification can reach (FixNotices.homeLines).
                val fixLines: @Composable () -> Unit = {
                    for (line in fixHomeLines) {
                        val module = line.mode == WorksReport.Mode.MODULE
                        FixNote(
                            stringResource(if (module) R.string.fix_home_module else R.string.fix_home, line.label, line.found.at.name),
                            line.found,
                            action = stringResource(R.string.fix_open),
                            onAction = {
                                closeFix(line.packageName, line.mode, line.found.at.code)
                                fixAsked = line.packageName to line.mode
                            },
                            onClose = { closeFix(line.packageName, line.mode, line.found.at.code) },
                        )
                    }
                }
                when (val current = screen) {
                    Screen.Home -> {
                        val rootState = root
                        when {
                            // A live game is resumed or closed from the shell's own home.
                            rootState != null && alive == null -> RootHomeScreen(
                                state = rootState,
                                apps = rootApps,
                                waiting = waitingReports,
                                switching = rootSwitching,
                                message = rootMessage,
                                onSwitch = { switchRoot(it) },
                                onAddApk = {
                                    picking = true
                                    picker.launch(arrayOf("*/*"))
                                },
                                onOpenApp = {
                                    played(it.info, WorksReport.Mode.MODULE)
                                    RootApps.open(context, it.info.packageName)
                                },
                                fix = { fixes.line(it.info.packageName, it.info.version, WorksReport.Mode.MODULE) },
                                onFrameRate = if (rates.size > 1) {
                                    { app ->
                                        scope.launch {
                                            rateFor = app to withContext(Dispatchers.IO) {
                                                RootModule.frameRate(app.info.packageName)
                                            }
                                        }
                                    }
                                } else {
                                    null
                                },
                                onWorks = { works = WorksTarget(it.info, WorksReport.Mode.MODULE) },
                                onOffline = { app, on -> playOffline(app.info.packageName, on) },
                                onSixtyFps = { sixtyFps(it) },
                                onOpenReport = { startActivity(CrashReportActivity.intent(context, it.id)) },
                                onSettings = { screen = Screen.Settings },
                                banner = {
                                    Column {
                                        updatedLine()
                                        appUpdate?.let { offer ->
                                            UpdateNotice(stringResource(R.string.update_notice, offer.version)) { updateOffer = offer }
                                        }
                                        moduleUpdate?.let { module ->
                                            UpdateNotice(stringResource(R.string.module_update_notice, module.version)) {
                                                rootManager?.let { startActivity(it.intent) }
                                            }
                                        }
                                        fixLines()
                                        // The game a module's fix notice was about: root mode has no page of its own.
                                        askedFix?.takeIf { it.second == WorksReport.Mode.MODULE }?.let { (game, mode) ->
                                            val app = rootApps?.firstOrNull { it.info.packageName == game }?.info
                                            val found = app?.let { fixes.find(game, it.version, mode) }
                                            if (app != null && found != null) {
                                                FixNote(
                                                    stringResource(R.string.fix_home_module, app.label, found.at.name),
                                                    found,
                                                    action = if (found.ready) {
                                                        stringResource(R.string.fix_try)
                                                    } else {
                                                        rootManager?.let { stringResource(R.string.root_open_manager_any) }
                                                    },
                                                    onAction = {
                                                        if (found.ready) {
                                                            works = WorksTarget(app, mode)
                                                        } else {
                                                            rootManager?.let { startActivity(it.intent) }
                                                        }
                                                    },
                                                    onClose = {
                                                        askedFix = null
                                                        closeFix(game, mode, found.at.code)
                                                    },
                                                )
                                            }
                                        }
                                    }
                                },
                            )

                            // A second at most: the shell's own home must not flash first.
                            !rootChecked -> Unit

                            else -> HomeScreen(
                                apps = visible,
                                query = query,
                                onQueryChange = { query = it },
                                running = running,
                                alive = alive,
                                onClose = ::close,
                                busy = busy || importer.running,
                                message = launchError,
                                onLaunch = { run(it) },
                                onDetails = { screen = Screen.Details(it) },
                                onAddApk = {
                                    picking = true
                                    picker.launch(arrayOf("*/*"))
                                },
                                onSettings = { screen = Screen.Settings },
                                fix = { fixes.line(it.packageName, it.version, WorksReport.Mode.APP) },
                                banner = {
                                    if (rootRefused) {
                                        RootAccessBanner(
                                            tool = rootManager?.tool ?: RootModule.lastTool(context),
                                            onOpenManager = rootManager?.let { manager -> { startActivity(manager.intent) } },
                                        )
                                    }
                                    updatedLine()
                                    appUpdate?.let { offer ->
                                        UpdateNotice(stringResource(R.string.update_notice, offer.version)) { updateOffer = offer }
                                    }
                                    fixLines()
                                },
                            )
                        }
                    }

                    is Screen.Details -> {
                        val game = current.app.packageName
                        var savedBytes by remember(game) { mutableStateOf(-1L) }
                        LaunchedEffect(game, running) {
                            savedBytes = withContext(Dispatchers.IO) {
                                SavedTranslations.size(SavedTranslations.directory(this@MainActivity), game)
                            }
                        }
                        DetailsScreen(
                            app = current.app,
                            launching = running == current.app.path,
                            alive = alive == current.app.path,
                            onClose = ::close,
                            launchError = launchError,
                            onLaunch = { run(current.app) },
                            onDelete = {
                                scope.launch {
                                    busy = true
                                    withContext(Dispatchers.IO) {
                                        library.delete(current.app)
                                        SavedTranslations.clear(SavedTranslations.directory(this@MainActivity), game)
                                    }
                                    busy = false
                                    screen = Screen.Home
                                    refresh()
                                }
                            },
                            onWorks = { works = WorksTarget(current.app, WorksReport.Mode.APP) },
                            fix = {
                                // A player who tapped a notice is asked; everyone else sees the line.
                                val asked = askedFix?.first == game
                                val found = if (asked) {
                                    fixes.find(game, current.app.version, WorksReport.Mode.APP)
                                } else {
                                    fixes.line(game, current.app.version, WorksReport.Mode.APP)
                                }
                                if (found != null) {
                                    FixNote(
                                        stringResource(R.string.fix_line, found.at.name),
                                        found,
                                        action = when {
                                            !found.ready && Updates.enabled -> stringResource(R.string.fix_get, found.at.name)
                                            found.ready && asked -> stringResource(R.string.fix_try)
                                            else -> null
                                        },
                                        onAction = {
                                            if (found.ready) {
                                                works = WorksTarget(current.app, WorksReport.Mode.APP)
                                            } else {
                                                scope.launch { offerUpdate() }
                                            }
                                        },
                                        onClose = {
                                            askedFix = null
                                            closeFix(game, WorksReport.Mode.APP, found.at.code)
                                        },
                                    )
                                }
                            },
                            onBack = ::back,
                            savedBytes = savedBytes,
                            onClearSaved = {
                                scope.launch {
                                    savedBytes = withContext(Dispatchers.IO) {
                                        // Slot processes that run now belong to the live game.
                                        if (alive == null) {
                                            SavedTranslations.stopGameProcesses(this@MainActivity)
                                        }
                                        val directory = SavedTranslations.directory(this@MainActivity)
                                        SavedTranslations.clear(directory, game)
                                        SavedTranslations.size(directory, game)
                                    }
                                }
                            },
                        )
                    }

                    Screen.Settings -> SettingsScreen(
                        localeTag = localeTag,
                        alive = alive != null,
                        logLevel = logLevel,
                        widescreen = widescreen,
                        version = version,
                        updateStatus = updateStatus,
                        onLocale = { tag ->
                            localeTag = tag
                            AppLocale.set(this@MainActivity, tag)
                        },
                        nightMode = nightMode,
                        onNightMode = { mode ->
                            nightMode = mode
                            AppNightMode.set(this@MainActivity, mode)
                        },
                        onLogLevel = { level ->
                            logLevel = level
                            ArmbatLog.setLevel(level)
                        },
                        crashMode = crashMode,
                        onCrashMode = { mode ->
                            crashMode = mode
                            CrashReports.setMode(this@MainActivity, mode)
                            if (mode != CrashReports.Mode.OFF) {
                                askForNotifications()
                            }
                        },
                        onWidescreen = { on ->
                            widescreen = on
                            GuestScreen.setWidescreen(this@MainActivity, on)
                        },
                        autoUpdates = autoUpdates,
                        onAutoUpdates = { on ->
                            autoUpdates = on
                            Updates.setAuto(this@MainActivity, on)
                        },
                        selfUpdates = selfUpdates,
                        onSelfUpdates = { on ->
                            selfUpdates = on
                            SelfUpdate.setOn(this@MainActivity, on)
                        },
                        installAllowed = installAllowed,
                        onAllowInstall = { Updates.requestInstallPermission(this@MainActivity) },
                        onCheckUpdates = { scope.launch { checkUpdates(manual = true) } },
                        onAbout = { screen = Screen.About },
                        onBack = ::back,
                    )

                    Screen.About -> AboutScreen(
                        appCount = apps.size,
                        version = version,
                        onBack = ::back,
                    )
                }

                works?.let { target ->
                    WorksSheet(
                        target,
                        onDismiss = {
                            works = null
                            askedFix = null
                        },
                    )
                }

                rateFor?.let { (app, chosen) ->
                    FrameRateDialog(
                        title = app.info.label,
                        rate = FrameRates.usable(chosen, rates),
                        choices = rates,
                        onPick = { rate ->
                            rateFor = null
                            rootMessage = ""
                            scope.launch {
                                val done = withContext(Dispatchers.IO) { RootModule.setFrameRate(app.info.packageName, rate) }
                                if (!done) {
                                    rootMessage = context.getString(R.string.root_frame_rate_failed)
                                }
                            }
                        },
                        onDismiss = { rateFor = null },
                    )
                }

                updateOffer?.let { offer ->
                    UpdateDialog(
                        version = offer.version,
                        download = updateDownload,
                        onInstall = { installUpdate(offer) },
                        onDismiss = {
                            if (updateDownload < 0) {
                                updateOffer = null
                            }
                        },
                    )
                }

                if (importer.running) {
                    ImportDialog(importer.percent, onCancel = importer::cancel)
                }

                // An alert of the updater (a failed download, a missing
                // install permission) has to be readable over the offer that
                // caused it, so it is drawn last.
                notice?.let { current ->
                    MessageDialog(
                        title = current.title,
                        text = current.text,
                        onDismiss = { notice = null },
                    )
                }

                if (running != null) {
                    LaunchScreen(
                        app = apps.firstOrNull { it.path == running },
                        stage = launchStage,
                    )
                }
            }
        }
    }

    companion object {
        /** What the notification's close button asks this activity to do. */
        const val ACTION_CLOSE = "dev.armbat.CLOSE"

        /** The archive (its path) a new process starts for the player, who tapped it in the last one. */
        private const val EXTRA_PLAY = "dev.armbat.play"

        /** Saved state: files that wait to be imported. */
        private const val STATE_IMPORT = "dev.armbat.import"

        /** The platform's expansion file name; group 1 is the package. */
        private val OBB_NAME = Regex("""(?:main|patch)\.\d+\.([A-Za-z0-9_.]+)\.obb""")
    }
}
