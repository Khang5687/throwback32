// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import java.io.File
import javax.xml.parsers.DocumentBuilderFactory
import org.junit.Assert.assertEquals
import org.junit.Test
import org.w3c.dom.Element

/** A player who picks one of the app's languages reads no English: each file has every string, with the same blanks. */
class TranslationsTest {
    /** The plural forms each language needs for the counts the app can show. */
    private val languages = mapOf(
        "es" to setOf("one", "other"),
        "hi" to setOf("one", "other"),
        "ru" to setOf("one", "few", "many", "other"),
        "zh" to setOf("other"),
    )

    private class Text(val translatable: Boolean, val forms: Map<String, String>)

    private fun read(folder: String): Map<String, Text> {
        // Unit tests run in the module's folder.
        val file = File("src/main/res/$folder/strings.xml")
        val root = DocumentBuilderFactory.newInstance().newDocumentBuilder().parse(file).documentElement
        return root.elements().associate { element ->
            val forms = if (element.tagName == "plurals") {
                element.elements().associate { it.getAttribute("quantity") to it.textContent }
            } else {
                mapOf("" to element.textContent)
            }
            element.getAttribute("name") to Text(element.getAttribute("translatable") != "false", forms)
        }
    }

    private fun Element.elements() = (0 until childNodes.length).mapNotNull { childNodes.item(it) as? Element }

    /** The blanks the app fills in, and the line breaks. A language may reorder them. */
    private fun blanks(text: String) = Regex("""%(\d+\$)?[sd]|%%|\\n""").findAll(text).map { it.value }.sorted().toList()

    @Test
    fun everyLanguageHasEveryString() {
        val english = read("values")
        val wanted = english.filterValues { it.translatable }
        val wrong = mutableListOf<String>()
        for ((language, quantities) in languages) {
            val translated = read("values-$language")
            wrong += (wanted.keys - translated.keys).map { "$language: $it is missing" }
            wrong += (translated.keys - wanted.keys).map { "$language: $it is not to be translated" }
            for ((name, text) in translated) {
                val source = wanted[name] ?: continue
                val plural = "" !in source.forms
                val needed = if (plural) quantities else setOf("")
                wrong += (needed - text.forms.keys).map { "$language: $name has no \"$it\" form" }
                val blanks = blanks(source.forms[if (plural) "other" else ""].orEmpty())
                for ((form, value) in text.forms) {
                    if (blanks(value) != blanks) wrong += "$language: $name $form has ${blanks(value)}, English has $blanks"
                }
            }
        }
        assertEquals("", wrong.joinToString("\n"))
    }
}
