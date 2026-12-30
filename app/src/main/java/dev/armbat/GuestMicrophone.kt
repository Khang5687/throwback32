// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.Manifest
import android.content.pm.PackageManager
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaSyncEvent
import android.os.Build
import android.os.SystemClock
import java.nio.ByteBuffer

/**
 * The AudioRecord a guest builds. [GuestDex] turns every `new AudioRecord(...)`
 * in the archive into one of these.
 *
 * An archive that targets below API 23 has the microphone by its manifest, so
 * it does not expect a "no". When the user takes it away, the platform lets
 * such an application open and read the microphone and gives it silence (a soft
 * denial: `recordingAllowed`, media/utils/ServiceUtilities.cpp). The platform
 * judges this process by the container's target SDK, and there a "no" means that
 * the AudioRecord stays uninitialized. Talking Angela 2.2 tries 30 times in 3
 * seconds, says that it could not get the microphone, and ends its process 5
 * seconds later.
 *
 * So the archive gets here what a phone gives it: silence, at the speed of a
 * real microphone, because its recording thread waits in read(). Nothing is
 * ever recorded then. With the permission, and for a newer archive, this is a
 * plain AudioRecord. MediaRecorder and native recorders are not covered.
 */
class GuestMicrophone(
    audioSource: Int,
    sampleRateInHz: Int,
    channelConfig: Int,
    audioFormat: Int,
    bufferSizeInBytes: Int,
) : AudioRecord(audioSource, sampleRateInHz, channelConfig, audioFormat, bufferSizeInBytes) {
    private val silence: Silence? =
        if (super.getState() != STATE_INITIALIZED && refusedToOldArchive()) Silence(maxOf(sampleRate, 8000)) else null

    override fun getState(): Int = silence?.state ?: super.getState()

    override fun getRecordingState(): Int = silence?.recordingState ?: super.getRecordingState()

    override fun startRecording() {
        silence?.start() ?: super.startRecording()
    }

    override fun startRecording(syncEvent: MediaSyncEvent?) {
        silence?.start() ?: super.startRecording(syncEvent)
    }

    override fun stop() {
        silence?.stop() ?: super.stop()
    }

    override fun release() {
        silence?.release()
        super.release()
    }

    // The three-argument forms of the platform call these.
    override fun read(audioData: ByteArray, offsetInBytes: Int, sizeInBytes: Int, readMode: Int): Int {
        val quiet = silence ?: return super.read(audioData, offsetInBytes, sizeInBytes, readMode)
        return quiet.read(offsetInBytes, sizeInBytes, audioData.size, frameBytes, readMode) { from, to ->
            // Unsigned 8-bit sound is silent in the middle.
            audioData.fill(if (audioFormat == AudioFormat.ENCODING_PCM_8BIT) 0x80.toByte() else 0, from, to)
        }
    }

    override fun read(audioData: ShortArray, offsetInShorts: Int, sizeInShorts: Int, readMode: Int): Int {
        val quiet = silence ?: return super.read(audioData, offsetInShorts, sizeInShorts, readMode)
        return quiet.read(offsetInShorts, sizeInShorts, audioData.size, channelCount, readMode) { from, to ->
            audioData.fill(0, from, to)
        }
    }

    override fun read(audioData: FloatArray, offsetInFloats: Int, sizeInFloats: Int, readMode: Int): Int {
        val quiet = silence ?: return super.read(audioData, offsetInFloats, sizeInFloats, readMode)
        return quiet.read(offsetInFloats, sizeInFloats, audioData.size, channelCount, readMode) { from, to ->
            audioData.fill(0f, from, to)
        }
    }

    override fun read(audioBuffer: ByteBuffer, sizeInBytes: Int, readMode: Int): Int {
        val quiet = silence ?: return super.read(audioBuffer, sizeInBytes, readMode)
        // The platform writes at the buffer's start and leaves its position.
        return quiet.read(0, sizeInBytes, maxOf(sizeInBytes, 0), frameBytes, readMode) { _, to ->
            val value = if (audioFormat == AudioFormat.ENCODING_PCM_8BIT) 0x80.toByte() else 0
            for (i in 0 until minOf(to, audioBuffer.capacity())) audioBuffer.put(i, value)
        }.coerceAtMost(audioBuffer.capacity())
    }

    override fun read(audioBuffer: ByteBuffer, sizeInBytes: Int): Int = read(audioBuffer, sizeInBytes, READ_BLOCKING)

    override fun setNotificationMarkerPosition(markerInFrames: Int): Int =
        if (silence != null) SUCCESS else super.setNotificationMarkerPosition(markerInFrames)

    override fun setPositionNotificationPeriod(periodInFrames: Int): Int =
        if (silence != null) SUCCESS else super.setPositionNotificationPeriod(periodInFrames)

    private val frameBytes: Int
        get() = channelCount * when (audioFormat) {
            AudioFormat.ENCODING_PCM_8BIT -> 1
            AudioFormat.ENCODING_PCM_FLOAT -> 4
            else -> 2
        }

    /** A recorder with nothing to hear: its states, and a clock that says how much it has by now. */
    private class Silence(private val rate: Int) {
        @Volatile
        var state = STATE_INITIALIZED
            private set

        @Volatile
        var recordingState = RECORDSTATE_STOPPED
            private set

        private var started = 0L
        private var taken = 0L

        @Synchronized
        fun start() {
            check(state == STATE_INITIALIZED) { "startRecording() called on an uninitialized AudioRecord." }
            if (recordingState == RECORDSTATE_STOPPED) {
                started = SystemClock.elapsedRealtimeNanos()
                taken = 0
                recordingState = RECORDSTATE_RECORDING
            }
        }

        @Synchronized
        fun stop() {
            check(state == STATE_INITIALIZED) { "stop() called on an uninitialized AudioRecord." }
            recordingState = RECORDSTATE_STOPPED
        }

        @Synchronized
        fun release() {
            recordingState = RECORDSTATE_STOPPED
            state = STATE_UNINITIALIZED
        }

        /** Fills `size` values of `unit` to a frame once a microphone would have them; the platform's answers. */
        inline fun read(offset: Int, size: Int, length: Int, unit: Int, mode: Int, fill: (Int, Int) -> Unit): Int {
            if (state != STATE_INITIALIZED) return ERROR_INVALID_OPERATION
            if (offset < 0 || size < 0 || offset > length - size) return ERROR_BAD_VALUE
            val count = take(size / unit, mode == READ_BLOCKING) * unit
            fill(offset, offset + count)
            return count
        }

        fun take(frames: Int, wait: Boolean): Int {
            // A second read of the same recorder waits its turn on the clock, not on the lock.
            val (from, due) = synchronized(this) {
                if (recordingState != RECORDSTATE_RECORDING) return 0
                val there = (SystemClock.elapsedRealtimeNanos() - started) * rate / 1_000_000_000L - taken
                val count = if (wait) frames else minOf(frames.toLong(), there).toInt()
                taken += count
                if (!wait) return count
                started to started + taken * 1_000_000_000L / rate
            }
            while (recordingState == RECORDSTATE_RECORDING && started == from) {
                val left = (due - SystemClock.elapsedRealtimeNanos() + 999_999L) / 1_000_000L
                if (left <= 0) return frames
                // Like the platform's read, this does not end for an interrupt.
                SystemClock.sleep(minOf(left, 20L))
            }
            return 0
        }
    }

    private companion object {
        /** Whether a phone would give this archive silence: made before API 23, asks for the microphone, was told no. */
        fun refusedToOldArchive(): Boolean =
            GuestAlarms.targetSdk in 1 until Build.VERSION_CODES.M &&
                Manifest.permission.RECORD_AUDIO in GuestAlarms.requestedPermissions &&
                GuestPendingIntents.host?.checkSelfPermission(Manifest.permission.RECORD_AUDIO) ==
                PackageManager.PERMISSION_DENIED
    }
}
