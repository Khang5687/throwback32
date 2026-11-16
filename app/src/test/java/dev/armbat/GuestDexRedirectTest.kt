// Throwback32 file, GPL-3; see COPYING.
package dev.armbat

import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction35c
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction3rc
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction3rc
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * A redirected call in range form (the only form for a register above v15)
 * must keep its registers. Telegram calls Environment.getExternalStoragePublicDirectory
 * on v18; with the first register and the count swapped, the patch asked for
 * 18 arguments and ART rejected the whole class.
 */
class GuestDexRedirectTest {
    private val lineage = GuestDex.Lineage(emptyList())

    @Test
    fun staticRangeRedirectKeepsRegisters() {
        val call = ImmutableInstruction3rc(
            Opcode.INVOKE_STATIC_RANGE,
            18,
            1,
            ImmutableMethodReference(
                "Landroid/os/Environment;",
                "getExternalStoragePublicDirectory",
                listOf("Ljava/lang/String;"),
                "Ljava/io/File;",
            ),
        )

        val moved = GuestDex.redirect(call, lineage) as Instruction3rc

        assertEquals(Opcode.INVOKE_STATIC_RANGE, moved.opcode)
        assertEquals(18, moved.startRegister)
        assertEquals(1, moved.registerCount)
        assertEquals("Ldev/armbat/GuestEnvironment;", (moved.reference as MethodReference).definingClass)
    }

    @Test
    fun instanceRangeRedirectKeepsReceiverAndArguments() {
        val call = ImmutableInstruction3rc(
            Opcode.INVOKE_VIRTUAL_RANGE,
            20,
            2,
            ImmutableMethodReference(
                "Landroid/widget/VideoView;",
                "setVideoPath",
                listOf("Ljava/lang/String;"),
                "V",
            ),
        )

        val moved = GuestDex.redirect(call, lineage) as Instruction3rc

        assertEquals(Opcode.INVOKE_STATIC_RANGE, moved.opcode)
        assertEquals(20, moved.startRegister)
        assertEquals(2, moved.registerCount)
        assertEquals("Ldev/armbat/GuestMedia;", (moved.reference as MethodReference).definingClass)
    }

    /**
     * Netflix and Instagram's SoLoader load their libraries by file path; the
     * call has to reach a static helper that exists with the receiver first,
     * or the patched class fails with NoSuchMethodError at the first load.
     */
    @Test
    fun loadByPathReachesGuestLibraries() {
        val runtimeLoad = ImmutableInstruction35c(
            Opcode.INVOKE_VIRTUAL, 2, 3, 4, 0, 0, 0,
            ImmutableMethodReference("Ljava/lang/Runtime;", "load", listOf("Ljava/lang/String;"), "V"),
        )
        val systemLoad = ImmutableInstruction35c(
            Opcode.INVOKE_STATIC, 1, 4, 0, 0, 0, 0,
            ImmutableMethodReference("Ljava/lang/System;", "load", listOf("Ljava/lang/String;"), "V"),
        )

        for ((call, receiver) in listOf(runtimeLoad to true, systemLoad to false)) {
            val moved = GuestDex.redirect(call, lineage) as Instruction35c
            val target = moved.reference as MethodReference
            assertEquals(Opcode.INVOKE_STATIC, moved.opcode)
            assertEquals(call.registerC, moved.registerC)
            assertEquals(call.registerCount, moved.registerCount)
            assertEquals("Ldev/armbat/GuestLibraries;", target.definingClass)
            val parameters = if (receiver) {
                arrayOf(Runtime::class.java, String::class.java)
            } else {
                arrayOf(String::class.java)
            }
            val helper = GuestLibraries::class.java.getMethod(target.name, *parameters)
            assertTrue(java.lang.reflect.Modifier.isStatic(helper.modifiers))
        }
    }

    /** System.loadLibrary already reaches the archive through the class loader. */
    @Test
    fun loadLibraryIsNotRedirected() {
        val call = ImmutableInstruction35c(
            Opcode.INVOKE_STATIC, 1, 0, 0, 0, 0, 0,
            ImmutableMethodReference("Ljava/lang/System;", "loadLibrary", listOf("Ljava/lang/String;"), "V"),
        )

        assertNull(GuestDex.redirect(call, lineage))
    }

    @Test
    fun alarmCancelReachesGuestAlarms() {
        val call = ImmutableInstruction35c(
            Opcode.INVOKE_VIRTUAL, 2, 1, 2, 0, 0, 0,
            ImmutableMethodReference("Landroid/app/AlarmManager;", "cancel", listOf("Landroid/app/PendingIntent;"), "V"),
        )

        val moved = GuestDex.redirect(call, lineage) as Instruction35c
        val target = moved.reference as MethodReference

        assertEquals(Opcode.INVOKE_STATIC, moved.opcode)
        assertEquals(1, moved.registerC)
        assertEquals(2, moved.registerD)
        val helper = GuestAlarms::class.java.getMethod(
            target.name,
            android.app.AlarmManager::class.java,
            android.app.PendingIntent::class.java,
        )
        assertTrue(java.lang.reflect.Modifier.isStatic(helper.modifiers))
    }
}
