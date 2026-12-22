// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.PendingIntent
import android.content.ComponentName
import android.content.Intent
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config

/**
 * The platform makes no PendingIntent for a package that is not this uid's
 * ("getIntentSender() ... not allowed to send as package"), and none it makes
 * reaches a service only the archive declares.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GuestSendersTest {
    private val application = RuntimeEnvironment.getApplication()

    private fun sender(type: Int, from: String, vararg intents: Intent): Array<Any?> =
        arrayOf(type, from, null, null, null, 7, arrayOf(*intents), arrayOf<String?>("text/plain"), 0, null, 0)

    @Test
    fun unrewrittenActivitySenderOpensTheArchiveThroughTheContainer() {
        val own = Intent().setComponent(ComponentName(GUEST, "$GUEST.Main"))
        val given = arrayOf(own)
        val args = sender(ACTIVITY, GUEST)
        args[6] = given
        GuestActivityManager.sendAsContainer(GUEST, args)

        assertEquals(BuildConfig.APPLICATION_ID, args[1])
        val sent = (args[6] as Array<*>)[0] as Intent
        assertEquals(BuildConfig.APPLICATION_ID, sent.component?.packageName)
        assertEquals(GUEST, sent.getStringExtra("launch"))
        assertNull((args[7] as Array<*>)[0])
        // The caller's own array is not changed.
        assertSame(own, given[0])
    }

    @Test
    fun aTargetOutsideTheArchiveIsKept() {
        val web = Intent(Intent.ACTION_VIEW)
        val args = sender(ACTIVITY, GUEST, web)
        GuestActivityManager.sendAsContainer(GUEST, args)

        assertEquals(BuildConfig.APPLICATION_ID, args[1])
        assertSame(web, (args[6] as Array<*>)[0])
        assertEquals("text/plain", (args[7] as Array<*>)[0])
    }

    @Test
    fun theContainersOwnSendersAreUntouched() {
        val args = sender(ACTIVITY, BuildConfig.APPLICATION_ID, Intent("a"))
        val before = args.copyOf()
        GuestActivityManager.sendAsContainer(GUEST, args)
        assertArrayEquals(before, args)
    }

    @Test
    fun aServicePendingIntentStartsTheArchivesService() {
        GuestReceivers.install(application, javaClass.classLoader!!, GUEST, application)
        val service = Intent("pause").setComponent(ComponentName(GUEST, "$GUEST.Player")).putExtra("n", 4)
        val wrapper = checkNotNull(GuestReceivers.servicePendingIntent(GUEST, service))
        PendingIntent.getBroadcast(application, 0, wrapper, PendingIntent.FLAG_IMMUTABLE)

        GuestReceivers.fromPendingIntent(wrapper, GuestBroadcastReceiver())

        val started = shadowOf(application).nextStartedService
        assertEquals(service.component, started.component)
        assertEquals("pause", started.action)
        assertEquals(4, started.getIntExtra("n", 0))
        assertTrue(started.extras!!.keySet() == setOf("n"))
        // A receiver's PendingIntent for the same intent is another one.
        assertTrue(!wrapper.filterEquals(GuestReceivers.pendingIntent(GUEST, service)))
    }

    private companion object {
        const val GUEST = "com.example.guest"
        const val ACTIVITY = 2
    }
}
