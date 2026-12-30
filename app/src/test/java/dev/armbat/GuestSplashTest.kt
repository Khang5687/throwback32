// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.window.SplashScreen
import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction35c
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction3rc
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction3rc
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** ZArchiver sets the theme of its splash screen in onCreate; the platform looked for it in the container's resources. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestSplashTest {
    private val none = GuestDex.Lineage(emptyList())
    private val screen = SplashScreen::class.java.descriptorString()

    @Test
    fun theThemeNeverReachesThePlatform() {
        val call = ImmutableMethodReference(screen, "setSplashScreenTheme", listOf("I"), "V")
        val short = GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_INTERFACE, 2, 3, 4, 0, 0, 0, call), none)
        val range = GuestDex.redirect(ImmutableInstruction3rc(Opcode.INVOKE_INTERFACE_RANGE, 18, 2, call), none)

        assertNotNull(short)
        assertEquals(Opcode.INVOKE_STATIC, short!!.opcode)
        assertEquals(listOf(3, 4), (short as Instruction35c).run { listOf(registerC, registerD) })
        assertEquals(Opcode.INVOKE_STATIC_RANGE, range!!.opcode)
        assertEquals(18, (range as Instruction3rc).startRegister)

        val target = short.reference as MethodReference
        val helper = GuestSplash::class.java.getMethod(target.name, SplashScreen::class.java, Int::class.java)
        assertEquals(GuestSplash::class.java.descriptorString(), target.definingClass)
        assertEquals(helper.parameterTypes.map { it.descriptorString() }, target.parameterTypes.map { it.toString() })
        assertEquals(helper.returnType.descriptorString(), target.returnType)
        helper.invoke(null, null, 0x7f0d0048)
    }

    @Test
    fun theOtherCallsStay() {
        val listener = "Landroid/window/SplashScreen\$OnExitAnimationListener;"
        val call = ImmutableMethodReference(screen, "setOnExitAnimationListener", listOf(listener), "V")
        assertNull(GuestDex.redirect(ImmutableInstruction35c(Opcode.INVOKE_INTERFACE, 2, 3, 4, 0, 0, 0, call), none))
    }
}
