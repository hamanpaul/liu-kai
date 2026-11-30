package com.hamanpaul.liukai.analysis

import android.content.Context
import android.os.Handler
import android.os.Looper
import java.io.File
import java.util.concurrent.Executor

/** One process-wide controller shared by the IME and analysis settings. */
internal object AnalysisRuntime {
    private var controller: AndroidAnalysisController? = null

    fun get(context: Context): AndroidAnalysisController {
        val mainLooper = Looper.getMainLooper()
        check(Looper.myLooper() === mainLooper) { "analysis runtime requires the main thread" }
        val current = controller ?: create(context.applicationContext, Handler(mainLooper)).also { controller = it }
        val state = current.state
        if (!state.ready && !state.pending) current.start { }
        return current
    }

    private fun create(appContext: Context, mainHandler: Handler): AndroidAnalysisController =
        AndroidAnalysisController(
            store = AnalysisStore(File(appContext.filesDir, "analysis")),
            mainExecutor = Executor { command -> check(mainHandler.post(command)) { "analysis callback rejected" } },
            worker = ScheduledAnalysisWorker(),
            nowUtcMs = System::currentTimeMillis,
        )
}
