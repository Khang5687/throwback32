// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Dialog
import android.content.Context
import android.content.res.Resources
import android.widget.TextView
import android.widget.Toast
import java.util.Collections

/**
 * The one Google dialog a no-Google phone shows over a game that plays on.
 *
 * Google's Play services library, inside the game, builds its error dialog out
 * of its own resources. The availability cases (install, enable, update,
 * updating) describe a phone without Play: the library has already taken its
 * no-Play path, so those boxes hide a game that runs. They are closed with
 * [Dialog.cancel], the Back answer, after the game's own cancellation listener
 * is left to hear it. Every other Google box -- unsupported, sign-in, account,
 * network, licence, permission -- says something real and stays open.
 *
 * A dialog is recognised by the resource names its title and message carry,
 * never by their English words: Google's entry names survive shrinking and
 * translation. Both texts must come from one availability pair; one name
 * alone is not a Google box.
 *
 * Dialogs arrive by the three paths Google uses. [GuestDex] sends a
 * Dialog.show() in the game's dex, and the show(FragmentManager, String) of
 * a platform or support ErrorDialogFragment, to [GuestUi.show]. The JNI
 * bridge (jni_bridge.cpp) sends a Dialog.show() called from native code there
 * too: Google's games library libgpg.so shows Stack's box that way. No window
 * watcher and no rewriting of a game's own fragments.
 */
internal object GuestPlayBox {
    private const val TAG = "Armbat"

    /**
     * Google's standard availability pairs: title name to message names.
     * These are the only dialogs this closes. The unsupported pair is matched
     * separately and is only ever reported.
     */
    private val AVAILABILITY = listOf(
        "common_google_play_services_install_title" to setOf(
            "common_google_play_services_install_text_phone",
            "common_google_play_services_install_text_tablet",
        ),
        "common_google_play_services_enable_title" to setOf("common_google_play_services_enable_text"),
        "common_google_play_services_update_title" to setOf("common_google_play_services_update_text"),
        "common_google_play_services_updating_title" to setOf("common_google_play_services_updating_text"),
    )
    private const val UNSUPPORTED_TITLE = "common_google_play_services_unsupported_title"
    private const val UNSUPPORTED_TEXT = "common_google_play_services_unsupported_text"

    /** The titles that prove a game carries Google's Play services resources. */
    private val GOOGLE_TITLES = AVAILABILITY.map { it.first } + UNSUPPORTED_TITLE

    /** A format argument in a Google string: the app name, never a resource name. */
    private val FORMAT_ARGUMENT = Regex("%\\d+\\$[a-zA-Z]")

    enum class Kind { NONE, AVAILABILITY, NEEDS_GOOGLE }

    /** Whether the cheap resource-name gate ran and what it answered. */
    internal enum class NameGate { UNKNOWN, ABSENT, PRESENT }

    internal data class Match(
        val kind: Kind,
        val titleName: String? = null,
        val messageName: String? = null,
        val reason: String? = null,
        val nameGate: NameGate = NameGate.UNKNOWN,
        val nameGateCached: Boolean = false,
    ) {
        val names: String get() = "$titleName + $messageName"
    }

    private val NO_MATCH = Match(Kind.NONE)

    /** Direct-dialog diagnostics: five matcher details and one absent-gate line per start. */
    private val directLogs = java.util.WeakHashMap<Any, DirectLog>()

    private data class DirectLog(var none: Int = 0, var absent: Boolean = false)

    /** The games this process has already shown the note for; one entry per game start. */
    private val noted: MutableSet<Any> =
        Collections.synchronizedSet(Collections.newSetFromMap(java.util.WeakHashMap()))

    /** Whether a game start carries Google's names; one answer per start. */
    private val googleNames = java.util.WeakHashMap<Any, GameNames>()

    private data class GameNames(val game: String, val present: Boolean)

    /**
     * What the resources of [dialog] say it is. A dialog that has not been
     * shown yet has no content view, so the same `create()` step `show()` would
     * run is done here first; the dialog is then never shown. Reading
     * `window.decorView` first would make an empty decor and skip the content
     * that shows the title and message.
     */
    fun kind(dialog: Dialog): Kind = match(dialog).kind

    internal fun match(dialog: Dialog): Match {
        val context = dialog.context ?: return Match(Kind.NONE, reason = "dialog has no context")
        val resources = context.resources
            ?: return Match(Kind.NONE, reason = "dialog context has no resources")
        val game = context.packageName.orEmpty()
        // Most games have none of Google's names. Leave their dialogs exactly
        // as they were: creating one here would run its onCreate twice.
        val names = hasGoogleNames(context, resources, game)
        if (!names.present) {
            return Match(
                Kind.NONE,
                reason = missingGoogleNames(context, game),
                nameGate = NameGate.ABSENT,
                nameGateCached = names.cached,
            )
        }
        val created = runCatching { dialog.create() }
        if (created.isFailure) {
            val error = created.exceptionOrNull()
            return Match(
                Kind.NONE,
                reason = "dialog create failed: ${error?.javaClass?.name}: ${error?.message}",
                nameGate = NameGate.PRESENT,
                nameGateCached = names.cached,
            )
        }
        val text = runCatching { dialog.window?.decorView?.let(::texts).orEmpty() }
        if (text.isFailure) {
            val error = text.exceptionOrNull()
            return Match(
                Kind.NONE,
                reason = "reading dialog text failed: ${error?.javaClass?.name}: ${error?.message}",
                nameGate = NameGate.PRESENT,
                nameGateCached = names.cached,
            )
        }
        val texts = text.getOrDefault(emptyList())
        if (texts.isEmpty()) {
            return Match(
                Kind.NONE,
                reason = "dialog has no text after create (package $game)",
                nameGate = NameGate.PRESENT,
                nameGateCached = names.cached,
            )
        }
        val match = match(texts) { name ->
            val id = resourceId(resources, game, name)
            if (id == 0) null else runCatching { resources.getString(id) }.getOrNull()
        }
        if (match.kind != Kind.NONE) {
            return match.copy(
                nameGate = NameGate.PRESENT,
                nameGateCached = names.cached,
            )
        }
        return match.copy(
            reason = "no Google pair for package $game in texts: " +
                texts.joinToString(" | ").take(300),
            nameGate = NameGate.PRESENT,
            nameGateCached = names.cached,
        )
    }

    /** Why the cheap gate said this game has none of Google's names. */
    private fun missingGoogleNames(context: Context, game: String): String {
        val start = startOf(context)
        val cached = synchronized(googleNames) { googleNames[start] }
        val state = when {
            game.isEmpty() -> "empty package"
            cached == null -> "first lookup"
            cached.game != game -> "cached for ${cached.game}"
            cached.present -> "cached present"
            else -> "cached absent"
        }
        return "no Google names for package '$game' ($state, start ${start.javaClass.name})"
    }

    /**
     * The cheap gate before [Dialog.create]. A game start is one guest
     * Application, so the answer is kept there; a different game under the
     * same container start is checked again.
     */
    private fun hasGoogleNames(context: Context, resources: Resources, game: String): NameLookup {
        val start = startOf(context)
        synchronized(googleNames) {
            googleNames[start]?.let { if (it.game == game) return NameLookup(it.present, cached = true) }
        }
        val present = game.isNotEmpty() && GOOGLE_TITLES.any { resourceId(resources, game, it) != 0 }
        synchronized(googleNames) {
            googleNames[start] = GameNames(game, present)
        }
        return NameLookup(present, cached = false)
    }

    private data class NameLookup(val present: Boolean, val cached: Boolean)

    /**
     * One privacy-safe line for a direct dialog the matcher did not consume.
     * A game with Google's names gets the reason and the resource names found,
     * never its dialog text. A game without them gets one line per start, so a
     * wrong resource gate cannot stay invisible. Null means the cap was hit.
     */
    internal fun directLog(dialog: Dialog, match: Match): String? {
        if (match.kind != Kind.NONE) return null
        val context = dialog.context
        val game = context?.let { runCatching { it.packageName }.getOrNull() }.orEmpty()
        val start = context?.let(::startOf)
        val key = start ?: dialog
        val state = synchronized(directLogs) {
            directLogs[key] ?: DirectLog().also { directLogs[key] = it }
        }
        if (match.nameGate == NameGate.ABSENT) {
            synchronized(directLogs) {
                if (state.absent) return null
                state.absent = true
            }
            val saved = if (match.nameGateCached) "saved absent" else "first lookup"
            return "play box: no Google names for package '$game' ($saved); " +
                "start ${start?.javaClass?.name}, context ${context?.javaClass?.name}; " +
                "tid ${android.os.Process.myTid()} ${Thread.currentThread().name}"
        }
        synchronized(directLogs) {
            if (state.none >= 5) return null
            state.none++
        }
        val resources = context?.let { runCatching { it.resources }.getOrNull() }
        val (titles, messages) = if (resources != null && match.nameGate == NameGate.PRESENT) {
            foundNames(resources, game)
        } else {
            emptyList<String>() to emptyList()
        }
        val reason = match.reason?.substringBefore(" in texts: ").orEmpty()
        return "play box: direct dialog not recognized: $reason; " +
            "dialog ${dialog.javaClass.name}; context ${context?.javaClass?.name}; " +
            "package $game; Google title names $titles, message names $messages; " +
            "tid ${android.os.Process.myTid()} ${Thread.currentThread().name}; showing dialog"
    }

    /** Resource entry names only; the words a game shows are never logged. */
    private fun foundNames(resources: Resources, game: String): Pair<List<String>, List<String>> {
        val titles = GOOGLE_TITLES.filter { resourceId(resources, game, it) != 0 }
        val messages = (AVAILABILITY.flatMap { it.second } + UNSUPPORTED_TEXT)
            .filter { resourceId(resources, game, it) != 0 }
        return titles to messages
    }

    private fun startOf(context: Context): Any =
        runCatching { context.applicationContext }.getOrNull() ?: context

    private fun resourceId(resources: Resources, game: String, name: String): Int {
        if (game.isEmpty()) return 0
        // The archive's own entry, not one a package table might call the same
        // name. A null package would search the container's table, and a name
        // only a game defines there is not evidence of Google's dialog.
        return runCatching { resources.getIdentifier(name, "string", game) }.getOrDefault(0)
    }

    /**
     * The rule, on the texts a dialog shows and the strings its resources
     * give for Google's names. Kept separate from Android views so the whole
     * decision can be exercised without a game APK.
     */
    internal fun match(texts: Collection<String>, resource: (String) -> String?): Match {
        fun shown(template: String?) = template != null && texts.any { matches(template, it) }
        for ((titleName, messageNames) in AVAILABILITY) {
            if (!shown(resource(titleName))) continue
            for (messageName in messageNames) {
                if (shown(resource(messageName))) {
                    return Match(Kind.AVAILABILITY, titleName, messageName)
                }
            }
        }
        if (shown(resource(UNSUPPORTED_TITLE)) && shown(resource(UNSUPPORTED_TEXT))) {
            return Match(Kind.NEEDS_GOOGLE, UNSUPPORTED_TITLE, UNSUPPORTED_TEXT)
        }
        return NO_MATCH
    }

    /** A resource string with the app name filled in, against the shown text. */
    private fun matches(template: String, text: String): Boolean {
        if (template == text) return true
        val parts = FORMAT_ARGUMENT.split(template)
        if (parts.size == 1) return false
        // A template that is only an app-name placeholder would match every
        // dialog; a Google name is not evidence without fixed text.
        if (parts.none { it.isNotEmpty() }) return false
        var from = 0
        for (part in parts) {
            if (part.isEmpty()) continue
            val at = text.indexOf(part, from)
            if (at < 0) return false
            from = at + part.length
        }
        return true
    }

    private fun texts(root: android.view.View): List<String> {
        val found = ArrayList<String>()
        fun collect(view: android.view.View) {
            if (view is TextView) {
                view.text?.toString()?.takeIf { it.isNotEmpty() }?.let(found::add)
            }
            if (view is android.view.ViewGroup) {
                for (index in 0 until view.childCount) collect(view.getChildAt(index))
            }
        }
        collect(root)
        return found
    }

    /** The game's package, which is also the name a guest context answers with. */
    fun game(dialog: Dialog): String = runCatching { dialog.context.packageName }.getOrNull().orEmpty()

    /**
     * Reports one sighting and, for an availability box, closes it. One line
     * per sighting: a game can show three boxes in a row and each is evidence.
     * The note is once per game start, not once per dialog, and is honest about
     * both kinds: this app does not have Google Play services.
     *
     * Only an availability box is consumed. A needs-Google box returns false
     * so its caller shows it; the supported-app contract leaves YouTube's box
     * on screen.
     */
    fun handle(dialog: Dialog): Boolean = handle(dialog, match(dialog))

    /**
     * [match] may already have been read by a fragment path that must decide
     * whether to cancel or show; read it once.
     */
    fun handle(dialog: Dialog, match: Match): Boolean {
        if (match.kind == Kind.NONE) return false
        val game = game(dialog).ifEmpty { dialog.javaClass.name }
        when (match.kind) {
            Kind.AVAILABILITY -> {
                // Back's path. For a plain dialog this calls the game's
                // OnCancelListener; a Google fragment holds that listener
                // itself and GuestUi calls its onCancel right after. Log after
                // cancel so a throwing listener does not leave a false
                // "closed" line ahead of the exception.
                dialog.cancel()
                note(dialog)
                ArmbatLog.i(TAG, "play box: $game availability dialog closed (${match.names})")
                return true
            }
            Kind.NEEDS_GOOGLE -> {
                ArmbatLog.i(
                    TAG,
                    "play box: $game needs Google Play services; box left open (${match.names})",
                )
                note(dialog)
            }
            Kind.NONE -> Unit
        }
        return false
    }

    private fun note(dialog: Dialog) {
        // A guest's Application is made for each start of its archive. The
        // dialog's context is below it, so this is one note per game start.
        val start = startOf(dialog.context)
        synchronized(noted) {
            if (!noted.add(start)) return
        }
        notifier(dialog.context)
    }

    /**
     * The Toast, after the one-per-start state. The guest's resources are the
     * archive's and its package name is the archive's, so the text is read
     * through a package context of this app, which the window manager also
     * accepts as the Toast's package. Replaceable so tests can count notes
     * without the app's resource table.
     */
    private val DEFAULT_NOTIFIER: (Context) -> Unit = { guest ->
        val app = runCatching {
            guest.createPackageContext(BuildConfig.APPLICATION_ID, 0)
        }.getOrNull()
        val text = app?.let { runCatching { it.getString(R.string.play_box_note) }.getOrNull() }
        if (app != null && text != null) {
            Toast.makeText(app, text, Toast.LENGTH_LONG).show()
        }
    }

    internal var notifier: (Context) -> Unit = DEFAULT_NOTIFIER

    /** Test hook: a new launch may show its note again, with the real notifier. */
    internal fun resetForTest() {
        synchronized(noted) {
            noted.clear()
        }
        synchronized(googleNames) {
            googleNames.clear()
        }
        synchronized(directLogs) {
            directLogs.clear()
        }
        notifier = DEFAULT_NOTIFIER
    }
}