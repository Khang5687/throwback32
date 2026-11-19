// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import dalvik.system.BaseDexClassLoader
import dalvik.system.DexFile
import java.io.File
import java.io.IOException
import java.lang.reflect.Field
import java.lang.reflect.Method
import java.util.Collections
import java.util.IdentityHashMap

/**
 * Dex the archive adds to its own class loader's path by reflection.
 *
 * Facebook's dex store (OdexSchemeOreo.threadSafeAddDexPath) puts its
 * secondary dex in a zip, builds elements for it with
 * DexPathList.makeDexElements and writes them into the guest loader's
 * dexElements. No DexClassLoader is built and no DexFile.loadClass call is
 * made, so neither [GuestDexClassLoader] nor [GuestDexFiles] sees that dex:
 * its classes reached the platform unrewritten, and Facebook's
 * PendingIntent.getActivity without a mutability flag threw on a pool thread.
 *
 * The guest loader calls [sync] before each class it looks for on its own
 * path. When the element array is not the one last seen, each element that
 * was not there at launch gets its rewrite ([GuestDexRuntime.patchesOf]) as
 * elements of its own, just ahead of it, as a launch puts a patch ahead of
 * the dex it shadows. The elements are made the way the archive made its
 * own, so the same platform rules apply to both.
 */
internal class GuestDexElements(private val loader: BaseDexClassLoader) {

    private class Reflected(
        val pathList: Any,
        val elements: Field,
        val elementType: Class<*>,
        val dexFile: Field,
        val make: Method,
    )

    private val reflected: Reflected? = runCatching {
        val pathList = GuestReflection.getDeclaredField(BaseDexClassLoader::class.java, "pathList")
            .apply { isAccessible = true }
            .get(loader)!!
        val type = pathList.javaClass
        val elements = GuestReflection.getDeclaredField(type, "dexElements").apply { isAccessible = true }
        val elementType = elements.type.componentType!!
        Reflected(
            pathList,
            elements,
            elementType,
            GuestReflection.getDeclaredField(elementType, "dexFile").apply { isAccessible = true },
            type.getDeclaredMethod(
                "makeDexElements",
                List::class.java,
                File::class.java,
                List::class.java,
                ClassLoader::class.java,
            ).apply { isAccessible = true },
        )
    }.onFailure {
        ArmbatLog.w(TAG, "guest class path: dex the archive adds itself stays unrewritten: $it")
    }.getOrNull()

    // The element array last seen or written; the launch's own at first.
    @Volatile
    private var seen: Any? = null

    // Every element looked at so far (the launch's own have no rewrite to add).
    private val known: MutableSet<Any> = Collections.newSetFromMap(IdentityHashMap())

    // The rewrites put on the path, and which element each group shadows.
    private val ours: MutableSet<Any> = Collections.newSetFromMap(IdentityHashMap())
    private val patches = IdentityHashMap<Any, List<Any>>()

    init {
        reflected?.let { r ->
            val launch = r.elements.get(r.pathList) as Array<*>
            launch.filterNotNullTo(known)
            seen = launch
        }
    }

    fun sync() {
        val r = reflected ?: return
        if (r.elements.get(r.pathList) === seen) {
            return
        }
        synchronized(this) {
            val now = r.elements.get(r.pathList) as Array<*>
            if (now === seen) {
                return
            }
            val next = splice(now.filterNotNull(), known, ours, patches) { rewrite(r, it) }
            if (next == null) {
                seen = now
                return
            }
            val array = java.lang.reflect.Array.newInstance(r.elementType, next.size)
            next.forEachIndexed { index, element -> java.lang.reflect.Array.set(array, index, element) }
            r.elements.set(r.pathList, array)
            seen = array
        }
    }

    private fun rewrite(r: Reflected, element: Any): List<Any> = runCatching {
        val dex = r.dexFile.get(element) as DexFile? ?: return@runCatching emptyList()
        val file = dex.name?.let(::File)?.takeIf { it.isFile } ?: return@runCatching emptyList()
        val files = GuestDexRuntime.patchesOf(file)
        if (files.isEmpty()) {
            return@runCatching emptyList()
        }
        val suppressed = ArrayList<IOException>()
        val made = (r.make.invoke(null, files, null, suppressed, loader) as Array<*>).filterNotNull()
        suppressed.forEach { ArmbatLog.w(TAG, "guest class path: rewrite of ${file.absolutePath}: $it") }
        ArmbatLog.i(TAG, "guest class path: ${file.absolutePath} added by the archive, ${made.size} rewrite(s) ahead of it")
        made
    }.onFailure {
        ArmbatLog.w(TAG, "guest class path: element added by the archive stays unrewritten: $it")
    }.getOrDefault(emptyList())

    companion object {
        private const val TAG = "Armbat"

        /**
         * The element list with each element's rewrites just ahead of it, or
         * null when [current] already has them all.
         *
         * An element first seen here is asked [rewrite] once; one in [known]
         * keeps what it got. Rewrites already on the path are dropped and put
         * back, so an archive that writes the array again from a copy it read
         * before ours loses none of them.
         */
        internal fun splice(
            current: List<Any>,
            known: MutableSet<Any>,
            ours: MutableSet<Any>,
            patches: MutableMap<Any, List<Any>>,
            rewrite: (Any) -> List<Any>,
        ): List<Any>? {
            val next = ArrayList<Any>(current.size)
            for (element in current) {
                if (element in ours) {
                    continue
                }
                if (known.add(element)) {
                    rewrite(element).takeIf { it.isNotEmpty() }?.let {
                        patches[element] = it
                        ours.addAll(it)
                    }
                }
                patches[element]?.let(next::addAll)
                next.add(element)
            }
            val same = next.size == current.size && next.indices.all { next[it] === current[it] }
            return if (same) null else next
        }
    }
}
