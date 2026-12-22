package com.hamanpaul.liukai.analysis

import android.content.Context
import android.os.Handler
import android.os.Looper
import java.io.File

/** One process-wide controller shared by the IME and analysis settings. */
internal object AnalysisRuntime {
    private var controller: AndroidAnalysisController? = null

    fun get(context: Context): AndroidAnalysisController {
        check(Looper.myLooper() === Looper.getMainLooper()) { "analysis runtime requires the main thread" }
        val current = controller ?: create(context.applicationContext).also { controller = it }
        if (!current.state.ready && !current.state.pending) current.start { }
        return current
    }

    private fun create(appContext: Context): AndroidAnalysisController {
        val mainHandler = Handler(Looper.getMainLooper())
        return AndroidAnalysisController(
            AnalysisStore(File(appContext.filesDir, "analysis")),
            { command -> check(mainHandler.post(command)) { "analysis callback rejected" } },
            ScheduledAnalysisWorker(),
            System::currentTimeMillis,
        )
    }
}
