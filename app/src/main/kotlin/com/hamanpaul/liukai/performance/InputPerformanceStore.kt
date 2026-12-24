package com.hamanpaul.liukai.performance

import com.hamanpaul.liukai.doctor.toHex
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Mode
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Phase
import com.hamanpaul.liukai.performance.InputPerformanceRecorder.Result
import com.hamanpaul.liukai.performance.InputPerformanceStore.Failure.*
import java.io.File
import java.io.FilterOutputStream
import java.io.IOException
import java.io.OutputStream
import java.io.RandomAccessFile
import java.nio.file.Files
import java.nio.file.LinkOption.NOFOLLOW_LINKS
import java.nio.file.StandardCopyOption.ATOMIC_MOVE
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
        val maxDocumentBytes: Int = MAX_DOCUMENT_BYTES,
        val maxTotalBytes: Long = MAX_TOTAL_BYTES,
        val maxOwnedFiles: Int = MAX_OWNED_FILES,
        val ttlMillis: Long = MAX_TTL_MS,
    )

    enum class Failure { INVALID_DATA, CORRUPT_DATA, LIMIT_EXCEEDED, IO, STALE_SNAPSHOT }

    class StoreException(val failure: Failure) : IOException(failure.name)

    data class FileInfo(val name: String, val sizeBytes: Long, val sha256: String)

    /** Loss is cumulative per retained run/generation, not a lifetime counter. */
    data class Summary(
        val sampleCount: Long = 0L,
        val episodeCount: Long = 0L,
        val dropped: Long = 0L,
        val droppedEpisodes: Long = 0L,
        val contendedDropped: Long = 0L,
        val rawBytes: Long = 0L,
        val fileCount: Int = 0,
    )

    class Snapshot internal constructor(
        internal val documents: Map<String, ByteArray>,
        val summary: Summary,
        internal val owner: Any,
        internal val generation: Long,
    ) {
        val files: List<FileInfo> = Collections.unmodifiableList(
            documents.map { (name, bytes) ->
                FileInfo(name, bytes.size.toLong(), MessageDigest.getInstance("SHA-256").digest(bytes).toHex())
            },
        )
    }

    private class Document(val json: JSONObject, val bytes: ByteArray = json.toString().toByteArray())

    /** 同一批資料的時段檔與說明檔；兩份通過彼此的檢查才建得起來。 */
    private class PairDocument(base: String, spans: Document, details: Document, failure: Failure) {
        init {
            checkStore(isConsistent(base, spans.json, details.json), failure)
        }

        val files = fileNames(base).zip(listOf(spans.bytes, details.bytes)).toMap()
        val facts = PairFacts(
            base, details.json, spans.json.getJSONArray("samples").length(), files.values.map { it.size },
        )
    }

    /** 配額、保留期限與統計需要的事實；兩次寫入之間只留這些，不留文件內容。 */
    private class PairFacts(val base: String, context: JSONObject, val sampleCount: Int, sizes: List<Int>) {
        val kind: String = context.getString("kind")
        val createdUtcMs = context.getLong("createdUtcMs")
        val run = context.getString("storeRunId") to context.getLong("generation")
        val dropped = context.getLong("dropped")
        val droppedEpisodes = context.getLong("droppedEpisodes")
        val contendedDropped = context.getLong("contendedDropped")
        val byteCount = sizes.sumOf { it.toLong() }
        private val largestBytes = sizes.max()

        fun exceeds(documentBytes: Int) = largestBytes > documentBytes
    }

    private val storeRunId = randomId()
    private val snapshotOwner = Any()
    private var snapshotGeneration = 0L
    private val verified = VerifiedPairs<PairFacts>()

    init {
        checkStore(
            limits.maxDocumentBytes in 1..MAX_DOCUMENT_BYTES && limits.maxTotalBytes in 1L..MAX_TOTAL_BYTES &&
                limits.maxOwnedFiles in 4..MAX_OWNED_FILES && limits.ttlMillis in 1L..MAX_TTL_MS &&
                BUILD(buildJson()),
            INVALID_DATA,
        )
    }

    fun append(
        batch: InputPerformanceRecorder.Batch,
        resources: List<InputPerformanceResources.Sample> = emptyList(),
    ): Summary = io {
        val now = now()
        // Field freshness belongs to the writer's same-round sampler guard, not the store.
        val sameRun = resources.all { it.lease.runGeneration == batch.generation && it.lease.mode == batch.mode }
        checkStore(sameRun && batch.episodes.size <= 8, INVALID_DATA)
        val incoming = listOf(encode(batch, null, now, resources)) +
            batch.episodes.map { encode(batch, it, now, emptyList()) }
        val oversized = incoming.any {
            it.facts.exceeds(limits.maxDocumentBytes) || it.facts.byteCount > limits.maxTotalBytes / 2L
        }
        checkStore(!oversized, LIMIT_EXCEEDED)
        val pairs = retained(now)
        incoming.forEach {
            makeRoom(pairs, it.facts.kind, it.facts.byteCount, 2)
            write(it)
            pairs += it.facts
        }
        summarize(pairs)
    }

    fun createSnapshot(): Snapshot = io {
        // 要匯出的內容一律重讀並完整驗證。
        verified.clear()
        val contents = HashMap<String, Map<String, ByteArray>>()
        val pairs = retained(now()) { contents[it.facts.base] = it.files }
        val documents = sortedMapOf<String, ByteArray>()
        pairs.forEach { documents.putAll(contents.getValue(it.base)) }
        Snapshot(documents, summarize(pairs), snapshotOwner, snapshotGeneration)
    }

    private fun summarize(pairs: List<PairFacts>): Summary {
        val runs = pairs.groupBy { it.run }.values
        fun lost(counter: (PairFacts) -> Long) = runs.fold(0L) { total, run ->
            val next = run.fold(0L) { most, pair -> maxOf(most, counter(pair)) }
            checkStore(total <= Long.MAX_VALUE - next, LIMIT_EXCEEDED)
            total + next
        }
        val (batches, episodes) = pairs.partition { it.kind == BATCH }
        return Summary(
            batches.sumOf { it.sampleCount.toLong() }, episodes.size.toLong(), lost { it.dropped },
            lost { it.droppedEpisodes }, lost { it.contendedDropped }, pairs.sumOf { it.byteCount }, pairs.size * 2,
        )
    }

    fun writeZip(snapshot: Snapshot, output: OutputStream) = io {
        checkStore(snapshot.owner === snapshotOwner && snapshot.generation == snapshotGeneration, STALE_SNAPSHOT)
        // Release the deflater while leaving ownership of the destination with the caller.
        val shielded = object : FilterOutputStream(output) {
            override fun write(bytes: ByteArray, offset: Int, length: Int) = out.write(bytes, offset, length)
            override fun close() = flush()
        }
        val summary = snapshot.summary
        val manifest = jsonOf(
            "format" to "liukai-android-performance-export",
            "schemaVersion" to 1,
            "files" to snapshot.files.map {
                jsonOf("name" to it.name, "sizeBytes" to it.sizeBytes, "sha256" to it.sha256)
            },
            "summary" to jsonOf(
                "sampleCount" to summary.sampleCount,
                "episodeCount" to summary.episodeCount,
                "dropped" to summary.dropped,
                "droppedEpisodes" to summary.droppedEpisodes,
                "contendedDropped" to summary.contendedDropped,
                "rawBytes" to summary.rawBytes,
                "fileCount" to summary.fileCount,
            ),
        )
        ZipOutputStream(shielded).use { zip ->
            (snapshot.documents + ("manifest.json" to manifest.toString().toByteArray())).forEach { (name, bytes) ->
                zip.putNextEntry(ZipEntry(name).apply { time = 0L })
                zip.write(bytes)
                zip.closeEntry()
            }
        }
    }

    /** Invalidate reviewed snapshots even if deleting an owned file subsequently fails. */
    fun clear() = io {
        snapshotGeneration++
        ensureDirectory()
        var failed = false
        ownedFiles().forEach {
            try {
                Files.delete(it.toPath())
            } catch (_: Exception) {
                failed = true
            }
        }
        checkStore(!failed, IO)
    }

    private fun encode(
        batch: InputPerformanceRecorder.Batch,
        episode: InputPerformanceRecorder.SlowEpisode?,
        now: Long,
        resources: List<InputPerformanceResources.Sample>,
    ): PairDocument {
        val base = "input-performance-${randomId()}"
        val spans = jsonOf(
            "format" to SPAN_FORMAT,
            "schemaVersion" to 1,
            "clockDomain" to CLOCK_DOMAIN,
            "mode" to batch.mode.wireValue,
            "build" to buildJson(),
            "samples" to (if (episode == null) batch.samples else episode.samples).map(::sampleJson),
            "dropped" to (episode?.droppedSamples ?: batch.dropped),
        )
        val context = jsonOf(
            "format" to CONTEXT_FORMAT,
            "schemaVersion" to 2,
            "createdUtcMs" to now,
            "storeRunId" to storeRunId,
            "generation" to batch.generation,
            "kind" to if (episode == null) BATCH else SLOW_EPISODE,
            "spanFile" to "$base-spans.json",
            "dropped" to batch.dropped,
            "droppedEpisodes" to batch.droppedEpisodes,
            "contendedDropped" to batch.contendedDropped,
            "episode" to episode?.let(::episodeJson),
            "resources" to resources.map(::resourceJson),
        )
        return PairDocument(base, Document(spans), Document(context), INVALID_DATA)
    }

    private fun buildJson() = jsonOf(
        "version" to build.version,
        "sourceCommit" to build.sourceCommit,
        "sourceOrigin" to build.sourceOrigin,
    )

    private fun retained(now: Long, onRead: (PairDocument) -> Unit = {}): MutableList<PairFacts> {
        ensureDirectory()
        val pairs = readPairs(onRead).toMutableList()
        pairs.filter { now - it.createdUtcMs > limits.ttlMillis || it.exceeds(limits.maxDocumentBytes) }
            .forEach { remove(pairs, it) }
        makeRoom(pairs, BATCH)
        makeRoom(pairs, SLOW_EPISODE)
        return pairs
    }

    /** 每次都列出並檢查所有檔案；[onRead] 收到這次真的重讀的每一對。 */
    private fun readPairs(onRead: (PairDocument) -> Unit): List<PairFacts> {
        val files = ownedFiles()
        val acceptable = files.size <= MAX_OWNED_FILES && files.none { it.name.endsWith(".tmp") } &&
            files.sumOf { it.length() } <= MAX_TOTAL_BYTES
        checkStore(acceptable, CORRUPT_DATA)
        val pairs = files.groupBy { it.name.substringBeforeLast('-') }
        checkStore(pairs.values.all { it.size == 2 }, CORRUPT_DATA)
        return verified.load(pairs.mapValues { (base) -> fileNames(base).map(::path) }) { base ->
            val (spans, context) = fileNames(base).map(::read)
            PairDocument(base, spans, context, CORRUPT_DATA).also(onRead).facts
        }
    }

    private fun read(name: String): Document {
        checkStore(Files.isRegularFile(path(name), NOFOLLOW_LINKS), CORRUPT_DATA)
        // 大小只取一次，再剛好讀這麼多：檢查後才變大的檔案也不會多讀。
        val bytes = RandomAccessFile(File(directory, name), "r").use { file ->
            val size = file.length()
            checkStore(size in 1L..MAX_DOCUMENT_BYTES, CORRUPT_DATA)
            ByteArray(size.toInt()).also(file::readFully)
        }
        val json = try {
            JSONObject(String(bytes))
        } catch (_: JSONException) {
            throw StoreException(CORRUPT_DATA)
        }
        // Owned files use this exact canonical encoding, so duplicate keys, trailing input,
        // coercible JSON numbers and permissive JSONTokener syntax cannot disappear on read.
        checkStore(bytes.contentEquals(json.toString()?.toByteArray()), CORRUPT_DATA)
        return Document(json, bytes)
    }

    /** 一般批次與慢速片段各用一半額度，讓大量一般資料擠不掉慢速片段。 */
    private fun makeRoom(
        pairs: MutableList<PairFacts>,
        kind: String,
        incomingBytes: Long = 0L,
        incomingFiles: Int = 0,
    ) {
        val oldestFirst = pairs.filter { it.kind == kind }.sortedWith(compareBy({ it.createdUtcMs }, { it.base }))
        var files = oldestFirst.size * 2 + incomingFiles
        var bytes = oldestFirst.sumOf { it.byteCount } + incomingBytes
        oldestFirst.forEach {
            if (files <= limits.maxOwnedFiles / 2 && bytes <= limits.maxTotalBytes / 2L) return
            remove(pairs, it)
            files -= 2
            bytes -= it.byteCount
        }
    }

    private fun remove(pairs: MutableList<PairFacts>, pair: PairFacts) {
        fileNames(pair.base).forEach { Files.delete(path(it)) }
        pairs.remove(pair)
    }

    private fun write(pair: PairDocument) {
        val created = pair.files.keys.flatMap { listOf(path("$it.tmp"), path(it)) }
        checkStore(created.none { Files.exists(it) }, IO)
        try {
            pair.files.forEach { (name, bytes) -> Files.write(path("$name.tmp"), bytes) }
            pair.files.keys.forEach { Files.move(path("$it.tmp"), path(it), ATOMIC_MOVE) }
        } catch (failure: IOException) {
            // Only paths freshly allocated by this append may be removed on failure.
            created.forEach {
                try {
                    Files.deleteIfExists(it)
                } catch (_: IOException) {
                    /* visible IO below */
                }
            }
            throw failure
        }
    }

    private fun path(name: String) = File(directory, name).toPath()

    private fun ensureDirectory() {
        checkStore(directory.exists() || directory.mkdirs(), IO)
        checkStore(Files.isDirectory(directory.toPath(), NOFOLLOW_LINKS), IO)
    }

    private fun ownedFiles(): List<File> =
        (directory.listFiles() ?: throw StoreException(IO)).filter { OWNED_NAME.matches(it.name) }

    private fun now(): Long = utcMillis().also { checkStore(it >= 0L, INVALID_DATA) }

    private fun <T> io(action: () -> T): T = try {
        action()
    } catch (failure: StoreException) {
        throw failure
    } catch (_: IOException) {
        throw StoreException(IO)
    } catch (_: SecurityException) {
        throw StoreException(IO)
    }

    companion object {
        private const val MAX_DOCUMENT_BYTES = 262_144
        private const val MAX_TOTAL_BYTES = 8_388_608L
        private const val MAX_OWNED_FILES = 128
        private const val MAX_TTL_MS = 604_800_000L
    }
}

private const val SPAN_FORMAT = "liukai-android-performance"
private const val CONTEXT_FORMAT = "liukai-android-performance-context"
private const val CLOCK_DOMAIN = "elapsedRealtimeNanos"
private const val BATCH = "batch"
private const val SLOW_EPISODE = "slow_episode"
private val OWNED_NAME = Regex("input-performance-[0-9a-f]{32}-(spans|context)\\.json(\\.tmp)?")

/** 磁碟文件的欄位檢查：鍵必須完全相符，值只接受寫入時的型別，不做 JSON 的寬鬆轉型。 */
private typealias Check = (Any) -> Boolean

private val COUNT = integer(0L)
private val POSITIVE = integer(1L)
private val FLAG: Check = { it is Boolean }
private val NOTHING = exactly(JSONObject.NULL)
private val BUILD = anyOf(
    build(exactly("0000000"), exactly("development-synthetic")),
    build(text("[0-9a-f]{7,40}"), text("gradle-property|distribution-git-head")),
)
private val LINK = record(
    "producerId" to POSITIVE,
    "sessionId" to POSITIVE,
    "epoch" to COUNT,
    "operationId" to POSITIVE,
)
private val SAMPLE = record(
    "sequence" to POSITIVE,
    "actionSequence" to POSITIVE,
    "doctorLink" to anyOf(NOTHING, LINK),
    "phase" to oneOf(Phase.entries.map { it.wireValue }),
    "startNs" to COUNT,
    "durationNs" to anyOf(NOTHING, COUNT),
    "result" to oneOf(Result.entries.map { it.wireValue }),
)
private val SPANS = record(
    "format" to exactly(SPAN_FORMAT),
    "schemaVersion" to exactly(1),
    "clockDomain" to exactly(CLOCK_DOMAIN),
    "mode" to oneOf(Mode.entries.map { it.wireValue }),
    "build" to BUILD,
    "samples" to list(1_024, SAMPLE),
    "dropped" to COUNT,
)
private val EPISODE = record(
    "startNs" to COUNT,
    "endNs" to COUNT,
    "triggers" to list(64, record("sequence" to POSITIVE, "severe" to FLAG)),
    "truncated" to FLAG,
    "droppedSamples" to COUNT,
    "droppedTriggers" to COUNT,
)

/** missingMask 的位元順序。 */
private val MEASUREMENTS = listOf("cpuMs", "pssKb", "gcCount", "gcTimeMs")
private val RESOURCE = record(
    "sequence" to POSITIVE,
    "intervalStartNs" to COUNT,
    "intervalEndNs" to COUNT,
    "readStartNs" to COUNT,
    "readEndNs" to COUNT,
    "missingMask" to COUNT,
    "gapPolls" to COUNT,
    *MEASUREMENTS.map { it to anyOf(NOTHING, COUNT) }.toTypedArray(),
)

// A drain's latest process reading does not describe a historical slow window.
private val CONTEXT = anyOf(context(BATCH, NOTHING, 16), context(SLOW_EPISODE, EPISODE, 0))

private fun integer(minimum: Long): Check = { (it is Int || it is Long) && (it as Number).toLong() >= minimum }

private fun text(pattern: String): Check {
    val regex = Regex(pattern)
    return { it is String && regex.matches(it) }
}

private fun exactly(expected: Any): Check = { it == expected }

private fun oneOf(allowed: List<Any>): Check = { it in allowed }

private fun anyOf(first: Check, second: Check): Check = { first(it) || second(it) }

private fun record(vararg fields: Pair<String, Check>): Check {
    val checks = fields.toMap()
    return { value ->
        value is JSONObject && value.keys().asSequence().toSet() == checks.keys &&
            checks.all { (name, check) -> check(value.get(name)) }
    }
}

private fun list(limit: Int, item: Check): Check = { value ->
    value is JSONArray && value.length() <= limit && (0 until value.length()).all { item(value.get(it)) }
}

private fun build(commit: Check, origin: Check) = record(
    "version" to text("[0-9A-Za-z][0-9A-Za-z.+_-]{0,127}"),
    "sourceCommit" to commit,
    "sourceOrigin" to origin,
)

/** 第 1 版沒有 resources 欄位，仍要能讀。 */
private fun context(kind: String, episode: Check, resourceLimit: Int): Check {
    val fields = arrayOf(
        "format" to exactly(CONTEXT_FORMAT),
        "createdUtcMs" to COUNT,
        "storeRunId" to text("[0-9a-f]{32}"),
        "generation" to POSITIVE,
        "kind" to exactly(kind),
        "spanFile" to text(".*"),
        "dropped" to COUNT,
        "droppedEpisodes" to COUNT,
        "contendedDropped" to COUNT,
        "episode" to episode,
    )
    return anyOf(
        record(*fields, "schemaVersion" to exactly(1)),
        record(*fields, "schemaVersion" to exactly(2), "resources" to list(resourceLimit, RESOURCE)),
    )
}

private fun isConsistent(base: String, spans: JSONObject, context: JSONObject): Boolean {
    if (!SPANS(spans) || !CONTEXT(context) || context.getString("spanFile") != "$base-spans.json") return false
    val samples = spans.records("samples")
    val omitted = spans.getLong("dropped")
    val dropped = context.getLong("dropped")
    if (!areConsistentSamples(samples, spans.getString("mode"))) return false
    if (context.getLong("contendedDropped") > dropped) return false
    val episode = context.optJSONObject("episode")
        ?: return areConsistentResources(context.records("resources")) && samples.size <= 256 && omitted == dropped
    val complete = episode.getLong("droppedSamples") == 0L && episode.getLong("droppedTriggers") == 0L
    return episode.getLong("startNs") <= episode.getLong("endNs") && (complete || episode.getBoolean("truncated")) &&
        omitted == episode.getLong("droppedSamples") && areIncreasing(episode.records("triggers"))
}

private fun areConsistentSamples(samples: List<JSONObject>, mode: String): Boolean {
    // Sequences only restart with another Doctor session or epoch.
    val scopes = samples.groupBy { sample ->
        sample.optJSONObject("doctorLink")?.let { listOf("producerId", "sessionId", "epoch").map(it::get) }
    }
    return scopes.values.all(::areIncreasing) && samples.all { sample ->
        val result = Result.entries.first { it.wireValue == sample.getString("result") }
        val forbiddenMode = if (sample.isNull("doctorLink")) Mode.DOCTOR_ON else Mode.BENCHMARK_OFF
        mode != forbiddenMode.wireValue && if (sample.isNull("durationNs")) {
            !result.completed
        } else {
            (result.completed || result == Result.CANCELLED) &&
                sample.getLong("startNs") <= Long.MAX_VALUE - sample.getLong("durationNs")
        }
    }
}

private fun areConsistentResources(resources: List<JSONObject>): Boolean = areIncreasing(resources) &&
    resources.zipWithNext().all { (before, after) ->
        before.getLong("intervalEndNs") <= after.getLong("intervalStartNs")
    } &&
    resources.all { resource ->
        val times = listOf("intervalStartNs", "readStartNs", "readEndNs", "intervalEndNs").map(resource::getLong)
        val missing = MEASUREMENTS.foldIndexed(0L) { bit, mask, name ->
            if (resource.isNull(name)) mask or (1L shl bit) else mask
        }
        times == times.sorted() && times[2] == times[3] && resource.getLong("missingMask") == missing
    }

private fun areIncreasing(records: List<JSONObject>): Boolean =
    records.zipWithNext().all { (before, after) -> before.getLong("sequence") < after.getLong("sequence") }

private fun JSONObject.records(name: String): List<JSONObject> {
    val array = optJSONArray(name) ?: return emptyList()
    return List(array.length(), array::getJSONObject)
}

/** null 寫成 JSON null，清單寫成 JSON 陣列；欄位順序就是檔案裡的順序。 */
private fun jsonOf(vararg fields: Pair<String, Any?>) = JSONObject().apply {
    fields.forEach { (name, value) -> put(name, JSONObject.wrap(value)) }
}

private fun sampleJson(sample: InputPerformanceRecorder.Sample) = jsonOf(
    "sequence" to sample.sequence,
    "actionSequence" to sample.actionSequence,
    "doctorLink" to sample.doctorLink?.let {
        jsonOf(
            "producerId" to it.producerId,
            "sessionId" to it.sessionId,
            "epoch" to it.epoch,
            "operationId" to it.operationId,
        )
    },
    "phase" to sample.phase.wireValue,
    "startNs" to sample.startNs,
    "durationNs" to sample.durationNs,
    "result" to sample.result.wireValue,
)

private fun episodeJson(episode: InputPerformanceRecorder.SlowEpisode) = jsonOf(
    "startNs" to episode.startNs,
    "endNs" to episode.endNs,
    "triggers" to episode.triggers.map { jsonOf("sequence" to it.sequence, "severe" to it.severe) },
    "truncated" to episode.truncated,
    "droppedSamples" to episode.droppedSamples,
    "droppedTriggers" to episode.droppedTriggers,
)

private fun resourceJson(sample: InputPerformanceResources.Sample) = jsonOf(
    "sequence" to sample.sequence,
    "intervalStartNs" to sample.intervalStartNs,
    "intervalEndNs" to sample.intervalEndNs,
    "readStartNs" to sample.readStartNs,
    "readEndNs" to sample.readEndNs,
    "cpuMs" to sample.cpuMs,
    "pssKb" to sample.pssKb,
    "gcCount" to sample.gcCount,
    "gcTimeMs" to sample.gcTimeMs,
    "missingMask" to sample.missingMask,
    "gapPolls" to sample.gapPolls,
)

private fun checkStore(valid: Boolean, failure: InputPerformanceStore.Failure) {
    if (!valid) throw InputPerformanceStore.StoreException(failure)
}

private fun fileNames(base: String) = listOf("$base-spans.json", "$base-context.json")

private fun randomId() = UUID.randomUUID().toString().replace("-", "")
