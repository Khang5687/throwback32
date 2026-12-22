// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * Nothing private leaves the phone in a report, wherever it stands in a line
 * and whatever stands around it, and what a developer needs stays as it is.
 * The private words are made up for each case, so any of them left in the
 * line was let through.
 */
class CrashRedactionPropertyTest {
    /** Private [text] and the [words] of it nobody may read; a line with [digits] may keep none. */
    private class Secret(val text: String, val words: List<String>, val digits: Boolean = false)

    private fun <T> Random.pick(vararg from: T): T = from[nextInt(from.size)]

    private fun Random.word(): String = String(CharArray(6 + nextInt(4)) { ('a'..'z').random(this) })

    private fun Random.digits(count: Int): String = String(CharArray(count) { ('1'..'9').random(this) })

    private fun Random.hex(count: Int): String = String(CharArray(count) { "0123456789abcdef".random(this) })

    /** The line [secret] ends up in: at its start, its end or inside, next to any mark. */
    private fun Random.around(secret: String, quoted: Boolean = false): String {
        val open = if (quoted) pick("\"", "'") else pick("", "", "opened ", "(", "[", "x=", "got:", "{\"a\": ")
        val close = if (quoted) open else pick("", "", " ok", ".", ". Next", ",", ", next", ")", "]", ": failed", "; next", "!", "\t|")
        return pick("", "sdk: ", "W/Guest  main ") + open + secret + close
    }

    private fun check(line: String, secret: Secret) {
        val clean = CrashRedaction.line(line)
        for (word in secret.words) assertTrue("'$word' of <$line> is still in <$clean>", word !in clean)
        if (secret.digits) assertTrue("digits of <$line> are still in <$clean>", clean.none { it.isDigit() })
    }

    private fun Random.email(): Secret {
        val (first, last, site) = List(3) { word() }
        val local = first + pick(".", "_", "-", "+", "%", "1", "é") + last
        return Secret(local + pick("@", "@", "%40") + pick("", "mail.") + site + pick(".com", ".co.uk", ".vn"), listOf(first, last, site))
    }

    private fun Random.phone(): Secret {
        val (a, b, c) = List(3) { digits(3) }
        val text = when (nextInt(8)) {
            0 -> "+84$a$b$c"
            1 -> "+84 $a $b $c"
            2 -> "+1 ($a) $b-1$c"
            3 -> "+1-$a-$b-1$c"
            4 -> "$a-$b-1$c"
            5 -> "($a) $b-1$c"
            6 -> "tel:+84$a$b$c"
            else -> "tel:+84 $a $b $c"
        }
        return Secret(text, emptyList(), digits = true)
    }

    @Test
    fun emailAddressesGo() = forAll { random ->
        val secret = random.email()
        check(random.around(secret.text), secret)
    }

    @Test
    fun phoneNumbersGo() = forAll { random ->
        val secret = random.phone()
        check(random.around(secret.text), secret)
    }

    @Test
    fun deviceNumbersGo() = forAll { random ->
        val secret = if (random.nextBoolean()) {
            Secret(random.digits(15), emptyList(), digits = true)
        } else {
            val mac = List(6) { random.pick("a", "b", "c", "d", "e", "f") + random.digits(1) }
            Secret(mac.joinToString(":"), emptyList(), digits = true)
        }
        check(random.around(secret.text), secret)
    }

    /** As logs name an account: `key=value`, `key: "two words"`, JSON, JSON inside a string, Account.toString(). */
    @Test
    fun accountAndUserNamesGo() = forAll { random ->
        val (first, last) = List(2) { random.word() }
        val key = random.pick("user", "userName", "user_name", "username", "account", "accountName", "login", "email", "msisdn")
        val equals = random.pick("=", " = ", ": ", ":")
        val text = when (random.nextInt(7)) {
            0 -> "$key$equals$first"
            1 -> "$key$equals\"$first $last\""
            2 -> "$key$equals'$first $last'"
            3 -> "\"$key\"$equals\"$first $last\""
            4 -> "\\\"$key\\\":\\\"$first $last\\\""
            5 -> "Account {name=$first $last, type=com.google}"
            else -> "Account {name=$first, $last, type=com.google}"
        }
        val said = listOf(first, last).filter { it in text }
        check(random.around(text), Secret(text, said))
    }

    @Test
    fun aNumberUnderAKeyGoesWhole() = forAll { random ->
        val phone = random.phone()
        val text = random.pick("phone_number", "phoneNumber", "msisdn", "login", "number") + random.pick("=", ": ", ":", " = ") + phone.text
        check(random.around(text), phone)
    }

    /** Whoever holds one is signed in as the user. */
    @Test
    fun tokensGo() = forAll { random ->
        val token = random.word() + random.digits(4) + random.word()
        val key = random.pick("token", "access_token", "accessToken", "refresh_token", "authToken", "id_token", "password")
        val text = when (random.nextInt(5)) {
            0 -> "$key=$token"
            1 -> "$key: $token"
            2 -> "\"$key\":\"$token\""
            3 -> "Authorization: Bearer $token"
            else -> "https://example.com/login?a=b&$key=$token&c=d"
        }
        check(random.around(text), Secret(text, listOf(token)))
    }

    /** A file's name ends where its extension or its quotes do, not at the first space. */
    @Test
    fun theUsersOwnFilesGo() = forAll { random ->
        val words = List(4) { random.word() }
        val gap = random.pick("_", "-", " ", " ")
        val root = random.pick("/storage/emulated/0", "/sdcard", "/mnt/sdcard", "/storage/self/primary", "/storage/1A2B-3C4D", "/data/media/0", "/mnt/user/0/primary", "/mnt/media_rw/1A2B-3C4D")
        val folder = random.pick("DCIM", "Download", "Documents", words[3])
        val name = words[2] + gap + words[1] + random.pick("", "", "_1", " (1)")
        val quoted = random.nextInt(3) == 0
        val path = "$root/$folder/${words[0]}$gap$name" + if (quoted && random.nextBoolean()) "" else random.pick(".jpg", ".pdf", ".mp3")
        val inside = if (random.nextBoolean()) path else path.replaceFirst("${words[0]}$gap", "${words[0]}/")
        check(random.around(random.pick("", "", "file://") + inside, quoted), Secret(inside, words.filter { it in inside }))
    }

    @Test
    fun contentAddressesGo() = forAll { random ->
        val word = random.word()
        val secret = Secret("content://" + random.pick("media", "com.android.externalstorage.documents", "com.x.files") + "/a/primary%3ADownload%2F$word", listOf(word))
        check(random.around(secret.text), secret)
    }

    /** Two secrets in one line do not hide each other. */
    @Test
    fun severalInOneLineGo() = forAll { random ->
        val secrets = List(2 + random.nextInt(2)) { random.email() }
        val line = secrets.joinToString(random.pick(" ", ", ", ";", " to ")) { it.text }
        check(line, Secret(line, secrets.flatMap { it.words }))
    }

    @Test
    fun developerFactsStay() = forAll { random ->
        val facts = List(1 + random.nextInt(6)) {
            when (random.nextInt(12)) {
                0 -> "2026-11-17 16:53:59.923"
                1 -> "11-19 18:01:02.010 23105 23110 E Armbat  :"
                2 -> "lib${random.word()}.so+0x${random.hex(6)}"
                3 -> "(Scene::draw(int, char)+0x${random.hex(2)})"
                4 -> "0x${random.hex(8)}"
                5 -> "version 1.8.0.${random.nextInt(100)}"
                6 -> "/data/app/~~${random.word()}/base.apk"
                7 -> "/storage/emulated/0/Android/obb/com.${random.word()}/main.1.obb"
                8 -> "/sdcard/armbat/com.${random.word()}/files/a.dat"
                9 -> "tid=${random.nextInt(32768)} took ${random.nextInt(10_000)} ms"
                10 -> "signal 11 (SIGSEGV), code 1, fault address 0x${random.hex(8)}"
                else -> "r0 ${random.hex(8)} r1 ${random.hex(8)} pc ${random.hex(8)}"
            }
        }.joinToString(" ")
        assertEquals(facts, CrashRedaction.line(facts))
    }

    /** Words of the game's memory are never sent, whoever logged them. */
    @Test
    fun rawMemoryLinesAreDropped() = forAll { random ->
        val word = random.hex(8)
        val raw = when (random.nextInt(4)) {
            0 -> "signal stack +${"%03x".format(random.nextInt(4096))}: $word 00000000"
            1 -> "guest stack +0x${Integer.toHexString(random.nextInt(4096))}: $word"
            2 -> "fault words: $word: e5901000"
            else -> "fault data: $word: 41 42 43"
        }
        val lines = listOf("before", random.pick("", "2026-11-17 16:12:09.232 E/Armbat     tid=5117  CombinedTP2 ") + raw, "after")
        assertEquals(listOf("before", "after"), CrashRedaction.lines(lines))
    }
}
