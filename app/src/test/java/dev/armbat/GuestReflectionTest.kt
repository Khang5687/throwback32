// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.lang.reflect.Field
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test

/**
 * A guest's Class.getDeclaredField. A platform class's field the non-SDK
 * policy hid has to come from the trusted lookup (Adobe Reader's Calligraphy
 * failed every layout without LayoutInflater.mConstructorArgs); an archive's
 * own class must keep the platform's answer, NoSuchFieldException included,
 * which reflection code catches to pick another path.
 */
class GuestReflectionTest {
    private val original = GuestReflection.trusted
    private val asked = mutableListOf<Pair<Class<*>, String>>()

    // Any real Field stands in for the hidden one.
    private val standIn: Field = Holder::class.java.getDeclaredField("value")

    @Suppress("unused")
    private class Holder(val value: Int)

    @After
    fun restore() {
        GuestReflection.trusted = original
    }

    private fun trustedAnswers(field: Field?) {
        GuestReflection.trusted = { type, name ->
            asked += type to name
            field
        }
    }

    @Test
    fun hiddenPlatformFieldComesFromTrustedLookup() {
        trustedAnswers(standIn)

        val field = GuestReflection.getDeclaredField(String::class.java, "mConstructorArgs")

        assertSame(standIn, field)
        assertEquals(listOf(String::class.java to "mConstructorArgs"), asked)
    }

    @Test
    fun visibleFieldIsAnsweredDirectly() {
        trustedAnswers(null)

        val field = GuestReflection.getDeclaredField(Holder::class.java, "value")

        assertEquals("value", field.name)
        assertTrue(asked.isEmpty())
    }

    @Test
    fun archiveClassKeepsNoSuchFieldException() {
        trustedAnswers(standIn)

        try {
            GuestReflection.getDeclaredField(Holder::class.java, "missing")
            fail("an archive class's missing field must stay missing")
        } catch (_: NoSuchFieldException) {
            assertTrue(asked.isEmpty())
        }
    }

    @Test
    fun platformFieldThatDoesNotExistStaysMissing() {
        trustedAnswers(null)

        try {
            GuestReflection.getDeclaredField(String::class.java, "noSuchField")
            fail("a field the trusted lookup cannot find must stay missing")
        } catch (_: NoSuchFieldException) {
            assertEquals(1, asked.size)
        }
    }
}
