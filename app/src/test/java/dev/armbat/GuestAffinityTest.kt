// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Activity
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction35c
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction3rc
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction3rc
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** Escape From Chernobyl calls finishAffinity in onCreate; the platform refuses it for an embedded activity. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestAffinityTest {
    private val none = GuestDex.Lineage(emptyList())
    private val activity = Activity::class.java.descriptorString()

    @Test
    fun theAffinityIsFinishedThroughOurFunction() {
        val call = ImmutableMethodReference(activity, "finishAffinity", emptyList<String>(), "V")
        val short = GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 1, 3, 0, 0, 0, 0, call), none)
        val range = GuestDex.redirect(ImmutableInstruction3rc(Opcode.INVOKE_VIRTUAL_RANGE, 18, 1, call), none)

        assertNotNull(short)
        assertEquals(Opcode.INVOKE_STATIC, short!!.opcode)
        assertEquals(3, (short as Instruction35c).registerC)
        assertEquals(Opcode.INVOKE_STATIC_RANGE, range!!.opcode)
        assertEquals(18, (range as Instruction3rc).startRegister)

        val target = short.reference as MethodReference
        val helper = GuestAffinity::class.java.getMethod(target.name, Activity::class.java)
        assertEquals(GuestAffinity::class.java.descriptorString(), target.definingClass)
        assertEquals(helper.parameterTypes.map { it.descriptorString() }, target.parameterTypes.map { it.toString() })
        assertEquals(helper.returnType.descriptorString(), target.returnType)
    }

    @Test
    fun onlyTheActivityCallIsMoved() {
        val superCall = ImmutableMethodReference("Lgame/Base;", "finishAffinity", emptyList<String>(), "V")
        assertNull(GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_SUPER, 1, 2, 0, 0, 0, 0, superCall), none))
        val other = ImmutableMethodReference("Lgame/Screen;", "finishAffinity", emptyList<String>(), "V")
        assertNull(GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 1, 2, 0, 0, 0, 0, other), none))
        val args = ImmutableMethodReference(activity, "finishAffinity", listOf("I"), "V")
        assertNull(GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 1, 2, 3, 0, 0, 0, args), none))
    }

    @Test
    fun aSuperCallBypassesTheGameOverride() {
        val call = ImmutableMethodReference(activity, "finishAffinity", emptyList<String>(), "V")
        val moved = GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_SUPER, 1, 3, 0, 0, 0, 0, call), none)
        val target = (moved as Instruction35c).reference as MethodReference
        val game = Own()
        GuestAffinity::class.java.getMethod(target.name, Activity::class.java).invoke(null, game)
        assertEquals(0, game.calls)
    }

    @Test
    fun onlyTheCallerAndScreensBelowItCloseBottomFirst() {
        val bottom = Activity()
        val middle = Activity()
        val top = Activity()
        val stack = ArrayDeque(listOf(bottom, middle, top))
        val closed = mutableListOf<Activity>()
        val requests = GuestRequests<Activity>({ true }, { throw it }) {
            closed.add(it)
            stack.remove(it)
        }
        fun finish(caller: Activity) = requests.hold {
            GuestAffinity.finishThrough(stack, { it === caller }) {
                requests.add(it)
                requests.drain()
            }
        }
        finish(middle)
        assertEquals(listOf(bottom, middle), closed)
        assertEquals(listOf(top), stack)
        finish(middle)
        assertEquals(listOf(top), stack)
        finish(top)
        assertEquals(listOf(bottom, middle, top), closed)
    }

    class Startup : Activity()
    class Own : Activity() {
        var calls = 0
        override fun finishAffinity() { calls++ }
    }

    @Test
    fun aCallCanNameTheGameEvenWhenItInheritsTheMethod() {
        val call = ImmutableMethodReference(Startup::class.java.descriptorString(), "finishAffinity", emptyList<String>(), "V")
        val moved = GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 1, 3, 0, 0, 0, 0, call), none)
        assertNotNull(moved)
        val target = (moved as Instruction35c).reference as MethodReference
        assertEquals(listOf(activity), target.parameterTypes.map { it.toString() })
    }

    @Test
    fun aGameOverrideStillRunsThroughAnActivityReference() {
        val game = Own()
        for (owner in listOf(activity, Own::class.java.descriptorString())) {
            val call = ImmutableMethodReference(owner, "finishAffinity", emptyList<String>(), "V")
            val moved = GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_VIRTUAL, 1, 3, 0, 0, 0, 0, call), none)
            val target = (moved as Instruction35c).reference as MethodReference
            GuestAffinity::class.java.getMethod(target.name, Activity::class.java).invoke(null, game)
        }
        assertEquals(2, game.calls)
    }
}
