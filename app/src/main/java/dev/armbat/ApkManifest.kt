// Modified for Throwback32: header() reads what an import decides on (package, split name, version, lowest Android); attributes are known by their resource id when an archive's attribute names were stripped.
package dev.armbat

/**
 * The activity an archive declares as the one its icon starts.
 *
 * The package manager answers an archive's activities but drops their intent
 * filters, so the entry point cannot be recognised from PackageInfo alone. The
 * container started the first activity the manifest lists, and an archive may
 * list a helper before its entry point -- a store sign-in wrapper, a licence
 * check -- which then asks the platform for a service the guest does not have
 * and shows a dialog instead of the game.
 *
 * Only the manifest knows, and only in its compiled form, so that form is read
 * here: the string pool, the element names, and the handful of attributes that
 * identify a component. Anything malformed answers null and the caller keeps
 * its own fallback.
 */
internal object ApkManifest {
    private const val CHUNK_STRING_POOL = 0x0001
    private const val CHUNK_XML = 0x0003
    private const val CHUNK_RESOURCE_MAP = 0x0180
    private const val CHUNK_START_ELEMENT = 0x0102
    private const val CHUNK_END_ELEMENT = 0x0103

    private const val TYPE_STRING = 0x03
    private const val TYPE_INT_DECIMAL = 0x10
    private const val TYPE_INT_HEX = 0x11
    private const val TYPE_INT_BOOLEAN = 0x12

    private const val ACTION_MAIN = "android.intent.action.MAIN"
    private const val CATEGORY_LAUNCHER = "android.intent.category.LAUNCHER"
    private const val CATEGORY_LEANBACK = "android.intent.category.LEANBACK_LAUNCHER"

    /** The compiled manifest, at the archive's root. */
    const val FILE = "AndroidManifest.xml"

    /**
     * What an import decides on before the archive is in the library.
     *
     * [split] is the name of a split APK, null for a base. [versionName] is
     * null when the manifest names a resource instead of a text. [minSdk] is
     * null when undeclared, or a preview's code name. [splitsRequired]: the
     * base says it does not run without its splits.
     */
    data class Header(
        val packageName: String,
        val split: String?,
        val versionCode: Int?,
        val versionName: String?,
        val minSdk: Int?,
        val splitsRequired: Boolean,
    )

    /** The header of [manifest], or null when it is malformed or names no package. */
    fun header(manifest: ByteArray): Header? =
        runCatching { parseHeader(Bin(manifest)) }.getOrNull()

    private fun parseHeader(bin: Bin): Header? {
        var root: Map<String, Attribute>? = null
        var minSdk: Int? = null
        var splitsRequired = false
        elements(
            bin,
            onStart = { name, attributes ->
                when (name) {
                    "manifest" -> if (root == null) {
                        root = attributes
                        splitsRequired = attributes["isSplitRequired"]?.flag == true ||
                            !attributes["requiredSplitTypes"]?.text.isNullOrEmpty()
                    }

                    "uses-sdk" -> minSdk = attributes["minSdkVersion"]?.number ?: minSdk

                    "meta-data" -> if (attributes["name"]?.text == SPLITS_REQUIRED_META &&
                        attributes["value"]?.let { it.flag == true || it.text == "true" } == true
                    ) {
                        splitsRequired = true
                    }
                }
            },
            onEnd = {},
        )
        val manifest = root ?: return null
        return Header(
            packageName = manifest["package"]?.text ?: return null,
            split = manifest["split"]?.text?.takeIf { it.isNotEmpty() },
            versionCode = manifest["versionCode"]?.number,
            versionName = manifest["versionName"]?.text,
            minSdk = minSdk,
            splitsRequired = splitsRequired,
        )
    }

    /** The entry point declared by [manifest], or null when it declares none. */
    fun launcherActivity(manifest: ByteArray): String? =
        runCatching { parse(Bin(manifest)) }.getOrNull()

    /** Walks the document: every element's name and attributes, and every end. */
    private inline fun elements(
        bin: Bin,
        onStart: (String, Map<String, Attribute>) -> Unit,
        onEnd: (String) -> Unit,
    ) {
        require(bin.u16(0) == CHUNK_XML)
        val end = minOf(bin.size, bin.u32(4))
        var strings: List<String> = emptyList()
        var resources = IntArray(0)
        var offset = 8
        while (offset + 8 <= end) {
            val type = bin.u16(offset)
            val header = bin.u16(offset + 2)
            val size = bin.u32(offset + 4)
            require(header >= 8 && size >= header && offset + size <= end)
            when (type) {
                CHUNK_STRING_POOL -> strings = readStrings(bin, offset)

                CHUNK_RESOURCE_MAP -> {
                    val at = offset + header
                    resources = IntArray((size - header) / 4) { bin.u32(at + it * 4) }
                }

                CHUNK_START_ELEMENT -> onStart(
                    strings[bin.u32(offset + header + 4)],
                    readAttributes(bin, offset, header, strings, resources),
                )

                CHUNK_END_ELEMENT -> onEnd(strings[bin.u32(offset + header + 4)])
            }
            offset += size
        }
    }

    private fun parse(bin: Bin): String? {
        var packageName: String? = null
        val candidates = ArrayList<Candidate>()
        var current: Candidate? = null
        var filter: Filter? = null

        elements(
            bin,
            onStart = { name, attributes ->
                when (name) {
                    "manifest" -> packageName = attributes["package"]?.text

                    "activity", "activity-alias" -> if (current == null) {
                        current = Candidate(
                            name = resolve(
                                attributes["name"]?.text ?: return null,
                                packageName,
                            ),
                            alias = name == "activity-alias",
                            target = attributes["targetActivity"]?.text?.let {
                                resolve(it, packageName)
                            },
                            enabled = attributes["enabled"]?.flag ?: true,
                        )
                    }

                    "intent-filter" -> current?.let {
                        filter = Filter().also(it.filters::add)
                    }

                    "action" -> attributes["name"]?.text?.let { filter?.actions?.add(it) }
                    "category" -> attributes["name"]?.text?.let { filter?.categories?.add(it) }
                }
            },
            onEnd = { name ->
                when (name) {
                    "intent-filter" -> filter = null
                    "activity", "activity-alias" -> {
                        current?.let(candidates::add)
                        current = null
                    }
                }
            },
        )

        var chosen: Candidate? = null
        var chosenRank = Int.MAX_VALUE
        for (candidate in candidates) {
            val rank = rank(candidate) ?: continue
            if (rank < chosenRank) {
                chosen = candidate
                chosenRank = rank
            }
        }
        val entry = chosen ?: return null
        // An alias has no class of its own; the platform starts its target.
        return if (entry.alias) entry.target ?: entry.name else entry.name
    }

    /**
     * How well a component fits "the activity an icon starts": a launcher
     * category beats a leanback one (the archive runs on a phone here), and
     * both beat a bare MAIN filter, which no launcher shows.
     */
    private fun rank(candidate: Candidate): Int? {
        if (!candidate.enabled) {
            return null
        }
        var best: Int? = null
        for (filter in candidate.filters) {
            if (ACTION_MAIN !in filter.actions) {
                continue
            }
            val value = when {
                CATEGORY_LAUNCHER in filter.categories -> 0
                CATEGORY_LEANBACK in filter.categories -> 1
                else -> 2
            }
            val previous = best
            if (previous == null || value < previous) {
                best = value
            }
        }
        return best
    }

    /**
     * A component name as the platform stores it: a manifest may write it
     * relative to the package (".MainActivity"), and the answer is compared
     * against PackageInfo, which only has the expanded form.
     */
    private fun resolve(name: String, packageName: String?): String = when {
        packageName == null -> name
        name.startsWith(".") -> packageName + name
        '.' !in name -> "$packageName.$name"
        else -> name
    }

    private fun readStrings(bin: Bin, chunk: Int): List<String> {
        val header = bin.u16(chunk + 2)
        val count = bin.u32(chunk + 8)
        val flags = bin.u32(chunk + 16)
        val start = bin.u32(chunk + 20)
        require(count >= 0 && start >= 0)
        val offsets = chunk + header
        val base = chunk + start
        val utf8 = flags and UTF8_FLAG != 0
        val strings = ArrayList<String>(count)
        for (index in 0 until count) {
            strings += readString(bin, base + bin.u32(offsets + index * 4), utf8)
        }
        return strings
    }

    /**
     * One pool entry: a length prefix, then the characters, in whichever of the
     * two encodings the pool declares. The prefix is one unit, or two when its
     * high bit is set; the count is not needed, only the width of the text.
     */
    private fun readString(bin: Bin, at: Int, utf8: Boolean): String {
        if (!utf8) {
            var cursor = at
            var length = bin.u16(cursor)
            cursor += 2
            if (length and 0x8000 != 0) {
                length = ((length and 0x7FFF) shl 16) or bin.u16(cursor)
                cursor += 2
            }
            return bin.utf16(cursor, length)
        }
        var cursor = at
        var characters = bin.u8(cursor++)
        if (characters and 0x80 != 0) {
            characters = ((characters and 0x7F) shl 8) or bin.u8(cursor++)
        }
        require(characters >= 0)
        var length = bin.u8(cursor++)
        if (length and 0x80 != 0) {
            length = ((length and 0x7F) shl 8) or bin.u8(cursor++)
        }
        return bin.utf8(cursor, length)
    }

    private fun readAttributes(
        bin: Bin,
        chunk: Int,
        header: Int,
        strings: List<String>,
        resources: IntArray,
    ): Map<String, Attribute> {
        val attributeStart = bin.u16(chunk + header + 8)
        val attributeSize = bin.u16(chunk + header + 10)
        val count = bin.u16(chunk + header + 12)
        require(attributeSize >= 20)
        val attributes = HashMap<String, Attribute>(count)
        for (index in 0 until count) {
            val at = chunk + header + attributeStart + index * attributeSize
            // The platform knows an attribute by its resource id; an
            // obfuscator may have emptied the name next to it.
            val nameIndex = bin.u32(at + 4)
            // One without an id is another namespace's or a slip of the pen,
            // whatever it is called; only "package" and "split" have none.
            val name = resources.getOrNull(nameIndex)?.let(ATTRIBUTE_IDS::get)
                ?: strings[nameIndex].takeIf { bin.u32(at) == -1 && (resources.isEmpty() || it in PLAIN) }
                ?: continue
            val raw = bin.u32(at + 8)
            val valueType = bin.u8(at + 15)
            val data = bin.u32(at + 16)
            attributes[name] = when {
                // A string attribute keeps its text in the pool, named either
                // by the raw value or by the typed value.
                valueType == TYPE_INT_BOOLEAN -> Attribute(strings.getOrNull(raw), flag = data != 0)
                valueType == TYPE_INT_DECIMAL || valueType == TYPE_INT_HEX ->
                    Attribute(strings.getOrNull(raw), number = data)
                raw != -1 -> Attribute(strings[raw])
                valueType == TYPE_STRING -> Attribute(strings[data])
                else -> Attribute()
            }
        }
        return attributes
    }

    private const val UTF8_FLAG = 0x100

    /** What a bundle tool writes into a base that needs its splits, for stores older than Android 11. */
    private const val SPLITS_REQUIRED_META = "com.android.vending.splits.required"

    /** The attributes read here that have no namespace. */
    private val PLAIN = setOf("package", "split")

    /** android.R.attr, for the attributes read here. */
    private val ATTRIBUTE_IDS = mapOf(
        0x01010003 to "name",
        0x0101000e to "enabled",
        0x01010024 to "value",
        0x01010202 to "targetActivity",
        0x0101020c to "minSdkVersion",
        0x0101021b to "versionCode",
        0x0101021c to "versionName",
        0x01010591 to "isSplitRequired",
        0x0101064e to "requiredSplitTypes",
    )

    private class Attribute(val text: String? = null, val flag: Boolean? = null, val number: Int? = null)

    private class Filter {
        val actions = HashSet<String>()
        val categories = HashSet<String>()
    }

    private class Candidate(
        val name: String,
        val alias: Boolean,
        val target: String?,
        val enabled: Boolean,
    ) {
        val filters = ArrayList<Filter>()
    }

    /** Bounds-checked little-endian reads; a broken manifest throws and is caught above. */
    private class Bin(private val bytes: ByteArray) {
        val size: Int get() = bytes.size

        fun u8(at: Int): Int {
            require(at in bytes.indices)
            return bytes[at].toInt() and 0xFF
        }

        fun u16(at: Int): Int {
            require(at >= 0 && at + 2 <= bytes.size)
            return u8(at) or (u8(at + 1) shl 8)
        }

        fun u32(at: Int): Int {
            require(at >= 0 && at + 4 <= bytes.size)
            return u8(at) or (u8(at + 1) shl 8) or (u8(at + 2) shl 16) or (u8(at + 3) shl 24)
        }

        fun utf8(at: Int, length: Int): String {
            require(at >= 0 && length >= 0 && at + length <= bytes.size)
            return String(bytes, at, length, Charsets.UTF_8)
        }

        fun utf16(at: Int, length: Int): String {
            require(at >= 0 && length >= 0 && at + length * 2 <= bytes.size)
            return String(bytes, at, length * 2, Charsets.UTF_16LE)
        }
    }
}
