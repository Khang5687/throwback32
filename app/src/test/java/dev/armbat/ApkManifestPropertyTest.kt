// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.R.attr
import android.content.res.XmlResourceParser
import java.io.ByteArrayOutputStream
import kotlin.random.Random
import org.junit.Assert.assertEquals
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.xmlpull.v1.XmlPullParser

/** What our reader says of a manifest is what the platform's own parser finds in it. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ApkManifestPropertyTest {

    /**
     * Package, split, version, lowest Android and "needs its splits" (an import
     * decides on them), with names an obfuscator emptied and attributes of
     * other namespaces that are called the same.
     */
    @Test
    fun theHeaderIsWhatThePlatformReads() = forAll { random ->
        val manifest = compiled(random.manifest(), random)
        assertEquals(platformHeader(read(manifest)), ApkManifest.header(manifest))
    }

    /** The first activity a phone's launcher would show, not the first in the file (Resident Evil 5's store wrapper). */
    @Test
    fun theLauncherActivityIsTheOneAnIconStarts() = forAll { random ->
        val manifest = compiled(random.manifest(), random)
        val seen = read(manifest)
        val packageName = seen.plain["package"] ?: return@forAll
        assertEquals(platformLauncher(seen, packageName), ApkManifest.launcherActivity(manifest))
    }

    // ---- The platform's answer ------------------------------------------

    /** [shown] is any value written out: "true" for a boolean, "7" for a number. */
    private class Value(val text: String?, val number: Int?, val shown: String?)

    /** An element as the platform's parser hands it over: android attributes by id, the ones without a namespace by name. */
    private class Seen(val name: String) {
        val android = HashMap<Int, Value>()
        val plain = HashMap<String, String?>()
        val children = ArrayList<Seen>()

        fun all(tag: String): List<Seen> = children.filter { it.name == tag }
        fun text(id: Int): String? = android[id]?.text
        fun shown(id: Int): String? = android[id]?.shown
    }

    private fun read(manifest: ByteArray): Seen {
        val block = Class.forName("android.content.res.XmlBlock")
        val open = block.getDeclaredConstructor(ByteArray::class.java).apply { isAccessible = true }
        val parser = block.getDeclaredMethod("newParser").apply { isAccessible = true }
            .invoke(open.newInstance(manifest)) as XmlResourceParser
        val top = Seen("")
        val path = arrayListOf(top)
        while (true) {
            when (parser.next()) {
                XmlPullParser.START_TAG -> {
                    val element = Seen(parser.name)
                    for (index in 0 until parser.attributeCount) {
                        val id = parser.getAttributeNameResource(index)
                        val reference = parser.getAttributeResourceValue(index, 0) != 0
                        // The default comes back only when the value is no number.
                        val typed = parser.getAttributeIntValue(index, 1) == parser.getAttributeIntValue(index, 2)
                        val number = if (typed) parser.getAttributeIntValue(index, 0) else null
                        val shown = parser.getAttributeValue(index)
                        val text = if (reference || typed) null else shown
                        if (id != 0) {
                            element.android[id] = Value(text, number, shown)
                        } else if (parser.getAttributeNamespace(index).isNullOrEmpty()) {
                            element.plain[parser.getAttributeName(index)] = text
                        }
                    }
                    path.last().children += element
                    path += element
                }

                XmlPullParser.END_TAG -> path.removeAt(path.size - 1)
                XmlPullParser.END_DOCUMENT -> return top.children.single()
            }
        }
    }

    private fun platformHeader(manifest: Seen): ApkManifest.Header? {
        val application = manifest.all("application").single()
        return ApkManifest.Header(
            packageName = manifest.plain["package"] ?: return null,
            split = manifest.plain["split"]?.ifEmpty { null },
            versionCode = manifest.android[attr.versionCode]?.number,
            versionName = manifest.text(attr.versionName),
            minSdk = manifest.all("uses-sdk").mapNotNull { it.android[attr.minSdkVersion]?.number }.lastOrNull(),
            splitsRequired = manifest.shown(attr.isSplitRequired) == "true" ||
                !manifest.text(attr.requiredSplitTypes).isNullOrEmpty() ||
                application.all("meta-data").any {
                    it.text(attr.name) == "com.android.vending.splits.required" && it.shown(attr.value) == "true"
                },
        )
    }

    private fun platformLauncher(manifest: Seen, packageName: String): String? {
        val activities = manifest.all("application").single().children
            .filter { (it.name == "activity" || it.name == "activity-alias") && it.shown(attr.enabled) != "false" }
        val kinds = listOf(setOf(LAUNCHER), setOf(LEANBACK), emptySet())
        for (categories in kinds) {
            val shown = activities.firstOrNull { activity ->
                activity.all("intent-filter").any { filter ->
                    filter.all("action").any { it.text(attr.name) == MAIN } &&
                        filter.all("category").mapTo(HashSet()) { it.text(attr.name) }.containsAll(categories)
                }
            } ?: continue
            val name = shown.text(attr.targetActivity) ?: shown.text(attr.name)!!
            return when (name.indexOf('.')) {
                -1 -> "$packageName.$name"
                0 -> "$packageName$name"
                else -> name
            }
        }
        return null
    }

    // ---- Made-up manifests ----------------------------------------------

    private fun Random.manifest(): Tag {
        val top = ArrayList<Attr>()
        if (nextInt(12) > 0) top += Attr("package", listOf("com.example.game", "org.x", "a.b.c_d").random(this))
        if (nextInt(3) == 0) top += Attr("split", listOf("config.armeabi_v7a", "maps", "").random(this))
        if (nextInt(8) > 0) top += android("versionCode", nextInt())
        when (nextInt(4)) {
            0 -> top += android("versionName", Reference(0x7f0a0000 + nextInt(100)))
            1, 2 -> top += android("versionName", text(if (nextInt(6) == 0) 300 else 12))
        }
        if (nextInt(3) == 0) top += android("isSplitRequired", nextBoolean())
        if (nextInt(5) == 0) top += android("requiredSplitTypes", listOf("", "base__abi,base__density").random(this))
        val meta = List(nextInt(3)) {
            Tag(
                "meta-data",
                listOf(
                    android("name", listOf("com.android.vending.splits.required", "other").random(this)),
                    android("value", listOf(true, false, "true", "no", 7).random(this)),
                ),
            )
        }
        val sdk = List(nextInt(3)) {
            Tag("uses-sdk", listOf(android("minSdkVersion", listOf<Any>(nextInt(1, 40), "Baklava").random(this))))
        }
        val activities = List(nextInt(5)) { activity() }
        val application = Tag("application", listOf(android("name", ".App")), (meta + activities).shuffled(this))
        return Tag("manifest", top, (sdk + application).shuffled(this)).withStrangers(this)
    }

    private fun Random.activity(): Tag {
        val attributes = arrayListOf(android("name", className()))
        val alias = nextInt(3) == 0
        if (alias) attributes += android("targetActivity", className())
        if (nextInt(3) == 0) attributes += android("enabled", nextBoolean())
        val filters = List(nextInt(3)) {
            val actions = List(nextInt(1, 3)) { Tag("action", listOf(android("name", listOf(MAIN, MAIN, "x.VIEW").random(this)))) }
            val categories = List(nextInt(3)) {
                Tag("category", listOf(android("name", listOf(LAUNCHER, LEANBACK, "android.intent.category.DEFAULT").random(this))))
            }
            Tag("intent-filter", emptyList(), (actions + categories).shuffled(this))
        }
        return Tag(if (alias) "activity-alias" else "activity", attributes, filters)
    }

    private fun Random.className(): String =
        listOf(".", "", "com.other.", ".ui.").random(this) + "Act" + nextInt(100) + listOf("", "\$Inner").random(this)

    /** Attributes the platform does not look at, though they are called like ones it does. */
    private fun Tag.withStrangers(random: Random): Tag {
        val strangers = if (random.nextInt(8) > 0) {
            emptyList()
        } else {
            val name = listOf("package", "split", "name", "enabled", "versionName", "minSdkVersion").random(random)
            // Without a namespace only "package" and "split" mean something.
            val space = if (name == "package" || name == "split" || random.nextBoolean()) "http://example.com/x" else null
            listOf(Attr(name, listOf<Any>("stranger", 5, false).random(random), space = space))
        }
        return Tag(name, attributes + strangers, children.map { it.withStrangers(random) })
    }

    private companion object {
        const val MAIN = "android.intent.action.MAIN"
        const val LAUNCHER = "android.intent.category.LAUNCHER"
        const val LEANBACK = "android.intent.category.LEANBACK_LAUNCHER"
    }
}

/** A resource a manifest names instead of a value. */
internal class Reference(val id: Int)

/** An attribute; [id] is its android.R.attr number, 0 for one that has none. */
internal class Attr(val name: String, val value: Any, val id: Int = 0, val space: String? = null)

internal class Tag(val name: String, val attributes: List<Attr> = emptyList(), val children: List<Tag> = emptyList())

internal fun android(name: String, value: Any): Attr =
    Attr(name, value, ANDROID.getValue(name), "http://schemas.android.com/apk/res/android")

private val ANDROID = mapOf(
    "enabled" to attr.enabled,
    "isSplitRequired" to attr.isSplitRequired,
    "minSdkVersion" to attr.minSdkVersion,
    "name" to attr.name,
    "requiredSplitTypes" to attr.requiredSplitTypes,
    "targetActivity" to attr.targetActivity,
    "targetSdkVersion" to attr.targetSdkVersion,
    "value" to attr.value,
    "versionCode" to attr.versionCode,
    "versionName" to attr.versionName,
)

/**
 * [root] as aapt2 writes it: the string pool with the names of the android
 * attributes first, the map of their ids, then the elements, with what varies
 * between tools picked by [random]: the pool's encoding and order, emptied
 * attribute names, texts and unknown chunks in between.
 */
internal fun compiled(root: Tag, random: Random = Random(0)): ByteArray {
    val tags = ArrayList<Tag>()
    fun walk(tag: Tag) {
        tags += tag
        tag.children.forEach(::walk)
    }
    walk(root)
    val attributes = tags.flatMap { it.attributes }
    val ids = attributes.filter { it.id != 0 }.associate { it.id to it.name }.toSortedMap()
    val texts = LinkedHashSet<String>()
    tags.mapTo(texts) { it.name }
    for (attribute in attributes) {
        if (attribute.id == 0) texts += attribute.name
        attribute.space?.let { texts += it }
        (attribute.value as? String)?.let { texts += it }
    }
    texts += "x"
    val emptied = random.nextInt(4) == 0
    val pool = ids.values.map { if (emptied) "" else it } + texts.shuffled(random)
    fun index(text: String?): Int =
        if (text == null) -1 else ids.size + pool.subList(ids.size, pool.size).indexOf(text)

    val body = Bytes()
    fun node(type: Int, content: Bytes) =
        body.chunk(type, Bytes().i32(1).i32(-1).toByteArray(), content.toByteArray())
    fun write(tag: Tag) {
        val start = Bytes().i32(-1).i32(index(tag.name)).i16(20).i16(20).i16(tag.attributes.size).i16(0).i16(0).i16(0)
        // aapt2 sorts by id and puts the ones without an id last.
        for (attribute in tag.attributes.sortedBy { it.id.toUInt() - 1u }) {
            val value = attribute.value
            val (type, data) = when (value) {
                is String -> 0x03 to index(value)
                is Boolean -> 0x12 to if (value) -1 else 0
                is Reference -> 0x01 to value.id
                else -> (if (random.nextBoolean()) 0x10 else 0x11) to value as Int
            }
            start.i32(index(attribute.space))
                .i32(if (attribute.id != 0) ids.keys.indexOf(attribute.id) else index(attribute.name))
                .i32(if (value is String) data else -1)
                .i16(8).i8(0).i8(type).i32(data)
        }
        node(0x0102, start)
        if (random.nextInt(6) == 0) node(0x0104, Bytes().i32(index("x")).i16(8).i8(0).i8(0).i32(0))
        tag.children.forEach(::write)
        node(0x0103, Bytes().i32(-1).i32(index(tag.name)))
    }
    node(0x0100, Bytes().i32(index("x")).i32(index("x")))
    write(root)
    node(0x0101, Bytes().i32(index("x")).i32(index("x")))

    val document = Bytes()
    document.write(encodedPool(pool, utf8 = random.nextBoolean()))
    document.chunk(0x0180, ByteArray(0), Bytes().apply { ids.keys.forEach { i32(it) } }.toByteArray())
    document.write(body.toByteArray())
    return Bytes().apply { chunk(0x0003, ByteArray(0), document.toByteArray()) }.toByteArray()
}

/** A ResStringPool chunk. */
internal fun encodedPool(strings: List<String>, utf8: Boolean): ByteArray {
    val data = Bytes()
    val offsets = Bytes()
    for (text in strings) {
        offsets.i32(data.size())
        if (utf8) {
            val bytes = text.toByteArray()
            for (length in listOf(text.length, bytes.size)) {
                if (length > 0x7F) data.i8(0x80 or (length shr 8))
                data.i8(length and 0xFF)
            }
            data.write(bytes)
            data.i8(0)
        } else {
            data.i16(text.length)
            text.forEach { data.i16(it.code) }
            data.i16(0)
        }
    }
    while (data.size() % 4 != 0) data.i8(0)
    val start = 28 + offsets.size()
    val header = Bytes().i32(strings.size).i32(0).i32(if (utf8) 0x100 else 0).i32(start).i32(0)
    return Bytes().apply { chunk(0x0001, header.toByteArray(), offsets.toByteArray() + data.toByteArray()) }.toByteArray()
}

/** Little-endian output. */
internal class Bytes : ByteArrayOutputStream() {
    fun i8(value: Int) = apply { write(value) }
    fun i16(value: Int) = i8(value).i8(value shr 8)
    fun i32(value: Int) = i16(value).i16(value shr 16)
    fun i64(value: Long) = i32(value.toInt()).i32((value shr 32).toInt())

    fun chunk(type: Int, header: ByteArray, content: ByteArray) {
        i16(type).i16(8 + header.size).i32(8 + header.size + content.size)
        write(header)
        write(content)
    }
}
