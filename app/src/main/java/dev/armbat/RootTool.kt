// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

/**
 * The root tool that runs the module: KernelSU, Magisk or APatch. The module
 * finds it the same way (module/ksu/common.sh, tb32_root_tool) and names it in
 * its status file; its switch and its manager differ per tool
 * (module/phone/toggle.sh).
 */
enum class RootTool(
    /** The tool's name in the app's texts. */
    val label: String,
    /** The tool's own value in the status file and in TB32_ROOT_TOOL. */
    val id: String,
    /** The manager apps under their own package names. */
    val packages: List<String>,
    /** A manager hidden under a random package name keeps its label. */
    private val managerLabel: Regex,
) {
    KSU(
        "KernelSU",
        "ksu",
        listOf("me.weishu.kernelsu", "com.rifsxd.ksunext", "com.sukisu.ultra"),
        Regex("""^(?:kernelsu|sukisu)""", RegexOption.IGNORE_CASE),
    ),
    MAGISK("Magisk", "magisk", listOf("com.topjohnwu.magisk"), Regex("""^magisk""", RegexOption.IGNORE_CASE)),
    APATCH("APatch", "apatch", listOf("me.bmax.apatch"), Regex("""^apatch""", RegexOption.IGNORE_CASE)),
    ;

    /**
     * The root script that turns module [module] on or off for the next boot,
     * as the tool's manager does: `ksud` and `apd` have a command for it;
     * Magisk's switch only adds or removes the module's `disable` file.
     */
    fun switchScript(module: String, on: Boolean): String {
        val verb = if (on) "enable" else "disable"
        return when (this) {
            KSU -> "ksud module $verb $module"
            APATCH -> "/data/adb/apd module $verb $module"
            MAGISK -> if (on) "rm -f /data/adb/modules/$module/disable" else "touch /data/adb/modules/$module/disable"
        }
    }

    fun isManager(label: CharSequence): Boolean = managerLabel.containsMatchIn(label)

    companion object {
        /**
         * The shell lines that print `tb32.tool=<id>`: the status file's
         * "root tool:" line from this boot, else the tool's own files, in
         * common.sh's order (APatch, KernelSU, Magisk).
         */
        const val PROBE = """t=${'$'}(sed -n 's/^root tool: \([a-z]*\).*/\1/p' /data/adb/throwback32/status.txt 2>/dev/null | head -n 1)
if [ -z "${'$'}t" ] || [ "${'$'}t" = none ]; then
  if [ -e /data/adb/apd ]; then t=apatch
  elif [ -e /data/adb/ksud ] || [ -e /data/adb/ksu/bin/ksud ]; then t=ksu
  elif [ -e /data/adb/magisk/magisk ] || [ -e /data/adb/magisk/magiskpolicy ]; then t=magisk
  fi
fi
echo "tb32.tool=${'$'}t""""

        fun of(id: String?): RootTool? = entries.firstOrNull { it.id == id?.trim() }

        /**
         * The manager to open among installed apps (package name to label):
         * [tool]'s own package, else an app labelled like it. Without a known
         * tool (root not allowed yet), the first manager of any tool.
         */
        fun manager(installed: List<Pair<String, CharSequence>>, tool: RootTool?): Pair<RootTool, String>? {
            val tools = tool?.let { listOf(it) } ?: entries
            for (candidate in tools) {
                candidate.packages.firstOrNull { name -> installed.any { it.first == name } }
                    ?.let { return candidate to it }
            }
            for (candidate in tools) {
                installed.firstOrNull { candidate.isManager(it.second) }?.let { return candidate to it.first }
            }
            return null
        }
    }
}
