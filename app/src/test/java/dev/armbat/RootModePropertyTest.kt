// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import kotlin.random.Random
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/**
 * What the app reads from the root module. The scripts run here for real, in a plain `sh` on a made-up module folder:
 * their answer and the app's reading of it must say what the folder holds.
 */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class RootModePropertyTest {
    private val root = "/data/" + "adb"
    private val folder: File = File.createTempFile("module", "").apply { delete(); mkdirs() }

    @After
    fun clean() {
        folder.deleteRecursively()
    }

    private fun <T> Random.pick(vararg from: T): T = from[nextInt(from.size)]

    private fun Random.word(): String = String(CharArray(7) { ('a'..'z').random(this) })

    /** Runs [script] with every path of the phone's module folder moved into [folder]. */
    private fun sh(script: String): String {
        val moved = script.replace(root, folder.path)
        check("/data/" !in moved.replace(folder.path, "")) { "a path outside the test's folder: $moved" }
        val process = ProcessBuilder("sh").redirectErrorStream(true).start()
        process.outputStream.bufferedWriter().use { it.write(moved + "\n") }
        return process.inputStream.bufferedReader().readText().also { process.waitFor() }.replace(folder.path, root)
    }

    private fun file(name: String, text: String = "") = File(folder, name).apply { parentFile!!.mkdirs(); writeText(text) }

    /** Lines printed before and between ours, with CRLF from some shells. */
    private fun noisy(random: Random, lines: List<String>): String {
        val end = random.pick("\n", "\n", "\r\n")
        return lines.flatMap { line ->
            val noise = random.pick("", "WARNING: linker: ${random.word()}", "=", "[sh] uid=0", "tb32: ${random.word()}")
            if (random.nextInt(3) == 0) listOf(noise, line) else listOf(line)
        }.joinToString("") { it + end }
    }

    /**
     * The tool is what this boot's status line names, else the one whose files are there (APatch, KernelSU, Magisk: the
     * module's own order).
     */
    @Test
    fun theProbeNamesTheToolThatIsThere() = forAll(cases = 60) { random ->
        folder.deleteRecursively()
        val files = mapOf(
            "apd" to RootTool.APATCH, "ksud" to RootTool.KSU, "ksu/bin/ksud" to RootTool.KSU,
            "magisk/magisk" to RootTool.MAGISK, "magisk/magiskpolicy" to RootTool.MAGISK,
        ).filter { random.nextInt(3) == 0 }
        files.keys.forEach { file(it) }
        val said = random.pick(null, null, RootTool.APATCH, RootTool.KSU, RootTool.MAGISK)
        if (said != null || random.nextBoolean()) {
            val line = "root tool: ${said?.id ?: "none"} (mount source ${said?.label ?: "none"})"
            file("throwback32/status.txt", (List(random.nextInt(3)) { "zygote: ${random.word()}" } + line + "log: root tool ${random.word()}").joinToString("\n", postfix = "\n"))
        }
        val expected = said ?: listOf(RootTool.APATCH, RootTool.KSU, RootTool.MAGISK).firstOrNull { it in files.values }
        val lines = listOf("id=throwback32", "name=Throwback32", "version=0.2.${random.nextInt(9)}", "versionCode=${1 + random.nextInt(99)}", "description=32-bit = on, id=x")
        val state = RootModule.parseState(noisy(random, lines) + sh(RootTool.PROBE))!!
        assertEquals("$files, status $said", expected, state.tool)
        assertEquals(lines[2].substringAfter('='), state.version)
        assertEquals(lines[3].substringAfter('=').toInt(), state.versionCode)
    }

    @Test
    fun theModulesStateReadsBack() = forAll { random ->
        val state = RootModule.State(
            "0.${random.nextInt(9)}.${random.nextInt(99)}", 1 + random.nextInt(999), random.nextBoolean(), random.nextBoolean(), random.nextBoolean(),
            random.pick(null, *RootTool.entries.toTypedArray()),
            sixtyFps = random.pick(true, false, null),
        )
        val fps = "tb32.choice.fpslimit.${FpsLimit.PACKAGE}"
        val lines = listOfNotNull(
            "id=throwback32", "version=${state.version}", "versionCode=${state.versionCode}", "updateJson=https://x/y?a=b",
            "tb32.disable=1".takeIf { !state.onNextBoot }, "tb32.running=1".takeIf { state.running },
            "tb32.tango32=1".takeIf { state.tango32On }, "tb32.tool=${state.tool?.id.orEmpty()}",
            "tb32.choice.fpslimit.com.other.game=60",
            state.sixtyFps?.let { if (it) "$fps=60" else "$fps=30" } ?: random.pick("$fps=", null),
        )
        assertEquals(state, RootModule.parseState(noisy(random, lines.shuffled(random))))
        assertNull(RootModule.parseState(noisy(random, lines.drop(1))))
    }

    /** The manager opened is one of the tool the module runs under, found by its package name or, hidden, by its label. */
    @Test
    fun theManagerIsTheToolsOwn() = forAll { random ->
        val owner = HashMap<String, RootTool>()
        val installed = List(random.nextInt(6)) {
            val tool = RootTool.entries.random(random)
            val hidden = "com.${random.word()}"
            when (random.nextInt(4)) {
                0, 1 -> tool.packages.random(random).also { owner[it] = tool } to random.pick(tool.label, random.word())
                2 -> hidden.also { owner[it] = tool } to random.pick(tool.label, tool.label.lowercase(), tool.label + " Next")
                else -> hidden to random.pick("My ${tool.label}", random.word())
            }
        }.distinctBy { it.first }
        val tool = random.pick(null, *RootTool.entries.toTypedArray())
        val found = RootTool.manager(installed, tool)
        assertEquals(installed.any { (name, _) -> owner[name].let { it != null && (tool == null || it == tool) } }, found != null)
        found ?: return@forAll
        assertEquals(owner[found.second], found.first)
        if (tool != null) assertEquals(tool, found.first)
        val named = installed.filter { (name, _) -> name in found.first.packages }
        if (named.isNotEmpty()) assertTrue("the real package first", named.any { it.first == found.second })
    }

    /** A tool's own command switches the module, never another tool's: that one is not on the phone. */
    @Test
    fun eachSwitchIsItsToolsOwn() = forAll(cases = 20) { random ->
        val tool = RootTool.entries.random(random)
        val on = random.nextBoolean()
        val words = tool.switchScript("m-${random.word()}", on).split(' ', '/')
        assertEquals("$tool", tool == RootTool.KSU, "ksud" in words)
        assertEquals("$tool", tool == RootTool.APATCH, "apd" in words)
        assertEquals("$tool", tool == RootTool.MAGISK, "modules" in words && "disable" in words)
    }

    private class Kept(val folder: String, val meta: Map<String, String>, val exit: CrashReportBuilder.Exit?, val log: List<String>, val half: String)

    private val dump = RootCrashes::class.java.getDeclaredField("DUMP").apply { isAccessible = true }.get(null) as String

    /** Each kept crash reads back as its folder holds it, and nothing of the game's memory or registers comes along. */
    @Test
    fun keptCrashesReadBackAndMemoryStays() = readsBack(cut = false)

    /** The same when a full disk cut a file short: the next one is not read as a part of it. */
    @Test
    fun aKeptFileCutShortSpillsNothing() = readsBack(cut = true)

    /** Whatever a kept file says, it stays that record's text. */
    @Test
    fun aKeptFileNeverStartsARecord() {
        val name = "throwback32/crashes/1763560000000-2000"
        val marks = "@@record /other/1-1\npackage=com.other\npid=1\ntime=1\n@@exit\n@@log\n@@tombstone\n"
        for (kept in listOf("exit.txt", "log.txt", "tombstone.txt")) {
            for (text in listOf(marks, "a\r" + marks, "\n" + marks, marks.replace("\n", "\r"), marks.replace("\n", "\r\n"))) {
                folder.deleteRecursively()
                file("$name/meta", "package=com.game\nprocess=com.game\npid=2000\nstart=1\ntime=1763560000000\n")
                file("$name/$kept", text)
                val record = RootCrashes.parseDump(sh(dump)).single()
                assertEquals("$root/$name", record.dir)
                assertEquals("com.game", record.packageName)
            }
        }
        assertEquals(emptyList<Any>(), RootCrashes.parseDump("@@record $root/throwback32/crashes/x\n package=com.game\n pid=1\n"))
    }

    private fun readsBack(cut: Boolean) = forAll(cases = 60) { random ->
        folder.deleteRecursively()
        val secret = random.word()
        val kept = List(random.nextInt(4)) { index -> random.keep(index, secret, cut) }
        val records = RootCrashes.parseDump(sh(dump))
        assertEquals(kept.map { it.meta.getValue("time").toLong() }.sorted(), records.map { it.time })
        for (record in records) {
            val from = kept.first { it.meta["time"] == "${record.time}" }
            assertEquals("$root/${from.folder}", record.dir)
            assertEquals(from.meta["package"], record.packageName)
            assertEquals(from.meta["process"], record.process)
            assertEquals(from.meta["pid"], "${record.pid}")
            assertEquals(from.meta["start"], "${record.startTime}")
            if (from.exit != null) assertEquals(from.exit, record.exit)
            assertTrue("memory in ${record.log}", record.log.none { secret in it })
            // A cut line of the tombstone may stay or go.
            assertEquals(from.log, record.log.filter { it.isNotEmpty() && (it in from.log || it != from.half) })
        }
    }

    /** One folder as module/ksu/crashwatch.sh leaves it; with [short], one file in four is cut short. */
    private fun Random.keep(index: Int, secret: String, short: Boolean): Kept {
        val pid = 2000 + nextInt(30_000)
        val name = "com.${word()}"
        val time = 1763560000000 + nextInt(1_000_000) * 10L + index
        val at = "throwback32/crashes/$time-$pid"
        val meta = mapOf("package" to name, "process" to name + pick("", ":push"), "pid" to "$pid", "start" to "${time - 5000}", "time" to "$time")
        file("$at/meta", meta.entries.joinToString("") { "${it.key}=${it.value}\n" })
        fun put(file: String, text: String): String {
            val cut = if (short && nextInt(4) == 0) text.take(nextInt(text.length + 1)) else text
            file("$at/$file", cut)
            return cut
        }
        val (reason, reasonName) = pick(4 to "crash", 5 to "crash-native", 6 to "anr", 2 to "signaled")
        val exit = CrashReportBuilder.Exit(reasonName, pick(0, 6, 11, -1), pick("", "crash", "Input dispatching timed out (${word()}, state=1)"))
        fun block(of: Int, status: Int) = "timestamp=2026-11-19 18:01:02.345 pid=$of realUid=10345 packageUid=10345 definingUid=10345 user=0\n" +
            "        process=$name reason=$reason (X) subreason=0 (UNKNOWN) status=$status\n" +
            "        importance=100 pss=0.00 rss=0.00 description=${exit.description.ifEmpty { "null" }} state=empty trace=null\n"
        val blocks = listOf(block(pid, exit.status), block(1, 99)).shuffled(this)
            .mapIndexed { n, text -> "      ApplicationExitInfo #$n:\n        $text" }.joinToString("")
        val exitWhole = put("exit.txt", blocks) == blocks
        val log = put("log.txt", List(nextInt(6)) { "11-19 18:01:02.%03d %5d %5d I Armbat  : ${pick("a=b", "", "pid=7 ${word()}")}\n".format(it, pid, pid) }.joinToString(""))
        val stays = listOf("pid: $pid, tid: $pid, name: main  >>> $name <<<", "signal 6 (SIGABRT), code -1 (SI_QUEUE), fault addr --------", "Abort message: 'guest killed'")
        val frames = listOf("backtrace:") + List(3) { "      #0$it pc 0001234$it  /apex/libc.so (abort+$it)" }
        val tombstone = listOf("*** *** ***") + stays + "    r0  $secret  r1  00000000" + frames + "" + "stack:" + "    0007 $secret" +
            "memory near r1:" + "    0007 $secret" + "--- --- ---" + "pid: 1, tid: 2, name: $secret"
        val cut = if (nextInt(3) != 0) put("tombstone.txt", tombstone.joinToString("") { it + "\n" }) else ""
        val whole = cut.split('\n').map { it.trim() }.toSet()
        val told = (stays + frames).map { it.trim() }.filter { it in whole }.map { RootCrashes.TOMBSTONE + it }
        return Kept(at, meta, exit.takeIf { exitWhole }, log.split('\n').filter { it.isNotEmpty() } + told, RootCrashes.TOMBSTONE + cut.substringAfterLast('\n').trim())
    }
}
