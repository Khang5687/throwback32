// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import com.android.tools.smali.dexlib2.Opcode
import com.android.tools.smali.dexlib2.iface.instruction.formats.Instruction35c
import com.android.tools.smali.dexlib2.iface.reference.MethodReference
import com.android.tools.smali.dexlib2.immutable.instruction.ImmutableInstruction35c
import com.android.tools.smali.dexlib2.immutable.reference.ImmutableMethodReference
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import java.io.IOException

/**
 * Google's push library throws a NullPointerException where no Google services
 * are installed, and a game catches only the IOException it promises.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestPushTest {
    /** As the library in the archive: register does [answer]. */
    class Messaging(private val answer: (List<String>) -> String?) {
        fun register(vararg senders: String): String? = answer(senders.toList())
    }

    private val lineage = GuestDex.Lineage(emptyList())

    private fun call(name: String, vararg parameters: String) = ImmutableInstruction35c(
        Opcode.INVOKE_VIRTUAL, 1 + parameters.size, 3, 5, 0, 0, 0,
        ImmutableMethodReference(MESSAGING, name, parameters.toList(), "Ljava/lang/String;"),
    )

    @Test
    fun registerReachesAHelperThatExists() {
        val moved = GuestDex.redirect(call("register", "[Ljava/lang/String;"), lineage) as Instruction35c
        val target = moved.reference as MethodReference

        assertEquals(Opcode.INVOKE_STATIC, moved.opcode)
        assertEquals(listOf(2, 3, 5), listOf(moved.registerCount, moved.registerC, moved.registerD))
        // The archive's class is unknown to the helper, so the receiver goes as Object.
        assertEquals(listOf("Ljava/lang/Object;", "[Ljava/lang/String;"), target.parameterTypes.map { it.toString() })
        val helper = Class.forName(target.definingClass.removePrefix("L").removeSuffix(";").replace('/', '.'))
            .getMethod(target.name, Any::class.java, Array<String>::class.java)
        assertEquals(String::class.java, helper.returnType)
    }

    @Test
    fun otherCallsStayTheLibrarys() {
        assertNull(GuestDex.redirect(call("getMessageType", "Landroid/content/Intent;"), lineage))
        assertNull(GuestDex.redirect(call("register"), lineage))
    }

    @Test
    fun noGoogleServicesIsTheAnswerTheLibraryPromises() {
        val none = Messaging { throw NullPointerException("String.contains on null") }
        val failed = assertThrows(IOException::class.java) { GuestPush.register(none, arrayOf("42")) }
        assertEquals("SERVICE_NOT_AVAILABLE", failed.message)
    }

    @Test
    fun everyOtherAnswerPassesThrough() {
        assertEquals("id of 42,43", GuestPush.register(Messaging { "id of " + it.joinToString(",") }, arrayOf("42", "43")))
        val io = IOException("MAIN_THREAD")
        assertEquals(io, assertThrows(IOException::class.java) { GuestPush.register(Messaging { throw io }, arrayOf("42")) })
        val wrong = IllegalArgumentException("No senderIds")
        assertEquals(
            wrong,
            assertThrows(IllegalArgumentException::class.java) { GuestPush.register(Messaging { throw wrong }, emptyArray()) },
        )
    }

    private companion object {
        const val MESSAGING = "Lcom/google/android/gms/gcm/GoogleCloudMessaging;"
    }
}
