package com.hamanpaul.liukai.performance

import java.io.File
import java.io.FilterOutputStream
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.StandardCopyOption
import java.security.MessageDigest
import java.util.Collections
import java.util.UUID
import java.util.zip.ZipEntry
import java.util.zip.ZipOutputStream
import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject

/** App-private storage. All operations are serialized by the existing Doctor writer thread. */
internal class InputPerformanceStore(
    private val directory: File,
    private val build: Build,
    private val utcMillis: () -> Long = System::currentTimeMillis,
    private val limits: Limits = Limits(),
) {
    data class Build(val version: String, val sourceCommit: String, val sourceOrigin: String)
    data class Limits(
        val maxDocumentBytes: Int = 262_144,
        val maxTotalBytes: Long = 8_388_608L,
        val maxOwnedFiles: Int = 128,
        val ttlMillis: Long = 604_800_000L,
    )
    enum class Failure { INVALID_DATA, CORRUPT_DATA, LIMIT_EXCEEDED, IO, STALE_SNAPSHOT }
    class StoreException(val failure: Failure) : IOException(failure.name)
    data class FileInfo(val name: String, val sizeBytes: Long, val sha256: String)
    /** Loss is cumulative per retained run/generation, not a lifetime counter. */
    data class Summary(
        val sampleCount: Long,
        val episodeCount: Long,
        val dropped: Long,
        val droppedEpisodes: Long,
        val contendedDropped: Long,
        val rawBytes: Long,
        val fileCount: Int,
    )
    class Snapshot internal constructor(
        documents: Map<String, ByteArray>,
        val summary: Summary,
        internal val owner: Any,
        internal val generation: Long,
    ) {
        private val documents = documents.mapValues { it.value.copyOf() }
        val files: List<FileInfo> = Collections.unmodifiableList(this.documents.map { (name, bytes) ->
            FileInfo(name, bytes.size.toLong(), sha256(bytes))
        })
        internal fun bytesFor(name: String): ByteArray = documents.getValue(name).copyOf()
    }

    private enum class Kind(val wire: String) { BATCH("batch"), SLOW_EPISODE("slow_episode") }
    private data class Span(val mode: InputPerformanceRecorder.Mode, val sampleCount: Int, val dropped: Long)
    private data class PairDocument(
        val base: String,
        val kind: Kind,
        val createdUtcMs: Long,
        val storeRunId: String,
        val generation: Long,
        val span: Span,
        val dropped: Long,
        val droppedEpisodes: Long,
        val contendedDropped: Long,
        val spanBytes: ByteArray,
        val contextBytes: ByteArray,
    ) {
        val spanName get() = "$base-spans.json"
        val contextName get() = "$base-context.json"
        val byteCount get() = spanBytes.size.toLong() + contextBytes.size
    }

    private val storeRunId = randomId()
    private val snapshotOwner = Any()
    private var snapshotGeneration = 0L

    init {
        checkData(limits.maxDocumentBytes in 1..262_144, Failure.INVALID_DATA)
        checkData(limits.maxTotalBytes in 1L..8_388_608L, Failure.INVALID_DATA)
        checkData(limits.maxOwnedFiles in 4..128, Failure.INVALID_DATA)
        checkData(limits.ttlMillis in 1L..604_800_000L, Failure.INVALID_DATA)
        validateBuild(buildJson(build), Failure.INVALID_DATA)
    }

    fun append(
        batch: InputPerformanceRecorder.Batch,
        resources: List<InputPerformanceResources.Sample> = emptyList(),
    ): Summary = io {
        val now = now()
        checkData(batch.generation > 0L && batch.dropped >= 0L && batch.droppedEpisodes >= 0L &&
            batch.contendedDropped in 0L..batch.dropped, Failure.INVALID_DATA)
        checkData(batch.samples.size <= 256 && batch.episodes.size <= 8, Failure.INVALID_DATA)
        checkData(resources.size <= 16, Failure.INVALID_DATA)
        resources.forEach { resource ->
            // Field freshness belongs to the writer's same-round sampler guard, not the store.
            checkData(resource.lease.runGeneration == batch.generation && resource.lease.mode == batch.mode, Failure.INVALID_DATA)
        }
        val incoming = ArrayList<PairDocument>()
        incoming += encode(batch, null, now, resources)
        batch.episodes.forEach { incoming += encode(batch, it, now, emptyList()) }
        incoming.forEach {
            checkData(it.spanBytes.size <= limits.maxDocumentBytes && it.contextBytes.size <= limits.maxDocumentBytes &&
                it.byteCount <= limits.maxTotalBytes / 2L, Failure.LIMIT_EXCEEDED)
        }
        ensureDirectory()
        val existing = readPairs().toMutableList()
        prune(existing, now)
        incoming.forEach { next ->
            makeRoom(existing, next.kind, next.byteCount, 2)
            writePair(next)
            existing += next
        }
        summarize(existing)
    }

    fun createSnapshot(): Snapshot = io {
        val now = now()
        ensureDirectory()
        val pairs = readPairs().toMutableList()
        prune(pairs, now)
        val documents = sortedMapOf<String, ByteArray>()
        pairs.forEach { documents[it.spanName] = it.spanBytes; documents[it.contextName] = it.contextBytes }
        Snapshot(documents, summarize(pairs), snapshotOwner, snapshotGeneration)
    }

    private fun summarize(pairs: List<PairDocument>): Summary {
        val losses = pairs.groupBy { it.storeRunId to it.generation }.values
        return Summary(
            pairs.filter { it.kind == Kind.BATCH }.sumOf { it.span.sampleCount.toLong() },
            pairs.count { it.kind == Kind.SLOW_EPISODE }.toLong(),
            losses.fold(0L) { total, group -> exactAdd(total, group.maxOf { it.dropped }) },
            losses.fold(0L) { total, group -> exactAdd(total, group.maxOf { it.droppedEpisodes }) },
            losses.fold(0L) { total, group -> exactAdd(total, group.maxOf { it.contendedDropped }) },
            pairs.sumOf { it.byteCount }, pairs.size * 2,
        )
    }

    fun writeZip(snapshot: Snapshot, output: OutputStream) = io {
        checkData(snapshot.owner === snapshotOwner && snapshot.generation == snapshotGeneration, Failure.STALE_SNAPSHOT)
        // Release the deflater while leaving ownership of the destination with the caller.
        ZipOutputStream(object : FilterOutputStream(output) {
            override fun write(bytes: ByteArray, offset: Int, length: Int) { out.write(bytes, offset, length) }
            override fun close() { flush() }
        }).use { zip ->
            snapshot.files.forEach { file ->
                zip.putNextEntry(ZipEntry(file.name).apply { time = 0L })
                zip.write(snapshot.bytesFor(file.name))
                zip.closeEntry()
            }
            val manifest = JSONObject().put("format", "liukai-android-performance-export")
                .put("schemaVersion", 1).put("files", JSONArray().apply {
                    snapshot.files.forEach { put(JSONObject().put("name", it.name)
                        .put("sizeBytes", it.sizeBytes).put("sha256", it.sha256)) }
                }).put("summary", summaryJson(snapshot.summary))
            zip.putNextEntry(ZipEntry("manifest.json").apply { time = 0L })
            zip.write(manifest.toString().toByteArray(Charsets.UTF_8))
            zip.closeEntry()
        }
    }

    /** Invalidate reviewed snapshots even if deleting an owned file subsequently fails. */
    fun clear() = io {
        checkData(snapshotGeneration != Long.MAX_VALUE, Failure.LIMIT_EXCEEDED)
        snapshotGeneration++
        ensureDirectory()
        var failed = false
        ownedFiles().forEach { file ->
            try { Files.delete(file.toPath()) } catch (_: IOException) { failed = true }
            catch (_: SecurityException) { failed = true }
        }
        checkData(!failed, Failure.IO)
    }

    private fun encode(batch: InputPerformanceRecorder.Batch, episode: InputPerformanceRecorder.SlowEpisode?,
        now: Long, resources: List<InputPerformanceResources.Sample>): PairDocument {
        if (episode != null) checkData(episode.samples.size <= 1_024 && episode.triggers.size <= 64, Failure.INVALID_DATA)
        val base = "input-performance-${randomId()}"
        val kind = if (episode == null) Kind.BATCH else Kind.SLOW_EPISODE
        val samples = episode?.samples ?: batch.samples
        val span = JSONObject().put("format", "liukai-android-performance").put("schemaVersion", 1)
            .put("clockDomain", "elapsedRealtimeNanos").put("mode", batch.mode.wireValue)
            .put("build", buildJson(build)).put("samples", JSONArray().apply { samples.forEach { put(sampleJson(it)) } })
            .put("dropped", episode?.droppedSamples ?: batch.dropped)
        val context = JSONObject().put("format", "liukai-android-performance-context").put("schemaVersion", 2)
            .put("createdUtcMs", now).put("storeRunId", storeRunId).put("generation", batch.generation)
            .put("kind", kind.wire).put("spanFile", "$base-spans.json").put("dropped", batch.dropped)
            .put("droppedEpisodes", batch.droppedEpisodes).put("contendedDropped", batch.contendedDropped)
            .put("episode", episode?.let { value -> JSONObject().put("startNs", value.startNs).put("endNs", value.endNs)
                .put("triggers", JSONArray().apply { value.triggers.forEach {
                    put(JSONObject().put("sequence", it.sequence).put("severe", it.severe))
                } }).put("truncated", value.truncated).put("droppedSamples", value.droppedSamples)
                .put("droppedTriggers", value.droppedTriggers) } ?: JSONObject.NULL)
            .put("resources", JSONArray().apply { resources.forEach { put(resourceJson(it)) } })
        return validatePair(base, span, context, span.toString().toByteArray(Charsets.UTF_8),
            context.toString().toByteArray(Charsets.UTF_8), Failure.INVALID_DATA)
    }

    private fun readPairs(): List<PairDocument> {
        val files = ownedFiles()
        checkData(files.size <= 128 && files.none { it.name.endsWith(".tmp") }, Failure.CORRUPT_DATA)
        checkData(files.sumOf { it.length() } <= 8_388_608L, Failure.CORRUPT_DATA)
        val groups = files.groupBy { OWNED_NAME.matchEntire(it.name)!!.groupValues[1] }
        return groups.map { (base, pair) ->
            checkData(pair.size == 2, Failure.CORRUPT_DATA)
            val spans = pair.singleOrNull { it.name == "$base-spans.json" }
            val context = pair.singleOrNull { it.name == "$base-context.json" }
            checkData(spans != null && context != null, Failure.CORRUPT_DATA)
            val spanBytes = readDocument(spans!!)
            val contextBytes = readDocument(context!!)
            validatePair(base, parse(spanBytes), parse(contextBytes), spanBytes, contextBytes, Failure.CORRUPT_DATA)
        }
    }

    private fun readDocument(file: File): ByteArray {
        checkData(Files.isRegularFile(file.toPath(), LinkOption.NOFOLLOW_LINKS) &&
            file.length() in 1L..262_144L, Failure.CORRUPT_DATA)
        val bytes = file.readBytes()
        checkData(bytes.size in 1..262_144, Failure.CORRUPT_DATA)
        return bytes
    }

    private fun parse(bytes: ByteArray): JSONObject {
        try {
            val json = JSONObject(String(bytes, Charsets.UTF_8))
            // Owned files use this exact canonical encoding, so duplicate keys, trailing input,
            // coercible JSON numbers and permissive JSONTokener syntax cannot disappear on read.
            val canonical = json.toString() ?: throw StoreException(Failure.CORRUPT_DATA)
            checkData(bytes.contentEquals(canonical.toByteArray(Charsets.UTF_8)), Failure.CORRUPT_DATA)
            return json
        } catch (_: JSONException) { throw StoreException(Failure.CORRUPT_DATA) }
    }

    private fun validatePair(base: String, document: JSONObject, context: JSONObject, spanBytes: ByteArray,
        contextBytes: ByteArray, failure: Failure): PairDocument {
        val span = validateSpan(document, failure)
        checkData(context.has("schemaVersion"), failure)
        val version = integer(context, "schemaVersion", 1L, failure)
        checkData(version == 1L || version == 2L, failure)
        fields(context, if (version == 1L) CONTEXT_FIELDS else CONTEXT_V2_FIELDS, failure)
        checkData(text(context, "format", failure) == "liukai-android-performance-context", failure)
        val resources = if (version == 2L) array(context, "resources", failure).also { validateResources(it, failure) } else null
        val created = integer(context, "createdUtcMs", 0L, failure)
        val runId = text(context, "storeRunId", failure)
        checkData(runId.matches(ID), failure)
        val generation = integer(context, "generation", 1L, failure)
        checkData(text(context, "spanFile", failure) == "$base-spans.json", failure)
        val kind = Kind.entries.firstOrNull { it.wire == text(context, "kind", failure) }
            ?: throw StoreException(failure)
        val dropped = integer(context, "dropped", 0L, failure)
        val droppedEpisodes = integer(context, "droppedEpisodes", 0L, failure)
        val contended = integer(context, "contendedDropped", 0L, failure)
        checkData(contended <= dropped, failure)
        if (kind == Kind.BATCH) {
            checkData(context.get("episode") === JSONObject.NULL && span.sampleCount <= 256 && span.dropped == dropped, failure)
        } else {
            // A drain's latest process reading does not describe a historical slow window.
            checkData(resources == null || resources.length() == 0, failure)
            val episode = objectValue(context, "episode", failure)
            fields(episode, EPISODE_FIELDS, failure)
            checkData(integer(episode, "startNs", 0L, failure) <= integer(episode, "endNs", 0L, failure), failure)
            val omitted = integer(episode, "droppedSamples", 0L, failure)
            val omittedTriggers = integer(episode, "droppedTriggers", 0L, failure)
            val truncated = episode.get("truncated")
            checkData(truncated is Boolean && ((omitted == 0L && omittedTriggers == 0L) || truncated == true), failure)
            checkData(span.dropped == omitted, failure)
            val triggers = array(episode, "triggers", failure)
            checkData(triggers.length() <= 64, failure)
            var previous = 0L
            repeat(triggers.length()) { index ->
                val trigger = triggers.get(index) as? JSONObject ?: throw StoreException(failure)
                fields(trigger, setOf("sequence", "severe"), failure)
                val sequence = integer(trigger, "sequence", 1L, failure)
                checkData(sequence > previous && trigger.get("severe") is Boolean, failure)
                previous = sequence
            }
        }
        return PairDocument(base, kind, created, runId, generation, span, dropped, droppedEpisodes,
            contended, spanBytes, contextBytes)
    }

    private fun validateResources(resources: JSONArray, failure: Failure) {
        checkData(resources.length() <= 16, failure)
        var previousSequence = 0L
        var previousEnd = 0L
        repeat(resources.length()) { index ->
            val resource = resources.get(index) as? JSONObject ?: throw StoreException(failure)
            fields(resource, RESOURCE_FIELDS, failure)
            val sequence = integer(resource, "sequence", 1L, failure)
            val intervalStart = integer(resource, "intervalStartNs", 0L, failure)
            val intervalEnd = integer(resource, "intervalEndNs", 0L, failure)
            val readStart = integer(resource, "readStartNs", 0L, failure)
            val readEnd = integer(resource, "readEndNs", 0L, failure)
            checkData(sequence > previousSequence && intervalStart >= previousEnd &&
                intervalStart <= readStart && readStart <= readEnd && readEnd == intervalEnd, failure)
            var expectedMask = 0L
            RESOURCE_VALUES.forEachIndexed { bit, field ->
                if (resource.get(field) === JSONObject.NULL) expectedMask = expectedMask or (1L shl bit)
                else integer(resource, field, 0L, failure)
            }
            checkData(integer(resource, "missingMask", 0L, failure) == expectedMask, failure)
            integer(resource, "gapPolls", 0L, failure)
            previousSequence = sequence
            previousEnd = intervalEnd
        }
    }

    private fun validateSpan(document: JSONObject, failure: Failure): Span {
        fields(document, SPAN_FIELDS, failure)
        checkData(text(document, "format", failure) == "liukai-android-performance" &&
            integer(document, "schemaVersion", 1L, failure) == 1L &&
            text(document, "clockDomain", failure) == "elapsedRealtimeNanos", failure)
        validateBuild(objectValue(document, "build", failure), failure)
        val mode = InputPerformanceRecorder.Mode.entries.firstOrNull { it.wireValue == text(document, "mode", failure) }
            ?: throw StoreException(failure)
        val dropped = integer(document, "dropped", 0L, failure)
        val samples = array(document, "samples", failure)
        checkData(samples.length() <= 1_024, failure)
        val sequences = HashMap<String, Long>()
        repeat(samples.length()) { index ->
            val sample = samples.get(index) as? JSONObject ?: throw StoreException(failure)
            fields(sample, SAMPLE_FIELDS, failure)
            val sequence = integer(sample, "sequence", 1L, failure)
            integer(sample, "actionSequence", 1L, failure)
            val link = sample.get("doctorLink")
            val group = if (link === JSONObject.NULL) {
                checkData(mode != InputPerformanceRecorder.Mode.DOCTOR_ON, failure)
                "null"
            } else {
                checkData(mode != InputPerformanceRecorder.Mode.BENCHMARK_OFF && link is JSONObject, failure)
                val ids = link as JSONObject
                fields(ids, LINK_FIELDS, failure)
                val producer = integer(ids, "producerId", 1L, failure)
                val session = integer(ids, "sessionId", 1L, failure)
                val epoch = integer(ids, "epoch", 0L, failure)
                integer(ids, "operationId", 1L, failure)
                "$producer/$session/$epoch"
            }
            checkData(sequence > (sequences[group] ?: 0L), failure)
            sequences[group] = sequence
            checkData(text(sample, "phase", failure) in PHASES, failure)
            val result = InputPerformanceRecorder.Result.entries.firstOrNull { it.wireValue == text(sample, "result", failure) }
                ?: throw StoreException(failure)
            val start = integer(sample, "startNs", 0L, failure)
            val duration = sample.get("durationNs")
            if (duration === JSONObject.NULL) {
                checkData(result != InputPerformanceRecorder.Result.OK && result != InputPerformanceRecorder.Result.FAILED, failure)
            } else {
                checkData(result == InputPerformanceRecorder.Result.OK || result == InputPerformanceRecorder.Result.FAILED ||
                    result == InputPerformanceRecorder.Result.CANCELLED, failure)
                val measured = integer(sample, "durationNs", 0L, failure)
                checkData(start <= Long.MAX_VALUE - measured, failure)
            }
        }
        return Span(mode, samples.length(), dropped)
    }

    private fun prune(pairs: MutableList<PairDocument>, now: Long) {
        pairs.toList().filter { (it.createdUtcMs <= now && now - it.createdUtcMs > limits.ttlMillis) ||
            it.spanBytes.size > limits.maxDocumentBytes || it.contextBytes.size > limits.maxDocumentBytes }
            .forEach { remove(pairs, it) }
        Kind.entries.forEach { makeRoom(pairs, it, 0L, 0) }
    }

    private fun makeRoom(pairs: MutableList<PairDocument>, kind: Kind, incomingBytes: Long, incomingFiles: Int) {
        while (true) {
            val retained = pairs.filter { it.kind == kind }
            if (retained.size * 2 + incomingFiles <= limits.maxOwnedFiles / 2 &&
                retained.sumOf { it.byteCount } + incomingBytes <= limits.maxTotalBytes / 2L) return
            val oldest = retained.minWithOrNull(compareBy<PairDocument> { it.createdUtcMs }.thenBy { it.base })
                ?: throw StoreException(Failure.LIMIT_EXCEEDED)
            remove(pairs, oldest)
        }
    }

    private fun remove(pairs: MutableList<PairDocument>, pair: PairDocument) {
        Files.delete(File(directory, pair.spanName).toPath())
        Files.delete(File(directory, pair.contextName).toPath())
        pairs.remove(pair)
    }

    private fun writePair(pair: PairDocument) {
        val spans = File(directory, pair.spanName)
        val context = File(directory, pair.contextName)
        val spanTemp = File(directory, "${pair.spanName}.tmp")
        val contextTemp = File(directory, "${pair.contextName}.tmp")
        checkData(listOf(spans, context, spanTemp, contextTemp).none { it.exists() }, Failure.IO)
        var movedSpan = false
        var movedContext = false
        try {
            Files.write(spanTemp.toPath(), pair.spanBytes)
            Files.write(contextTemp.toPath(), pair.contextBytes)
            Files.move(spanTemp.toPath(), spans.toPath(), StandardCopyOption.ATOMIC_MOVE)
            movedSpan = true
            Files.move(contextTemp.toPath(), context.toPath(), StandardCopyOption.ATOMIC_MOVE)
            movedContext = true
        } catch (failure: IOException) {
            // Only paths freshly allocated by this append may be removed on failure.
            listOf(spanTemp, contextTemp).plus(if (movedSpan) listOf(spans) else emptyList())
                .plus(if (movedContext) listOf(context) else emptyList()).forEach {
                    try { Files.deleteIfExists(it.toPath()) } catch (_: IOException) { /* visible IO below */ }
                }
            throw failure
        }
    }

    private fun ensureDirectory() {
        if (!directory.exists()) checkData(directory.mkdirs(), Failure.IO)
        checkData(Files.isDirectory(directory.toPath(), LinkOption.NOFOLLOW_LINKS), Failure.IO)
    }

    private fun ownedFiles(): List<File> = (directory.listFiles() ?: throw StoreException(Failure.IO))
        .filter { OWNED_NAME.matches(it.name) }

    private fun now(): Long = utcMillis().also { checkData(it >= 0L, Failure.INVALID_DATA) }

    private inline fun <T> io(action: () -> T): T = try { action() }
        catch (failure: StoreException) { throw failure }
        catch (_: IOException) { throw StoreException(Failure.IO) }
        catch (_: SecurityException) { throw StoreException(Failure.IO) }

    companion object {
        private val ID = Regex("[0-9a-f]{32}")
        private val OWNED_NAME = Regex("(input-performance-[0-9a-f]{32})-(spans|context)\\.json(?:\\.tmp)?")
        private val SPAN_FIELDS = setOf("format", "schemaVersion", "clockDomain", "mode", "build", "samples", "dropped")
        private val SAMPLE_FIELDS = setOf("sequence", "actionSequence", "doctorLink", "phase", "startNs", "durationNs", "result")
        private val LINK_FIELDS = setOf("producerId", "sessionId", "epoch", "operationId")
        private val CONTEXT_FIELDS = setOf("format", "schemaVersion", "createdUtcMs", "storeRunId", "generation", "kind",
            "spanFile", "dropped", "droppedEpisodes", "contendedDropped", "episode")
        private val CONTEXT_V2_FIELDS = CONTEXT_FIELDS + "resources"
        private val RESOURCE_VALUES = listOf("cpuMs", "pssKb", "gcCount", "gcTimeMs")
        private val RESOURCE_FIELDS = setOf("sequence", "intervalStartNs", "intervalEndNs", "readStartNs", "readEndNs",
            "cpuMs", "pssKb", "gcCount", "gcTimeMs", "missingMask", "gapPolls")
        private val EPISODE_FIELDS = setOf("startNs", "endNs", "triggers", "truncated", "droppedSamples", "droppedTriggers")
        private val PHASES = InputPerformanceRecorder.Phase.entries.map { it.wireValue }.toSet()
        private fun randomId() = UUID.randomUUID().toString().replace("-", "")
        private fun sha256(bytes: ByteArray) = MessageDigest.getInstance("SHA-256").digest(bytes)
            .joinToString("") { "%02x".format(it.toInt() and 255) }
        private fun checkData(valid: Boolean, failure: Failure) { if (!valid) throw StoreException(failure) }
        private fun exactAdd(left: Long, right: Long): Long {
            checkData(left <= Long.MAX_VALUE - right, Failure.LIMIT_EXCEEDED)
            return left + right
        }
        private fun fields(value: JSONObject, expected: Set<String>, failure: Failure) =
            checkData(value.keys().asSequence().toSet() == expected, failure)
        private fun text(value: JSONObject, key: String, failure: Failure): String =
            value.get(key) as? String ?: throw StoreException(failure)
        private fun integer(value: JSONObject, key: String, minimum: Long, failure: Failure): Long {
            val number = value.get(key)
            checkData(number is Int || number is Long, failure)
            return (number as Number).toLong().also { checkData(it >= minimum, failure) }
        }
        private fun objectValue(value: JSONObject, key: String, failure: Failure): JSONObject =
            value.get(key) as? JSONObject ?: throw StoreException(failure)
        private fun array(value: JSONObject, key: String, failure: Failure): JSONArray =
            value.get(key) as? JSONArray ?: throw StoreException(failure)
        private fun buildJson(build: Build) = JSONObject().put("version", build.version)
            .put("sourceCommit", build.sourceCommit).put("sourceOrigin", build.sourceOrigin)
        private fun validateBuild(value: JSONObject, failure: Failure) {
            fields(value, setOf("version", "sourceCommit", "sourceOrigin"), failure)
            checkData(text(value, "version", failure).matches(Regex("[0-9A-Za-z][0-9A-Za-z.+_-]{0,127}")), failure)
            val commit = text(value, "sourceCommit", failure)
            val origin = text(value, "sourceOrigin", failure)
            checkData(commit.matches(Regex("[0-9a-f]{7,40}")) &&
                origin in setOf("development-synthetic", "gradle-property", "distribution-git-head") &&
                (origin != "development-synthetic" || commit == "0000000"), failure)
        }
        private fun sampleJson(sample: InputPerformanceRecorder.Sample): JSONObject = JSONObject()
            .put("sequence", sample.sequence).put("actionSequence", sample.actionSequence)
            .put("doctorLink", sample.doctorLink?.let { JSONObject().put("producerId", it.producerId)
                .put("sessionId", it.sessionId).put("epoch", it.epoch).put("operationId", it.operationId) } ?: JSONObject.NULL)
            .put("phase", sample.phase.wireValue).put("startNs", sample.startNs)
            .put("durationNs", sample.durationNs ?: JSONObject.NULL).put("result", sample.result.wireValue)
        private fun resourceJson(sample: InputPerformanceResources.Sample): JSONObject = JSONObject()
            .put("sequence", sample.sequence).put("intervalStartNs", sample.intervalStartNs)
            .put("intervalEndNs", sample.intervalEndNs).put("readStartNs", sample.readStartNs).put("readEndNs", sample.readEndNs)
            .put("cpuMs", sample.cpuMs ?: JSONObject.NULL).put("pssKb", sample.pssKb ?: JSONObject.NULL)
            .put("gcCount", sample.gcCount ?: JSONObject.NULL).put("gcTimeMs", sample.gcTimeMs ?: JSONObject.NULL)
            .put("missingMask", sample.missingMask).put("gapPolls", sample.gapPolls)
        private fun summaryJson(summary: Summary): JSONObject = JSONObject().put("sampleCount", summary.sampleCount)
            .put("episodeCount", summary.episodeCount).put("dropped", summary.dropped)
            .put("droppedEpisodes", summary.droppedEpisodes).put("contendedDropped", summary.contendedDropped)
            .put("rawBytes", summary.rawBytes).put("fileCount", summary.fileCount)
    }
}
