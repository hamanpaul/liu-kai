package com.hamanpaul.liukai.ime

import android.app.Instrumentation
import com.hamanpaul.liukai.performance.InputPerformanceRecorder as Recorder
import com.hamanpaul.liukai.performance.InputPerformanceResources as Resources
import com.hamanpaul.liukai.performance.InputPerformanceStore as Store
import java.io.ByteArrayInputStream
import java.io.ByteArrayOutputStream
import java.io.File
import java.io.IOException
import java.io.OutputStream
import java.nio.file.Files
import java.security.MessageDigest
import java.util.UUID
import java.util.zip.ZipInputStream
import org.json.JSONArray
import org.json.JSONObject

/** Uses Android's actual JSON and app-private filesystem; never touches existing diagnostics. */
internal object InputPerformanceStoreDeviceProbe {
    private val build = Store.Build("0.0.0", "0000000", "development-synthetic")
    private const val START_UTC = 1_800_000_000_000L

    fun run(inst: Instrumentation, onlyCase: String? = null): String {
        val root = File(inst.targetContext.filesDir, "performance-store-probe-${UUID.randomUUID()}")
        check(root.mkdir())
        val neighbor = File(root, "neighbor.txt").apply { writeText("keep-neighbor") }
        var passed = 0
        fun case(name: String, action: (File) -> Unit) {
            if (onlyCase != null && onlyCase != name) return
            val directory = File(root, name)
            check(directory.mkdir())
            try { action(directory); passed++ }
            catch (failure: Throwable) {
                throw AssertionError("performance store case=$name: ${failure.message}", failure)
            }
            check(neighbor.readText() == "keep-neighbor")
        }
        try {
            case("fixed-span-and-companion-roundtrip") { directory ->
                val store = Store(directory, build, { START_UTC })
                val original = batch(1L, episode = true)
                store.append(original)
                val snapshot = store.createSnapshot()
                check(snapshot.summary.sampleCount == 2L && snapshot.summary.episodeCount == 1L)
                check(snapshot.summary.dropped == 3L && snapshot.summary.droppedEpisodes == 2L)
                check(snapshot.summary.contendedDropped == 1L && snapshot.files.size == 4)
                val documents = snapshot.files.associate { it.name to JSONObject(File(directory, it.name).readText()) }
                val companion = documents.values.single {
                    it.optString("format") == "liukai-android-performance-context" && it.getString("kind") == "batch"
                }
                val spans = documents.getValue(companion.getString("spanFile"))
                check(keys(spans) == setOf("format", "schemaVersion", "clockDomain", "mode", "build", "samples", "dropped"))
                check(spans.getInt("schemaVersion") == 1 && spans.getString("clockDomain") == "elapsedRealtimeNanos")
                check(spans.getString("mode") == "doctor_on" && spans.getLong("dropped") == 3L)
                check(keys(spans.getJSONObject("build")) == setOf("version", "sourceCommit", "sourceOrigin"))
                val samples = spans.getJSONArray("samples")
                check(samples.length() == 2)
                check(keys(samples.getJSONObject(0)) == setOf("sequence", "actionSequence", "doctorLink", "phase", "startNs", "durationNs", "result"))
                check(samples.getJSONObject(0).getLong("startNs") == 100L)
                // Nested spans finish in a different order; start time need not be monotonic.
                check(samples.getJSONObject(1).getLong("startNs") == 80L)
                check(keys(companion) == CONTEXT_V2_FIELDS && companion.getInt("schemaVersion") == 2)
                check(companion.getJSONArray("resources").length() == 0)
                check(companion.isNull("episode"))
                check(companion.getLong("createdUtcMs") == START_UTC)
                val episode = documents.values.single { it.optString("kind") == "slow_episode" }
                check(episode.getInt("schemaVersion") == 2 && episode.getJSONArray("resources").length() == 0)
                check(keys(episode.getJSONObject("episode")) == setOf("startNs", "endNs", "triggers", "truncated", "droppedSamples", "droppedTriggers"))
                check(documents.getValue(episode.getString("spanFile")).getJSONArray("samples").length() == 2)
                val reopened = Store(directory, build, { START_UTC }).createSnapshot()
                check(reopened.summary == snapshot.summary && reopened.files == snapshot.files)
            }
            case("snapshot-is-immutable-and-zip-is-exact") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val snapshot = store.createSnapshot()
                val captured = snapshot.files.associate { it.name to File(directory, it.name).readBytes() }
                store.append(batch(3L))
                val output = ByteArrayOutputStream()
                store.writeZip(snapshot, output)
                val entries = unzip(output.toByteArray())
                check(entries.keys == captured.keys + "manifest.json")
                captured.forEach { (name, bytes) -> check(entries.getValue(name).contentEquals(bytes)) }
                val manifest = JSONObject(String(entries.getValue("manifest.json"), Charsets.UTF_8))
                check(keys(manifest) == setOf("format", "schemaVersion", "files", "summary"))
                check(manifest.getString("format") == "liukai-android-performance-export")
                val listed = manifest.getJSONArray("files")
                check(listed.length() == captured.size)
                repeat(listed.length()) { index ->
                    val entry = listed.getJSONObject(index)
                    check(keys(entry) == setOf("name", "sizeBytes", "sha256"))
                    val bytes = captured.getValue(entry.getString("name"))
                    check(entry.getLong("sizeBytes") == bytes.size.toLong())
                    check(entry.getString("sha256") == sha256(bytes))
                }
                check(snapshot.summary.sampleCount == 2L)
                check(store.createSnapshot().summary.sampleCount == 4L)
            }
            case("clear-invalidates-snapshot-and-preserves-unowned") { directory ->
                val sentinel = File(directory, "unrelated.json").apply { writeText("keep-unowned") }
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val snapshot = store.createSnapshot()
                store.clear()
                check(store.createSnapshot().files.isEmpty())
                expect(Store.Failure.STALE_SNAPSHOT) { store.writeZip(snapshot, ByteArrayOutputStream()) }
                check(sentinel.readText() == "keep-unowned")
                store.append(batch(3L))
                check(store.createSnapshot().summary.sampleCount == 2L)
                expect(Store.Failure.STALE_SNAPSHOT) { store.writeZip(snapshot, ByteArrayOutputStream()) }
            }
            case("owned-file-quota") { directory ->
                var now = START_UTC
                val store = Store(directory, build, { now }, Store.Limits(maxOwnedFiles = 8))
                var appended: Store.Summary? = null
                repeat(4) { index -> now++; appended = store.append(batch(index * 2L + 1L)) }
                val snapshot = store.createSnapshot()
                check(snapshot.files.size == 4 && snapshot.summary.sampleCount == 4L)
                check(appended == snapshot.summary)
                check(directory.listFiles()!!.size == 4)
            }
            case("raw-byte-quota-and-oversize-rejection") { directory ->
                var now = START_UTC
                val initial = Store(directory, build, { now })
                initial.append(batch(1L))
                val oneBatchBytes = initial.createSnapshot().summary.rawBytes
                val bounded = Store(directory, build, { now }, Store.Limits(maxTotalBytes = oneBatchBytes * 4L - 1L))
                now++
                bounded.append(batch(3L))
                val snapshot = bounded.createSnapshot()
                check(snapshot.summary.rawBytes <= oneBatchBytes * 2L - 1L)
                check(snapshot.summary.sampleCount == 2L)
                val small = Store(directory, build, { now }, Store.Limits(maxDocumentBytes = 1024))
                val many = (1L..100L).map { sample(it) }
                expect(Store.Failure.LIMIT_EXCEEDED) { small.append(batch(1L).copy(samples = many)) }
                check(bounded.createSnapshot().files == snapshot.files)
            }
            case("normal-flood-preserves-slow-windows") { directory ->
                var now = START_UTC
                val store = Store(directory, build, { now }, Store.Limits(maxOwnedFiles = 8))
                store.append(batch(1L, episode = true))
                val episodeFiles = store.createSnapshot().files.filter {
                    JSONObject(File(directory, it.name).readText()).optString("kind") == "slow_episode"
                }.map { it.name }.toSet()
                check(episodeFiles.size == 1)
                repeat(12) { index -> now++; store.append(batch(index * 2L + 3L)) }
                val snapshot = store.createSnapshot()
                check(snapshot.summary.episodeCount == 1L && snapshot.summary.sampleCount == 4L)
                check(snapshot.files.map { it.name }.containsAll(episodeFiles))
                check(snapshot.files.size == 6)
            }
            case("cumulative-loss-grouping-and-large-episode-batch") { directory ->
                var now = START_UTC
                val store = Store(directory, build, { now })
                store.append(batch(1L, episode = true))
                now++
                val appended = store.append(batch(3L))
                val snapshot = store.createSnapshot()
                check(snapshot.summary.dropped == 3L && snapshot.summary.droppedEpisodes == 2L)
                check(snapshot.summary.contendedDropped == 1L && snapshot.summary.sampleCount == 4L)
                check(appended == snapshot.summary)
                val context = (1L..256L).map { sample(it) }
                val largeEpisode = Recorder.SlowEpisode(0L, 1_000L, context,
                    listOf(Recorder.SlowTrigger(1L, true)), false, 0L, 0L)
                now++
                store.append(batch(5L).copy(episodes = List(4) { largeEpisode }))
                check(store.createSnapshot().summary.episodeCount == 5L)
                val restarted = Store(directory, build, { now })
                restarted.append(batch(1L))
                val afterRestart = restarted.createSnapshot()
                check(afterRestart.summary.dropped == 6L && afterRestart.summary.droppedEpisodes == 4L)
                check(afterRestart.summary.contendedDropped == 2L)
            }
            case("ttl-and-clock-validation") { directory ->
                var now = START_UTC
                val store = Store(directory, build, { now }, Store.Limits(ttlMillis = 100L))
                store.append(batch(1L))
                val snapshot = store.createSnapshot()
                now += 101L
                check(store.createSnapshot().files.isEmpty())
                // Retention does not mutate an already reviewed in-memory export.
                store.writeZip(snapshot, ByteArrayOutputStream())
                now = -1L
                expect(Store.Failure.INVALID_DATA) { store.append(batch(3L)) }
                check(directory.listFiles()!!.isEmpty())
            }
            case("utc-rollback-preserves-elapsed-data-and-bounds") { directory ->
                var now = START_UTC
                val store = Store(directory, build, { now }, Store.Limits(maxOwnedFiles = 8, ttlMillis = 100L))
                store.append(batch(1L))
                val before = store.createSnapshot()
                val original = before.files.associate { it.name to File(directory, it.name).readBytes() }
                now = START_UTC - 1L
                check(store.createSnapshot().files == before.files)
                store.append(batch(3L))
                now = START_UTC - 101L
                val retained = store.createSnapshot()
                check(retained.summary.sampleCount == 4L && retained.files.size == 4)
                original.forEach { (name, bytes) -> check(File(directory, name).readBytes().contentEquals(bytes)) }
                // Capacity bounds remain effective even while wall UTC moves backward.
                repeat(4) { index -> store.append(batch(index * 2L + 5L)) }
                check(store.createSnapshot().files.size == 4)
                now = START_UTC + 101L
                check(store.createSnapshot().files.isEmpty())
            }
            case("recognized-corruption-is-visible-and-preserved") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val spans = spanFile(directory)
                val corrupt = "{broken".toByteArray()
                spans.writeBytes(corrupt)
                expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                expect(Store.Failure.CORRUPT_DATA) { store.append(batch(3L)) }
                check(spans.readBytes().contentEquals(corrupt))
                // Explicit clear remains available to recover from owned corruption.
                store.clear()
                check(directory.listFiles()!!.isEmpty())
            }
            case("strict-append-validation") { directory ->
                val store = Store(directory, build, { START_UTC })
                val valid = batch(1L)
                val invalid = listOf(
                    valid.copy(samples = listOf(sample(0L))),
                    valid.copy(samples = listOf(sample(1L), sample(1L))),
                    valid.copy(samples = listOf(sample(2L), sample(1L))),
                    valid.copy(samples = listOf(sample(1L).copy(startNs = -1L))),
                    valid.copy(samples = listOf(sample(1L).copy(startNs = Long.MAX_VALUE, durationNs = 1L))),
                    valid.copy(samples = listOf(sample(1L).copy(result = Recorder.Result.MISSING))),
                    valid.copy(samples = listOf(sample(1L).copy(durationNs = null))),
                    valid.copy(mode = Recorder.Mode.BENCHMARK_OFF),
                    valid.copy(samples = listOf(sample(1L).copy(doctorLink = null))),
                    valid.copy(dropped = -1L),
                    valid.copy(contendedDropped = valid.dropped + 1L),
                )
                invalid.forEach { bad -> expect(Store.Failure.INVALID_DATA) { store.append(bad) } }
                check(directory.listFiles()!!.isEmpty())
                store.append(valid.copy(mode = Recorder.Mode.BENCHMARK_OFF,
                    samples = valid.samples.map { it.copy(doctorLink = null) }))
                check(store.createSnapshot().summary.sampleCount == 2L)
            }
            case("strict-file-schema-and-number-types") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val spans = spanFile(directory)
                val original = spans.readText()
                val mutations: List<(JSONObject) -> Unit> = listOf(
                    { it.put("inputText", "must-be-rejected") },
                    { it.put("dropped", true) },
                    { it.put("dropped", 1.5) },
                    { it.getJSONObject("build").put("sourceCommit", "ABCDEF0") },
                    { it.getJSONArray("samples").getJSONObject(0).put("durationNs", JSONObject.NULL) },
                    { it.getJSONArray("samples").getJSONObject(0).put("sequence", true) },
                    { it.getJSONArray("samples").getJSONObject(1).put("sequence", 1L) },
                    { it.getJSONArray("samples").getJSONObject(0).put("hostname", "rejected") },
                )
                mutations.forEach { mutate ->
                    val altered = JSONObject(original).also(mutate).toString()
                    spans.writeText(altered)
                    expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                    check(spans.readText() == altered)
                }
                spans.writeText(original)
                val companion = directory.listFiles()!!.single { it.name.endsWith("-context.json") }
                val companionOriginal = companion.readText()
                val negativeUtc = JSONObject(companionOriginal).put("createdUtcMs", -1L).toString()
                companion.writeText(negativeUtc)
                expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                check(companion.readText() == negativeUtc)
                companion.writeText(companionOriginal)
                check(store.createSnapshot().summary.sampleCount == 2L)
            }
            case("non-finite-json-corruption-is-visible-and-preserved") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val spans = spanFile(directory)
                val original = spans.readText()
                // JSONTokener accepts non-finite doubles inside arrays. JSONObject.toString()
                // then returns null; this must still produce the fixed corruption failure.
                val corruptions = listOf(
                    original.substringBefore("\"samples\":") + "\"samples\":[1e309],\"dropped\":3}",
                    original.dropLast(1) + ",\"unknown\":[1e309]}",
                )
                corruptions.forEach { corruption ->
                    val bytes = corruption.toByteArray(Charsets.UTF_8)
                    spans.writeBytes(bytes)
                    expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                    expect(Store.Failure.CORRUPT_DATA) { store.append(batch(3L)) }
                    check(spans.readBytes().contentEquals(bytes))
                }
                spans.writeText(original)
                check(store.createSnapshot().summary.sampleCount == 2L)
            }
            case("write-fault-and-missing-pair-are-visible") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val snapshot = store.createSnapshot()
                for (fault in listOf(IOException("synthetic-output-fault"), SecurityException("synthetic-revoked-grant"))) {
                    expect(Store.Failure.IO) {
                        store.writeZip(snapshot, object : OutputStream() {
                            override fun write(value: Int) { throw fault }
                        })
                    }
                }
                check(store.createSnapshot().files == snapshot.files)
                val spans = spanFile(directory)
                val bytes = spans.readBytes()
                check(directory.listFiles()!!.single { it.name.endsWith("-context.json") }.delete())
                expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                check(spans.readBytes().contentEquals(bytes))
                val blocked = File(directory, "blocked").apply { writeText("not-a-directory") }
                expect(Store.Failure.IO) { Store(blocked, build, { START_UTC }).append(batch(3L)) }
                check(blocked.readText() == "not-a-directory")
            }
            case("limits-have-enforced-maxima") { directory ->
                val invalid = listOf(
                    Store.Limits(maxDocumentBytes = 262_145), Store.Limits(maxDocumentBytes = 0),
                    Store.Limits(maxTotalBytes = 8_388_609L), Store.Limits(maxTotalBytes = 0L),
                    Store.Limits(maxOwnedFiles = 129), Store.Limits(maxOwnedFiles = 3),
                    Store.Limits(ttlMillis = 604_800_001L), Store.Limits(ttlMillis = 0L),
                )
                invalid.forEach { limits ->
                    expect(Store.Failure.INVALID_DATA) { Store(directory, build, { START_UTC }, limits) }
                }
                val invalidBuilds = listOf(
                    build.copy(version = "free text"), build.copy(sourceCommit = "ABCDEF0"),
                    build.copy(sourceOrigin = "hostname"),
                )
                invalidBuilds.forEach { bad -> expect(Store.Failure.INVALID_DATA) { Store(directory, bad, { START_UTC }) } }
                check(directory.listFiles()!!.isEmpty())
            }
            case("resources-schema2-roundtrip-without-span-or-lease-drift") { directory ->
                val store = Store(directory, build, { START_UTC })
                val measured = resourceSamples(2)
                val returned = store.append(batch(1L, episode = true), resources = measured)
                val snapshot = Store(directory, build, { START_UTC }).createSnapshot()
                check(returned == snapshot.summary && returned.sampleCount == 2L && returned.episodeCount == 1L)
                val context = JSONObject(contextFile(directory).readText())
                check(keys(context) == CONTEXT_V2_FIELDS && context.getInt("schemaVersion") == 2)
                val resources = context.getJSONArray("resources")
                check(resources.length() == 2)
                repeat(resources.length()) { index ->
                    assertResourceJson(resources.getJSONObject(index), measured[index])
                }
                check(measured[0].cpuMs == 25L && measured[0].pssKb == 3_072L)
                check(measured[0].gcCount == 2L && measured[0].gcTimeMs == 7L)
                val spans = JSONObject(File(directory, context.getString("spanFile")).readText())
                check(spans.getInt("schemaVersion") == 1 && spans.getString("mode") == "doctor_on")
                check(spans.getJSONArray("samples").length() == 2 && spans.getLong("dropped") == 3L)
                val span = spans.getJSONArray("samples").getJSONObject(0)
                check(keys(span) == setOf("sequence", "actionSequence", "doctorLink", "phase", "startNs", "durationNs", "result"))
                check(span.getLong("durationNs") == 20L && span.getJSONObject("doctorLink").getLong("producerId") == 1L)
                val slow = JSONObject(contextFile(directory, "slow_episode").readText())
                check(keys(slow) == CONTEXT_V2_FIELDS && slow.getInt("schemaVersion") == 2)
                check(slow.getJSONArray("resources").length() == 0)
            }
            case("resource-zero-null-mask-and-gap-roundtrip") { directory ->
                val measured = resourceSamples(1).single()
                val zero = measured.copy(cpuMs = 0L, pssKb = 0L, gcCount = 0L, gcTimeMs = 0L)
                val variants = listOf(zero, measured.copy(cpuMs = null, missingMask = 1L),
                    measured.copy(pssKb = null, missingMask = 2L), measured.copy(gcCount = null, missingMask = 4L),
                    measured.copy(gcTimeMs = null, missingMask = 8L),
                    measured.copy(cpuMs = null, pssKb = null, gcCount = null, gcTimeMs = null, missingMask = 15L),
                    measured.copy(intervalEndNs = measured.intervalEndNs + 3L * RESOURCE_PERIOD_NS,
                        readStartNs = measured.readStartNs + 3L * RESOURCE_PERIOD_NS,
                        readEndNs = measured.readEndNs + 3L * RESOURCE_PERIOD_NS, gapPolls = 3L))
                variants.forEachIndexed { index, value ->
                    val target = File(directory, "valid-$index").apply { check(mkdir()) }
                    val store = Store(target, build, { START_UTC })
                    store.append(batch(1L), resources = listOf(value))
                    val persisted = JSONObject(contextFile(target).readText()).getJSONArray("resources").getJSONObject(0)
                    assertResourceJson(persisted, value)
                    check(store.createSnapshot().summary.sampleCount == 2L)
                }
                val invalidDirectory = File(directory, "invalid").apply { check(mkdir()) }
                val store = Store(invalidDirectory, build, { START_UTC })
                store.append(batch(1L), resources = listOf(zero))
                val original = ownedBytes(invalidDirectory)
                val invalid = listOf(measured.copy(cpuMs = null), measured.copy(missingMask = 1L),
                    measured.copy(missingMask = 16L), measured.copy(missingMask = -1L),
                    zero.copy(missingMask = 1L), measured.copy(gapPolls = -1L))
                invalid.forEach { value ->
                    expect(Store.Failure.INVALID_DATA) { store.append(batch(3L), resources = listOf(value)) }
                    assertOwnedBytes(original, invalidDirectory)
                }
            }
            case("resource-lease-and-sixteen-item-bound-before-write") { directory ->
                val store = Store(directory, build, { START_UTC })
                val measured = resourceSamples(17)
                store.append(batch(1L), resources = measured.take(16))
                val original = ownedBytes(directory)
                expect(Store.Failure.INVALID_DATA) { store.append(batch(3L), resources = measured) }
                val sample = measured.first()
                val invalid = listOf(sample.copy(lease = sample.lease.copy(runGeneration = 2L)),
                    sample.copy(lease = sample.lease.copy(mode = Recorder.Mode.BENCHMARK_OFF)))
                invalid.forEach { value ->
                    expect(Store.Failure.INVALID_DATA) {
                        store.append(batch(3L), resources = measured.take(15) + value.copy(sequence = 16L,
                            intervalStartNs = measured[15].intervalStartNs, intervalEndNs = measured[15].intervalEndNs,
                            readStartNs = measured[15].readStartNs, readEndNs = measured[15].readEndNs))
                    }
                }
                assertOwnedBytes(original, directory)
                check(JSONObject(contextFile(directory).readText()).getJSONArray("resources").length() == 16)
            }
            case("resource-time-sequence-future-bracket-and-long-boundaries") { directory ->
                val store = Store(directory, build, { START_UTC })
                val measured = resourceSamples(2)
                val first = measured[0]
                val second = measured[1]
                val invalid = listOf(listOf(first.copy(sequence = 0L)), listOf(first.copy(intervalStartNs = -1L)),
                    listOf(first.copy(intervalStartNs = first.readStartNs + 1L)),
                    listOf(first.copy(readStartNs = first.readEndNs + 1L)),
                    listOf(first.copy(readEndNs = first.intervalEndNs + 1L)),
                    listOf(first.copy(intervalEndNs = first.readEndNs + 1L)),
                    listOf(first, second.copy(sequence = first.sequence)),
                    listOf(first.copy(sequence = 2L), second.copy(sequence = 1L)),
                    listOf(first, second.copy(intervalStartNs = first.intervalEndNs - 1L)))
                invalid.forEach { values ->
                    expect(Store.Failure.INVALID_DATA) { store.append(batch(1L), resources = values) }
                    check(directory.listFiles()!!.isEmpty())
                }
                val boundary = first.copy(intervalStartNs = Long.MAX_VALUE - 10L,
                    intervalEndNs = Long.MAX_VALUE, readStartNs = Long.MAX_VALUE, readEndNs = Long.MAX_VALUE,
                    cpuMs = Long.MAX_VALUE, pssKb = Long.MAX_VALUE, gcCount = Long.MAX_VALUE, gcTimeMs = Long.MAX_VALUE)
                store.append(batch(1L), resources = listOf(boundary))
                assertResourceJson(JSONObject(contextFile(directory).readText()).getJSONArray("resources").getJSONObject(0), boundary)
            }
            case("exact-context-v1-backcompat-and-version-shape") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L), resources = resourceSamples(1))
                val legacyFile = contextFile(directory)
                val legacy = JSONObject(legacyFile.readText()).apply { put("schemaVersion", 1); remove("resources") }.toString()
                legacyFile.writeText(legacy)
                check(Store(directory, build, { START_UTC }).createSnapshot().summary.sampleCount == 2L)
                check(legacyFile.readText() == legacy)
                store.append(batch(3L), resources = resourceSamples(1))
                val versions = directory.listFiles()!!.filter { it.name.endsWith("-context.json") }
                    .map { JSONObject(it.readText()).getInt("schemaVersion") }.toSet()
                check(versions == setOf(1, 2))
                val malformed = listOf(
                    JSONObject(legacy).put("resources", JSONArray()),
                    JSONObject(legacy).put("schemaVersion", 2),
                    JSONObject(legacy).put("schemaVersion", 2).put("resources", JSONObject.NULL),
                    JSONObject(legacy).put("schemaVersion", 2).put("resources", JSONObject()),
                    JSONObject(legacy).put("schemaVersion", 3).put("resources", JSONArray()),
                )
                malformed.forEach { value ->
                    val bytes = value.toString().toByteArray(Charsets.UTF_8)
                    legacyFile.writeBytes(bytes)
                    expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                    expect(Store.Failure.CORRUPT_DATA) { store.append(batch(5L), resources = resourceSamples(1)) }
                    check(legacyFile.readBytes().contentEquals(bytes))
                }
                legacyFile.writeText(legacy)
                val snapshot = store.createSnapshot()
                check(snapshot.summary.sampleCount == 4L)
                val output = ByteArrayOutputStream().also { store.writeZip(snapshot, it) }
                check(unzip(output.toByteArray()).getValue(legacyFile.name).contentEquals(legacy.toByteArray(Charsets.UTF_8)))
            }
            case("owned-resource-privacy-fields-are-rejected-and-preserved") { directory ->
                val sentinel = File(directory, "unrelated.txt").apply { writeText("keep-unowned") }
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L), resources = resourceSamples(1))
                val snapshot = store.createSnapshot()
                val original = ownedBytes(directory)
                val context = contextFile(directory)
                val valid = context.readText()
                val mutations: List<(JSONObject) -> Unit> = listOf("text", "hostname", "editor", "lease", "fieldGeneration")
                    .map { field -> { value: JSONObject -> value.getJSONArray("resources").getJSONObject(0).put(field, "rejected"); Unit } } +
                    listOf<(JSONObject) -> Unit>({ value: JSONObject -> value.put("inputText", "rejected") },
                        { value: JSONObject -> value.getJSONArray("resources").getJSONObject(0).remove("cpuMs") })
                mutations.forEach { mutate ->
                    val bytes = JSONObject(valid).also(mutate).toString().toByteArray(Charsets.UTF_8)
                    context.writeBytes(bytes)
                    expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                    expect(Store.Failure.CORRUPT_DATA) { store.append(batch(3L), resources = resourceSamples(1)) }
                    check(context.readBytes().contentEquals(bytes))
                }
                val zip = ByteArrayOutputStream().also { store.writeZip(snapshot, it) }
                val exported = unzip(zip.toByteArray())
                original.forEach { (name, bytes) -> check(exported.getValue(name).contentEquals(bytes)) }
                store.clear()
                check(sentinel.readText() == "keep-unowned" && ownedBytes(directory).isEmpty())
            }
            case("owned-resource-numbers-have-no-coercion-or-nonfinite-escape") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L), resources = resourceSamples(1))
                val context = contextFile(directory)
                val original = context.readText()
                fun changed(field: String, value: Any): String = JSONObject(original).apply {
                    getJSONArray("resources").getJSONObject(0).put(field, value)
                }.toString()
                val malformed = listOf(changed("sequence", true), changed("cpuMs", true), changed("missingMask", true),
                    changed("gapPolls", 1.5), changed("readStartNs", "100"), changed("cpuMs", -1L), changed("gapPolls", -1L),
                    changed("sequence", "OVERFLOW_LITERAL").replace("\"OVERFLOW_LITERAL\"", "9223372036854775808"),
                    changed("cpuMs", "NONFINITE_LITERAL").replace("\"NONFINITE_LITERAL\"", "1e309"),
                    original.dropLast(1) + ",\"unknown\":[1e309]}")
                malformed.forEach { value ->
                    val bytes = value.toByteArray(Charsets.UTF_8)
                    context.writeBytes(bytes)
                    expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                    expect(Store.Failure.CORRUPT_DATA) { store.append(batch(3L), resources = resourceSamples(1)) }
                    check(context.readBytes().contentEquals(bytes))
                }
                context.writeText(original)
                check(store.createSnapshot().summary.sampleCount == 2L)
            }
            case("resource-snapshot-exact-zip-and-clear-generation") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val legacy = contextFile(directory)
                legacy.writeText(JSONObject(legacy.readText()).apply { put("schemaVersion", 1); remove("resources") }.toString())
                store.append(batch(3L), resources = resourceSamples(1))
                val snapshot = store.createSnapshot()
                val captured = ownedBytes(directory)
                store.append(batch(5L), resources = resourceSamples(2))
                val output = ByteArrayOutputStream().also { store.writeZip(snapshot, it) }
                val entries = unzip(output.toByteArray())
                check(entries.keys == captured.keys + "manifest.json")
                snapshot.files.forEach { file ->
                    check(entries.getValue(file.name).contentEquals(captured.getValue(file.name)))
                    check(sha256(entries.getValue(file.name)) == file.sha256)
                }
                val manifest = JSONObject(String(entries.getValue("manifest.json"), Charsets.UTF_8))
                check(keys(manifest.getJSONObject("summary")) == setOf("sampleCount", "episodeCount", "dropped", "droppedEpisodes", "contendedDropped", "rawBytes", "fileCount"))
                check(snapshot.summary.sampleCount == 4L && store.createSnapshot().summary.sampleCount == 6L)
                store.clear()
                expect(Store.Failure.STALE_SNAPSHOT) { store.writeZip(snapshot, ByteArrayOutputStream()) }
                store.append(batch(7L), resources = resourceSamples(1))
                expect(Store.Failure.STALE_SNAPSHOT) { store.writeZip(snapshot, ByteArrayOutputStream()) }
            }
            case("resource-bytes-obey-existing-quota-ttl-and-slow-reservation") { directory ->
                var now = START_UTC
                val store = Store(directory, build, { now }, Store.Limits(maxOwnedFiles = 8, ttlMillis = 100L))
                store.append(batch(1L, episode = true), resources = resourceSamples(16))
                val slowContext = contextFile(directory, "slow_episode")
                val slowJson = JSONObject(slowContext.readText())
                val slowFiles = listOf(slowContext.name, slowJson.getString("spanFile"))
                    .associateWith { File(directory, it).readBytes() }
                repeat(8) { index -> now++; store.append(batch(index * 2L + 3L), resources = resourceSamples(16)) }
                val retained = store.createSnapshot()
                check(retained.summary.sampleCount == 4L && retained.summary.episodeCount == 1L && retained.files.size == 6)
                check(retained.summary.rawBytes == retained.files.sumOf { it.sizeBytes })
                slowFiles.forEach { (name, bytes) -> check(File(directory, name).readBytes().contentEquals(bytes)) }
                check(JSONObject(slowContext.readText()).getJSONArray("resources").length() == 0)
                now = START_UTC - 1L
                check(store.createSnapshot().files == retained.files)
                now = START_UTC + 109L
                check(store.createSnapshot().files.isEmpty())

                val measuredDirectory = File(directory, "measured").apply { check(mkdir()) }
                val measured = Store(measuredDirectory, build, { START_UTC })
                measured.append(batch(1L), resources = resourceSamples(1))
                val onePairBytes = measured.createSnapshot().summary.rawBytes
                val limited = Store(measuredDirectory, build, { START_UTC }, Store.Limits(maxTotalBytes = onePairBytes * 4L - 1L))
                limited.append(batch(3L), resources = resourceSamples(1))
                check(limited.createSnapshot().summary.sampleCount == 2L)
                check(limited.createSnapshot().summary.rawBytes <= onePairBytes * 2L - 1L)

                val empty = batch(1L).copy(samples = emptyList())
                val sizeDirectory = File(directory, "document-size").apply { check(mkdir()) }
                val sizeStore = Store(sizeDirectory, build, { START_UTC })
                sizeStore.append(empty, resources = resourceSamples(16))
                check(spanFile(sizeDirectory).length() <= 1024L && contextFile(sizeDirectory).length() > 1024L)
                val smallDirectory = File(directory, "small-document").apply { check(mkdir()) }
                val small = Store(smallDirectory, build, { START_UTC }, Store.Limits(maxDocumentBytes = 1024))
                small.append(empty)
                val before = ownedBytes(smallDirectory)
                val reviewed = small.createSnapshot()
                expect(Store.Failure.LIMIT_EXCEEDED) { small.append(empty, resources = resourceSamples(16)) }
                assertOwnedBytes(before, smallDirectory)
                check(smallDirectory.listFiles()!!.none { it.name.endsWith(".tmp") })
                val zip = ByteArrayOutputStream().also { small.writeZip(reviewed, it) }
                val exported = unzip(zip.toByteArray())
                before.forEach { (name, bytes) -> check(exported.getValue(name).contentEquals(bytes)) }
            }
            case("append-envelope-and-episode-bounds-before-write") { directory ->
                val store = Store(directory, build, { START_UTC })
                val valid = batch(1L, episode = true)
                val episode = valid.episodes.single()
                val invalid = listOf(valid.copy(generation = 0L), valid.copy(droppedEpisodes = -1L),
                    valid.copy(contendedDropped = -1L),
                    valid.copy(samples = (1L..257L).map(::sample)),
                    valid.copy(episodes = List(9) { episode }),
                    valid.copy(episodes = listOf(episode.copy(samples = (1L..1_025L).map(::sample)))),
                    valid.copy(episodes = listOf(episode.copy(triggers = List(65) { Recorder.SlowTrigger(it + 1L, false) }))))
                invalid.forEach { value ->
                    expect(Store.Failure.INVALID_DATA) { store.append(value) }
                    check(directory.listFiles()!!.isEmpty())
                }
                val tiny = Store(directory, build, { START_UTC }, Store.Limits(maxTotalBytes = 1L))
                expect(Store.Failure.LIMIT_EXCEEDED) { tiny.append(batch(1L)) }
                check(directory.listFiles()!!.isEmpty())
                store.append(valid)
                check(store.createSnapshot().summary.episodeCount == 1L)
            }
            case("owned-span-identity-and-sample-corruption") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val spans = spanFile(directory)
                val mutations: List<(JSONObject) -> Unit> = listOf(
                    { it.put("format", "other-format") }, { it.put("schemaVersion", 2) },
                    { it.put("clockDomain", "uptimeMillis") }, { it.put("mode", "unknown") },
                    { it.put("build", JSONObject.NULL) }, { it.put("samples", JSONObject.NULL) },
                    { it.getJSONObject("build").put("version", JSONObject.NULL) },
                    { it.getJSONObject("build").put("sourceCommit", "1234567") },
                    { it.put("samples", JSONArray().put(true)) },
                    { it.put("samples", JSONArray().apply {
                        repeat(257) { index -> put(JSONObject(sampleJson(it, 0).toString()).put("sequence", index + 1)) }
                    }) },
                    { it.put("samples", JSONArray().apply {
                        repeat(1_025) { index -> put(JSONObject(sampleJson(it, 0).toString()).put("sequence", index + 1)) }
                    }) },
                    { sampleJson(it, 0).put("doctorLink", "not-an-object") },
                    { sampleJson(it, 0).getJSONObject("doctorLink").put("producerId", 0L) },
                    { sampleJson(it, 0).put("phase", "unknown") },
                    { sampleJson(it, 0).put("result", "unknown") },
                    { sampleJson(it, 0).put("result", "not_applicable") },
                    { sampleJson(it, 0).put("result", "coalesced") },
                    { sampleJson(it, 0).put("startNs", Long.MAX_VALUE).put("durationNs", 1L) },
                )
                rejectMutations(store, directory, spans, mutations)
                // Explicit missing/cancelled boundaries stay distinct from zero-duration success.
                store.append(batch(3L).copy(samples = listOf(
                    sample(3L).copy(durationNs = null, result = Recorder.Result.MISSING),
                    sample(4L).copy(result = Recorder.Result.CANCELLED),
                    sample(5L).copy(startNs = Long.MAX_VALUE, durationNs = 0L))))
                check(store.createSnapshot().summary.sampleCount == 5L)
            }
            case("owned-context-and-slow-metadata-corruption") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L, episode = true), resourceSamples(1))
                val normal = contextFile(directory)
                val normalMutations: List<(JSONObject) -> Unit> = listOf(
                    { it.put("format", "other-context") }, { it.put("kind", "unknown") },
                    { it.put("storeRunId", "not-a-run-id") }, { it.put("generation", 0L) },
                    { it.put("spanFile", "../neighbor.txt") }, { it.put("contendedDropped", 4L) },
                    { it.put("dropped", 4L) }, { it.put("episode", JSONObject()) },
                    { it.put("resources", JSONArray().put(true)) },
                    { value -> value.put("resources", JSONArray().apply {
                        repeat(17) { put(JSONObject(value.getJSONArray("resources").getJSONObject(0).toString())) }
                    }) },
                )
                rejectMutations(store, directory, normal, normalMutations)
                val slow = contextFile(directory, "slow_episode")
                val original = slow.readText()
                // A real v1 slow companion is allowed without the newer resource field.
                slow.writeText(JSONObject(original).apply { put("schemaVersion", 1); remove("resources") }.toString())
                check(store.createSnapshot().summary.episodeCount == 1L)
                slow.writeText(original)
                val reading = JSONObject(normal.readText()).getJSONArray("resources")
                val mutations: List<(JSONObject) -> Unit> = listOf(
                    { it.put("resources", reading) }, { it.put("episode", true) },
                    { it.getJSONObject("episode").put("startNs", 201L) },
                    { it.getJSONObject("episode").put("truncated", "false") },
                    { it.getJSONObject("episode").put("droppedSamples", 1L) },
                    { it.getJSONObject("episode").put("droppedTriggers", 1L) },
                    { it.getJSONObject("episode").put("droppedSamples", 1L).put("truncated", true) },
                    { it.getJSONObject("episode").put("triggers", JSONArray().apply {
                        repeat(65) { index -> put(JSONObject().put("sequence", index + 1).put("severe", false)) }
                    }) },
                    { it.getJSONObject("episode").put("triggers", JSONArray().put(true)) },
                    { it.getJSONObject("episode").getJSONArray("triggers").getJSONObject(0).put("severe", "true") },
                    { it.getJSONObject("episode").getJSONArray("triggers").put(JSONObject().put("sequence", 1L).put("severe", false)) },
                )
                rejectMutations(store, directory, slow, mutations)
            }
            case("owned-path-and-footprint-corruption-stays-visible") { directory ->
                val store = Store(directory, build, { START_UTC })
                val sentinel = File(directory, "unowned.txt").apply { writeText("keep-unowned") }
                store.append(batch(1L))
                val spans = spanFile(directory)
                val original = ownedBytes(directory)
                val temporary = File(directory, spans.name + ".tmp").apply { writeBytes(original.getValue(spans.name)) }
                expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                check(temporary.readBytes().contentEquals(original.getValue(spans.name)))
                check(temporary.delete())
                for (size in listOf(0, 262_145, 8_388_609)) {
                    val corrupt = ByteArray(size) { 0x20 }
                    spans.writeBytes(corrupt)
                    expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                    check(spans.readBytes().contentEquals(corrupt))
                }
                check(spans.delete())
                Files.createSymbolicLink(spans.toPath(), sentinel.toPath())
                expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                store.clear()
                check(!Files.exists(spans.toPath(), java.nio.file.LinkOption.NOFOLLOW_LINKS))
                check(sentinel.readText() == "keep-unowned")

                // Combine actual Store-produced pairs to model an oversized recognized directory.
                val crowded = File(directory, "crowded").apply { check(mkdir()) }
                repeat(65) { index ->
                    val source = File(directory, "source-$index").apply { check(mkdir()) }
                    val generated = Store(source, build, { START_UTC })
                    generated.append(batch(1L))
                    generated.createSnapshot().files.forEach { file ->
                        File(source, file.name).copyTo(File(crowded, file.name))
                    }
                }
                val excessive = Store(crowded, build, { START_UTC })
                val copied = ownedBytes(crowded)
                check(copied.size == 130)
                expect(Store.Failure.CORRUPT_DATA) { excessive.createSnapshot() }
                assertOwnedBytes(copied, crowded)
                excessive.clear()
                check(crowded.listFiles()!!.isEmpty() && sentinel.readText() == "keep-unowned")
            }
            case("equal-time-quota-order-and-stricter-document-retention") { directory ->
                val store = Store(directory, build, { START_UTC }, Store.Limits(maxOwnedFiles = 8))
                repeat(2) { index -> store.append(batch(index * 2L + 1L)) }
                val before = store.createSnapshot()
                val oldestBase = before.files.filter { it.name.endsWith("-spans.json") }
                    .minOf { it.name.removeSuffix("-spans.json") }
                store.append(batch(5L))
                val after = store.createSnapshot()
                check(after.files.size == 4 && after.summary.sampleCount == 4L)
                check(after.files.none { it.name.startsWith(oldestBase) })

                val large = File(directory, "larger-document").apply { check(mkdir()) }
                val unrestricted = Store(large, build, { START_UTC })
                unrestricted.append(batch(1L).copy(samples = (1L..12L).map(::sample)))
                check(spanFile(large).length() > 1024L && contextFile(large).length() <= 1024L)
                check(Store(large, build, { START_UTC }, Store.Limits(maxDocumentBytes = 1024))
                    .createSnapshot().files.isEmpty())
                unrestricted.append(batch(1L).copy(samples = emptyList()), resourceSamples(16))
                check(spanFile(large).length() <= 1024L && contextFile(large).length() > 1024L)
                check(Store(large, build, { START_UTC }, Store.Limits(maxDocumentBytes = 1024))
                    .createSnapshot().files.isEmpty())
            }
            case("cumulative-summary-overflow-fails-without-erasing-evidence") { directory ->
                for (episodes in listOf(false, true)) {
                    val target = File(directory, "overflow-$episodes").apply { check(mkdir()) }
                    val first = batch(1L).copy(dropped = if (episodes) 0L else Long.MAX_VALUE,
                        droppedEpisodes = if (episodes) Long.MAX_VALUE else 0L, contendedDropped = 0L)
                    Store(target, build, { START_UTC }).append(first)
                    val original = ownedBytes(target)
                    val reopened = Store(target, build, { START_UTC })
                    val next = batch(3L).copy(dropped = if (episodes) 0L else 1L,
                        droppedEpisodes = if (episodes) 1L else 0L, contendedDropped = 0L)
                    expect(Store.Failure.LIMIT_EXCEEDED) { reopened.append(next) }
                    original.forEach { (name, bytes) -> check(File(target, name).readBytes().contentEquals(bytes)) }
                    expect(Store.Failure.LIMIT_EXCEEDED) { reopened.createSnapshot() }
                    reopened.clear()
                    check(reopened.createSnapshot().files.isEmpty())
                }
            }
            case("real-directory-write-and-clear-failures") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val original = ownedBytes(directory)
                check(directory.setWritable(false, false))
                try {
                    check(!directory.canWrite()) { "fixture did not deny actual directory writes" }
                    expect(Store.Failure.IO) { store.append(batch(3L)) }
                } finally { check(directory.setWritable(true, true)) }
                assertOwnedBytes(original, directory)
                check(directory.listFiles()!!.none { it.name.endsWith(".tmp") })
                val blocked = File(directory, "not-directory").apply { writeText("keep-blocker") }
                expect(Store.Failure.IO) { Store(File(blocked, "nested"), build, { START_UTC }).append(batch(3L)) }
                check(blocked.readText() == "keep-blocker")
                val snapshot = store.createSnapshot()
                val spans = spanFile(directory)
                check(spans.delete() && spans.mkdir())
                val child = File(spans, "keep.txt").apply { writeText("owned-nonempty-directory") }
                expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
                expect(Store.Failure.IO) { store.clear() }
                check(child.readText() == "owned-nonempty-directory")
                expect(Store.Failure.STALE_SNAPSHOT) { store.writeZip(snapshot, ByteArrayOutputStream()) }
                check(child.delete() && spans.delete())
                store.clear()
                check(blocked.readText() == "keep-blocker")
            }
            case("failed-cleanup-keeps-the-io-failure-and-leaves-no-partial-pair") { directory ->
                // Linux 的路徑最多 4095 個位元組：這一層只放得下時段檔的暫存檔，說明檔的暫存檔寫不進去也刪不了。
                val depth = 4_095 - "/input-performance-${"0".repeat(32)}-spans.json.tmp".length
                var deep = directory.absoluteFile
                while (deep.path.length < depth) {
                    val room = depth - deep.path.length - 1
                    deep = File(deep, "d".repeat(if (room <= 255) room else minOf(255, room - 2)))
                    check(deep.mkdir()) { "path-limit fixture could not create its directory" }
                }
                val store = Store(deep, build, { START_UTC })
                expect(Store.Failure.IO) { store.append(batch(1L)) }
                check(deep.listFiles()!!.isEmpty()) { "a failed append left part of its pair behind" }
                check(store.createSnapshot().files.isEmpty())
            }
            case("foreign-snapshot-and-real-closed-export-stream") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val snapshot = store.createSnapshot()
                val otherDirectory = File(directory, "other").apply { check(mkdir()) }
                val other = Store(otherDirectory, build, { START_UTC })
                val rejected = ByteArrayOutputStream()
                expect(Store.Failure.STALE_SNAPSHOT) { other.writeZip(snapshot, rejected) }
                check(rejected.size() == 0)
                val target = File(directory, "closed-export.zip")
                val closed = target.outputStream().apply { close() }
                expect(Store.Failure.IO) { store.writeZip(snapshot, closed) }
                check(target.length() == 0L)
                val bytes = ByteArrayOutputStream()
                var callerClosed = false
                val stream = object : OutputStream() {
                    override fun write(value: Int) { bytes.write(value) }
                    override fun write(value: ByteArray, offset: Int, length: Int) { bytes.write(value, offset, length) }
                    override fun close() { callerClosed = true }
                }
                store.writeZip(snapshot, stream)
                check(!callerClosed)
                check(unzip(bytes.toByteArray()).keys == snapshot.files.map { it.name }.toSet() + "manifest.json")
                stream.write(0x7f)
                check(bytes.toByteArray().last() == 0x7f.toByte())
                check(store.createSnapshot().files == snapshot.files)
            }
            case("same-run-increasing-losses-use-cumulative-maxima") { directory ->
                val store = Store(directory, build, { START_UTC })
                store.append(batch(1L))
                val increased = batch(3L).copy(dropped = 7L, droppedEpisodes = 5L, contendedDropped = 3L)
                store.append(increased)
                val returned = store.append(increased.copy(samples = listOf(sample(5L), sample(6L))))
                val snapshot = store.createSnapshot()
                check(returned == snapshot.summary && snapshot.summary.sampleCount == 6L)
                check(snapshot.summary.dropped == 7L && snapshot.summary.droppedEpisodes == 5L &&
                    snapshot.summary.contendedDropped == 3L)
                val contexts = directory.listFiles()!!.filter { it.name.endsWith("-context.json") }
                    .map { JSONObject(it.readText()) }
                check(contexts.map { it.getString("storeRunId") }.toSet().size == 1)
                check(contexts.all { it.getLong("generation") == 1L })
                check(contexts.map { it.getLong("dropped") }.sorted() == listOf(3L, 7L, 7L))
                check(contexts.map { it.getLong("droppedEpisodes") }.sorted() == listOf(2L, 5L, 5L))
                check(contexts.map { it.getLong("contendedDropped") }.sorted() == listOf(1L, 3L, 3L))
                check(Store(directory, build, { START_UTC }).createSnapshot().summary == snapshot.summary)
            }
            case("failed-span-duration-contract-roundtrip-and-corruption") { directory ->
                val store = Store(directory, build, { START_UTC })
                val failed = sample(1L).copy(result = Recorder.Result.FAILED)
                expect(Store.Failure.INVALID_DATA) {
                    store.append(batch(1L).copy(samples = listOf(failed.copy(durationNs = null))))
                }
                check(directory.listFiles()!!.isEmpty())
                store.append(batch(1L).copy(samples = listOf(failed)))
                val spans = spanFile(directory)
                val persisted = sampleJson(JSONObject(spans.readText()), 0)
                check(persisted.getString("result") == "failed" && persisted.getLong("durationNs") == 20L)
                check(store.createSnapshot().summary.sampleCount == 1L)
                rejectMutations(store, directory, spans, listOf({ sampleJson(it, 0).put("durationNs", JSONObject.NULL) }))
                val output = ByteArrayOutputStream().also { store.writeZip(store.createSnapshot(), it) }
                val exported = JSONObject(String(unzip(output.toByteArray()).getValue(spans.name), Charsets.UTF_8))
                check(sampleJson(exported, 0).getString("result") == "failed")
            }
            case("explicit-gradle-property-build-metadata-roundtrip") { directory ->
                // A deliberately synthetic property value, with no Git HEAD provenance claim.
                val explicit = Store.Build("0.0.0", "0000000", "gradle-property")
                val store = Store(directory, explicit, { START_UTC })
                store.append(batch(1L))
                val metadata = JSONObject(spanFile(directory).readText()).getJSONObject("build")
                check(keys(metadata) == setOf("version", "sourceCommit", "sourceOrigin"))
                check(metadata.getString("version") == explicit.version &&
                    metadata.getString("sourceCommit") == explicit.sourceCommit &&
                    metadata.getString("sourceOrigin") == explicit.sourceOrigin)
                val snapshot = store.createSnapshot()
                check(Store(directory, explicit, { START_UTC }).createSnapshot().files == snapshot.files)
                check(snapshot.summary.sampleCount == 2L)
            }
            check(passed > 0) { "unknown performance store case filter" }
            return "Input performance store verified: $passed cases."
        } finally {
            // This unique fixture root is the only directory this probe ever removes.
            check(root.deleteRecursively())
        }
    }

    private fun sample(sequence: Long) = Recorder.Sample(sequence, 1L,
        Recorder.DoctorLink(1L, 2L, 0L, 3L), Recorder.Phase.LOOKUP, 100L, 20L, Recorder.Result.OK)

    private fun sampleJson(document: JSONObject, index: Int) = document.getJSONArray("samples").getJSONObject(index)

    private fun rejectMutations(store: Store, directory: File, file: File, mutations: List<(JSONObject) -> Unit>) {
        val before = ownedBytes(directory)
        val original = file.readText()
        mutations.forEach { mutate ->
            val corrupt = JSONObject(original).also(mutate).toString().toByteArray(Charsets.UTF_8)
            file.writeBytes(corrupt)
            expect(Store.Failure.CORRUPT_DATA) { store.createSnapshot() }
            expect(Store.Failure.CORRUPT_DATA) { store.append(batch(7L)) }
            check(file.readBytes().contentEquals(corrupt))
            before.filterKeys { it != file.name }.forEach { (name, bytes) ->
                check(File(directory, name).readBytes().contentEquals(bytes))
            }
            file.writeText(original)
        }
        assertOwnedBytes(before, directory)
        check(store.createSnapshot().summary.fileCount == before.size)
    }

    private fun batch(sequence: Long, episode: Boolean = false): Recorder.Batch {
        val samples = listOf(sample(sequence), sample(sequence + 1L).copy(startNs = 80L))
        return Recorder.Batch(1L, Recorder.Mode.DOCTOR_ON, samples,
            if (episode) listOf(Recorder.SlowEpisode(50L, 200L, samples,
                listOf(Recorder.SlowTrigger(sequence, true)), false, 0L, 0L)) else emptyList(),
            3L, 2L, 1L)
    }

    private fun spanFile(directory: File): File = directory.listFiles()!!.single { it.name.endsWith("-spans.json") }
    private fun contextFile(directory: File, kind: String = "batch"): File = directory.listFiles()!!
        .filter { it.name.endsWith("-context.json") }.single { JSONObject(it.readText()).getString("kind") == kind }
    private fun ownedBytes(directory: File): Map<String, ByteArray> = directory.listFiles()!!
        .filter { it.name.startsWith("input-performance-") }.associate { it.name to it.readBytes() }
    private fun assertOwnedBytes(expected: Map<String, ByteArray>, directory: File) {
        val actual = ownedBytes(directory)
        check(actual.keys == expected.keys)
        expected.forEach { (name, bytes) -> check(actual.getValue(name).contentEquals(bytes)) }
    }

    private fun resourceSamples(count: Int): List<Resources.Sample> {
        var now = 1_000L
        var reading = 0L
        val recorder = Recorder(clockNs = { now }).apply {
            start(Recorder.Mode.DOCTOR_ON)
            onFieldChanged(ordinary = true, focused = true)
        }
        val sampler = Resources(clockNs = { now }, readings = {
            val index = reading++
            now += 10L
            Resources.Readings(100L + 25L * index, 2_048L + 1_024L * index, 10L + 2L * index, 20L + 7L * index)
        }, currentLease = recorder::resourceLease)
        check(sampler.poll() == null)
        return (1..count).map { index ->
            now = 1_000L + index.toLong() * RESOURCE_PERIOD_NS
            checkNotNull(sampler.poll())
        }
    }

    private fun assertResourceJson(actual: JSONObject, expected: Resources.Sample) {
        check(keys(actual) == RESOURCE_FIELDS)
        val values = mapOf("sequence" to expected.sequence, "intervalStartNs" to expected.intervalStartNs,
            "intervalEndNs" to expected.intervalEndNs, "readStartNs" to expected.readStartNs,
            "readEndNs" to expected.readEndNs, "cpuMs" to expected.cpuMs, "pssKb" to expected.pssKb,
            "gcCount" to expected.gcCount, "gcTimeMs" to expected.gcTimeMs,
            "missingMask" to expected.missingMask, "gapPolls" to expected.gapPolls)
        values.forEach { (field, value) ->
            if (value == null) check(actual.get(field) === JSONObject.NULL)
            else {
                check(actual.get(field) is Int || actual.get(field) is Long)
                check(actual.getLong(field) == value)
            }
        }
    }

    private const val RESOURCE_PERIOD_NS = 1_000_000_000L
    private val RESOURCE_FIELDS = setOf("sequence", "intervalStartNs", "intervalEndNs", "readStartNs", "readEndNs",
        "cpuMs", "pssKb", "gcCount", "gcTimeMs", "missingMask", "gapPolls")
    private val CONTEXT_V2_FIELDS = setOf("format", "schemaVersion", "createdUtcMs", "storeRunId", "generation", "kind",
        "spanFile", "dropped", "droppedEpisodes", "contendedDropped", "episode", "resources")
    private fun keys(value: JSONObject): Set<String> = value.keys().asSequence().toSet()
    private fun sha256(bytes: ByteArray): String = MessageDigest.getInstance("SHA-256")
        .digest(bytes).joinToString("") { "%02x".format(it.toInt() and 255) }

    private fun unzip(bytes: ByteArray): Map<String, ByteArray> = buildMap {
        ZipInputStream(ByteArrayInputStream(bytes)).use { zip ->
            while (true) {
                val entry = zip.nextEntry ?: break
                check(!entry.isDirectory && !containsKey(entry.name))
                put(entry.name, zip.readBytes())
                zip.closeEntry()
            }
        }
    }

    private fun expect(expected: Store.Failure, action: () -> Unit) {
        try { action() } catch (failure: Store.StoreException) {
            check(failure.failure == expected) { "expected $expected, got ${failure.failure}" }
            check(failure.message == expected.name) { "store failures must have fixed safe messages" }
            return
        }
        throw AssertionError("expected fixed store failure $expected")
    }
}
