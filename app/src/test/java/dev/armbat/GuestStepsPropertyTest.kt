// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.random.Random

/** Any order of starts, stops, library visits, opened and closed screens gives each screen the callbacks a phone gives it. */
class GuestStepsPropertyTest {
    /** Where a screen is, by the callbacks it has had. The moves are the ones in Android's activity lifecycle drawing. */
    private enum class Phase { CREATED, STARTED, RESUMED, PAUSED, STOPPED, DESTROYED }

    private inner class World(val random: Random) {
        val log = ArrayList<String>()
        val presence = GuestPresence { 0 }
        val stack = ArrayDeque<Screen>()
        val screens = ArrayList<Screen>()
        val requests = GuestRequests<() -> Unit>({ true }, { throw it }) { it() }
        var inside = 0
        var budget = 12
        var nested = 0

        inner class Screen(val number: Int) : GuestSteps() {
            var phase = Phase.CREATED

            /** It had its first onStart and not yet what follows it. */
            var first = false

            private fun step(what: String, from: Set<Phase>, to: Phase) {
                log += "$number $what"
                assertEquals("a callback inside another: $log", 0, inside)
                assertTrue("$number $what after $phase: $log", phase in from)
                phase = to
                inside++
                during()
                inside--
            }

            /** What a game does from its own callback. */
            fun during() {
                if (budget == 0 || random.nextInt(4) != 0) return
                budget--
                nested++
                when (random.nextInt(4)) {
                    0, 1 -> open()
                    2 -> finish(this)
                    else -> stack.randomOrNull(random)?.let { finish(it) }
                }
            }

            override fun onStart(again: Boolean) {
                assertEquals("$number onRestart: $log", phase == Phase.STOPPED, again)
                first = phase == Phase.CREATED
                step("start", setOf(Phase.CREATED, Phase.STOPPED), Phase.STARTED)
            }

            override fun onFirstStart() {
                assertTrue("$number first start: $log", first)
                first = false
                step("first start", setOf(Phase.STARTED), Phase.STARTED)
            }

            override fun onResume() {
                assertFalse("$number resumed after finish(): $log", finished)
                assertFalse("$number resumed without its first start: $log", first)
                assertTrue("$number resumed behind the library: $log", presence.front)
                assertTrue("two resumed: $log", screens.none { it.phase == Phase.RESUMED })
                step("resume", setOf(Phase.STARTED, Phase.PAUSED), Phase.RESUMED)
            }

            override fun onFront() = Unit
            override fun onPause() = step("pause", setOf(Phase.RESUMED), Phase.PAUSED)
            override fun onStop() = step("stop", setOf(Phase.STARTED, Phase.PAUSED), Phase.STOPPED)
            fun onDestroy() = step("destroy", setOf(Phase.CREATED, Phase.STOPPED), Phase.DESTROYED)
        }

        /** As GuestLauncher.open. */
        fun open() {
            requests.add {
                stack.lastOrNull()?.quiet(stop = true)
                val created = Screen(screens.size)
                screens += created
                stack.addLast(created)
                created.during()
                if (!requests.waiting()) {
                    if (presence.visible) created.start()
                    if (!requests.waiting() && created.raise(presence, requests) && !presence.visible) {
                        created.quiet(stop = true)
                    }
                }
            }
            requests.drain()
        }

        /** As GuestLauncher.close. */
        fun finish(screen: Screen) {
            if (screen.finished) return
            screen.finished = true
            requests.add {
                stack.remove(screen)
                screen.quiet(stop = true)
                screen.destroyed = true
                screen.onDestroy()
                stack.lastOrNull()?.takeIf { !it.finished }?.raise(presence, requests)
            }
            requests.drain()
        }

        fun lift() = requests.hold { stack.lastOrNull()?.takeIf { !it.finished }?.raise(presence, requests) }

        fun settle(stop: Boolean) = requests.hold { stack.lastOrNull()?.quiet(stop) }

        fun check() {
            assertTrue("nothing waits: $log", !requests.waiting())
            val top = stack.lastOrNull()
            for (screen in screens) {
                assertEquals("$log", screen.phase == Phase.RESUMED, screen.resumed)
                if (screen !== top) {
                    assertTrue("${screen.number} runs under ${top?.number}: $log", screen.phase in setOf(Phase.CREATED, Phase.STOPPED, Phase.DESTROYED))
                }
                assertEquals("$log", screen.finished, screen.phase == Phase.DESTROYED)
            }
            if (top == null) return
            when {
                presence.front -> assertEquals("top of $log", Phase.RESUMED, top.phase)
                !presence.visible -> assertTrue("top of $log", top.phase == Phase.CREATED || top.phase == Phase.STOPPED)
                else -> assertTrue("top of $log", top.phase != Phase.RESUMED)
            }
        }
    }

    @Test
    fun everyScreenGetsThePhonesOrder() {
        var nested = 0
        var answers = 0
        forAll(4000) { random ->
            val world = World(random)
            // The container's own activity, driven by Android in its legal order.
            var host = Phase.STOPPED
            repeat(random.nextInt(4, 25)) {
                when (random.nextInt(10)) {
                    0, 1, 2 -> {
                        when (host) {
                            Phase.STOPPED -> {
                                world.presence.hostStarted(alive = world.stack.isNotEmpty())
                                host = Phase.STARTED
                            }
                            Phase.STARTED, Phase.PAUSED -> if (random.nextInt(4) > 0) {
                                world.presence.hostResumed()
                                host = Phase.RESUMED
                                if (!world.presence.covered) world.lift()
                            } else {
                                world.presence.hostStopped()
                                host = Phase.STOPPED
                                world.settle(stop = true)
                            }
                            else -> {
                                world.presence.hostPaused()
                                host = Phase.PAUSED
                                world.settle(stop = false)
                            }
                        }
                    }
                    3 -> if (world.presence.cover()) world.settle(stop = true)
                    4 -> if (world.presence.uncover()) world.lift()
                    5, 6 -> world.open()
                    7 -> world.stack.randomOrNull(random)?.let { world.finish(it) }
                    else -> world.stack.lastOrNull()?.let { asked ->
                        // A permission box over the asking screen alone: it is paused around its answer.
                        val before = asked.phase
                        val from = world.log.size
                        asked.answered(world.presence, world.requests, { world.stack.lastOrNull() }) {
                            world.log += "${asked.number} answer"
                            asked.during()
                        }
                        if (before == Phase.RESUMED) {
                            answers++
                            assertEquals(listOf("${asked.number} pause", "${asked.number} answer"), world.log.drop(from).take(2))
                        }
                    }
                }
                world.check()
            }
            nested += world.nested
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) {
            assertTrue("screens opened or closed from callbacks: $nested, answers: $answers", nested > 2000 && answers > 500)
        }
    }

    /** One process holds one game: whoever took it keeps it until its start is over and it let go, or for good once a world was built. */
    @Test
    fun oneProcessHoldsOneGame() = forAll(2000) { random ->
        val claim = GuestClaim<String>()
        val copies = listOf("first", "second", "third")
        var holder: String? = null
        var starting = false
        var gone = false
        var built = false
        val log = ArrayList<String>()
        repeat(random.nextInt(1, 20)) {
            val who = copies.random(random)
            when (random.nextInt(5)) {
                0, 1 -> {
                    val free = holder == null && !built
                    log += "$who takes"
                    assertEquals("$log", free, claim.take(who))
                    if (free) {
                        holder = who
                        starting = true
                        gone = false
                    }
                }
                2 -> if (starting) {
                    // The world is built, or not, before the start is over.
                    if (random.nextBoolean()) {
                        built = true
                        claim.used = true
                    }
                    log += "loaded, built $built"
                    claim.loaded()
                    starting = false
                    if (gone && !built) holder = null
                }
                3 -> {
                    log += "$who releases"
                    claim.release(who)
                    if (who == holder) {
                        gone = true
                        if (!starting && !built) holder = null
                    }
                }
                else -> {
                    val back = ArrayList<Pair<String, Boolean>>()
                    claim.bringBack(who) { owner, elsewhere -> back += owner to elsewhere }
                    assertEquals("$log", listOfNotNull(holder?.let { it to (it != who) }), back)
                }
            }
            assertEquals("$log", holder, claim.holder)
            assertEquals("$log", holder != null || built, claim.taken)
            assertEquals("$log", holder == null || holder == who, claim.mayEnd(who))
        }
    }

    /** A tap never starts a second world in one process, and never restarts the game that is alive. */
    @Test
    fun aTapNeverStartsASecondGameInOneProcess() = forAll(200) { random ->
        val games = listOf("a.apk", "b.apk", "c.apk")
        val alive = games.randomOrNull(random).takeIf { random.nextBoolean() }
        val used = alive != null || random.nextBoolean()
        val wanted = games.random(random)
        when (GuestPresence.choose(alive, used, wanted)) {
            GuestPresence.Choice.RESUME -> assertEquals(wanted, alive)
            GuestPresence.Choice.START -> assertTrue(alive == null && !used)
            GuestPresence.Choice.SWITCH -> assertTrue(used && alive != wanted)
        }
    }

    /** What a game asks for behind the library never turns the library, and the last wish is applied once on the way back. */
    @Test
    fun anOrientationBehindTheLibraryWaits() = forAll(1000) { random ->
        val presence = GuestPresence { 0 }
        var window = -1
        var wish = -1
        repeat(random.nextInt(1, 20)) {
            when (random.nextInt(4)) {
                0 -> if (presence.cover()) presence.holdOrientation(window)
                1 -> if (presence.uncover()) {
                    window = presence.takeOrientation() ?: window
                    assertNull(presence.takeOrientation())
                }
                else -> {
                    val asked = random.nextInt(-1, 15)
                    val before = window
                    wish = asked
                    if (!presence.askOrientation(asked)) window = asked
                    if (presence.covered) assertEquals(before, window)
                }
            }
            // The game always reads back what it asked for last.
            assertEquals(wish, presence.orientation ?: window)
            if (!presence.covered) assertEquals(wish, window)
        }
    }

    /** The way back is timed from the player's step to the game's onResume, once, and never for a player who went elsewhere. */
    @Test
    fun aWayBackIsTimedOnce() = forAll(1000) { random ->
        var now = 0L
        val presence = GuestPresence { now }
        // The time of the first step of a way back that is still open.
        var from: Long? = null
        var started = false
        repeat(random.nextInt(2, 30)) {
            now += random.nextLong(1, 500)
            when (random.nextInt(6)) {
                0 -> if (!started) {
                    presence.hostStarted(alive = true)
                    started = true
                    if (!presence.covered && from == null) from = now
                }
                1 -> {
                    presence.hostStopped()
                    started = false
                    from = null
                }
                2 -> {
                    presence.cover()
                    from = null
                }
                3 -> if (presence.covered) {
                    presence.ask()
                    from = now
                    presence.uncover()
                }
                else -> {
                    val expected = from?.let { now - it }
                    from = null
                    assertEquals(expected, presence.returned())
                }
            }
        }
        assertFalse(presence.visible && presence.covered)
    }
}
