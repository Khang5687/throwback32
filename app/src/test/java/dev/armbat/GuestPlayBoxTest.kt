// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import android.app.AlertDialog
import android.app.Application
import android.app.Dialog
import android.app.DialogFragment
import android.content.Context
import android.content.ContextWrapper
import android.content.DialogInterface
import android.content.res.Resources
import android.os.Bundle
import android.os.Looper
import android.widget.LinearLayout
import android.widget.TextView
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction3rc
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction3rc
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Assume
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config
import org.robolectric.Shadows.shadowOf
import org.robolectric.shadows.ShadowLog
import java.io.File

/**
 * Google's standard availability box is the one dialog a no-Google phone
 * closes. The rule is exercised on a fake game resource table; one check uses
 * the real APKs when they are present, and skips cleanly on CI.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestPlayBoxTest {
    private val app = RuntimeEnvironment.getApplication()
    private lateinit var activity: Activity
    private val notes = ArrayList<String>()

    @Before
    fun setUp() {
        activity = Robolectric.buildActivity(Activity::class.java).create().get()
        ShadowLog.clear()
        GuestPlayBox.resetForTest()
        GuestPlayBox.notifier = { notes += it.packageName }
    }

    @After
    fun tearDown() {
        GuestPlayBox.resetForTest()
    }

    @Test
    fun availabilityPairsAreClosedWithTheirCancelListener() {
        val resources = googleResources()
        for ((titleName, messageNames) in AVAILABILITY_PAIRS) {
            for (messageName in messageNames) {
                val dialog = box(resources, titleName, messageName)
                val shown = intArrayOf(0)
                val cancelled = intArrayOf(0)
                dialog.setOnShowListener { shown[0]++ }
                dialog.setOnCancelListener { cancelled[0]++ }

                assertTrue("$titleName + $messageName", GuestPlayBox.handle(dialog))
                assertEquals("the box must not be shown", 0, shown[0])
                shadowOf(Looper.getMainLooper()).idle()
                assertEquals("cancel() must reach the game's Back listener", 1, cancelled[0])
                val log = lastLog()
                assertTrue(log, log.contains(GAME))
                assertTrue(log, log.contains("closed"))
                assertTrue(log, log.contains(titleName))
                // Phone and tablet text can be identical, so the matcher may
                // name the other message from the same pair.
                assertTrue(
                    log,
                    log.contains(INSTALL_PHONE) ||
                        log.contains(INSTALL_TABLET) ||
                        log.contains(messageName),
                )
            }
        }
        assertEquals("one note per game start", 1, notes.size)
    }

    /** The real GuestUi.show path must consume an availability box. */
    @Test
    fun guestUiCancelsAvailabilityBox() {
        val dialog = box(googleResources(), INSTALL_TITLE, INSTALL_PHONE)
        val cancelled = intArrayOf(0)
        dialog.setOnCancelListener { cancelled[0]++ }

        GuestUi.show(dialog)
        shadowOf(Looper.getMainLooper()).idle()

        assertFalse(dialog.isShowing)
        assertEquals(1, cancelled[0])
        assertTrue(lastLog().contains("closed"))
    }

    /** A game's own box can repeat Google's title; only a matching pair is Google's. */
    @Test
    fun aTitleAloneIsNotAGoogleBox() {
        val dialog = literalBox(googleResources(), INSTALL_TITLE, "This game is out of coins.")

        assertFalse(GuestPlayBox.handle(dialog))
        assertEquals(GuestPlayBox.Kind.NONE, GuestPlayBox.kind(dialog))
        assertTrue("the ordinary dialog stays visible", visible(dialog))
        assertTrue(notes.isEmpty())
        assertEquals(emptyList<String>(), playBoxLogs())
    }

    /** A title from one pair and a message from another is still not Google's box. */
    @Test
    fun mixedAvailabilityPairsAreNotAGoogleBox() {
        val resources = googleResources()
        val title = text(resources, INSTALL_TITLE)
        val other = text(resources, ENABLE_TEXT).format(GAME)

        assertEquals(GuestPlayBox.Kind.NONE, GuestPlayBox.match(listOf(title, other)) { string(resources, it) }.kind)
        val dialog = box(resources, INSTALL_TITLE, ENABLE_TEXT)
        assertFalse(GuestPlayBox.handle(dialog))
        assertTrue(visible(dialog))
    }

    @Test
    fun nonAvailabilityGoogleBoxesStayOpen() {
        val dialog = box(googleResources(), UNSUPPORTED_TITLE, UNSUPPORTED_TEXT, "YouTube")
        val cancelled = intArrayOf(0)
        dialog.setOnCancelListener { cancelled[0]++ }

        GuestUi.show(dialog)
        shadowOf(Looper.getMainLooper()).idle()

        assertTrue("YouTube's needs-Google box must stay open", dialog.isShowing)
        assertTrue(visible(dialog))
        assertEquals(0, cancelled[0])
        assertEquals(1, notes.size)
        val log = lastLog()
        assertTrue(log, log.contains("left open"))
        assertTrue(log, log.contains(UNSUPPORTED_TITLE))
        assertTrue(log, log.contains(UNSUPPORTED_TEXT))

        // The same Google resources in other combinations are not the
        // availability or unsupported pair either.
        for ((titleName, messageName) in listOf(
            UNKNOWN to UNKNOWN,
            UNSUPPORTED_TITLE to UNKNOWN,
            UNKNOWN to INSTALL_PHONE,
        )) {
            val other = box(googleResources(), titleName, messageName, "YouTube")
            other.show()
            assertFalse("$titleName must stay", GuestPlayBox.handle(other))
            assertTrue("$titleName must stay", other.isShowing)
        }
    }

    /** Stack can show three boxes in a row; every show attempt is handled again. */
    @Test
    fun everyShowAttemptIsHandledButTheNoteIsOncePerGameStart() {
        val resources = googleResources()
        val start = gameApplication(resources)
        val context = guestContext(resources, start)

        repeat(3) {
            val dialog = guestBox(resources, INSTALL_TITLE, INSTALL_PHONE, context)
            assertTrue(GuestPlayBox.handle(dialog))
        }
        assertEquals("one note for three boxes in one start", 1, notes.size)
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals("three sightings", 3, playBoxLogs().size)

        val nextStart = gameApplication(resources)
        val next = guestBox(resources, INSTALL_TITLE, INSTALL_PHONE, guestContext(resources, nextStart))
        assertTrue(GuestPlayBox.handle(next))
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals("a new game start gets its own note", 2, notes.size)
    }

    /**
     * Stack's path: Google's platform ErrorDialogFragment. It clears the
     * dialog's own cancel listener in newInstance and keeps the game's in the
     * fragment, so the box is gone only when GuestUi closes it and calls the
     * fragment's onCancel once.
     */
    @Test
    fun googleErrorFragmentCancelsOnceWithoutShowing() {
        val resources = googleResources()
        val gameCancels = intArrayOf(0)
        val fragment = GoogleErrorFragment(box(resources, INSTALL_TITLE, INSTALL_PHONE), gameCancels)

        GuestUi.show(fragment, activity.fragmentManager, "GooglePlayServicesErrorDialog", true)
        shadowOf(Looper.getMainLooper()).idle()

        assertEquals("the game's cancel listener", 1, gameCancels[0])
        assertFalse("the box must never be shown", fragment.dialog?.isShowing == true)
        assertEquals("one note", 1, notes.size)
        val log = lastLog()
        assertTrue(log, log.contains("closed"))
        assertTrue(log, log.contains(INSTALL_TITLE))
    }

    /** YouTube's needs-Google box stays open on the same fragment route. */
    @Test
    fun googleErrorFragmentLeavesNeedsGoogleBoxOpen() {
        val resumed = Robolectric.buildActivity(Activity::class.java).setup().get()
        val resources = googleResources()
        val gameCancels = intArrayOf(0)
        val fragment = GoogleErrorFragment(
            box(resources, UNSUPPORTED_TITLE, UNSUPPORTED_TEXT, "YouTube"),
            gameCancels,
        )

        GuestUi.show(fragment, resumed.fragmentManager, "GooglePlayServicesErrorDialog", true)
        shadowOf(Looper.getMainLooper()).idle()

        assertTrue("the needs-Google box is shown", fragment.dialog?.isShowing == true)
        assertEquals("no cancel", 0, gameCancels[0])
        assertEquals("one note", 1, notes.size)
        val log = lastLog()
        assertTrue(log, log.contains("left open"))
        assertTrue(log, log.contains(UNSUPPORTED_TITLE))
    }

    /**
     * The build30 Stack failure: Google's fragment arrives, but the box does
     * not match. The reason must be in the log before it is shown as asked.
     */
    @Test
    fun googleErrorFragmentWithUnrecognisedBoxLogsReasonAndShows() {
        val resumed = Robolectric.buildActivity(Activity::class.java).setup().get()
        val resources = googleResources()
        val gameCancels = intArrayOf(0)
        val fragment = GoogleErrorFragment(
            literalBox(resources, INSTALL_TITLE, "This game is out of coins."),
            gameCancels,
        )

        GuestUi.show(fragment, resumed.fragmentManager, "GooglePlayServicesErrorDialog", true)
        shadowOf(Looper.getMainLooper()).idle()

        assertTrue("the box is still shown", fragment.dialog?.isShowing == true)
        assertEquals("not cancelled", 0, gameCancels[0])
        assertEquals("one line for the fallback", 1, playBoxLogs().size)
        val log = lastLog()
        assertTrue(log, log.contains("arrived"))
        assertTrue(log, log.contains("box not recognized"))
        assertTrue(log, log.contains("no Google pair"))
        assertTrue(log, log.contains(GAME))
        assertTrue(log, log.contains("tid"))
    }

    /** A null onCreateDialog must say so, not fall through silently. */
    @Test
    fun googleErrorFragmentWithNullDialogLogsAndShows() {
        val shown = intArrayOf(0)
        val fragment = object : DialogFragment() {
            override fun onCreateDialog(savedInstanceState: Bundle?): Dialog? = null

            override fun show(manager: android.app.FragmentManager, tag: String?) {
                shown[0]++
            }
        }

        GuestUi.show(fragment, activity.fragmentManager, "GooglePlayServicesErrorDialog", true)
        shadowOf(Looper.getMainLooper()).idle()

        assertEquals("the original show is still called", 1, shown[0])
        assertEquals("one line for the fallback", 1, playBoxLogs().size)
        val log = lastLog()
        assertTrue(log, log.contains("onCreateDialog returned null"))
        assertTrue(log, log.contains("tid"))
    }

    /** An exception in onCreateDialog was swallowed by runCatching; report it. */
    @Test
    fun googleErrorFragmentWithFailingDialogCreationLogsOnce() {
        val fragment = object : DialogFragment() {
            override fun onCreateDialog(savedInstanceState: Bundle?): Dialog =
                throw IllegalStateException("no dialog for you")
        }

        // A manager that cannot be passed to show(): this call only records
        // the failure; the real fallback is covered by the other tests.
        GuestUi.show(fragment, Any(), "GooglePlayServicesErrorDialog", true)

        assertEquals("one line, no duplicate no-show warning", 1, playBoxLogs().size)
        val log = lastLog()
        assertTrue(log, log.contains("onCreateDialog failed"))
        assertTrue(log, log.contains("IllegalStateException"))
        assertTrue(log, log.contains("no dialog for you"))
    }

    /** A direct NONE logs resource names, no dialog text, five times at most. */
    @Test
    fun directUnrecognisedBoxLogsReasonWithoutTextAndCapsAtFive() {
        val resources = googleResources()
        val start = gameApplication(resources)
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
            override fun getApplicationContext(): Context = start
        }
        val dialog = AlertDialog.Builder(context)
            .setTitle(text(resources, INSTALL_TITLE))
            .setMessage("The game's private message")
            .create()
        val match = GuestPlayBox.match(dialog)
        assertEquals(GuestPlayBox.Kind.NONE, match.kind)
        val secretTitle = text(resources, INSTALL_TITLE)
        val reason = GuestPlayBox.directLog(dialog, match).orEmpty()
        assertTrue(reason, reason.contains("direct dialog not recognized"))
        assertTrue(reason, reason.contains(INSTALL_TITLE))
        assertTrue(reason, reason.contains(INSTALL_PHONE))
        assertTrue(reason, reason.contains("dialog "))
        assertTrue(reason, reason.contains("context "))
        assertTrue(reason, reason.contains("package $GAME"))
        assertTrue(reason, reason.contains("tid "))
        assertFalse(reason, reason.contains(secretTitle))
        assertFalse(reason, reason.contains("The game's private message"))

        val diagnostics = arrayListOf(reason)
        repeat(6) {
            GuestPlayBox.directLog(dialog, match)?.let { diagnostics += it }
        }
        assertEquals("five lines at most per game start", 5, diagnostics.size)
    }

    /** The cap is on the lines GuestUi writes, not just on the message builder. */
    @Test
    fun directUnrecognisedBoxWritesAtMostFiveLines() {
        val resources = googleResources()
        val start = gameApplication(resources)
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
            override fun getApplicationContext(): Context = start
        }
        repeat(6) {
            val dialog = AlertDialog.Builder(context)
                .setTitle(text(resources, INSTALL_TITLE))
                .setMessage("Game line $it")
                .create()
            GuestUi.show(dialog)
        }
        shadowOf(Looper.getMainLooper()).idle()

        assertEquals(5, playBoxLogs().size)
        assertTrue(playBoxLogs().all { it.contains("direct dialog not recognized") })
        assertFalse(playBoxLogs().any { it.contains("Game line") })
    }

    /** A wrong no-Google-names gate must still leave one line per game start. */
    @Test
    fun directNoGoogleNamesLogsOncePerGameStart() {
        val resources = googleResources(includeGoogle = false)
        val start = gameApplication(resources)
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
            override fun getApplicationContext(): Context = start
        }
        val first = AlertDialog.Builder(context).setTitle("Game box").setMessage("Not Google").create()
        val second = AlertDialog.Builder(context).setTitle("Another box").setMessage("Also game").create()

        GuestUi.show(first)
        GuestUi.show(second)
        shadowOf(Looper.getMainLooper()).idle()

        assertTrue("the ordinary dialogs are still shown", first.isShowing && second.isShowing)
        assertEquals("one line for this game start", 1, playBoxLogs().size)
        val log = lastLog()
        assertTrue(log, log.contains("no Google names"))
        assertTrue(log, log.contains(GAME))
        assertTrue(log, log.contains("first lookup"))
        assertTrue(log, log.contains("start "))
        assertTrue(log, log.contains("context "))
        assertFalse(log, log.contains("Game box"))
        assertFalse(log, log.contains("Not Google"))
        assertEquals("no note for an ordinary dialog", 0, notes.size)
    }

    /** A saved absent answer is named, not hidden as a first lookup. */
    @Test
    fun directNoGoogleNamesReportsSavedAbsentAnswer() {
        val resources = googleResources(includeGoogle = false)
        val start = gameApplication(resources)
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
            override fun getApplicationContext(): Context = start
        }
        val first = AlertDialog.Builder(context).setTitle("Game box").create()
        assertEquals(GuestPlayBox.NameGate.ABSENT, GuestPlayBox.match(first).nameGate)
        val second = AlertDialog.Builder(context).setTitle("Another box").create()

        GuestUi.show(second)
        shadowOf(Looper.getMainLooper()).idle()

        assertEquals(1, playBoxLogs().size)
        assertTrue(lastLog(), lastLog().contains("saved absent"))
    }

    /** A failed handle must be reported and must not swallow the dialog. */
    @Test
    fun directHandleFailureLogsAndShowsDialog() {
        val resources = googleResources()
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
        }
        val dialog = object : AlertDialog(context) {
            override fun onCreate(savedInstanceState: Bundle?) {
                super.onCreate(savedInstanceState)
                setContentView(LinearLayout(context).apply {
                    orientation = LinearLayout.VERTICAL
                    addView(TextView(context).apply { text = text(resources, INSTALL_TITLE) })
                    addView(TextView(context).apply { text = text(resources, INSTALL_PHONE).format(GAME) })
                })
            }

            override fun cancel() = throw IllegalStateException("cancel exploded")
        }

        GuestUi.show(dialog)
        shadowOf(Looper.getMainLooper()).idle()

        assertTrue("the dialog is still shown", dialog.isShowing)
        val logs = playBoxLogs()
        assertEquals(1, logs.size)
        assertTrue(logs[0], logs[0].contains("direct dialog handle failed"))
        assertTrue(logs[0], logs[0].contains("IllegalStateException"))
        assertTrue(logs[0], logs[0].contains("cancel exploded"))
        assertEquals(GuestPlayBox.Kind.AVAILABILITY, GuestPlayBox.kind(dialog))
    }

    /** A failed match is reported and the original show still runs. */
    @Test
    fun directMatchFailureLogsAndShowsDialog() {
        val resources = googleResources()
        var failPackage = false
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String {
                if (failPackage) throw IllegalStateException("package exploded")
                return GAME
            }

            override fun getResources(): Resources = resources
        }
        var shown = false
        val dialog = object : Dialog(context) {
            override fun show() {
                shown = true
            }
        }
        failPackage = true

        GuestUi.show(dialog)
        shadowOf(Looper.getMainLooper()).idle()

        assertTrue("the original show is still called", shown)
        val logs = playBoxLogs()
        assertEquals(1, logs.size)
        assertTrue(logs[0], logs[0].contains("direct dialog match failed"))
        assertTrue(logs[0], logs[0].contains("package exploded"))
    }

    /** A dialog with no text is a silent NONE unless the reason is recorded. */
    @Test
    fun googleErrorFragmentWithEmptyDialogLogsReason() {
        val resumed = Robolectric.buildActivity(Activity::class.java).setup().get()
        val resources = googleResources()
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
        }
        val fragment = GoogleErrorFragment(Dialog(context), intArrayOf(0))

        GuestUi.show(fragment, resumed.fragmentManager, "GooglePlayServicesErrorDialog", true)
        shadowOf(Looper.getMainLooper()).idle()

        assertEquals(1, playBoxLogs().size)
        assertTrue(lastLog(), lastLog().contains("dialog has no text after create"))
    }

    /**
     * The cheap Google-name gate is cached per game start. If the first
     * answer was wrong for the real box, the reason must say it was cached.
     */
    @Test
    fun googleErrorFragmentReportsCachedGoogleNameAnswer() {
        val resumed = Robolectric.buildActivity(Activity::class.java).setup().get()
        val withoutGoogle = googleResources(includeGoogle = false)
        val start = gameApplication(withoutGoogle)
        val first = AlertDialog.Builder(object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = withoutGoogle
            override fun getApplicationContext(): Context = start
        }).setTitle("Game box").setMessage("not Google").create()
        assertEquals(GuestPlayBox.Kind.NONE, GuestPlayBox.match(first).kind)

        val withGoogle = googleResources()
        val box = AlertDialog.Builder(object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = withGoogle
            override fun getApplicationContext(): Context = start
        })
            .setTitle(text(withGoogle, INSTALL_TITLE))
            .setMessage(text(withGoogle, INSTALL_PHONE).format(GAME))
            .create()
        val match = GuestPlayBox.match(box)
        assertEquals(GuestPlayBox.Kind.NONE, match.kind)
        assertTrue(match.reason.orEmpty(), match.reason.orEmpty().contains("cached absent"))

        val fragment = GoogleErrorFragment(box, intArrayOf(0))
        GuestUi.show(fragment, resumed.fragmentManager, "GooglePlayServicesErrorDialog", true)
        shadowOf(Looper.getMainLooper()).idle()
        assertTrue(lastLog(), lastLog().contains("cached absent"))
    }

    /** An ordinary game DialogFragment must still show and must not be rewritten. */
    @Test
    fun gameOwnedDialogFragmentStillShowsNormally() {
        val resumed = Robolectric.buildActivity(Activity::class.java).setup().get()
        val gameCancels = intArrayOf(0)
        val fragment = PlainFragment(gameCancels)

        GuestUi.show(fragment, resumed.fragmentManager, "game-box")
        shadowOf(Looper.getMainLooper()).idle()

        assertTrue("the game's own box is shown", fragment.dialog?.isShowing == true)
        assertEquals("no cancel callback", 0, gameCancels[0])
        assertTrue("no play box log", playBoxLogs().isEmpty())
        assertTrue("no note", notes.isEmpty())
    }

    /**
     * Google's fragment shape: newInstance clears the Dialog's own
     * OnCancelListener and stores the game's listener in the fragment. Public,
     * as Android wants of a fragment in an app for Android 8 and newer.
     */
    class GoogleErrorFragment(
        private val box: Dialog,
        private val gameCancels: IntArray,
    ) : DialogFragment() {
        init {
            box.setOnCancelListener(null)
            box.setOnDismissListener(null)
        }

        override fun onCreateDialog(savedInstanceState: Bundle?): Dialog = box

        override fun onCancel(dialog: DialogInterface) {
            gameCancels[0]++
        }
    }

    /** What the game's copy of Google's class does; the code picks how it goes. */
    class Availability {
        @Suppress("UNUSED_PARAMETER")
        fun getErrorDialog(activity: Activity, code: Int, request: Int, cancelled: DialogInterface.OnCancelListener?): Dialog? =
            when (code) {
                1 -> AlertDialog.Builder(activity).setMessage("Google's own box").setOnCancelListener(cancelled).create()
                2 -> throw Resources.NotFoundException("missing text")
                9 -> throw NoSuchFieldError("common_google_play_services_unsupported_text")
                0 -> null
                else -> throw IllegalStateException("the game's own failure")
            }
    }

    @Test
    fun bothCallsForGooglesBoxReachAHelperThatExists() {
        val short = listOf("Landroid/app/Activity;", "I", "I")
        for (parameters in listOf(short, short + "Landroid/content/DialogInterface\$OnCancelListener;")) {
            val call = ImmutableMethodReference(
                "Lcom/google/android/gms/common/GoogleApiAvailability;", "getErrorDialog", parameters, "Landroid/app/Dialog;",
            )
            val moved = GuestDex.redirect(
                ImmutableInstruction3rc(Opcode.INVOKE_VIRTUAL_RANGE, 11, parameters.size + 1, call),
                GuestDex.Lineage(emptyList()),
            ) as Instruction3rc
            val target = moved.reference as MethodReference
            // The runtime links by the exact types, so a helper that differs in one is not found.
            val helpers = GuestErrorDialog::class.java.methods.filter { it.name == target.name }
                .map { method -> method.parameterTypes.map { it.descriptorString() } }
            assertTrue("$helpers", target.parameterTypes.map { it.toString() } in helpers)
            assertEquals(GuestErrorDialog::class.java.descriptorString(), target.definingClass)
            assertEquals(Opcode.INVOKE_STATIC_RANGE, moved.opcode)
        }
    }

    @Test
    fun aGoogleBoxTheGameCannotBuildIsCancelledWhenShown() {
        for (code in listOf(2, 9)) {
            var cancelled = 0
            val box = GuestErrorDialog.getErrorDialog(Availability(), activity, code, 9000) { cancelled++ }!!
            shadowOf(Looper.getMainLooper()).idle()
            assertEquals("before it is shown", 0, cancelled)
            GuestUi.show(box)
            shadowOf(Looper.getMainLooper()).idle()
            assertEquals(1, cancelled)
            assertFalse(box.isShowing)
        }
        // Without a listener, as Angry Birds Go asks.
        GuestUi.show(GuestErrorDialog.getErrorDialog(Availability(), activity, 9, 9000)!!)
    }

    @Test
    fun aGoogleBoxTheGameCanBuildAndAnyOtherErrorStayItsOwn() {
        val box = GuestErrorDialog.getErrorDialog(Availability(), activity, 1, 9000)!!
        box.show()
        assertTrue(box.isShowing)
        assertEquals("Google's own box", box.findViewById<TextView>(android.R.id.message).text.toString())
        assertEquals(null, GuestErrorDialog.getErrorDialog(Availability(), activity, 0, 9000))
        val error = assertThrows(IllegalStateException::class.java) {
            GuestErrorDialog.getErrorDialog(Availability(), activity, 5, 9000)
        }
        assertEquals("the game's own failure", error.message)
    }

    class PlainFragment(private val gameCancels: IntArray) : DialogFragment() {
        override fun onCreateDialog(savedInstanceState: Bundle?): Dialog =
            AlertDialog.Builder(activity).setTitle("Game box").setMessage("A game's own dialog").create()

        override fun onCancel(dialog: DialogInterface) {
            gameCancels[0]++
        }
    }

    /** The guest Application's applicationContext is itself, not the container's. */
    @Test
    fun guestApplicationContextIsItsOwn() {
        val resources = googleResources()
        val start = gameApplication(resources)
        val context = guestContext(resources, start)
        GuestLauncher.attachBaseContext(start, context)

        assertSame(start, start.applicationContext)
        assertSame(start, context.applicationContext)
    }

    /** A game-owned resource named like a container one must not identify its box. */
    @Test
    fun resourcesAreScopedToTheGamePackage() {
        val resources = googleResources()
        val foreign = object : ContextWrapper(activity) {
            override fun getPackageName(): String = "com.example.not_a_game"
            override fun getResources() = resources
        }

        assertEquals(0, resources.getIdentifier(INSTALL_TITLE, "string", foreign.packageName))
        val dialog = AlertDialog.Builder(foreign)
            .setTitle(text(resources, INSTALL_TITLE))
            .setMessage(text(resources, INSTALL_PHONE).format(GAME))
            .create()
        assertEquals(GuestPlayBox.Kind.NONE, GuestPlayBox.match(dialog).kind)
        assertFalse(GuestPlayBox.handle(dialog))
        assertTrue(visible(dialog))
        assertEquals(emptyList<String>(), playBoxLogs())
    }

    /** The lookup must name the game package; a null package would search the container. */
    @Test
    fun resourceLookupNamesTheGamePackage() {
        val gameResources = googleResources()
        val requested = ArrayList<String?>()
        val resources = object : Resources(app.assets, app.resources.displayMetrics, app.resources.configuration) {
            override fun getIdentifier(name: String?, defType: String?, packageName: String?): Int {
                requested += packageName
                return gameResources.getIdentifier(name, defType, packageName)
            }

            override fun getString(id: Int): String = gameResources.getString(id)
        }

        val dialog = box(resources, INSTALL_TITLE, INSTALL_PHONE)
        assertEquals(GuestPlayBox.Kind.AVAILABILITY, GuestPlayBox.match(dialog).kind)
        assertTrue("the lookup must name the game package", requested.isNotEmpty())
        assertTrue("null package searches the container", requested.all { it == GAME })
        assertTrue(GuestPlayBox.handle(dialog))
        assertFalse(dialog.isShowing)
    }

    /** A dialog from a game without Google's names is never created by us. */
    @Test
    fun nonGoogleDialogIsNotCreatedByTheMatcher() {
        val resources = googleResources(includeGoogle = false)
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = "com.example.plain_game"
            override fun getResources() = resources
        }
        val created = intArrayOf(0)
        val dialog = object : Dialog(context) {
            override fun onCreate(savedInstanceState: Bundle?) {
                super.onCreate(savedInstanceState)
                created[0]++
            }
        }

        assertFalse(GuestPlayBox.handle(dialog))
        assertEquals(0, created[0])
        assertEquals(emptyList<String>(), playBoxLogs())

        // The normal path creates it once, exactly as before this hook.
        GuestUi.show(dialog)
        shadowOf(Looper.getMainLooper()).idle()
        assertEquals(1, created[0])
        assertTrue(dialog.isShowing)
    }

    /** A template with only a placeholder would match any text, so it is not evidence. */
    @Test
    fun placeholderOnlyTemplateDoesNotMatch() {
        val resources = googleResources()
        val title = text(resources, INSTALL_TITLE)
        val text = text(resources, INSTALL_PHONE).format(GAME)
        val resource = mapOf(
            INSTALL_TITLE to title,
            INSTALL_PHONE to "%1\$s",
        )

        assertEquals(
            GuestPlayBox.Kind.NONE,
            GuestPlayBox.match(listOf(title, text)) { resource[it] }.kind,
        )
    }

    /** One lookup per game start, not one per dialog. */
    @Test
    fun googleNameLookupIsCachedPerGameStart() {
        var lookups = 0
        val resources = object : Resources(app.assets, app.resources.displayMetrics, app.resources.configuration) {
            override fun getIdentifier(name: String?, defType: String?, packageName: String?): Int {
                lookups++
                return 0
            }
        }
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
        }
        val first = AlertDialog.Builder(context).setTitle("First").create()
        val second = AlertDialog.Builder(context).setTitle("Second").create()

        GuestPlayBox.match(first)
        val afterFirst = lookups
        assertTrue("the first dialog checks Google's names", afterFirst > 0)
        GuestPlayBox.match(second)
        assertEquals("the second dialog reuses the answer", afterFirst, lookups)
    }

    /** The matcher reads the same content show() would put on screen. */
    @Test
    fun contentIsReadBeforeTheDialogIsShown() {
        val dialog = box(googleResources(), INSTALL_TITLE, INSTALL_PHONE)

        assertEquals(GuestPlayBox.Kind.AVAILABILITY, GuestPlayBox.kind(dialog))
        assertEquals("kind() must not show it", 0, dialog.window?.decorView?.visibility ?: 0)
        assertTrue(GuestPlayBox.handle(dialog))
        assertFalse(dialog.isShowing)
    }

    /** GuestUi must leave YouTube's unsupported box open and show it normally. */
    @Test
    fun guestUiShowsTheNeedsGoogleBox() {
        val dialog = box(googleResources(), UNSUPPORTED_TITLE, UNSUPPORTED_TEXT, "YouTube")
        val cancelled = intArrayOf(0)
        dialog.setOnCancelListener { cancelled[0]++ }

        GuestUi.show(dialog)
        shadowOf(Looper.getMainLooper()).idle()

        assertTrue(dialog.isShowing)
        assertEquals(0, cancelled[0])
        assertTrue(lastLog().contains("left open"))
    }

    /** A dialog whose content is made by onCreate() must be created before its text is read. */
    @Test
    fun contentMadeByOnCreateIsReadAfterCreate() {
        val resources = googleResources()
        val title = text(resources, INSTALL_TITLE)
        val message = text(resources, INSTALL_PHONE).format(GAME)
        val dialogContext = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
        }
        val dialog = object : Dialog(dialogContext) {
            override fun onCreate(savedInstanceState: Bundle?) {
                super.onCreate(savedInstanceState)
                setContentView(LinearLayout(context).apply {
                    orientation = LinearLayout.VERTICAL
                    addView(TextView(context).apply { text = title })
                    addView(TextView(context).apply { text = message })
                })
            }
        }

        assertEquals(GuestPlayBox.Kind.AVAILABILITY, GuestPlayBox.kind(dialog))
        assertTrue(GuestPlayBox.handle(dialog))
        assertFalse(dialog.isShowing)
    }

    /** Resource-name matching, not English matching: localized entries still match. */
    @Test
    fun localizedGoogleStringsStillMatch() {
        for ((locale, title, message) in listOf(
            Triple("es", "Obtener servicios de Google Play", "%1\$s no funcionará sin los servicios de Google Play."),
            Triple("hi", "Google Play सेवाएं पाएं", "%1\$s, Google Play सेवाओं के बिना नहीं चलेगा."),
            Triple("ru", "Установить сервисы Google Play", "Приложение %1\$s не будет работать без сервисов Google Play."),
            Triple("zh", "获取 Google Play 服务", "%1\$s 需要 Google Play 服务才能运行。"),
            Triple("ja", "Google Play 開発者サービスを入手", "%1\$s は Google Play 開発者サービスがないと動作しません。"),
        )) {
            val resources = googleResources(
                overrides = mapOf(
                    INSTALL_TITLE to title,
                    INSTALL_PHONE to message,
                ),
            )
            val dialog = box(resources, INSTALL_TITLE, INSTALL_PHONE)
            assertTrue("$locale $title", GuestPlayBox.handle(dialog))
            assertFalse(dialog.isShowing)
        }
    }

    /**
     * TokenFragment's direct shape: an Activity-context AlertDialog.Builder,
     * title/message, no explicit create() before GuestUi.show. Real resources.
     */
    @Test
    fun realStackTokenFragmentShapeIsRecognised() {
        val paths = listOf(STACK, ROLLING_SKY)
        Assume.assumeTrue(
            "needs the shared top50 APKs",
            paths.all { File(it.path).isFile },
        )
        for (apk in paths) {
            val resources = ApkResources.of(app, apk.path)!!
            val game = apk.packageName
            val start = gameApplication(resources)
            val context = object : ContextWrapper(activity) {
                override fun getPackageName(): String = game
                override fun getResources() = resources
                override fun getApplicationContext(): Context = start
            }
            for ((titleName, messageNames) in AVAILABILITY_PAIRS) {
                for (messageName in messageNames) {
                    val dialog = AlertDialog.Builder(context)
                        .setTitle(realString(resources, game, titleName))
                        .setMessage(realString(resources, game, messageName).format(game))
                        .setPositiveButton(android.R.string.ok, null)
                        .create()
                    var cancels = 0
                    dialog.setOnCancelListener { cancels++ }
                    GuestUi.show(dialog)
                    shadowOf(Looper.getMainLooper()).idle()
                    assertEquals("$game $titleName + $messageName cancel", 1, cancels)
                    assertFalse("$game $titleName + $messageName shown", dialog.isShowing)
                }
            }
        }
    }

    /** One real-resource check when the shared APKs exist; CI skips it. */
    @Test
    fun realGameResourcesAreRecognisedWhenPresent() {
        val paths = listOf(STACK, ROLLING_SKY, YOUTUBE)
        Assume.assumeTrue(
            "needs the shared top50 APKs",
            paths.all { File(it.path).isFile },
        )
        for (apk in paths) {
            val resources = ApkResources.of(app, apk.path)!!
            val game = apk.packageName
            val context = object : ContextWrapper(activity) {
                override fun getPackageName(): String = game
                override fun getResources() = resources
            }
            if (apk == YOUTUBE) {
                val titleName = UNSUPPORTED_TITLE
                val textName = UNSUPPORTED_TEXT
                val dialog = AlertDialog.Builder(context)
                    .setTitle(realString(resources, game, titleName))
                    .setMessage(realString(resources, game, textName).format("YouTube"))
                    .create()
                assertEquals(GuestPlayBox.Kind.NEEDS_GOOGLE, GuestPlayBox.kind(dialog))
                continue
            }
            for ((titleName, messageNames) in AVAILABILITY_PAIRS) {
                for (messageName in messageNames) {
                    val dialog = AlertDialog.Builder(context)
                        .setTitle(realString(resources, game, titleName))
                        .setMessage(realString(resources, game, messageName).format(game))
                        .create()
                    assertEquals(
                        "$game $titleName + $messageName",
                        GuestPlayBox.Kind.AVAILABILITY,
                        GuestPlayBox.kind(dialog),
                    )
                }
            }
        }
    }

    private fun box(
        resources: Resources,
        titleName: String,
        messageName: String,
        appName: String = GAME,
    ): AlertDialog {
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
        }
        return AlertDialog.Builder(context)
            .setTitle(text(resources, titleName))
            .setMessage(text(resources, messageName).format(appName))
            .create()
    }

    private fun literalBox(
        resources: Resources,
        titleName: String,
        text: String,
    ): AlertDialog {
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
        }
        return AlertDialog.Builder(context)
            .setTitle(text(resources, titleName))
            .setMessage(text)
            .create()
    }

    private fun guestBox(
        resources: Resources,
        titleName: String,
        messageName: String,
        start: Context,
    ): AlertDialog {
        val context = object : ContextWrapper(activity) {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
            override fun getApplicationContext(): Context = start
        }
        return AlertDialog.Builder(context)
            .setTitle(text(resources, titleName))
            .setMessage(text(resources, messageName).format(GAME))
            .create()
    }

    /** A distinct guest Application stands for one game start; only its identity matters. */
    private fun gameApplication(resources: Resources): Application =
        object : Application() {
            override fun getPackageName(): String = GAME
            override fun getResources() = resources
        }

    /** The context the game sees, as GuestLauncher builds it for a guest Application. */
    private fun guestContext(
        resources: Resources,
        start: Application,
        slot: GuestLauncher.ApplicationSlot = GuestLauncher.ApplicationSlot(),
    ): Context {
        slot.application = start
        return GuestLauncher.GuestContext(
            activity,
            resources,
            javaClass.classLoader!!,
            "/nonexistent.apk",
            null,
            null,
            activity.getSystemService(android.hardware.display.DisplayManager::class.java)
                .getDisplay(android.view.Display.DEFAULT_DISPLAY),
            GAME,
            startGuest = { false },
            services = GuestServices({ null }, { _, _, _ -> error("no services") }),
            slots = GuestSlots(
                activity,
                "/nonexistent.apk",
                GAME,
                GuestServiceProcesses.read(activity, "/nonexistent.apk"),
                ownProcess = null,
            ),
            guestResourcesFor = { null },
            applicationSlot = slot,
        )
    }

    private fun googleResources(
        includeGoogle: Boolean = true,
        overrides: Map<String, String> = emptyMap(),
    ): Resources {
        val strings = if (includeGoogle) {
            linkedMapOf(
                INSTALL_TITLE to "Get Google Play services",
                INSTALL_PHONE to "%1\$s won't run without Google Play services.",
                INSTALL_TABLET to "%1\$s won't run without Google Play services.",
                ENABLE_TITLE to "Enable Google Play services",
                ENABLE_TEXT to "%1\$s won't run unless you enable Google Play services.",
                UPDATE_TITLE to "Update Google Play services",
                UPDATE_TEXT to "%1\$s won't run unless you update Google Play services.",
                UPDATING_TITLE to "Updating Google Play services",
                UPDATING_TEXT to "%1\$s won't run while Google Play services is updating.",
                UNSUPPORTED_TITLE to "Unsupported",
                UNSUPPORTED_TEXT to "%1\$s is not supported without Google Play services.",
                UNKNOWN to "Unknown issue",
            )
        } else {
            linkedMapOf()
        }
        strings.putAll(overrides)
        val ids = strings.keys.withIndex().associate { (index, name) -> name to 0x7f000000 + index }
        val fallback = app.resources
        return object : Resources(app.assets, app.resources.displayMetrics, app.resources.configuration) {
            override fun getIdentifier(name: String?, defType: String?, packageName: String?): Int {
                if (defType != "string" || packageName != GAME) return 0
                return ids[name] ?: 0
            }

            override fun getString(id: Int): String {
                val name = ids.entries.firstOrNull { it.value == id }?.key
                    ?: return fallback.getString(id)
                return strings.getValue(name)
            }
        }
    }

    private fun string(resources: Resources, name: String): String? {
        val id = resources.getIdentifier(name, "string", GAME)
        return if (id == 0) null else resources.getString(id)
    }

    private fun text(resources: Resources, name: String): String =
        resources.getString(resources.getIdentifier(name, "string", GAME))

    private fun realString(resources: Resources, game: String, name: String): String {
        val id = resources.getIdentifier(name, "string", game)
        assertTrue("missing $game $name", id != 0)
        return resources.getString(id)
    }

    private fun lastLog(): String = playBoxLogs().last()

    private fun playBoxLogs(): List<String> = ShadowLog.getLogsForTag("Armbat").map { it.msg }.filter { it.contains("play box:") }

    private fun visible(dialog: AlertDialog): Boolean = dialog.window?.decorView?.visibility == android.view.View.VISIBLE

    private fun String.format(value: String): String = replace("%1\$s", value)

    private data class Apk(val packageName: String, val path: String)

    private companion object {
        const val GAME = "com.example.game"
        const val INSTALL_TITLE = "common_google_play_services_install_title"
        const val INSTALL_PHONE = "common_google_play_services_install_text_phone"
        const val INSTALL_TABLET = "common_google_play_services_install_text_tablet"
        const val ENABLE_TITLE = "common_google_play_services_enable_title"
        const val ENABLE_TEXT = "common_google_play_services_enable_text"
        const val UPDATE_TITLE = "common_google_play_services_update_title"
        const val UPDATE_TEXT = "common_google_play_services_update_text"
        const val UPDATING_TITLE = "common_google_play_services_updating_title"
        const val UPDATING_TEXT = "common_google_play_services_updating_text"
        const val UNSUPPORTED_TITLE = "common_google_play_services_unsupported_title"
        const val UNSUPPORTED_TEXT = "common_google_play_services_unsupported_text"
        const val UNKNOWN = "common_google_play_services_unknown_issue"

        val AVAILABILITY_PAIRS = listOf(
            INSTALL_TITLE to listOf(INSTALL_PHONE, INSTALL_TABLET),
            ENABLE_TITLE to listOf(ENABLE_TEXT),
            UPDATE_TITLE to listOf(UPDATE_TEXT),
            UPDATING_TITLE to listOf(UPDATING_TEXT),
        )

        val STACK = Apk(
            "com.ketchapp.stack",
            "/home/k/git/throwback32/scratch/top50/apks/com.ketchapp.stack/com.ketchapp.stack-2.1-APK4Fun.com.apk",
        )
        val ROLLING_SKY = Apk(
            "com.turbochilli.rollingsky",
            "/home/k/git/throwback32/scratch/top50/apks/com.turbochilli.rollingsky/com.turbochilli.rollingsky_85145505.apk",
        )
        val YOUTUBE = Apk(
            "com.google.android.youtube",
            "/home/k/git/throwback32/scratch/top50/apks/com.google.android.youtube/com.google.android.youtube_11.45.59-114559632_minAPI16(armeabi-v7a)(240dpi)_apkmirror.com.apk",
        )
    }
}
