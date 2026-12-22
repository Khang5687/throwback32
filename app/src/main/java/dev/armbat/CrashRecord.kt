// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

/**
 * What a game's process wrote about its own native crash in its last moments:
 * the file CrashWatch names and the runtime fills from its signal handler
 * (runtime/include/armbat/crash_handler.h has the format). It exists only when
 * the process died of a crash; a signal the game's own handler recovers from
 * leaves none. It can be cut short, when the crash took the writer down too:
 * [parse] takes what is there.
 */
data class CrashRecord(
    val pid: Int,
    /** Wall-clock time of the crash, epoch milliseconds; 0 when it was cut off. */
    val time: Long,
    val thread: String,
    /** True when Throwback32's own code, a phone library or translated code crashed, not a guest instruction. */
    val host: Boolean,
    /** The signal that ended the process. */
    val signal: Int,
    val fault: Fault?,
    /** The fault is the guard below the thread's stack. */
    val stackOverflow: Boolean,
    /** For a [host] crash, where: `libarmbat_jni.so+0x1c0`, or an address outside it. */
    val hostPc: String,
    /** r0-r15 and, when known, cpsr: eight hex digits each. */
    val registers: List<String>,
    /** `libgame.so+0x30e0`, or an address outside every library; the innermost first. */
    val frames: List<String>,
    /** The newest log lines, as the log file has them. */
    val log: List<String>,
) {
    /** The guest instruction that raised the signal: which one, its si_code and address. */
    data class Fault(val signal: Int, val code: Int, val address: String)

    /**
     * The signal that says what went wrong: the fault's, also when the game's
     * own crash handler ended the process with abort().
     */
    val cause: Int get() = fault?.signal ?: signal

    /** The lines a report puts above the frames, the way a tombstone starts. */
    fun summary(): List<String> = buildList {
        add(
            buildString {
                append("signal ").append(cause)
                SIGNALS[cause]?.let { append(" (").append(it).append(')') }
                if (fault != null) append(", code ").append(fault.code).append(", fault address ").append(fault.address)
                if (stackOverflow) append(" (stack overflow)")
                if (thread.isNotEmpty()) append(", thread ").append(thread)
                if (cause != signal) append(", ended by signal ").append(signal).append(" from the game's own handler")
            },
        )
        if (host) add("not a guest instruction: host pc $hostPc")
        REGISTERS.zip(registers).chunked(4).forEach { row -> add(row.joinToString(" ") { (name, value) -> "$name $value" }) }
    }

    companion object {
        private const val HEADER = "throwback32-crash 1"

        private val REGISTERS =
            listOf("r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc", "cpsr")

        private val SIGNALS = mapOf(
            4 to "SIGILL", 5 to "SIGTRAP", 6 to "SIGABRT", 7 to "SIGBUS", 8 to "SIGFPE", 11 to "SIGSEGV",
            16 to "SIGSTKFLT", 31 to "SIGSYS",
        )

        /** The record in [text], or null when it does not say which signal ended which process. */
        fun parse(text: String): CrashRecord? {
            val lines = text.split('\n')
            if (lines.first() != HEADER) {
                return null
            }
            val log = lines.indexOf("log").let {
                // Cut before the log: the last line may be half of one ("signal 1" of 11).
                if (it < 0) lines.size - 1 else it
            }
            val head = lines.subList(0, log)
            fun value(key: String) = head.firstOrNull { it.startsWith("$key ") }?.substring(key.length + 1)
            val fault = value("fault")?.split(' ')?.takeIf { it.size == 3 }
            return CrashRecord(
                pid = value("pid")?.toIntOrNull() ?: return null,
                time = value("time")?.toLongOrNull() ?: 0,
                thread = value("thread").orEmpty(),
                host = value("kind") == "host",
                signal = value("signal")?.toIntOrNull() ?: return null,
                fault = fault?.let { (signal, code, address) ->
                    Fault(signal.toIntOrNull() ?: return@let null, code.toIntOrNull() ?: return@let null, address)
                },
                stackOverflow = "stack-overflow" in head,
                hostPc = value("host")?.substringBefore(' ').orEmpty(),
                registers = value("regs")?.split(' ').orEmpty(),
                frames = head.filter { it.startsWith("frame ") }.map { it.removePrefix("frame ") },
                log = lines.drop(log + 1).dropLastWhile { it.isEmpty() || it == "end" },
            )
        }
    }
}
