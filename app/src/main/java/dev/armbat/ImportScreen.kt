// Throwback32 file, GPL-3.0-or-later; see LICENSE.
package dev.armbat

import android.app.Application
import android.content.Context
import android.net.Uri
import android.os.SystemClock
import android.text.format.Formatter
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.AndroidViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.ensureActive
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * The import that runs, apart from the activity: copying 2 GB takes long
 * enough for the phone to be folded or to turn dark, and both recreate the
 * activity. Leaving the shell for good cancels it.
 */
class ImportModel(application: Application) : AndroidViewModel(application) {
    private var job: Job? = null

    /** Whether an import runs. */
    var running by mutableStateOf(false)
        private set

    /** How much of it is written, or -1 when that is not known. */
    var percent by mutableStateOf(-1)
        private set

    /** What the last import did, until [taken]; empty after a cancel, which may have come after a first game. */
    var results by mutableStateOf<List<ImportResult>?>(null)
        private set

    /** When the pick of the last import reached the app, for the log. */
    var pickedAt = 0L
        private set

    /** Imports [uris] into the library, or with [install] into Android itself (root mode). */
    fun start(uris: List<Uri>, install: Boolean = false) {
        if (running || uris.isEmpty()) {
            return
        }
        pickedAt = SystemClock.elapsedRealtime()
        running = true
        importing = true
        percent = -1
        job = viewModelScope.launch {
            try {
                results = withContext(Dispatchers.IO) {
                    val library = Library(getApplication<Application>())
                    val files = uris.map(library::picked)
                    val check = { ensureActive() }
                    val progress = { done: Long, total: Long ->
                        percent = if (total > 0) (done * 100 / total).toInt() else -1
                    }
                    if (install) {
                        RootInstall.import(getApplication(), files, check, progress)
                    } else {
                        library.import(files, check = check, progress = progress)
                    }
                }
            } catch (cancel: CancellationException) {
                results = emptyList()
                throw cancel
            } finally {
                running = false
                importing = false
            }
        }
    }

    /** Stops the import; it removes what it had written. */
    fun cancel() {
        job?.cancel()
    }

    fun taken() {
        results = null
    }

    companion object {
        /** An import runs in this process; read on a binder thread ([GuestProviderBroker]). */
        @Volatile
        var importing = false
            private set
    }
}

/** The import's progress and its cancel button; a short import never shows it. */
@Composable
internal fun ImportDialog(percent: Int, onCancel: () -> Unit) {
    var shown by remember { mutableStateOf(false) }
    LaunchedEffect(Unit) {
        delay(500)
        shown = true
    }
    if (!shown) {
        return
    }
    AlertDialog(
        // Only the button cancels: a stray tap must not end a long copy.
        onDismissRequest = {},
        title = { Text(stringResource(R.string.import_title)) },
        text = {
            Column {
                if (percent >= 0) {
                    Text(stringResource(R.string.import_copying, percent))
                    Spacer(Modifier.height(16.dp))
                    LinearProgressIndicator(progress = { percent / 100f }, modifier = Modifier.fillMaxWidth())
                } else {
                    Text(stringResource(R.string.import_reading))
                    Spacer(Modifier.height(16.dp))
                    LinearProgressIndicator(modifier = Modifier.fillMaxWidth())
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onCancel) { Text(stringResource(R.string.cancel)) }
        },
    )
}

/** The title and text to tell about [results], or null when the library shows it all. */
internal fun importNotice(context: Context, results: List<ImportResult>): Pair<String, String>? {
    val lines = results.mapNotNull { result ->
        when (result) {
            is ImportResult.Added -> null

            is ImportResult.Duplicate -> context.getString(R.string.error_already_added) to
                context.getString(R.string.error_already_added_detail, result.app.label)

            is ImportResult.Expansions -> context.getString(R.string.import_files_added) to
                if (result.app != null) {
                    context.getString(R.string.import_files_added_detail, result.app.label) +
                        result.app.note?.let { " " + gameNoteText(context, it) }.orEmpty()
                } else {
                    context.getString(R.string.import_files_need_game, result.packageName)
                }

            is ImportResult.Refused -> context.getString(R.string.import_refused, result.name) to
                importProblemText(context, result.problem)
        }
    }
    return if (lines.size > 1) {
        context.getString(R.string.import_several) to
            lines.joinToString("\n\n") { (title, text) -> "$title\n$text" }
    } else {
        lines.firstOrNull()
    }
}

/** One plain sentence that says why, and what to do about it. */
internal fun importProblemText(context: Context, problem: ImportProblem): String = when (problem) {
    ImportProblem.Unreadable -> context.getString(R.string.import_unreadable)
    ImportProblem.Encrypted -> context.getString(R.string.import_encrypted)
    ImportProblem.Incomplete -> context.getString(R.string.import_incomplete)
    ImportProblem.UnnamedExpansion -> context.getString(R.string.import_unnamed_files)
    ImportProblem.Only64Bit -> context.getString(R.string.import_64bit)
    is ImportProblem.OtherProcessor ->
        context.getString(R.string.import_other_processor, problem.abis.joinToString(", "))
    is ImportProblem.NewerAndroid ->
        context.getString(R.string.import_newer_android, androidVersion(problem.sdk))
    is ImportProblem.NoRoom -> context.getString(
        R.string.import_no_room,
        Formatter.formatFileSize(context, problem.needed),
        Formatter.formatFileSize(context, problem.free),
    )
    ImportProblem.NotSaved -> context.getString(R.string.import_not_saved)
    is ImportProblem.NotInstalled -> when {
        RootInstall.NO_GAME in problem.reason -> context.getString(R.string.root_install_no_game)
        "UPDATE_INCOMPATIBLE" in problem.reason || "VERSION_DOWNGRADE" in problem.reason ->
            context.getString(R.string.root_install_other_version)
        "NO_MATCHING_ABIS" in problem.reason -> context.getString(R.string.root_install_off)
        else -> context.getString(R.string.root_install_failed, problem.reason)
    }
}

/** What the library says about a game that is not copied yet, or could not be. */
internal fun gameNoteText(context: Context, note: GameNote): String = context.getString(
    when (note) {
        GameNote.COPYING -> R.string.game_copying
        GameNote.NO_ROOM -> R.string.game_no_room
        GameNote.NOT_SAVED -> R.string.game_not_saved
        GameNote.GONE -> R.string.game_file_gone
        GameNote.CHANGED -> R.string.game_file_changed
        GameNote.DAMAGED -> R.string.game_file_damaged
    },
)

/** [gameNoteText] below a game's name; red when something is wrong. */
@Composable
internal fun GameNoteLine(note: GameNote) {
    Text(
        gameNoteText(LocalContext.current, note),
        color = if (note == GameNote.COPYING) Color.Unspecified else MaterialTheme.colorScheme.error,
    )
}

/** The version a phone's About page shows for an API level the app can meet (it needs 31 itself). */
private fun androidVersion(sdk: Int): String = when (sdk) {
    32 -> "12L"
    in 33..99 -> (sdk - 20).toString()
    else -> "API $sdk"
}
