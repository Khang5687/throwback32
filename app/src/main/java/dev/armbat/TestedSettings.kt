// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.os.Build
import java.io.File
import java.io.IOException
import java.util.concurrent.ConcurrentHashMap

/**
 * Decides whether a game of [TestedGames] starts with one of its settings on.
 * Everything that reads such a setting asks here, so the rules stand once:
 *
 * 1. What the player picked, on or off, always wins.
 * 2. A heavy setting stays off where the game ran too slowly with it
 *    ([SlowGame]), and on a phone that is not fast ([FastPhone]).
 * 3. "Play offline" waits until the game's files are on the phone.
 * 4. Else the list's answer; a game or version not on it gets the default, off.
 */
internal object TestedSettings {
    private const val TAG = "Armbat"
    private const val SLOW_PREFS = "armbat.too_slow"

    /** Who decided, as the log says it. */
    enum class By(val label: String) {
        PLAYER("picked by the player"),
        TOO_SLOW("too slow with it on this phone"),
        LIST("tested setting"),
        NOBODY("default"),
    }

    data class Decision(val on: Boolean, val by: By) {
        /** We turned it on: the page says so. */
        val tested: Boolean get() = on && by == By.LIST
    }

    /** [own] is the player's choice, null when there is none; [inPlace] looks a file of the game up. */
    fun decide(
        context: Context,
        setting: TestedSetting,
        packageName: String,
        versionCode: Long,
        own: Boolean?,
        inPlace: (GameFile) -> Boolean = { inLibrary(packageName, it) },
    ): Decision {
        if (own != null) {
            return Decision(own, By.PLAYER)
        }
        val game = TestedGames.find(packageName, versionCode)?.takeIf { setting in it.settings }
        return when {
            game == null -> Decision(false, By.NOBODY)
            setting.heavy && slow(context).contains(key(setting, packageName)) -> Decision(false, By.TOO_SLOW)
            setting.heavy && !FastPhone.isFast() -> Decision(false, By.NOBODY)
            setting == TestedSetting.OFFLINE && !game.files.all(inPlace) -> Decision(false, By.NOBODY)
            else -> Decision(true, By.LIST)
        }
    }

    /** The game was too slow with [setting], which the list had turned on: off from its next start. */
    fun tooSlow(context: Context, setting: TestedSetting, packageName: String) {
        slow(context).edit().putBoolean(key(setting, packageName), true).apply()
        ArmbatLog.w(TAG, "settings: $packageName is too slow with ${setting.key}; off from its next start")
    }

    /** The settings of this run and who decided them; nothing for a game that has all its defaults. */
    fun log(packageName: String, vararg decided: Pair<TestedSetting, Decision>) {
        val said = decided.filter { it.second.by != By.NOBODY }
            .joinToString { (setting, decision) -> "${setting.key} ${if (decision.on) "on" else "off"} (${decision.by.label})" }
        if (said.isNotEmpty()) {
            ArmbatLog.i(TAG, "settings: $packageName: $said")
        }
    }

    /** Whether [file] is in the app's own folders for [packageName]. */
    private fun inLibrary(packageName: String, file: GameFile): Boolean {
        val folders = when (file.place) {
            GameFile.Place.FILES -> listOf(File(GuestStorage.dataDir(packageName), "files"))
            // The second is another one only in the earlier layout, for a game that builds the path itself.
            GameFile.Place.EXTERNAL_FILES ->
                listOf(GuestStorage.externalFilesDir(packageName), File(GuestStorage.sharedDir(packageName), "files"))
            GameFile.Place.OBB -> listOf(GuestStorage.obbDir(packageName))
        }
        return folders.any { folder ->
            val found = File(folder, file.path)
            try {
                found.isFile && (file.text == null || found.length() == file.text.length.toLong() && found.readText() == file.text)
            } catch (_: IOException) {
                false
            }
        }
    }

    private fun slow(context: Context) = context.getSharedPreferences(SLOW_PREFS, Context.MODE_PRIVATE)

    private fun key(setting: TestedSetting, packageName: String) = "${setting.key}.$packageName"
}

/**
 * Whether this phone gets the heavy settings from the start. Android's media
 * performance class says it on many phones: 33 (Android 13's) and up promise
 * 8 GB of memory and a chip of 2022 or newer. 0 means the maker did not say,
 * not that the phone is slow; then the chip's name decides. A phone taken for
 * fast that is not loses the setting again ([SlowGame]).
 */
internal object FastPhone {
    private const val CLASS = Build.VERSION_CODES.TIRAMISU

    /**
     * The makers' top chips since 2022. A newer one missing here only means
     * that the player turns the setting on himself.
     */
    private val CHIPS = listOf(
        "SM8475", "SM8550", "SM8650", "SM8750", "SM8850", // Snapdragon 8+ Gen 1, 8 Gen 2, 8 Gen 3, 8 Elite, 8 Elite Gen 5
        "MT6985", "MT6989", "MT6991", "MT6993", // Dimensity 9200, 9300, 9400, 9500
        "s5e9945", "s5e9955", // Exynos 2400, 2500
    )

    fun isFast(performanceClass: Int = Build.VERSION.MEDIA_PERFORMANCE_CLASS, chip: String = Build.SOC_MODEL): Boolean =
        if (performanceClass != 0) performanceClass >= CLASS else CHIPS.any { chip.startsWith(it, ignoreCase = true) }
}

/**
 * [TestedSettings] in root mode. The module keeps each value and hands it to
 * the game; this keeps who chose it, and has the module turn on what the list
 * says. The module has no "Sharp picture". A player who never opens this app
 * gets nothing from the list.
 */
internal object RootTested {
    private const val TAG = "Armbat"
    private const val PREFS = "armbat.root_choices"
    private const val PLAYER = "player"
    private const val LIST = "list"
    private val SETTINGS = listOf(TestedSetting.SIXTY_FPS, TestedSetting.OFFLINE)

    /** Where an app before 0.1.8 kept the 60 fps switch, in the game's files. */
    private const val OLD_LIMIT = "throwback32/switches/debug.armbat.fpslimit"

    /** What the module refused; asked again only after the app's next start. */
    private val refused: MutableSet<String> = ConcurrentHashMap.newKeySet()

    /** What only root can see of one installed game. */
    class Facts(val files: Set<GameFile>, val tooSlow: Boolean, val oldLimit: Boolean)

    /** The player picked [setting] for [packageName] in root mode's home. */
    fun picked(context: Context, setting: TestedSetting, packageName: String) = mark(context, setting, packageName, PLAYER)

    /** The value the module has for [setting] came from the list. */
    fun tested(context: Context, setting: TestedSetting, packageName: String): Boolean =
        chooser(context, setting, packageName) == LIST

    /**
     * Brings the module in line with the list for the games in [installed]
     * (package to version code). True when a value changed. Blocking.
     */
    fun apply(
        context: Context,
        state: RootModule.State,
        installed: Map<String, Long>,
        facts: (List<TestedGame>) -> Map<String, Facts> = ::read,
        set: (TestedSetting, String, Boolean) -> Boolean = ::set,
    ): Boolean {
        val games = installed.mapNotNull { (name, version) -> TestedGames.find(name, version) }
        // Also a game that is gone, or whose version is no longer the tested one: what the list set there goes.
        val names = games.mapTo(mutableSetOf()) { it.packageName } +
            prefs(context).all.filterValues { it == LIST }.keys.map { it.substringAfter('.') }
        if (names.isEmpty()) {
            return false
        }
        val known = if (games.isEmpty()) emptyMap() else facts(games)
        var changed = false
        for (name in names) {
            val seen = known[name]
            if (seen == null && games.any { it.packageName == name }) {
                continue
            }
            for (setting in SETTINGS) {
                val kept = if (setting == TestedSetting.OFFLINE) name in state.offline else name == FpsLimit.PACKAGE && state.sixtyFps != null
                val on = if (setting == TestedSetting.OFFLINE) kept else kept && state.sixtyFps == true
                val chooser = chooser(context, setting, name)
                // From before this list, or set in a root shell.
                val before = chooser == null && (kept || setting == TestedSetting.SIXTY_FPS && seen?.oldLimit == true)
                if (before) {
                    mark(context, setting, name, PLAYER)
                }
                if (before || chooser == PLAYER) {
                    continue
                }
                if (setting == TestedSetting.SIXTY_FPS && on && seen?.tooSlow == true) {
                    TestedSettings.tooSlow(context, setting, name)
                }
                val wanted = TestedSettings.decide(context, setting, name, installed[name] ?: -1, own = null) {
                    it in seen?.files.orEmpty()
                }.on
                val key = "${setting.key}.$name"
                if (wanted == on || key in refused) {
                    continue
                }
                if (set(setting, name, wanted)) {
                    mark(context, setting, name, LIST)
                    ArmbatLog.i(TAG, "settings: root mode: $name: ${setting.key} ${if (wanted) "on (tested setting)" else "off again"}")
                    changed = true
                } else {
                    refused += key
                    ArmbatLog.w(TAG, "settings: root mode: the module did not take ${setting.key} for $name")
                }
            }
        }
        return changed
    }

    private fun set(setting: TestedSetting, packageName: String, on: Boolean): Boolean = when (setting) {
        TestedSetting.SIXTY_FPS -> RootModule.setSixtyFps(on)
        TestedSetting.OFFLINE -> RootModule.setOffline(packageName, on)
        TestedSetting.SHARP -> false
    }

    private fun read(games: List<TestedGame>): Map<String, Facts> {
        val answer = RootShell.run(script(games, android.os.Process.myUid() / 100_000)) ?: return emptyMap()
        return parse(games, answer)
    }

    /**
     * One line `<package> <what>` for everything found: a file's place in
     * [TestedGame.files], "slow" for the mark ModuleFixes left, "limit" for a
     * 60 fps switch from an app before 0.1.8, "seen" for the game itself. The
     * files are the games' own, so only regular ones are read, and a few bytes.
     */
    internal fun script(games: List<TestedGame>, user: Int, data: String = "/data"): String = games.joinToString("\n", postfix = "\ntrue") { game ->
        val name = game.packageName
        val own = "$data/user/$user/$name/files"
        val lines = mutableListOf(
            "echo '$name seen'",
            "[ -f '$own/${SlowGame.MARK}' ] && echo '$name slow'",
            "[ -f '$own/$OLD_LIMIT' ] && echo '$name limit'",
        )
        game.files.forEachIndexed { index, file ->
            val path = when (file.place) {
                GameFile.Place.FILES -> own
                GameFile.Place.EXTERNAL_FILES -> "$data/media/$user/Android/data/$name/files"
                GameFile.Place.OBB -> "$data/media/$user/Android/obb/$name"
            } + "/" + file.path
            val same = file.text?.let { " && [ \"$(head -c ${it.length + 1} '$path')\" = '$it' ]" }.orEmpty()
            lines += "[ -f '$path' ]$same && echo '$name $index'"
        }
        lines.joinToString("\n")
    }

    internal fun parse(games: List<TestedGame>, answer: String): Map<String, Facts> {
        val lines = answer.lineSequence().toSet()
        return games.filter { "${it.packageName} seen" in lines }.associate { game ->
            game.packageName to Facts(
                files = game.files.filterIndexedTo(mutableSetOf()) { index, _ -> "${game.packageName} $index" in lines },
                tooSlow = "${game.packageName} slow" in lines,
                oldLimit = "${game.packageName} limit" in lines,
            )
        }
    }

    private fun chooser(context: Context, setting: TestedSetting, packageName: String): String? =
        prefs(context).getString("${setting.key}.$packageName", null)

    private fun mark(context: Context, setting: TestedSetting, packageName: String, who: String) {
        prefs(context).edit().putString("${setting.key}.$packageName", who).apply()
    }

    private fun prefs(context: Context) = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE)
}
