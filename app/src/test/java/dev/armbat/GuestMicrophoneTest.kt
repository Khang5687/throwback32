// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.Manifest
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import android.os.SystemClock
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import java.nio.ByteBuffer

/**
 * An archive for Android 5 or older whose player said no to the microphone
 * reads silence, as on a phone, instead of getting no recorder at all. Talking
 * Angela 2.2 ends its process when `getState()` never says it is ready.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31, 35], shadows = [GuestMicrophoneTest.RefusedRecord::class])
class GuestMicrophoneTest {
    /** The platform's AudioRecord in a process that has no permission. */
    @Implements(AudioRecord::class)
    class RefusedRecord {
        @Implementation
        fun getState(): Int = AudioRecord.STATE_UNINITIALIZED
    }

    private val app = RuntimeEnvironment.getApplication()

    @Before
    fun oldGameWithoutTheMicrophone() {
        GuestPendingIntents.host = app
        GuestAlarms.targetSdk = 17
        GuestAlarms.requestedPermissions = setOf(Manifest.permission.RECORD_AUDIO)
        shadowOf(app).denyPermissions(Manifest.permission.RECORD_AUDIO)
    }

    @After
    fun tearDown() {
        GuestPendingIntents.host = null
        GuestAlarms.targetSdk = 0
        GuestAlarms.requestedPermissions = emptySet()
    }

    private fun recorder(encoding: Int = AudioFormat.ENCODING_PCM_16BIT): AudioRecord =
        GuestMicrophone(MediaRecorder.AudioSource.MIC, 16000, AudioFormat.CHANNEL_IN_MONO, encoding, 6400)

    @Test
    fun oldGameReadsSilenceAtTheSpeedOfAMicrophone() {
        val record = recorder()
        assertEquals(AudioRecord.STATE_INITIALIZED, record.state)
        record.startRecording()
        assertEquals(AudioRecord.RECORDSTATE_RECORDING, record.recordingState)

        val sound = ShortArray(1600) { 7 }
        val start = SystemClock.elapsedRealtime()
        repeat(3) { assertEquals(1600, record.read(sound, 0, 1600)) }
        val took = SystemClock.elapsedRealtime() - start

        assertTrue("three reads of 100 ms took $took ms", took in 280..400)
        assertTrue(sound.all { it.toInt() == 0 })

        record.stop()
        assertEquals(AudioRecord.RECORDSTATE_STOPPED, record.recordingState)
        assertEquals(0, record.read(sound, 0, 1600))
        record.release()
        assertEquals(AudioRecord.STATE_UNINITIALIZED, record.state)
        assertEquals(AudioRecord.ERROR_INVALID_OPERATION, record.read(sound, 0, 1600))
        assertThrows(IllegalStateException::class.java) { record.startRecording() }
    }

    @Test
    fun everyFormOfReadIsAnswered() {
        val record = recorder(AudioFormat.ENCODING_PCM_8BIT)
        record.startRecording()
        val bytes = ByteArray(20) { 7 }
        assertEquals(10, record.read(bytes, 5, 10))
        // The middle of unsigned sound, and nothing outside the asked range.
        assertEquals(List(5) { 7 } + List(10) { -128 } + List(5) { 7 }, bytes.map { it.toInt() })
        val buffer = ByteBuffer.allocateDirect(32)
        assertEquals(32, record.read(buffer, 32))
        assertEquals(0, buffer.position())
        assertEquals(-128, buffer.get(31).toInt())
        assertEquals(AudioRecord.ERROR_BAD_VALUE, record.read(bytes, 15, 10))
        assertEquals(AudioRecord.ERROR_BAD_VALUE, record.read(bytes, -1, 10))
        // Without waiting there is only what has come in since, not the 10 s asked for.
        assertTrue(record.read(ByteArray(160_000), 0, 160_000, AudioRecord.READ_NON_BLOCKING) < 160_000)
    }

    /** Only there: a newer game, one that never asked, and a player who said yes get the platform's own answer. */
    @Test
    fun nobodyElseGetsSilence() {
        GuestAlarms.targetSdk = 23
        assertEquals(AudioRecord.STATE_UNINITIALIZED, recorder().state)

        GuestAlarms.targetSdk = 17
        GuestAlarms.requestedPermissions = emptySet()
        assertEquals(AudioRecord.STATE_UNINITIALIZED, recorder().state)

        GuestAlarms.requestedPermissions = setOf(Manifest.permission.RECORD_AUDIO)
        shadowOf(app).grantPermissions(Manifest.permission.RECORD_AUDIO)
        assertEquals(AudioRecord.STATE_UNINITIALIZED, recorder().state)
    }
}
