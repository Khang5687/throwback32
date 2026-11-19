// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test
import java.util.Collections
import java.util.IdentityHashMap

/**
 * Where the rewrites of dex the archive adds to its own loader's path go
 * (GuestDexElements.splice). A rewrite must sit just ahead of the element it
 * shadows, the launch's own elements must stay as they are, and an archive
 * that writes the array again from a copy without our rewrites must get them
 * back without a second rewrite.
 */
class GuestDexElementsTest {

    private class Element(val name: String) {
        override fun toString() = name
    }

    private val known: MutableSet<Any> = Collections.newSetFromMap(IdentityHashMap())
    private val ours: MutableSet<Any> = Collections.newSetFromMap(IdentityHashMap())
    private val patches = IdentityHashMap<Any, List<Any>>()
    private val rewrites = mutableListOf<Any>()

    private val launchPatch = Element("launch-patch")
    private val launchDex = Element("classes")
    private val added = Element("store.zip")
    private val addedPatch = Element("store-patch")

    private fun splice(current: List<Any>) =
        GuestDexElements.splice(current, known, ours, patches) { element ->
            rewrites += element
            if (element === added) listOf(addedPatch) else emptyList()
        }

    @Test
    fun launchElementsAreLeftAlone() {
        known.addAll(listOf(launchPatch, launchDex))

        assertNull(splice(listOf(launchPatch, launchDex)))
        assertEquals(emptyList<Any>(), rewrites)
    }

    @Test
    fun addedDexGetsItsRewriteJustAheadOfIt() {
        known.addAll(listOf(launchPatch, launchDex))

        val next = splice(listOf(launchPatch, launchDex, added))!!

        assertEquals(listOf(launchPatch, launchDex, addedPatch, added), next)
        assertEquals(listOf<Any>(added), rewrites)
        // The written array is final until the archive changes it again.
        assertNull(splice(next))
    }

    @Test
    fun aStaleCopyGetsTheRewritesBackWithoutRewritingAgain() {
        known.addAll(listOf(launchPatch, launchDex))
        splice(listOf(launchPatch, launchDex, added))
        val other = Element("plugin")

        // The archive wrote an array built from one it read before ours.
        val next = splice(listOf(launchPatch, launchDex, added, other))!!

        assertEquals(listOf(launchPatch, launchDex, addedPatch, added, other), next)
        assertEquals(listOf<Any>(added, other), rewrites)
    }
}
