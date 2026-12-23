// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

/** The archive's screens: what one asks for from its own callback, and which process and orientation they get. */
class GuestStepsTest {
    private val log = ArrayList<String>()

    /** The step each first start came right after. */
    private val firstStarts = ArrayList<String>()
    private val stack = ArrayDeque<Screen>()
    private val presence = GuestPresence { 0 }

    // Opens and closes as GuestLauncher does, without a window.
    private val requests = GuestRequests<() -> Unit>({ true }, { throw it }) { it() }

    private inner class Screen(val name: String, val during: (String) -> Unit = {}) : GuestSteps() {
        private fun step(what: String) {
            log += "$name $what"
            during(what)
        }

        override fun onStart(again: Boolean) = step("start")
        override fun onFirstStart() {
            firstStarts += log.last()
        }
        override fun onResume() = step("resume")
        override fun onFront() = Unit
        override fun onPause() = step("pause")
        override fun onStop() = step("stop")
    }

    private fun open(screen: Screen) {
        requests.add {
            stack.lastOrNull()?.quiet(stop = true)
            stack.addLast(screen)
            screen.raise(presence, requests)
        }
        requests.drain()
    }

    private fun finish(screen: Screen) {
        screen.finished = true
        requests.add {
            stack.remove(screen)
            screen.quiet(stop = true)
            log += "${screen.name} destroy"
        }
        requests.drain()
    }

    private fun inFront(screen: Screen) {
        presence.hostStarted(alive = false)
        presence.hostResumed()
        open(screen)
        log.clear()
    }

    private fun leave() {
        presence.hostPaused()
        presence.hostStopped()
        requests.hold { stack.last().quiet(stop = true) }
        log.clear()
    }

    private fun comeBack() {
        presence.hostStarted(alive = true)
        presence.hostResumed()
        requests.hold { stack.last().raise(presence, requests) }
    }

    /** The container never called onPostCreate, which Android calls once, after the first onStart. */
    @Test
    fun aScreenHasOneFirstStart() {
        inFront(Screen("menu"))
        leave()
        comeBack()
        assertEquals(listOf("menu start"), firstStarts)
        assertEquals(listOf("menu start", "menu resume"), log)

        // Opened after the player left: its start waits for the way back.
        leave()
        open(Screen("late"))
        assertEquals(listOf("menu start"), firstStarts)
        comeBack()
        assertEquals(listOf("menu start", "late start"), firstStarts)
    }

    @Test
    fun aScreenOpenedOnTheWayBackLeavesNothingRunningUnderIt() {
        var back = false
        val login = Screen("login")
        val menu = Screen("menu") { if (it == "start" && back) open(login) }
        inFront(menu)
        leave()

        back = true
        comeBack()
        assertEquals(listOf("menu start", "menu stop", "login start", "login resume"), log)
        assertFalse(menu.resumed)
    }

    @Test
    fun aScreenThatFinishesOnTheWayBackIsNotResumed() {
        var back = false
        lateinit var menu: Screen
        menu = Screen("menu") { if (it == "start" && back) finish(menu) }
        inFront(menu)
        leave()

        back = true
        comeBack()
        assertEquals(listOf("menu start", "menu stop", "menu destroy"), log)
    }

    @Test
    fun aScreenThatFinishesInItsPauseGetsItsStopBeforeItsEnd() {
        lateinit var menu: Screen
        menu = Screen("menu") { if (it == "pause") finish(menu) }
        inFront(menu)

        requests.hold { menu.quiet(stop = true) }
        assertEquals(listOf("menu pause", "menu stop", "menu destroy"), log)
    }

    @Test
    fun aScreenOpenedByAPermissionAnswerIsResumed() {
        val splash = Screen("splash")
        val game = Screen("game")
        inFront(splash)

        splash.answered(presence, requests, { stack.lastOrNull() }) { open(game) }
        assertEquals(listOf("splash pause", "splash stop", "game start", "game resume"), log)
        assertTrue(game.resumed)
        assertTrue(presence.front)
    }

    @Test
    fun aScreenThatOnlyGetsItsPermissionAnswerIsPausedAndResumed() {
        val splash = Screen("splash")
        inFront(splash)

        splash.answered(presence, requests, { stack.lastOrNull() }) { log += "answer" }
        assertEquals(listOf("splash pause", "answer", "splash resume"), log)
    }

    @Test
    fun aSecondCopyOfTheContainerNeitherStartsAGameNorEndsTheFirstOne() {
        val claim = GuestClaim<String>()
        assertTrue(claim.take("first"))
        // Still loading: no world yet, but one is on its way.
        assertEquals(GuestPresence.Choice.SWITCH, GuestPresence.choose(null, claim.taken, "b.apk"))
        claim.used = true
        claim.loaded()

        assertFalse(claim.take("second"))
        assertFalse(claim.mayEnd("second"))
        claim.release("second")
        assertEquals("first", claim.holder)
        assertTrue(claim.mayEnd("first"))
    }

    @Test
    fun theCopyThatHoldsTheGameBringsItBackWhicheverIsAsked() {
        val claim = GuestClaim<String>()
        val back = ArrayList<Pair<String, Boolean>>()
        claim.bringBack("first") { holder, elsewhere -> back += holder to elsewhere }
        assertTrue(back.isEmpty())

        claim.take("first")
        claim.bringBack("first") { holder, elsewhere -> back += holder to elsewhere }
        claim.bringBack("second") { holder, elsewhere -> back += holder to elsewhere }
        assertEquals(listOf("first" to false, "first" to true), back)
    }

    @Test
    fun whatAPermissionAnswerThrowsReachesTheProcess() {
        val splash = Screen("splash")
        inFront(splash)
        assertThrows(IllegalStateException::class.java) {
            splash.answered(presence, requests, { stack.lastOrNull() }) { error("no storage") }
        }
    }

    @Test
    fun aStartThatFailedOrLostItsActivityKeepsTheProcessOnlyWhileItLoads() {
        val claim = GuestClaim<String>()
        claim.take("first")
        claim.release("first")
        // Its activity is gone, its loading thread is not.
        assertFalse(claim.take("second"))
        claim.loaded()
        assertNull(claim.holder)
        assertTrue(claim.take("second"))
    }

    @Test
    fun anOrientationAskedForBehindTheLibraryWaitsForTheWayBack() {
        val portrait = 1
        val landscape = 0
        assertFalse(presence.askOrientation(portrait))

        presence.cover()
        presence.holdOrientation(portrait)
        assertTrue(presence.askOrientation(landscape))
        assertEquals(landscape, presence.orientation)

        presence.uncover()
        assertEquals(landscape, presence.takeOrientation())
        assertFalse(presence.askOrientation(portrait))
    }
}
