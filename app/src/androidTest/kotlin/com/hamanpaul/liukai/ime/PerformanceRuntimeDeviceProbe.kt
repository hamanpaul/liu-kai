package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import android.system.Os
import com.hamanpaul.liukai.doctor.DoctorExportTarget
import com.hamanpaul.liukai.performance.InputPerformanceRecorder
import com.hamanpaul.liukai.performance.InputPerformanceStore
import com.hamanpaul.liukai.performance.PerformanceClearIntent
import com.hamanpaul.liukai.performance.PerformanceOperation
import com.hamanpaul.liukai.performance.PerformancePreparedExport
import com.hamanpaul.liukai.performance.PerformanceRuntime
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.nio.channels.FileChannel
import java.nio.file.StandardOpenOption
import java.util.zip.ZipInputStream

/** ART component tests with real Store JSON/files. This is not a Service or release timing probe. */
internal object PerformanceRuntimeDeviceProbe {
    fun run(inst: Instrumentation): String {
        val root = Files.createTempDirectory(inst.targetContext.cacheDir.toPath(), "performance-runtime-").toFile()
        var cases = 0
        fun fixture(label: String, block: (Fixture) -> Unit) {
            val folder = File(root, label).apply { check(mkdir()) }
            block(Fixture(folder))
            cases++
        }
        try {
            fixture("recover-status") { f ->
                check(f.runtime.recover())
                check(!f.status().writerStale && !f.runtime.collectionFailed)
                f.runtime.markBusy()
                check(f.status().writerStale)
                f.now += 10L
                f.runtime.finishWriterOperation()
                check(!f.status().writerStale && f.status().lastProgressElapsedNs == f.now)
            }
            fixture("immutable-wrong-token") { f ->
                f.append()
                val a = f.prepare()
                val captured = a.files.associate { it.name to File(f.directory, it.name).readBytes() }
                f.append()
                val untouched = Target()
                check(f.runtime.save(a.token + 1L, untouched, 1L, false).failure == InputPerformanceStore.Failure.STALE_SNAPSHOT)
                check(f.runtime.cancel(a.token + 1L, 1L, false).failure == InputPerformanceStore.Failure.STALE_SNAPSHOT)
                check(untouched.validations == 0 && f.status().prepared)
                val saved = Target()
                check(f.runtime.save(a.token, saved, 1L, false).success && saved.closed)
                val zip = unzip(saved.bytes.toByteArray())
                check(zip.keys == captured.keys + "manifest.json")
                captured.forEach { (name, bytes) -> check(zip.getValue(name).contentEquals(bytes)) }
                check(!f.status().prepared)
                val b = f.prepare()
                check(b.token > a.token && b.summary.sampleCount > a.summary.sampleCount)
                check(f.runtime.cancel(b.token, 1L, false).success && !f.status().prepared)
            }
            // Real provider behaviors: false validation, IO/revoked validation, null/open
            // failure, write failure, and close+discard failure. Every failed export is retryable.
            for (fault in 0..6) fixture("provider-$fault") { f ->
                f.append()
                val p = f.prepare()
                val target = Target(fault)
                val failed = f.runtime.save(p.token, target, 1L, false)
                check(!failed.success && failed.operation == PerformanceOperation.SAVE)
                check(failed.failure == if (fault == 0) InputPerformanceStore.Failure.INVALID_DATA else InputPerformanceStore.Failure.IO)
                check(!failed.toString().contains("private-provider-detail"))
                check(!f.runtime.collectionFailed && f.status().prepared)
                check(target.discards == if (fault >= 5) 1 else 0)
                f.append() // An export failure must not prevent subsequent numeric collection.
                check(f.status().capturing)
                val retry = Target()
                check(f.runtime.save(p.token, retry, 1L, false).success && retry.closed)
                check(f.status().failure == null)
            }
            fixture("serial-and-requested-clear") { f ->
                f.append()
                val a = f.prepare()
                val unused = Target()
                check(f.runtime.save(a.token, unused, 2L, false).failure == InputPerformanceStore.Failure.STALE_SNAPSHOT)
                check(!f.status().prepared && unused.validations == 0)
                val b = f.prepare()
                check(f.runtime.save(b.token, unused, 1L, true).failure == InputPerformanceStore.Failure.STALE_SNAPSHOT)
                check(!f.status().prepared && unused.validations == 0)
            }
            fixture("expiry-and-negative-readback") { f ->
                f.append()
                val a = f.prepare()
                f.now = a.expiresAtElapsedMs * 1_000_000L
                check(!f.status().prepared)
                val unused = Target()
                check(f.runtime.save(a.token, unused, 1L, false).failure == InputPerformanceStore.Failure.STALE_SNAPSHOT)
                val b = f.prepare()
                f.now = -1L
                check(f.runtime.cancel(b.token, 1L, false).failure == InputPerformanceStore.Failure.STALE_SNAPSHOT)
                check(!f.status().prepared && unused.validations == 0)
            }
            fixture("invalid-prepare-clock") { f ->
                f.append()
                f.now = -1L
                val failed = f.runtime.prepare(1L, false)
                check(failed.failure == InputPerformanceStore.Failure.INVALID_DATA && f.runtime.collectionFailed)
                check(!f.status().capturing)
                f.now = 100_000_000L
                check(f.runtime.recover() && !f.runtime.collectionFailed)
                val fresh = f.prepare()
                check(f.runtime.cancel(fresh.token, 1L, false).success)
                // 時鐘自己丟例外時，也只記成失敗，不會穿出寫入迴圈。
                var broken = false
                val fragile = PerformanceRuntime(f.directory,
                    InputPerformanceStore.Build("0.0.0", "0000000", "development-synthetic"), {
                        check(!broken) { "synthetic clock failure" }
                        f.now
                    })
                check(fragile.recover())
                broken = true
                val rejected = fragile.prepare(1L, false)
                check(rejected.failure == InputPerformanceStore.Failure.INVALID_DATA && rejected.prepared == null)
                check(fragile.collectionFailed)
                broken = false
                check(fragile.recover() && !fragile.collectionFailed)
            }
            fixture("corrupt-retention") { f ->
                f.append()
                val owned = f.directory.listFiles()!!.single { it.name.endsWith("-context.json") }
                owned.writeText("{malformed")
                val failed = f.runtime.prepare(1L, false)
                check(failed.failure == InputPerformanceStore.Failure.CORRUPT_DATA && f.runtime.collectionFailed)
                check(!f.runtime.recover())
                check(f.runtime.clear() && !f.runtime.collectionFailed)
                check(f.status().summary.fileCount == 0 && f.status().summary.rawBytes == 0L)
            }
            fixture("partial-clear") { f ->
                f.append()
                val blocked = File(f.directory, "input-performance-${"f".repeat(32)}-spans.json").apply { check(mkdir()) }
                val child = File(blocked, "owned-test-blocker").apply { writeText("fixed test blocker") }
                check(!f.runtime.clear())
                check(f.runtime.collectionFailed && f.status().pendingClear && !f.status().capturing)
                check(!f.runtime.recover())
                check(f.runtime.prepare(1L, false).failure == InputPerformanceStore.Failure.STALE_SNAPSHOT)
                check(child.delete() && blocked.delete())
                f.append() // 清除還沒完成時，寫得進去也不代表可以恢復收集。
                check(f.runtime.collectionFailed && f.status().pendingClear && !f.status().capturing)
                check(f.runtime.clear() && !f.runtime.collectionFailed && !f.status().pendingClear)
                f.append()
                check(f.status().summary.sampleCount == 1L)
            }
            fixture("durable-intent") { f ->
                val intent = PerformanceClearIntent(f.root)
                check(!intent.exists())
                intent.begin()
                check(intent.exists())
                check(File(f.root, "doctor-performance-clear.pending").readText() == "liukai-combined-clear-v1\n")
                intent.begin() // A retry rewrites the same fixed intent, not another transaction.
                intent.complete()
                check(!intent.exists())
            }
            fixture("intent-parent-sync-failure") { f ->
                val intent = PerformanceClearIntent(f.root)
                val marker = File(f.root, "doctor-performance-clear.pending")
                intent.begin()
                val originalMode = Os.stat(f.root.absolutePath).st_mode and 0xfff
                val originalInode = Os.stat(marker.absolutePath).st_ino
                // Holding the unlinked old inode prevents immediate inode reuse. A different
                // inode at this path proves deletion succeeded and the recovery marker is new.
                FileChannel.open(marker.toPath(), StandardOpenOption.READ).use {
                    try {
                        Os.chmod(f.root.absolutePath, 0xC0) // POSIX 0300: owner write+execute, no read.
                        check(!f.root.canRead() && f.root.canWrite() && f.root.canExecute())
                        val failure = runCatching { intent.complete() }.exceptionOrNull()
                        check(failure is IOException) { "parent directory fsync failure was not surfaced" }
                        check(intent.exists() && Os.stat(marker.absolutePath).st_ino != originalInode) {
                            "failed durable completion did not recreate its fixed pending-clear intent"
                        }
                        check(marker.readText() == "liukai-combined-clear-v1\n")
                    } finally { Os.chmod(f.root.absolutePath, originalMode) }
                }
                intent.complete()
                check(!intent.exists())
            }
            return "Performance runtime actual JSON/files/provider/control boundaries verified: $cases cases."
        } finally { root.deleteRecursively() }
    }

    private class Fixture(val root: File) {
        var now = 1_000_000L
        val directory = File(root, "performance")
        val recorder = InputPerformanceRecorder({ now }).apply {
            start(InputPerformanceRecorder.Mode.BENCHMARK_OFF)
            onFieldChanged(ordinary = true, focused = true)
        }
        val runtime = PerformanceRuntime(directory,
            InputPerformanceStore.Build("0.0.0", "0000000", "development-synthetic"), { now })
        fun append() {
            val action = checkNotNull(recorder.beginAction(InputPerformanceRecorder.Source.HARDWARE))
            now++
            check(recorder.recordMeasured(action, InputPerformanceRecorder.Phase.LOOKUP, action.startNs, 1L))
            check(runtime.append(checkNotNull(recorder.drainBatch(force = true))))
        }
        fun prepare(): PerformancePreparedExport {
            val result = runtime.prepare(1L, false)
            check(result.success && result.operation == PerformanceOperation.PREPARE)
            return checkNotNull(result.prepared)
        }
        fun status() = runtime.status(recorder.snapshot(), capturing = true, clearRequested = false)
    }

    private class Target(private val fault: Int = -1) : DoctorExportTarget {
        val bytes = ByteArrayOutputStream()
        var validations = 0
        var discards = 0
        var closed = false
        override fun validate(): Boolean {
            validations++
            if (fault == 1) throw IOException("private-provider-detail")
            if (fault == 2) throw SecurityException("private-provider-detail")
            return fault != 0
        }
        override fun open(): OutputStream? {
            if (fault == 3) return null
            if (fault == 4) throw IOException("private-provider-detail")
            return object : OutputStream() {
                override fun write(value: Int) {
                    if (fault == 5) throw IOException("private-provider-detail")
                    bytes.write(value)
                }
                override fun close() {
                    closed = true
                    if (fault == 6) throw IOException("private-provider-detail")
                }
            }
        }
        override fun discard() {
            discards++
            if (fault == 6) throw IOException("private-provider-detail")
        }
    }

    private fun unzip(bytes: ByteArray): Map<String, ByteArray> = buildMap {
        ZipInputStream(bytes.inputStream()).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                check(entry.name !in this)
                put(entry.name, zip.readBytes())
                zip.closeEntry()
            }
        }
    }
}
