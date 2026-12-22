// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.content.Context
import android.net.Uri
import android.provider.OpenableColumns
import android.content.ContentProvider
import android.content.ContentValues
import android.database.Cursor
import android.database.MatrixCursor
import android.os.ParcelFileDescriptor
import java.io.File
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.annotation.Config

/** What the user reads after an import, in both full languages, and how a picked document is opened. */
@RunWith(RobolectricTestRunner::class)
@Config(sdk = [31])
class ImportTextTest {
    private val context: Context get() = RuntimeEnvironment.getApplication()
    private val app = ApkInfo("/x.apk", "Game", "com.example.game", "1", 0, emptyList(), emptyList(), null)
    private val problems = listOf(
        ImportProblem.Unreadable,
        ImportProblem.Encrypted,
        ImportProblem.Incomplete,
        ImportProblem.UnnamedExpansion,
        ImportProblem.Only64Bit,
        ImportProblem.OtherProcessor(listOf("x86")),
        ImportProblem.NewerAndroid(36),
        ImportProblem.NoRoom(2_000_000_000, 5_000_000),
        ImportProblem.NotSaved,
    )

    private fun texts(): List<String> = problems.map { importProblemText(context, it) } +
        GameNote.entries.map { gameNoteText(context, it) } +
        listOf(
            ImportResult.Duplicate(app),
            ImportResult.Expansions("com.example.game", app),
            ImportResult.Expansions("com.example.game", null),
            ImportResult.Refused("a.apk", ImportProblem.Only64Bit),
        ).flatMap { importNotice(context, listOf(it))!!.toList() } +
        listOf(
            R.string.import_title, R.string.import_reading, R.string.import_several, R.string.empty_hint,
            R.string.add_game, R.string.back, R.string.search_empty, R.string.clear_search, R.string.close_search,
        ).map(context::getString)

    @Test
    fun chineseHasEveryText() {
        RuntimeEnvironment.setQualifiers("en")
        val english = texts()
        RuntimeEnvironment.setQualifiers("zh")
        for ((en, zh) in english.zip(texts())) {
            assertNotEquals(en, zh)
        }
    }

    @Test
    fun namesTheAndroidVersion() {
        assertTrue("Android 16 " in importProblemText(context, ImportProblem.NewerAndroid(36)))
        assertTrue("Android 12L " in importProblemText(context, ImportProblem.NewerAndroid(32)))
    }

    @Test
    fun anAddedGameNeedsNoNotice() {
        assertNull(importNotice(context, listOf(ImportResult.Added(app))))
        val several = importNotice(
            context,
            listOf(
                ImportResult.Refused("a.apk", ImportProblem.Only64Bit),
                ImportResult.Added(app),
                ImportResult.Refused("b.apk", ImportProblem.Unreadable),
            ),
        )
        assertTrue("a.apk" in several!!.second && "b.apk" in several.second)
    }

    /** A document whose URI says nothing about its name, as the system's picker returns. */
    class Documents : ContentProvider() {
        override fun onCreate() = true
        override fun getType(uri: Uri) = "application/octet-stream"
        override fun insert(uri: Uri, values: ContentValues?): Uri? = null
        override fun update(uri: Uri, values: ContentValues?, where: String?, args: Array<String>?) = 0
        override fun delete(uri: Uri, where: String?, args: Array<String>?) = 0
        override fun query(
            uri: Uri,
            columns: Array<String>?,
            where: String?,
            args: Array<String>?,
            order: String?,
        ): Cursor = MatrixCursor(arrayOf(OpenableColumns.DISPLAY_NAME)).apply { addRow(arrayOf("main.1.a.b.obb")) }

        override fun openFile(uri: Uri, mode: String): ParcelFileDescriptor =
            ParcelFileDescriptor.open(File(context!!.cacheDir, "doc"), ParcelFileDescriptor.MODE_READ_ONLY)
    }

    @Test
    fun opensAPickedDocument() {
        val content = ByteArray(300) { it.toByte() }
        File(context.cacheDir, "doc").writeBytes(content)
        Robolectric.setupContentProvider(Documents::class.java, "docs")

        val picked = Library(context).picked(Uri.parse("content://docs/42"))
        assertEquals("main.1.a.b.obb", picked.name)
        picked.open().use {
            assertEquals(300L, it.size)
            assertArrayEquals(content, it.data!!.stream().readBytes())
        }
    }
}
