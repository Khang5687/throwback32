// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Notification
import android.app.NotificationManager
import android.app.Service
import android.content.ComponentName
import android.os.Looper
import android.os.SystemClock
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import java.time.Duration
import kotlin.random.Random

/** The archive's foreground services: their notifications are the ones a phone shows, and the session lives as long as they do. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestForegroundPropertyTest {
    private val app = RuntimeEnvironment.getApplication()
    private val manager = app.getSystemService(NotificationManager::class.java)
    private val looper = shadowOf(Looper.getMainLooper())

    @After
    fun reset() {
        manager.cancelAll()
        GuestAlarms.targetSdk = 0
    }

    private class Shown(var id: Int, var foreground: Boolean)

    private fun visible(id: Int): Boolean {
        val shadow = shadowOf(manager)
        return shadow.getNotification(GuestNotifications.ARCHIVE_TAG.takeIf { id == 1 }, id) != null
    }

    /**
     * startForeground, stopForeground in its three forms and the end of
     * services. What a phone shows: the notification of a service that is in
     * the foreground or left it with stopForeground(false), and whatever a
     * service detached. A service that lets go of a number another one is in
     * the foreground with leaves it there (ActiveServices,
     * cancelForegroundNotificationLocked).
     */
    private fun notifications(random: Random, ids: (Int) -> List<Int>) {
        manager.cancelAll()
        // The container's own service shows number 1 and nothing the archive does may take it.
        manager.notify(1, Notification())
        val foreground = GuestForeground { manager }
        val services = List(3) { ComponentName("com.example.game", "S$it") }
        val states = HashMap<Int, Shown>()
        val shown = HashSet<Int>()
        fun letGo(which: Int, id: Int) {
            if (states.none { (other, state) -> other != which && state.foreground && state.id == id }) shown -= id
        }
        val log = ArrayList<String>()
        repeat(random.nextInt(2, 14)) {
            val which = random.nextInt(services.size)
            val state = states[which]
            when (random.nextInt(6)) {
                0, 1, 2 -> {
                    val id = ids(which).random(random)
                    foreground.set(services[which], id, Notification(), 0)
                    if (state != null && state.id != id) letGo(which, state.id)
                    states[which] = Shown(id, true)
                    shown += id
                    log += "S$which startForeground($id)"
                }
                3, 4 -> {
                    val flags = listOf(0, Service.STOP_FOREGROUND_REMOVE, Service.STOP_FOREGROUND_DETACH).random(random)
                    foreground.set(services[which], 0, null, flags)
                    if (state != null) {
                        state.foreground = false
                        if (flags != 0) states.remove(which)
                        if (flags == Service.STOP_FOREGROUND_REMOVE) letGo(which, state.id)
                    }
                    log += "S$which stopForeground($flags)"
                }
                else -> {
                    foreground.ended(services[which])
                    states.remove(which)?.let { letGo(which, it.id) }
                    log += "S$which ends"
                }
            }
            for (id in (0..2).flatMap(ids).distinct()) {
                assertEquals("notification $id after $log", id in shown, visible(id))
            }
            assertTrue("the container's own after $log", shadowOf(manager).getNotification(null, 1) != null)
            assertEquals("$log", states.values.any { it.foreground }, foreground.any())
        }
    }

    @Test
    fun eachServiceShowsItsOwnNotification() = forAll(700) { random ->
        notifications(random) { which -> listOf(1 + which, 11 + which) }
    }

    /** Two services may share a notification: it goes with the last one that shows it. */
    @Test
    fun aSharedNotificationGoesWithItsLastService() = forAll(700) { random ->
        notifications(random) { listOf(7, 8) }
    }

    /**
     * An archive with no screen left ends a minute after the last service left
     * the foreground: never while one runs, never sooner, and once. A promise
     * that is never kept does not hold it for ever.
     */
    @Test
    fun aSessionWithoutAScreenEndsAMinuteAfterItsLastService() {
        var ended = 0
        forAll(500) { random ->
            val foreground = GuestForeground { null }
            var screen = false
            val background = GuestBackground(foreground) { !screen }
            val service = ComponentName("com.example.game", "S")
            var finishes = 0
            var held = false
            var changed = 0L
            var shown = false
            fun now() = SystemClock.uptimeMillis()
            repeat(random.nextInt(3, 20)) {
                when (random.nextInt(8)) {
                    0, 1 -> {
                        foreground.set(service, 5, Notification(), 0)
                        shown = true
                        changed = now()
                    }
                    2, 3 -> {
                        if (shown) changed = now()
                        shown = false
                        foreground.ended(service)
                    }
                    4 -> foreground.promise(service)
                    5 -> if (!held && !screen) {
                        val any = foreground.any()
                        held = background.keep {
                            finishes++
                            assertFalse("ended with a service in the foreground", foreground.any())
                            assertFalse("ended with a screen", screen)
                            assertTrue("ended ${now() - changed} ms after the last change", now() - changed >= 60_000)
                            held = false
                        }
                        assertEquals(any, held)
                        if (held) changed = now()
                    }
                    6 -> if (held && random.nextInt(3) == 0) {
                        // A new screen: what waits must not end it.
                        screen = true
                        background.forget()
                        held = false
                    } else {
                        screen = false
                    }
                    else -> looper.idleFor(Duration.ofMillis(random.nextLong(1, 40_000)))
                }
            }
            val waits = held
            foreground.ended(service)
            val before = finishes
            looper.idleFor(Duration.ofSeconds(130))
            if (waits) assertEquals("ends once everything is quiet", before + 1, finishes) else assertEquals(before, finishes)
            looper.idleFor(Duration.ofSeconds(130))
            assertEquals("and only once", before + if (waits) 1 else 0, finishes)
            ended += finishes
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("sessions that ended: $ended", ended > 100)
    }
}
