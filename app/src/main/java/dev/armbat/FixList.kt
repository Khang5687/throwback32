// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import org.json.JSONObject

/** The first version of the app, or of the root module, that has a fix. */
data class FixVersion(val code: Int, val name: String)

/**
 * One entry of the published list of fixed games (fixes.json in the repository
 * root, DEVELOPING.md "Fix notices"). [versions] are the game's version names
 * it is about; none means all.
 */
data class Fix(
    val packageName: String,
    val versions: Set<String>,
    val app: FixVersion?,
    val module: FixVersion?,
    val tips: Map<String, String>,
) {
    fun side(mode: WorksReport.Mode) = if (mode == WorksReport.Mode.APP) app else module

    fun about(packageName: String, version: String) =
        this.packageName == packageName && (versions.isEmpty() || version in versions)
}

/** A fix for this player: in the version they have ([ready]), or in one they can take now. */
data class FoundFix(val fix: Fix, val at: FixVersion, val ready: Boolean)

/** Version codes of the app or of the module: [now] is installed (0: not known), [next] can be taken. */
data class Have(val now: Int, val next: Int)

object FixList {
    const val FORMAT = 1
    const val MAX_BYTES = 64 * 1024
    private const val MAX_FIXES = 500
    private const val MAX_TEXT = 200
    private val LANGUAGES = listOf("en", "es", "hi", "ru", "zh")
    private val PACKAGE = Regex("""[A-Za-z0-9_]+(\.[A-Za-z0-9_]+)+""")

    /** The list in [text], or null when anything in it is wrong: a broken file changes nothing. */
    fun parse(text: String): List<Fix>? = runCatching {
        require(text.length <= MAX_BYTES)
        val json = JSONObject(text)
        require(json.get("format") == FORMAT)
        val fixes = json.getJSONArray("fixes")
        require(fixes.length() <= MAX_FIXES)
        List(fixes.length()) { fix(fixes.getJSONObject(it)) }
    }.getOrNull()

    private fun fix(json: JSONObject): Fix {
        val packageName = text(json.get("package"), MAX_TEXT)
        require(PACKAGE.matches(packageName))
        val versions = if (json.has("versions")) {
            val array = json.getJSONArray("versions")
            (0 until array.length()).mapTo(HashSet()) { text(array.get(it), 64) }
        } else {
            emptySet()
        }
        val tips = if (json.has("tip")) {
            val tip = json.getJSONObject("tip")
            LANGUAGES.filter(tip::has).associateWith { text(tip.get(it), MAX_TEXT) }
        } else {
            emptyMap()
        }
        val app = version(json, "app")
        val module = version(json, "module")
        require(app != null || module != null)
        return Fix(packageName, versions, app, module, tips)
    }

    private fun version(json: JSONObject, key: String): FixVersion? {
        if (!json.has(key)) return null
        val side = json.getJSONObject(key)
        val code = side.get("code")
        require(code is Int && code > 0)
        return FixVersion(code, text(side.get("name"), 32))
    }

    /** A short line of plain text. */
    private fun text(value: Any, max: Int): String {
        require(value is String && value.isNotBlank() && value.length <= max && value.none(Char::isISOControl))
        return value
    }

    /**
     * The fix to tell a player of [packageName] [version] about: one newer than
     * [had] (what they had when the game failed; 0: any) that is installed, or
     * else one in a version they can take now. A fix that is not released is
     * never found.
     */
    fun find(
        fixes: List<Fix>,
        packageName: String,
        version: String,
        mode: WorksReport.Mode,
        have: Have,
        had: Int = 0,
    ): FoundFix? {
        // A module whose version nobody read: nothing can be said of it.
        if (have.now <= 0) return null
        return fixes.mapNotNull { fix ->
            val at = fix.side(mode)?.takeIf { fix.about(packageName, version) && it.code > had } ?: return@mapNotNull null
            if (at.code <= have.now || at.code <= have.next) FoundFix(fix, at, at.code <= have.now) else null
        }.maxWithOrNull(compareBy<FoundFix> { it.ready }.thenBy { it.at.code })
    }
}
