// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

/** A switch of a game's page that [TestedGames] can turn on. */
internal enum class TestedSetting(
    /** Its name in the log and in what is stored. */
    val key: String,
    /** Costs speed: only a fast phone gets it, and a phone that turns out too slow loses it again. */
    val heavy: Boolean,
) {
    /** Asphalt 8's 60 fps ([FpsLimit]). */
    SIXTY_FPS("60fps", heavy = true),

    /** "Sharp picture" ([GuestScreen.sharp]). It does nothing for a game that targets Android 6 or later. */
    SHARP("sharp", heavy = true),

    /** "Play offline" ([GuestOffline]), once the game's files are on the phone. */
    OFFLINE("offline", heavy = false),
}

/** A file that proves a game's data is on the phone whole. */
internal data class GameFile(
    val place: Place,
    val path: String,
    /** What the file says; null when it only has to be there. */
    val text: String? = null,
) {
    enum class Place {
        /** Context.getFilesDir */
        FILES,

        /** Context.getExternalFilesDir */
        EXTERNAL_FILES,

        /** Context.getObbDir */
        OBB,
    }
}

/** The settings a game was tested with. */
internal data class TestedGame(
    val packageName: String,
    /** The version codes tested. */
    val versions: LongRange,
    val settings: Set<TestedSetting>,
    /** With all of them on the phone the game needs no download, and [TestedSetting.OFFLINE] may be on. */
    val files: List<GameFile> = emptyList(),
    /** Its data only exists as an old copy, which Unity would delete for its age ([UnityCache]). */
    val oldUnityCache: Boolean = false,
)

/**
 * The games we tested, and the settings each of them starts with by itself
 * ([TestedSettings] has the rules). Only from a test on a phone, and only what
 * differs from the default. DEVELOPING.md says how to add one.
 *
 * All fps were measured on a OnePlus 13 at 1080 with widescreen on.
 */
internal object TestedGames {
    val all: List<TestedGame> = listOf(
        // Asphalt 8 3.9.0j. 60 fps: 59.3 in a race, which runs about 5% slower than real time. Offline: with a network it
        // hangs at the age question, without one it races (2026-12). It downloads 1.4 GB first, in parts that have their
        // full size from the start. Only a whole download makes the game write its version into prefs/gl_ver.
        TestedGame(
            FpsLimit.PACKAGE,
            39029L..39029L,
            setOf(TestedSetting.SIXTY_FPS, TestedSetting.OFFLINE),
            listOf(
                GameFile(GameFile.Place.FILES, "prefs/gl_ver", "39029"),
                GameFile(GameFile.Place.EXTERNAL_FILES, FpsLimit.FILE),
            ),
        ),
        // Angry Birds Go 1.0.1. With a network it stops at "Download failed", without one it races (2026-12-24).
        TestedGame("com.rovio.angrybirdsgo", 4L..4L, setOf(TestedSetting.OFFLINE), obb("com.rovio.angrybirdsgo", 4)),
        // Defenders & Dragons 1.0.3: 59.7 fps over a minute of battle (2026-12-28).
        TestedGame("com.glu.prt", 103L..103L, setOf(TestedSetting.SHARP)),

        // Below: played sharp and offline on 2026-12-29, their start with a network was not tried.
        // Batman: Arkham Origins 1.3.0: 60.2 fps in a fight.
        sharpOffline("com.wb.goog.batman.brawler2013", 3030),
        // Frontline Commando: D-Day 3.0.4: 59.9 fps in the first fight.
        sharpOffline("com.glu.flcn_new", 304),
        // Frontline Commando 1.1.1: the first fight, offline (2026-12-29). Never "Sharp picture": its data has the intro film
        // for a small screen only, and on one wider than about 1024 the game deletes that film and asks for the other.
        TestedGame(
            "com.glu.modwarsniper",
            111L..111L,
            setOf(TestedSetting.OFFLINE),
            listOf(
                GameFile(GameFile.Place.EXTERNAL_FILES, "intro.3gp"),
                GameFile(GameFile.Place.EXTERNAL_FILES, "editor_menu.bytes"),
                GameFile(GameFile.Place.EXTERNAL_FILES, "UnityCache/Shared/9adc6b8601869fd8ba405487d670c3af561925f6/__info"),
            ),
            oldUnityCache = true,
        ),
        // RoboCop 3.0.6: 58.8 fps in the first lesson.
        sharpOffline("com.glu.robocop", 1309),
        // Deer Hunter Reloaded 3.8.2: 59 fps.
        sharpOffline("com.glu.deerhuntnew", 382),
        // Samurai vs Zombies Defense 2 2.1.0: 58.3 fps in the first wave.
        sharpOffline("com.glu.samuzombie2", 210),
        // Gun Bros 2 1.2.3: 59.1 fps.
        sharpOffline("com.glu.gunbros2", 123),
        // Frontline Commando 2 3.0.3: 59.5 fps. The APK holds all its data.
        TestedGame("com.glu.flc2", 3030L..3030L, setOf(TestedSetting.SHARP, TestedSetting.OFFLINE)),
        // Punch Quest 1.2.5: 60 fps. The APK holds all its data.
        TestedGame("com.noodlecake.punchquest", 18L..18L, setOf(TestedSetting.SHARP, TestedSetting.OFFLINE)),
        // Assassin's Creed Pirates 2.9.1: 30.2 fps, its own limit. It draws at 1080 by itself.
        TestedGame("com.ubisoft.assassin.pirates", 253L..253L, setOf(TestedSetting.OFFLINE), obb("com.ubisoft.assassin.pirates", 253)),
    )

    /** The entry for this version of [packageName], or null: then nothing is known about it. */
    fun find(packageName: String, versionCode: Long): TestedGame? =
        all.firstOrNull { it.packageName == packageName && versionCode in it.versions }

    private fun sharpOffline(packageName: String, versionCode: Int) = TestedGame(
        packageName,
        versionCode.toLong()..versionCode.toLong(),
        setOf(TestedSetting.SHARP, TestedSetting.OFFLINE),
        obb(packageName, versionCode),
    )

    /** The game's data file, whose name carries the version it belongs to. */
    private fun obb(packageName: String, versionCode: Int) =
        listOf(GameFile(GameFile.Place.OBB, "main.$versionCode.$packageName.obb"))
}
