// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import java.io.FilterInputStream
import java.io.IOException
import java.util.concurrent.CancellationException
import java.util.zip.CRC32
import java.util.zip.ZipFile
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config

/** An import adds the whole game that was picked, or leaves the library as it was. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class GameImportPropertyTest {

    /**
     * One game, packed in any of the shapes it comes in, between files that
     * are not for this phone: every byte of it lands under the names the
     * platform uses, its old version goes, its old obbs and other games stay.
     */
    @Test
    fun aGameLandsWholeInAnyShape() = forAll(cases = 120) { random ->
        World().use { world ->
            val other = random.game("com.example.other", 1)
            val old = random.game(GAME, 1)
            if (random.nextBoolean()) world.added(other.loose(random))
            val update = random.nextBoolean()
            if (update) world.added(old.loose(random))
            val before = world.files()

            val new = random.game(GAME, 3)
            val picks = if (random.nextInt(3) == 0) new.loose(random) else listOf(new.archive(random))
            world.added(picks)

            val kept = before.filterKeys { !it.startsWith("$GAME-") }
            assertEquals(kept + new.files(), world.files(GAME))
        }
    }

    /**
     * Any heap of parts: what is installed runs here (32-bit code when there
     * is any, a base of one version, the splits it says it needs) and leaves out no part offered
     * for this phone; what is refused holds no such game.
     */
    @Test
    fun whatIsInstalledRunsHere() {
        val outcomes = HashMap<String, Int>()
        forAll(cases = 300) { random ->
            World().use { world ->
                val parts = List(random.nextInt(1, 6)) { random.part() }
                val entries = parts.mapIndexed { index, part -> Packed("$index/${"x".repeat(random.nextInt(3))}.apk", part.bytes) }
                val picks = if (random.nextBoolean()) entries.map { it.picked() } else listOf(Packed("game.apks", packed(entries)).picked())
                val result = world.run(picks).single()

                fun runs(base: Part): Boolean {
                    val offered = parts.filter { it.split != null && it.code == base.code }
                    val abis = (offered + base).flatMap { it.abis }
                    return base.split == null && base.minSdk <= SDK &&
                        (abis.isEmpty() || abis.any { it in ARM32 }) &&
                        (!base.needsSplits || offered.any { it.split !in FOREIGN })
                }
                if (result is ImportResult.Added) {
                    val stamps = world.files().values
                    val installed = parts.filter { it.stamp in stamps }
                    val base = installed.first { it.split == null }
                    assertTrue("cannot run: $base of $parts", runs(base))
                    assertEquals(
                        "of $parts",
                        parts.filter { it.code == base.code && it.split != null && it.split !in FOREIGN }.map { it.split }.toSet(),
                        world.files(GAME).keys.mapNotNull { SPLIT_PATH.matchEntire(it)?.groupValues?.get(1) }.toSet(),
                    )
                } else {
                    result as ImportResult.Refused
                    assertFalse("${result.problem}: $parts", parts.any(::runs))
                    val said = when (val problem = result.problem) {
                        ImportProblem.Incomplete -> parts.none { it.split == null } || parts.any { it.needsSplits }
                        ImportProblem.Only64Bit -> parts.any { "arm64-v8a" in it.abis }
                        is ImportProblem.OtherProcessor -> parts.any { "x86" in it.abis }
                        is ImportProblem.NewerAndroid -> parts.any { it.minSdk == problem.sdk }
                        else -> false
                    }
                    assertTrue("${result.problem}: $parts", said)
                    assertEquals(emptyMap<String, String>(), world.files())
                }
                val kind = (result as? ImportResult.Refused)?.problem?.javaClass?.simpleName ?: "Added"
                outcomes[kind] = (outcomes[kind] ?: 0) + 1
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) {
            assertEquals("$outcomes", 5, outcomes.count { it.value >= 5 })
        }
    }

    /**
     * An import that is cancelled, cannot read, cannot move or is killed, at
     * any step: each game is wholly the old one or wholly the new one, as its
     * result says, and a base never shows without its splits.
     */
    @Test
    fun anImportThatStopsAnywhereLeavesNoHalf() = forAll(cases = 120) { random ->
        World().use { world ->
            val names = listOf(GAME, "com.example.other").take(random.nextInt(1, 3))
            for (name in names) {
                if (random.nextInt(4) > 0) world.added(random.game(name, 1).loose(random))
            }
            val stop = random.nextInt(5)
            var bytes = 0L
            var limit = Long.MAX_VALUE
            val picks = names.flatMap { name ->
                val game = random.game(name, 2)
                if (random.nextBoolean()) game.loose(random) else listOf(game.archive(random))
            }.map { pick ->
                if (stop != 4) {
                    pick
                } else {
                    pick.streaming { count ->
                        bytes += count
                        if (bytes > limit) throw IOException("the provider went away")
                    }
                }
            }
            val before = world.files()
            world.keep()

            // Once without trouble, to know the end and how many steps there are.
            var checks = 0
            var moves = 0
            fun counted(from: File, to: File): Boolean = from.renameTo(to).also {
                moves++
                world.assertBasesHaveSplits()
            }
            assertTrue(world.run(picks, { checks++ }, ::counted).all { it is ImportResult.Added })
            val after = world.files()
            world.restore()
            assertEquals(before, world.files())

            val at = random.nextInt(if (stop == 0) checks else moves)
            if (stop == 4) limit = random.nextLong(bytes)
            bytes = 0
            var checked = 0
            var made = 0
            val rename = { from: File, to: File ->
                val step = made++
                when {
                    stop == 1 && step >= at -> throw Killed()
                    stop == 2 && step == at -> false
                    stop == 3 && step >= at -> false
                    else -> from.renameTo(to)
                }
            }
            val results = try {
                world.run(picks, { if (stop == 0 && checked++ == at) throw CancellationException() }, rename)
            } catch (_: CancellationException) {
                null
            } catch (_: Killed) {
                null
            }
            val journal = File(world.root, "${GameImport.STAGING}/journal")
            if (stop == 1 && journal.isFile && random.nextBoolean()) {
                // Killed inside the write of the last line, so before its rename.
                val text = journal.readText()
                val line = text.trimEnd().length - text.trimEnd().lastIndexOf('\n') - 1
                journal.writeText(text.dropLast(random.nextInt(2, line + 2)))
            }
            if (stop == 1 || stop == 3) assertTrue(GameImport.clean(world.root))

            assertFalse("staging is left", File(world.root, GameImport.STAGING).exists())
            val now = world.files()
            for (name in names) {
                val (was, will, has) = listOf(before, after, now).map { files -> files.filterKeys { name in it } }
                val result = results?.singleOrNull { it is ImportResult.Added && it.app.packageName == name }
                val expected = if (results == null) listOf(was, will) else if (result != null) listOf(will) else listOf(was)
                assertTrue("stop $stop at $at: $has\nwas  $was\nwill $will", has in expected)
            }
            assertEquals(before.keys + after.keys, before.keys + after.keys + now.keys)
        }
    }

    /** Hostile names, texts and damaged archives: a plain answer, and nothing but whole files of the archive, below the game's own names. */
    @Test
    fun aHostileArchiveStaysInItsPlace() {
        var refused = 0
        forAll(cases = 300) { random ->
            World().use { world ->
                val outside = File(world.root.parentFile, "evil.obb").apply { writeText("the user's own") }
                if (random.nextBoolean()) world.added(random.game(GAME, 1).loose(random))
                val before = world.files()
                val game = random.game(GAME, 2)
                val entries = ArrayList(game.entries(random))
                val damage = random.nextInt(4)
                if (damage == 0) {
                    entries += Packed(random.hostilePath(), OBB)
                } else if (damage == 1) {
                    val bad = Part(random.hostilePackage(), 2, split = if (random.nextBoolean()) random.hostilePackage() else null)
                    entries += Packed("extra.apk", bad.bytes)
                } else if (damage == 2) {
                    val target = random.hostilePath().replace("\\", "\\\\").replace("\u0000", "\\u0000")
                    entries.removeAll { it.name.endsWith("manifest.json") }
                    entries += Packed("data/a.bin", OBB)
                    entries += Packed("manifest.json", """{"expansions":[{"file":"data/a.bin","install_path":"$target"}]}""".toByteArray())
                }
                var archive = packed(entries.shuffled(random))
                if (damage == 3) archive = random.damaged(archive)

                val results = world.run(listOf(Packed("game.xapk", archive).picked()))
                val now = world.files()
                assertEquals("the user's own", outside.readText())
                assertEquals(setOf("evil.obb", "library"), world.root.parentFile!!.list()!!.toSet())
                if (results.all { it is ImportResult.Refused }) {
                    refused++
                    assertEquals("$results", before, now)
                }
                val packed = entries.mapTo(HashSet()) { stamp(it.content) }
                val games = results.mapNotNull { (it as? ImportResult.Added)?.app?.packageName ?: (it as? ImportResult.Expansions)?.packageName }
                for ((path, content) in now) {
                    if (before[path] == content) continue
                    assertTrue("$path is not of the archive", content in packed)
                    assertTrue("$path is in nobody's place", games.any { path.startsWith("$it-") || path.startsWith("Android/obb/$it/") })
                }
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("$refused refused", refused in 60..270)
    }

    /** 64 MB stay free at every moment of an import that is made, and one is refused only when they would not. */
    @Test
    fun anImportNeverFillsTheDisk() {
        var noRoom = 0
        forAll(cases = 100) { random ->
            World().use { world ->
                if (random.nextBoolean()) world.added(random.game(GAME, 1).loose(random, streams = false))
                val game = random.game(GAME, 2)
                val picks = if (random.nextBoolean()) game.loose(random, streams = false) else listOf(game.archive(random, streams = false))
                val before = world.files()
                val most = picks.sumOf { pick -> pick.open().use { it.size } } * 2
                val disk = world.used() + GameImport.RESERVE + random.nextLong(most)
                world.free = { disk - world.used() }
                val result = world.run(picks, progress = { assertTrue("${world.free()} free", world.free() >= GameImport.RESERVE) }).single()
                if (result is ImportResult.Added) return@use
                noRoom++
                val problem = (result as ImportResult.Refused).problem as ImportProblem.NoRoom
                assertTrue("$problem", problem.free < problem.needed && problem.needed <= GameImport.RESERVE + most)
                assertEquals(before, world.files())
            }
        }
        if (System.getenv("TB32_PROP_SEEDS") == null) assertTrue("$noRoom without room", noRoom in 15..85)
    }

    /** Sizes a table only claims, up to a sum past the largest number, are answered before a byte is written. */
    @Test
    fun aClaimedSizeThatCannotFitIsSaidFirst() = forAll(cases = 100) { random ->
        World().use { world ->
            val largest = Long.MAX_VALUE
            val claims = when (random.nextInt(4)) {
                0 -> listOf(largest - random.nextLong(2 * GameImport.RESERVE))
                1 -> List(random.nextInt(2, 6)) { largest / 2 + random.nextLong(largest / 2) }
                2 -> listOf(random.nextLong(1L shl 40, largest))
                else -> listOf(random.nextLong(Long.MIN_VALUE, 0))
            }
            val entries = listOf(Packed("game.apk", Part(GAME, 1, abis = ARM32.take(1)).bytes)) +
                claims.mapIndexed { index, claim -> Packed("main.${index + 1}.$GAME.obb", OBB, claim = claim) }
            world.free = { 1L shl 40 }
            var written = false
            val result = world.run(listOf(Packed("game.xapk", packed(entries.shuffled(random))).picked()), progress = { written = true })

            val problem = (result.single() as ImportResult.Refused).problem
            assertFalse("written for $claims", written)
            if (claims.any { it < 0 }) {
                assertEquals(ImportProblem.Unreadable, problem)
            } else {
                assertTrue("$problem for $claims", problem is ImportProblem.NoRoom && problem.needed >= claims.max())
            }
        }
    }

    /**
     * The same version again: kept as it is for a user, replaced for a test
     * build when any byte of any part changed.
     */
    @Test
    fun aRebuiltGameReplacesOnlyWhenAsked() = forAll(cases = 80) { random ->
        World().use { world ->
            val old = random.game(GAME, 1)
            world.added(old.loose(random))
            val before = world.files()
            val change = random.nextInt(-1, old.splits.size + 1)
            val new = Game(
                if (change == 0) old.base.rebuilt() else old.base,
                old.splits.mapIndexed { index, split -> if (index + 1 == change) split.rebuilt() else split },
                emptyMap(),
            )
            val asked = random.nextBoolean()
            val result = world.run(new.loose(random), replaceChanged = asked).single()
            if (asked && change >= 0) {
                assertTrue("$result", result is ImportResult.Added && result.replaced)
                assertEquals(before.filterKeys { !it.startsWith("$GAME-") } + new.files(), world.files(GAME))
            } else {
                assertTrue("$result", result is ImportResult.Duplicate)
                assertEquals(before, world.files())
            }
        }
    }

    /** A loose obb goes to the game its name says; one that names none goes to the one game picked with it, and nowhere else. */
    @Test
    fun everyExpansionFileGoesToItsOwnGame() = forAll(cases = 200) { random ->
        World().use { world ->
            val games = listOf(GAME, "com.example.other", "org.third.g").shuffled(random)
            val picked = games.take(random.nextInt(3))
            val named = List(random.nextInt(3)) { "${listOf("main", "patch").random(random)}.${it + 1}.${games.random(random)}.obb" }
            val unnamed = listOf("data.obb", "main.3.data.obb", "patch.obb").shuffled(random).take(random.nextInt(3))
            val files = picked.map { Packed("$it.apk", Part(it, 1).bytes) } +
                (named + unnamed).map { Packed(it, it.toByteArray()) }
            if (files.isEmpty()) return@use
            val results = world.run(files.shuffled(random).map { it.picked() })

            val placed = world.files().keys.filter { it.startsWith("Android/obb/") }.toSet()
            if (unnamed.isNotEmpty() && picked.size != 1) {
                assertEquals(ImportProblem.UnnamedExpansion, (results.single() as ImportResult.Refused).problem)
                assertEquals(emptySet<String>(), world.files().keys)
            } else {
                val expected = named.map { "Android/obb/${it.split('.', limit = 3)[2].removeSuffix(".obb")}/$it" } +
                    unnamed.map { "Android/obb/${picked.single()}/$it" }
                assertEquals("$results", expected.toSet(), placed)
            }
        }
    }

    // ---- Made-up games --------------------------------------------------

    /** One APK. */
    private class Part(
        val game: String,
        val code: Int,
        val split: String? = null,
        val abis: List<String> = emptyList(),
        val minSdk: Int = 21,
        val needsSplits: Boolean = false,
        val version: String? = "$code.0",
        val salt: Int = 0,
    ) {
        val bytes: ByteArray by lazy {
            val top = arrayListOf(Attr("package", game), android("versionCode", code))
            split?.let { top += Attr("split", it) } ?: top.add(android("versionName", version ?: Reference(0x7f0a0001)))
            if (needsSplits) top += android("isSplitRequired", true)
            val sdk = Tag("uses-sdk", listOf(android("minSdkVersion", minSdk)))
            packed(
                listOf(
                    Packed(ApkManifest.FILE, compiled(Tag("manifest", top, listOf(sdk, Tag("application")))), deflated = true),
                    Packed("assets/data", Random(salt + 31 * code + split.hashCode()).bytes(300)),
                ) + abis.map { Packed("lib/$it/libgame.so", ByteArray(40)) },
            )
        }
        val stamp: String by lazy { stamp(bytes) }

        fun rebuilt() = Part(game, code, split, abis, minSdk, needsSplits, version, salt + 1)

        override fun toString() = "[$code ${split ?: "base"} $abis min$minSdk${if (needsSplits) " needs" else ""} #$salt]"
    }

    /** What a player has on the phone in the end. */
    private inner class Game(val base: Part, val splits: List<Part>, val obbs: Map<String, ByteArray>) {

        /** Its files as [World.files] names them. */
        fun files(): Map<String, String> =
            mapOf("$GAME-.apk" to base.stamp) +
                splits.associate { "$GAME-.splits/${it.split}.apk" to it.stamp } +
                obbs.entries.associate { (path, content) -> "Android/obb/${base.game}/$path" to stamp(content) }

        /** Picked one by one, as a browser may have named them, with a split for another processor in between. */
        fun loose(random: Random, streams: Boolean = true): List<PickedFile> {
            val parts = splits + base + random.foreign(this)
            val files = parts.mapIndexed { index, part -> Packed("download ($index)" + listOf("", ".apk").random(random), part.bytes) } +
                obbs.map { (path, content) ->
                    Packed(if (random.nextBoolean()) path else path.removeSuffix(".obb") + " (1).obb", content)
                }
            return files.shuffled(random).map { it.picked(streams && random.nextInt(4) == 0) }
        }

        fun archive(random: Random, streams: Boolean = true): PickedFile {
            var entries = entries(random)
            if (random.nextInt(8) == 0) {
                entries = entries.map { Packed(it.name.replace('/', '\\'), it.content, it.deflated, it.wide) }
            }
            val name = listOf("game.apks", "game.xapk", "game.apkm", "game.zip", "download").random(random)
            return Packed(name, packed(entries, end64 = random.nextInt(4) == 0)).picked(streams && random.nextInt(6) == 0)
        }

        /** Its parts under one packer's names, with other versions, other processors and ready-made builds beside them. */
        fun entries(random: Random): List<Packed> {
            val top = if (random.nextInt(3) == 0) "Game v1/" else ""
            fun place(part: Part) = when {
                part.split == null -> top + listOf("base.apk", "splits/base-master.apk", "${part.game}.apk").random(random)
                random.nextBoolean() -> "${top}split_${part.split}.apk"
                else -> "${top}splits/base-${part.split.removePrefix("config.")}.apk"
            }
            val parts = ArrayList<Pair<String, Part>>()
            (splits + base).mapTo(parts) { place(it) to it }
            if (random.nextBoolean()) {
                // A bundle for several Android versions has each part again, for the newer ones.
                parts += parts.filter { random.nextBoolean() }.map { (path, part) -> path.removeSuffix(".apk") + "_2.apk" to part.rebuilt() }
            }
            random.foreign(this).mapTo(parts) { place(it) to it }
            if (random.nextInt(3) == 0) {
                val older = Part(base.game, base.code - 1, abis = ARM32.take(1))
                parts += "old/base.apk" to older
                parts += "old/split_maps.apk" to Part(base.game, base.code - 1, "maps", salt = 5)
            }
            if (random.nextInt(3) == 0) {
                val newer = random.nextBoolean()
                parts += "new/base.apk" to Part(
                    base.game, base.code + 1, abis = listOf(if (newer) "armeabi-v7a" else "arm64-v8a"), minSdk = if (newer) 99 else 21,
                )
            }
            if (random.nextInt(3) == 0) {
                parts += "standalones/standalone-armeabi_v7a.apk" to Part(base.game, base.code, abis = ARM32.take(1), salt = 7)
                parts += "instant/instant-base-master.apk" to Part(base.game, base.code, abis = ARM32.take(1), salt = 8)
            }
            val installed = ArrayList<String>()
            val expansions = obbs.entries.mapIndexed { index, (path, content) ->
                val target = "Android/obb/${base.game}/$path"
                val name = when (random.nextInt(3)) {
                    0 -> "data/$index.bin".also { installed += """{"file":"$it","install_path":"$target"}""" }
                    1 -> top + path
                    else -> top + target
                }
                Packed(name, content, random.nextBoolean())
            }
            val junk = listOf(
                Packed("${top}readme.txt", byteArrayOf(1)),
                Packed("__MACOSX/${top}base.apk", byteArrayOf(1)),
                Packed("${top}._base.apk", byteArrayOf(1)),
                Packed("${top}Android/obb/org.stranger.g/main.1.org.stranger.g.obb", byteArrayOf(1)),
            ).filter { random.nextInt(3) == 0 }
            val manifest = Packed("manifest.json", """{"xapk_version":1,"expansions":[${installed.joinToString(",")}]}""".toByteArray(), true)
            return (parts.map { (path, part) -> Packed(path, part.bytes, random.nextInt(4) == 0, random.nextInt(8)) } + expansions + junk + manifest)
                .distinctBy { it.name }.shuffled(random)
        }
    }

    private fun Random.game(name: String, code: Int): Game {
        val salt = nextInt(1000)
        val version = listOf("$code.0", "$code.0-beta (3)", "$code/0", null).random(this)
        val abi = ARM32.random(this)
        val where = nextInt(4)
        val splits = ArrayList<Part>()
        if (where > 1) splits += Part(name, code, "config.${abi.replace('-', '_')}", listOf(abi), salt = salt)
        for (split in listOf("config.xhdpi", "config.vi", "maps", "maps.config.armeabi_v7a", "assets_pack-1")) {
            if (nextInt(3) == 0) splits += Part(name, code, split, if ("armeabi" in split) listOf("armeabi-v7a") else emptyList(), salt = salt)
        }
        val base = Part(name, code, null, if (where == 1) listOf(abi, "arm64-v8a") else emptyList(), 21, splits.isNotEmpty(), version, salt)
        // The name carries the version, so another version's file differs in length.
        val obbs = listOf("main.${code / 3 + 1}.$name.obb", "patch.$code.$name.obb").filter { nextInt(3) == 0 }
            .associateWith { bytes(500 * code + nextInt(400)) }
        return Game(base, splits, obbs)
    }

    /** Splits that only hold another processor's libraries; a game without any for ours could not run with them. */
    private fun Random.foreign(game: Game): List<Part> =
        listOf("config.arm64_v8a" to "arm64-v8a", "maps.config.x86_64" to "x86_64", "config.x86" to "x86")
            .filter { nextInt(4) == 0 && (game.splits + game.base).any { it.abis.isNotEmpty() } }
            .map { (split, abi) -> Part(game.base.game, game.base.code, split, listOf(abi), salt = 3) }

    private fun Random.part(): Part {
        val split = listOf(null, null, "config.armeabi_v7a", "config.arm64_v8a", "config.x86", "config.xhdpi", "maps").random(this)
        val abis = when (split) {
            null -> listOf(emptyList(), listOf("armeabi-v7a"), listOf("arm64-v8a"), listOf("x86", "armeabi"), listOf("x86")).random(this)
            "config.armeabi_v7a" -> listOf("armeabi-v7a")
            "config.arm64_v8a" -> listOf("arm64-v8a")
            "config.x86" -> listOf("x86")
            else -> emptyList()
        }
        return Part(GAME, nextInt(1, 3), split, abis, if (nextInt(5) == 0) 99 else 21, split == null && nextInt(3) == 0, salt = nextInt(1000))
    }

    private fun Random.hostilePath(): String = listOf(
        "../evil.obb", "../../evil.obb", "Android/obb/$GAME/../../../../evil.obb", "..\\evil.obb",
        "Android\\obb\\$GAME\\..\\..\\..\\..\\evil.obb", "/evil.obb", "Android/obb/../../../evil.obb",
        "Android/obb/$GAME//evil.obb", "Android/obb/$GAME/./evil.obb", "Android/obb/$GAME/..", "a\u0000b.obb",
        "Android/obb/$GAME/a\u0000b.dat", "Android/obb/$GAME/${"long".repeat(100)}.dat", "Android/obb/$GAME/main.1.$GAME.obb/x",
        "Android/obb/${GameImport.STAGING}/journal", "Android/obb/${"a.".repeat(20_000)}b/x.dat", "main.1.${"a.".repeat(20_000)}b.obb",
        "main.1...obb", "evil/../../evil.obb",
    ).random(this)

    private fun Random.hostilePackage(): String = listOf(
        "../../evil", "..", ".", "a/b", "/evil", "", "evil", "com..evil", "com.evil\n", "com.evil/..", ".incoming-set",
        "a.".repeat(20_000) + "b", "com.${"evil".repeat(80)}", "com.evil\u0000",
    ).random(this)

    // ---- The library ----------------------------------------------------

    private class Killed : Error()

    private inner class World : AutoCloseable {
        private val memory = File("/dev/shm").takeIf { it.isDirectory && it.canWrite() }
        private val folder = File.createTempFile("tb32-import", "", memory).apply { delete(); mkdirs() }
        private val spare = File(folder.path + "-kept")
        val root = File(folder, "library")
        var free: () -> Long = { Long.MAX_VALUE / 2 }

        private val shelf = object : GameImport.Shelf {
            override fun inspect(path: String): ApkInfo? = ZipFile(path).use { zip ->
                val header = zip.getInputStream(zip.getEntry(ApkManifest.FILE)).use { ApkManifest.header(it.readBytes()) }
                    ?: return null
                // The platform resolves a version the manifest names by a resource.
                val version = header.versionName ?: "resource ${header.versionCode}"
                ApkInfo(path, "Game", header.packageName, version, 0, emptyList(), emptyList(), null)
            }

            override fun installed(packageName: String): List<ApkInfo> =
                root.listFiles { file -> file.isFile }.orEmpty().mapNotNull { inspect(it.path) }.filter { it.packageName == packageName }

            override fun expansionFolder(packageName: String) = File(root, "Android/obb/$packageName")

            override fun prepare(packageName: String) {
                expansionFolder(packageName).mkdirs()
            }
        }

        fun run(
            picks: List<PickedFile>,
            check: () -> Unit = {},
            rename: (File, File) -> Boolean = File::renameTo,
            progress: () -> Unit = {},
            replaceChanged: Boolean = false,
        ): List<ImportResult> =
            GameImport(root, SDK, shelf, { free() }, check, { _, _ -> progress() }, rename).run(picks, replaceChanged)

        fun added(picks: List<PickedFile>) {
            val results = run(picks)
            assertNotNull("$results", results.singleOrNull() as? ImportResult.Added)
            assertFalse("staging is left", File(root, GameImport.STAGING).exists())
        }

        /** Every file with its length and CRC; the version in the names of [game]'s files is left out. */
        fun files(game: String? = null): Map<String, String> = root.walk().filter { it.isFile }.associate { file ->
            val path = file.relativeTo(root).path
            val top = path.substringBefore('/')
            val name = if (game != null && top.startsWith("$game-")) {
                "$game-." + top.substringAfterLast('.') + path.removePrefix(top)
            } else {
                path
            }
            name to stamp(file.readBytes())
        }

        fun used(): Long = root.walk().filter { it.isFile }.sumOf { it.length() }

        fun assertBasesHaveSplits() {
            for (base in root.listFiles { file -> file.extension == "apk" }.orEmpty()) {
                val needs = ZipFile(base).use { zip ->
                    ApkManifest.header(zip.getInputStream(zip.getEntry(ApkManifest.FILE)).readBytes())!!.splitsRequired
                }
                assertTrue("${base.name} shows without its splits", !needs || ApkSplits.paths(base.path).isNotEmpty())
            }
        }

        fun keep() {
            spare.deleteRecursively()
            if (root.exists()) root.copyRecursively(spare) else spare.mkdirs()
        }

        fun restore() {
            root.deleteRecursively()
            spare.copyRecursively(root)
        }

        override fun close() {
            folder.deleteRecursively()
            spare.deleteRecursively()
        }
    }

    /** This entry's content as a picked file of that name; [streams] is a cloud drive, which gives no file to read in. */
    private fun Packed.picked(streams: Boolean = false): PickedFile {
        val bytes = content
        return PickedFile(name) {
            if (streams) {
                PickedFile.Opened(null, if (bytes.size % 2 == 0) -1 else bytes.size.toLong(), bytes.inputStream())
            } else {
                val file = File.createTempFile("tb32-pick", "", File("/dev/shm").takeIf { it.isDirectory && it.canWrite() })
                try {
                    file.writeBytes(bytes)
                    PickedFile.of(file).open()
                } finally {
                    // An open file is still read after its name is gone.
                    file.delete()
                }
            }
        }
    }

    /** The same file from a provider that only streams, a few bytes at a time; [taken] hears how many and may throw. */
    private fun PickedFile.streaming(taken: (Int) -> Unit): PickedFile {
        val pick = this
        return PickedFile(name) {
            val opened = pick.open()
            val stream = object : FilterInputStream(opened.stream) {
                override fun read(target: ByteArray, offset: Int, length: Int): Int =
                    super.read(target, offset, minOf(length, 100)).also { if (it > 0) taken(it) }
            }
            PickedFile.Opened(null, -1, stream)
        }
    }

    private companion object {
        const val GAME = "com.example.game"
        const val SDK = 35
        val ARM32 = listOf("armeabi-v7a", "armeabi")
        val FOREIGN = setOf("config.arm64_v8a", "config.x86")
        val OBB = ByteArray(700) { (it * 7).toByte() }
        val SPLIT_PATH = Regex("""\Q$GAME\E-\.splits/(.*)\.apk""")

        fun stamp(content: ByteArray): String = "${content.size}:%08x".format(CRC32().apply { update(content) }.value)
    }
}
