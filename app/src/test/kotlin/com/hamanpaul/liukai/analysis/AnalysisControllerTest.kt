package com.hamanpaul.liukai.analysis

import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Failure
import com.hamanpaul.liukai.analysis.AndroidAnalysisController.Reply
import com.hamanpaul.liukai.core.analysis.AnalysisCodec
import com.hamanpaul.liukai.core.analysis.AnalysisControl
import com.hamanpaul.liukai.core.analysis.AnalysisSnapshot
import com.hamanpaul.liukai.core.analysis.ClearResult
import com.hamanpaul.liukai.core.analysis.CodeKind
import com.hamanpaul.liukai.core.analysis.ConfirmedPair
import com.hamanpaul.liukai.core.analysis.EngineObservation
import com.hamanpaul.liukai.core.analysis.ObservationKey
import com.hamanpaul.liukai.core.analysis.ObservationKind
import com.hamanpaul.liukai.core.analysis.ObservationReason
import com.hamanpaul.liukai.core.analysis.PairCategory
import com.hamanpaul.liukai.core.analysis.PairKey
import com.hamanpaul.liukai.core.doctor.DoctorBuildMetadata
import com.hamanpaul.liukai.core.doctor.DoctorClock
import com.hamanpaul.liukai.core.doctor.DoctorEditorState
import com.hamanpaul.liukai.core.doctor.DoctorStore
import com.hamanpaul.liukai.core.doctor.DoctorStoreResult
import com.hamanpaul.liukai.core.engine.EngineEvent
import com.hamanpaul.liukai.core.engine.EngineResult
import com.hamanpaul.liukai.core.engine.ImeEvent
import com.hamanpaul.liukai.core.engine.Language
import com.hamanpaul.liukai.core.engine.LiuEngine
import com.hamanpaul.liukai.core.ime.ImeController
import com.hamanpaul.liukai.core.table.CompiledTable
import com.hamanpaul.liukai.core.table.TableEntry
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executor
import java.util.concurrent.RejectedExecutionException
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertFailsWith
import kotlin.test.assertIs
import kotlin.test.assertNotNull
import kotlin.test.assertNotSame
import kotlin.test.assertNull
import kotlin.test.assertSame
import kotlin.test.assertTrue
import org.junit.Rule
import org.junit.rules.TemporaryFolder

/** Synthetic content, a real Store, and scheduling only controlled by this test. */
class AnalysisControllerTest {
    @get:Rule val temporary = TemporaryFolder()

    @Test
    fun `construction is disabled lazy and leaves a missing store untouched`() {
        val h = harness()

        assertFalse(h.controller.state.captureEnabled)
        assertFalse(h.controller.state.ready)
        assertNull(h.controller.state.savedSnapshot)
        assertEquals(0, h.worker.pendingCount)
        assertEquals(0, h.main.pendingCount)
        assertFalse(h.directory.exists())
    }

    @Test
    fun `fresh start replies with a view on main without creating a saved file`() {
        val h = harness()
        var reply: Reply? = null

        h.controller.start { reply = it }
        assertNull(reply, "start must not synchronously pretend that load completed")
        h.worker.runDue()
        assertNull(reply, "worker completion must be delivered through main")
        h.main.runAll()

        assertEquals(Reply.Viewed(AnalysisSnapshot()), reply)
        assertTrue(h.controller.state.ready)
        assertFalse(h.controller.state.captureEnabled)
        assertNull(h.controller.state.savedSnapshot, "a fresh view is not a durable save")
        assertFalse(h.directory.exists())
    }

    @Test
    fun `valid persisted consent resumes only after successful load reaches main`() {
        val initial = enabledSnapshot()
        val h = harness(initial)

        h.controller.start {}
        h.worker.runDue()
        assertFalse(h.controller.state.captureEnabled)
        h.main.runAll()

        assertTrue(h.controller.state.captureEnabled)
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertEquals(initial.control.generation, h.controller.state.generation)
        assertContentEquals(AnalysisCodec.encode(initial), h.finalFile.readBytes())
    }

    @Test
    fun `persisted OFF with old consent stays OFF and exposes the last saved snapshot`() {
        val initial = enabledSnapshot().copy(control = AnalysisControl(consentVersion = 1, generation = 7L))
        val h = harness(initial).also { it.start() }
        val trace = Trace(h)

        h.controller.editorChanged(ORDINARY, true)
        trace.reject()
        h.flush()

        assertFalse(h.controller.state.captureEnabled)
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertEquals(initial, h.read())
        assertTrue(trace.hooks.all { it == null })
    }

    @Test
    fun `explicit enable waits for real Store save and then the matching main ACK`() {
        val h = harness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        var reply: Reply? = null

        h.controller.enable(1) { reply = it }
        assertFalse(h.controller.state.captureEnabled)
        assertNull(reply, "enable cannot ACK before worker I/O")
        assertFalse(h.finalFile.exists())
        h.worker.runDue()

        assertTrue(h.finalFile.isFile, "the Controller must actually persist before ACK")
        val persisted = h.read()
        assertTrue(persisted.control.enabled)
        assertEquals(1, persisted.control.consentVersion)
        assertFalse(h.controller.state.captureEnabled, "a worker result alone cannot open the main gate")
        assertNull(reply)
        h.main.runAll()

        assertEquals(Reply.Saved(persisted), reply)
        assertEquals(persisted, h.controller.state.savedSnapshot)
        assertTrue(h.controller.state.captureEnabled)
        assertContentEquals(AnalysisCodec.encode(persisted), h.finalFile.readBytes())
        assertEquals(persisted, assertNotNull(AnalysisStore(h.directory).load()))
    }

    @Test
    fun `missing or unsupported consent never saves or installs an observer`() {
        for (consent in listOf(0, 2)) {
            val h = harness().also { it.start() }
            var reply: Reply? = null
            h.controller.enable(consent) { reply = it }
            h.settle()
            h.controller.editorChanged(ORDINARY, true)
            val trace = Trace(h)
            trace.reject()

            assertEquals(Reply.NotSaved(Failure.INVALID_CONSENT), reply)
            assertFalse(h.controller.state.captureEnabled)
            assertTrue(trace.hooks.all { it == null })
            assertFalse(h.directory.exists())
        }
    }

    @Test
    fun `real failed enable retains the last durable OFF snapshot and reports NOT SAVED`() {
        val initial = AnalysisSnapshot(control = AnalysisControl(generation = 7L))
        val h = harness(initial).also { it.start() }
        val before = h.finalFile.readBytes()
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        val foreign = File(obstacle, "foreign.txt").apply { writeText("synthetic foreign") }
        var reply: Reply? = null

        h.controller.enable(1) { reply = it }
        h.settle()

        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), reply)
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        assertContentEquals(before, h.finalFile.readBytes())
        assertEquals("synthetic foreign", foreign.readText())
    }

    @Test
    fun `ordinary actual rejection reaches the file once without changing input or creating a pair`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)

        trace.reject()
        h.flush()

        val saved = h.read()
        assertEquals(emptyList(), saved.pairs)
        assertEquals(listOf(REJECTION), saved.observations.map { it.key })
        assertEquals(1L, saved.observations.single().count)
        assertEquals(EVENT_TIME, saved.observations.single().firstSeenUtcMs)
        assertEquals(EVENT_TIME, saved.observations.single().lastSeenUtcMs)
        assertTrue(trace.hooks.all { it != null })
        assertNull(trace.observed.analysisObserver)
    }

    @Test
    fun `password field rejection is silent while the ordinary positive control is captured`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        for (inputType in listOf(0x81, 0x91, 0xe1, 0x12)) {
            h.controller.editorChanged(DoctorEditorState(inputType, 0), true)
            val trace = Trace(h)
            trace.reject()
            assertTrue(trace.hooks.all { it == null }, "password must be excluded before Engine snapshots")
        }

        h.assertOrdinaryPositiveControl()
    }

    @Test
    fun `private form excludes ambient rejection while the ordinary positive control is captured`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(DoctorEditorState(1, 0x1000000), true)
        val trace = Trace(h)

        trace.reject()
        assertTrue(trace.hooks.all { it == null }, "NO_PERSONALIZED_LEARNING excludes ambient content")

        h.assertOrdinaryPositiveControl()
    }

    @Test
    fun `unknown null and unfocused fields exclude actual rejection before the ordinary positive control`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        for ((editor, focused) in listOf(null to true, DoctorEditorState(0, 0) to true, ORDINARY to false)) {
            h.controller.editorChanged(editor, focused)
            val trace = Trace(h)
            trace.reject()
            assertTrue(trace.hooks.all { it == null })
        }

        h.assertOrdinaryPositiveControl()
    }

    @Test
    fun `real Doctor consent alone leaves analysis OFF and creates no content or queued work`() {
        val clock = object : DoctorClock {
            override fun wallUtcMs() = EVENT_TIME
            override fun monotonicNs() = 1L
        }
        val doctor = DoctorStore.open(temporary.newFolder().toPath(), DoctorBuildMetadata("1.0.0", "713a466"), clock)
        assertIs<DoctorStoreResult.Ok<Unit>>(doctor.enable())
        assertTrue(doctor.status().enabled)
        val h = harness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)

        trace.reject()

        assertTrue(trace.hooks.all { it == null })
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(0, h.worker.pendingCount)
        assertFalse(h.directory.exists())
    }

    @Test
    fun `hiding the soft view leaves the current logical editor eligible for actual hardware rejection`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val original = ImeController(engine()).apply { tableLoaded = true; startInput(1) }
        val observed = ImeController(engine()).apply { tableLoaded = true; startInput(1) }
        // View hiding has no Controller input-end call. Only finishInput changes that boundary.
        for ((keyCode, unicode) in listOf(29 to 'a'.code, 8 to '!'.code)) {
            val expected = original.keyDown(keyCode, 0, unicode, false, false, false)
            val actual = h.controller.withEngineObservation(observed.engine) {
                observed.keyDown(keyCode, 0, unicode, false, false, false)
            }
            assertEquals(expected, actual)
            assertEngineState(original.engine, observed.engine)
            assertNull(observed.engine.analysisObserver)
        }
        assertTrue(observed.engine.failed)
        h.flush()

        assertEquals(listOf(REJECTION), h.read().observations.map { it.key })
    }

    @Test
    fun `logical scope change rejects a callback captured in the previous ordinary scope`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)
        trace.reject()
        val oldHook = assertNotNull(trace.hooks.last(), "a valid operation must have a hook")

        h.controller.editorChanged(ORDINARY, true)
        oldHook(REJECTION)
        trace.reject()
        h.flush()

        assertEquals(2L, h.read().observations.single().count, "stale scope callback must not become a third event")
    }

    @Test
    fun `finishInput rejects a retained callback and the next actual rejection has a null hook`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)
        trace.reject()
        val oldHook = assertNotNull(trace.hooks.last())
        h.flush()

        h.controller.finishInput()
        oldHook(REJECTION)
        trace.reject()
        h.flush()

        assertTrue(trace.hooks.takeLast(2).all { it == null })
        assertEquals(1L, h.read().observations.single().count)
    }

    @Test
    fun `an unsafe replacement rejects the old callback and a real rejection without changing the input`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)
        trace.reject()
        val oldHook = assertNotNull(trace.hooks.last())
        h.flush()

        h.controller.editorChanged(DoctorEditorState(0x81, 0), true)
        oldHook(REJECTION)
        trace.reject()
        h.flush()

        assertTrue(trace.hooks.takeLast(2).all { it == null })
        assertEquals(1L, h.read().observations.single().count)
    }

    @Test
    fun `wrapper replaces any old hook and clears it rather than restoring it after success`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val observed = engine()
        val oldHook: (ObservationKey) -> Unit = {}
        observed.analysisObserver = oldHook
        var inAction: ((ObservationKey) -> Unit)? = null

        val actual = h.controller.withEngineObservation(observed) {
            inAction = observed.analysisObserver
            "unchanged action result"
        }

        assertEquals("unchanged action result", actual)
        assertNotNull(inAction)
        assertNotSame(oldHook, inAction)
        assertNull(observed.analysisObserver, "finally must leave null, never restore an old callback")
    }

    @Test
    fun `action exception is propagated unchanged while finally clears the analysis hook`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val observed = engine().apply { analysisObserver = {} }
        val originalFailure = IllegalStateException("synthetic input computation failure")

        val actual = runCatching {
            h.controller.withEngineObservation(observed) { throw originalFailure }
        }.exceptionOrNull()

        assertSame(originalFailure, actual, "only analysis failures may be isolated")
        assertNull(observed.analysisObserver)
    }

    @Test
    fun `disabled wrapper removes a preexisting hook before the real Engine rejection`() {
        val h = harness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)
        var staleCalls = 0
        trace.observed.analysisObserver = { staleCalls++ }

        trace.reject()

        assertEquals(0, staleCalls)
        assertTrue(trace.hooks.all { it == null })
        assertNull(trace.observed.analysisObserver)
        assertFalse(h.directory.exists())
    }

    @Test
    fun `late successful enable ACK cannot reopen the gate after disable revokes it`() {
        val h = harness(AnalysisSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        h.controller.enable(1) {}
        h.worker.runDue()
        val savedOn = h.read()
        assertTrue(savedOn.control.enabled, "this must be a real completed save awaiting main ACK")

        h.controller.disable {}
        val revokedGeneration = h.controller.state.generation
        assertFalse(h.controller.state.captureEnabled)
        h.main.runAll()
        val trace = Trace(h)
        trace.reject()

        assertFalse(h.controller.state.captureEnabled)
        assertEquals(revokedGeneration, h.controller.state.generation)
        assertTrue(trace.hooks.all { it == null })
    }

    @Test
    fun `BUSY disable still revokes immediately and old enable cannot erase NOT SAVED state`() {
        val h = harness(AnalysisSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        h.controller.enable(1) {}
        val before = h.controller.state.generation
        var reply: Reply? = null

        h.controller.disable { reply = it }

        assertEquals(Reply.NotSaved(Failure.BUSY), reply, "the one pending command slot is occupied")
        assertFalse(h.controller.state.captureEnabled)
        assertTrue(h.controller.state.generation > before)
        assertEquals(Failure.BUSY, h.controller.state.lastNotSaved)
        h.settle()

        assertFalse(h.controller.state.captureEnabled, "old enable success is not current consent")
        assertEquals(Failure.BUSY, h.controller.state.lastNotSaved)
    }

    @Test
    fun `main owned editor mutation rejects another thread without mutating collection state`() {
        val h = harness()
        val caught = AtomicReference<Throwable?>()
        val finished = CountDownLatch(1)
        Thread {
            try {
                h.controller.editorChanged(ORDINARY, true)
            } catch (failure: Throwable) {
                caught.set(failure)
            } finally {
                finished.countDown()
            }
        }.start()

        assertTrue(finished.await(5, TimeUnit.SECONDS), "owner check did not complete")
        assertIs<IllegalStateException>(caught.get())
        assertFalse(h.controller.state.captureEnabled)
        assertFalse(h.directory.exists())
    }

    @Test
    fun `disable before startup worker keeps the loaded generation revoked until a durable retry`() {
        val initial = enabledSnapshot()
        val h = harness(initial)
        var firstDisable: Reply? = null
        h.controller.start {}

        h.controller.disable { firstDisable = it }
        assertFalse(h.controller.state.captureEnabled)
        h.settle()

        assertEquals(initial, h.read(), "an unacknowledged disable must leave the last durable ON snapshot visible")
        assertTrue(h.controller.state.generation > initial.control.generation,
            "startup must adopt and invalidate the larger loaded generation")
        assertFalse(h.controller.state.captureEnabled)
        val notSaved = assertIs<Reply.NotSaved>(firstDisable)
        assertEquals(notSaved.reason, h.controller.state.lastNotSaved)

        var retry: Reply? = null
        h.controller.disable { retry = it }
        h.settle()

        val persisted = h.read()
        assertFalse(persisted.control.enabled)
        assertTrue(persisted.control.generation > initial.control.generation)
        assertEquals(Reply.Saved(persisted), retry, "only the explicit ready-state retry can ACK the durable OFF state")
        assertFalse(h.controller.state.captureEnabled)
        assertContentEquals(AnalysisCodec.encode(persisted), h.finalFile.readBytes())
    }

    @Test
    fun `disable after startup load but before main ACK cannot save a smaller generation`() {
        val initial = enabledSnapshot()
        val h = harness(initial)
        var disableReply: Reply? = null
        h.controller.start {}
        h.worker.runDue()
        assertFalse(h.controller.state.ready, "the loaded snapshot is still waiting for main")

        h.controller.disable { disableReply = it }
        assertFalse(h.controller.state.captureEnabled)
        h.worker.runDue()
        h.main.runAll()

        val persisted = h.read()
        assertTrue(persisted.control.generation >= initial.control.generation,
            "a command queued before load ACK must never roll the durable generation backwards")
        assertTrue(h.controller.state.generation > initial.control.generation)
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(initial, persisted, "NOT SAVED must not be presented as a durable disable")
        val notSaved = assertIs<Reply.NotSaved>(disableReply)
        assertEquals(notSaved.reason, h.controller.state.lastNotSaved)
    }

    @Test
    fun `startup revocation at the loaded generation limit stays MAX OFF and refuses explicit enable`() {
        val initial = enabledSnapshot().let { it.copy(control = it.control.copy(generation = Long.MAX_VALUE)) }
        val h = harness(initial)
        var disableReply: Reply? = null
        h.controller.start {}

        h.controller.disable { disableReply = it }
        h.settle()

        assertEquals(initial, h.read(), "an unacknowledged startup revoke cannot replace the durable MAX snapshot")
        assertEquals(Long.MAX_VALUE, h.controller.state.generation, "loaded MAX must never become a smaller RAM generation")
        assertFalse(h.controller.state.captureEnabled)
        val notSaved = assertIs<Reply.NotSaved>(disableReply)
        assertEquals(notSaved.reason, h.controller.state.lastNotSaved)
        var enableReply: Reply? = null

        h.controller.enable(1) { enableReply = it }
        h.settle()

        assertEquals(Reply.NotSaved(Failure.GENERATION_LIMIT), enableReply)
        assertEquals(Long.MAX_VALUE, h.controller.state.generation)
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(initial, h.read(), "a new ON save must not overwrite MAX with a smaller generation")
        assertContentEquals(AnalysisCodec.encode(initial), h.finalFile.readBytes())
    }

    @Test
    fun `BUSY second enable cannot release the first operation before its real main ACK`() {
        val h = harness(AnalysisSnapshot()).also { it.start() }
        var firstReply: Reply? = null
        var secondReply: Reply? = null
        h.controller.enable(1) { firstReply = it }

        h.controller.enable(1) { secondReply = it }

        assertTrue(h.controller.state.pending, "BUSY is not completion of the already accepted enable")
        assertEquals(Reply.NotSaved(Failure.BUSY), secondReply)
        assertNull(firstReply)
        assertFalse(h.read().control.enabled)
        h.settle()

        val persisted = h.read()
        assertEquals(Reply.Saved(persisted), firstReply)
        assertFalse(h.controller.state.pending, "the original main ACK finally releases the operation")
    }

    @Test
    fun `real first enable Saved ACK cannot erase a later BUSY result from another enable`() {
        val h = harness(AnalysisSnapshot()).also { it.start() }
        var firstReply: Reply? = null
        var secondReply: Reply? = null
        h.controller.enable(1) { firstReply = it }
        h.controller.enable(1) { secondReply = it }

        h.settle()

        val persisted = h.read()
        assertTrue(persisted.control.enabled, "the accepted first enable really saves ON")
        assertEquals(Reply.Saved(persisted), firstReply)
        assertContentEquals(AnalysisCodec.encode(persisted), h.finalFile.readBytes())
        assertEquals(Failure.BUSY, h.controller.state.lastNotSaved,
            "a prior operation ACK must not erase the newer visible command failure")
        assertEquals(Reply.NotSaved(Failure.BUSY), secondReply)
        assertFalse(h.controller.state.pending)
    }

    @Test
    fun `disable before start remains revoked after matching startup ACK until an explicit durable retry`() {
        val initial = enabledSnapshot()
        val h = harness(initial)
        var earlyDisable: Reply? = null
        h.controller.disable { earlyDisable = it }
        assertFalse(h.controller.state.captureEnabled)

        h.controller.start {}
        h.settle()

        assertEquals(initial, h.read(), "early NOT SAVED must retain the last durable ON file")
        assertFalse(h.controller.state.captureEnabled, "matching start ACK cannot undo an earlier RAM revocation")
        assertTrue(h.controller.state.generation > initial.control.generation)
        val notSaved = assertIs<Reply.NotSaved>(earlyDisable)
        assertEquals(notSaved.reason, h.controller.state.lastNotSaved)
        var retry: Reply? = null

        h.controller.disable { retry = it }
        h.settle()

        val persisted = h.read()
        assertFalse(persisted.control.enabled)
        assertTrue(persisted.control.generation > initial.control.generation)
        assertEquals(Reply.Saved(persisted), retry)
        assertContentEquals(AnalysisCodec.encode(persisted), h.finalFile.readBytes())
    }

    @Test
    fun `second start while load awaits main ACK is BUSY and cannot manufacture a revocation`() {
        val initial = enabledSnapshot()
        val h = harness(initial)
        var firstReply: Reply? = null
        var secondReply: Reply? = null
        h.controller.start { firstReply = it }
        h.worker.runDue()

        h.controller.start { secondReply = it }
        val queuedAfterSecondStart = h.worker.pendingCount
        h.settle()

        assertTrue(h.controller.state.captureEnabled, "a duplicate start is not a user revocation")
        assertEquals(initial.control.generation, h.controller.state.generation)
        assertEquals(initial, h.read())
        assertEquals(Reply.Viewed(initial), firstReply)
        assertEquals(Reply.NotSaved(Failure.BUSY), secondReply)
        assertEquals(0, queuedAfterSecondStart, "duplicate start must not enqueue another load")
        assertFalse(h.controller.state.pending)
    }

    @Test
    fun `start after a completed load replies asynchronously from the saved view without worker IO`() {
        for (initial in listOf(null, contentSnapshot())) {
            val h = harness(initial).also { it.start() }
            val beforeState = h.controller.state
            val beforeBytes = h.finalFile.takeIf { it.isFile }?.readBytes()
            var reply: Reply? = null

            h.controller.start { reply = it }

            assertNull(reply, "opening an already loaded view still acknowledges on main")
            assertTrue(h.controller.state.pending)
            assertEquals(beforeState.captureEnabled, h.controller.state.captureEnabled,
                "opening a view cannot revoke persisted collection consent")
            assertEquals(beforeState.savedSnapshot, h.controller.state.savedSnapshot)
            assertEquals(0, h.worker.pendingCount, "a ready view must not enqueue another load or save")
            assertEquals(1, h.main.pendingCount)
            h.main.runAll()

            assertEquals(Reply.Viewed(initial ?: AnalysisSnapshot()), reply)
            assertEquals(beforeState, h.controller.state)
            assertEquals(0, h.worker.pendingCount)
            if (beforeBytes == null) {
                assertFalse(h.directory.exists(), "opening a fresh view cannot manufacture a saved snapshot")
            } else {
                assertContentEquals(beforeBytes, h.finalFile.readBytes())
                assertEquals(initial, h.read())
            }
        }
    }

    @Test
    fun `65 actual rejections retain 64 events and visibly account for one overflow with one active wakeup`() {
        val initial = enabledSnapshot()
        val h = harness(initial).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val before = h.finalFile.readBytes()
        val trace = Trace(h)

        repeat(65) { trace.reject() }

        assertEquals(1, h.worker.pendingCount, "input may keep only one coalesced active job")
        assertContentEquals(before, h.finalFile.readBytes(), "offer cannot pretend that worker I/O happened")
        h.flush()

        val persisted = h.read()
        assertEquals(listOf(REJECTION), persisted.observations.map { it.key })
        assertEquals(64L, persisted.observations.single().count)
        assertEquals(1L, persisted.control.dropped)
        assertEquals(persisted, h.controller.state.savedSnapshot)
        assertEquals(1L, assertNotNull(h.controller.state.savedSnapshot).control.dropped)
        assertEquals(0, h.worker.pendingCount)
    }

    @Test
    fun `overflow loss saturates at MAX without discarding the 64 accepted real events`() {
        val initial = enabledSnapshot().let {
            it.copy(control = it.control.copy(dropped = Long.MAX_VALUE - 1L, pruned = 2L, clockRollback = 3L))
        }
        val h = harness(initial).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)

        repeat(66) { trace.reject() }
        h.flush()

        val persisted = h.read()
        assertEquals(64L, persisted.observations.single().count)
        assertEquals(REJECTION, persisted.observations.single().key)
        assertEquals(EVENT_TIME, persisted.observations.single().firstSeenUtcMs)
        assertEquals(EVENT_TIME, persisted.observations.single().lastSeenUtcMs)
        assertEquals(initial.control.copy(dropped = Long.MAX_VALUE), persisted.control)
        assertEquals(persisted, h.controller.state.savedSnapshot)
    }

    @Test
    fun `one event saves at 250 virtual milliseconds with acceptance wall time instead of save time`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val before = h.finalFile.readBytes()
        Trace(h).reject()
        h.nowUtcMs = 5_000L

        h.worker.advanceBy(249L)
        h.main.runAll()
        assertContentEquals(before, h.finalFile.readBytes(), "a partial batch must still wait at 249 ms")
        assertEquals(1, h.worker.pendingCount)
        h.worker.advanceBy(1L)
        h.main.runAll()

        val observation = h.read().observations.single()
        assertEquals(1L, observation.count)
        assertEquals(EVENT_TIME, observation.firstSeenUtcMs)
        assertEquals(EVENT_TIME, observation.lastSeenUtcMs)
        assertEquals(0, h.worker.pendingCount)
    }

    @Test
    fun `the sixteenth real event advances one coalesced batch without waiting 250 milliseconds`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val before = h.finalFile.readBytes()
        val trace = Trace(h)

        repeat(15) { trace.reject() }
        h.worker.runDue()
        h.main.runAll()
        assertContentEquals(before, h.finalFile.readBytes(), "15 events alone do not make an immediate batch")
        assertEquals(1, h.worker.pendingCount)
        trace.reject()
        assertEquals(1, h.worker.pendingCount, "the immediate wakeup replaces the delayed one")
        h.worker.runDue()
        h.main.runAll()

        assertEquals(16L, h.read().observations.single().count)
        assertEquals(0, h.worker.pendingCount)
    }

    @Test
    fun `64 real events produce actual saved file histories of 16 32 48 and 64 occurrences`() {
        val directory = File(temporary.newFolder(), "analysis")
        AnalysisStore(directory).save(enabledSnapshot())
        val worker = ManualWorker()
        val main = RecordingMain(directory)
        val controller = AndroidAnalysisController(AnalysisStore(directory), main, worker) { EVENT_TIME }
        controller.start {}
        worker.runDue()
        main.runAll()
        main.savedBytes.clear()
        controller.editorChanged(ORDINARY, true)
        val original = engine()
        val observed = engine()

        repeat(64) {
            for (event in listOf(ImeEvent.Key('a'), ImeEvent.Key('!'))) {
                val expected = original.handle(event)
                val actual = controller.withEngineObservation(observed) { observed.handle(event) }
                assertEquals(expected, actual)
                assertEngineState(original, observed)
                assertNull(observed.analysisObserver)
            }
            assertTrue(observed.failed)
        }
        assertEquals(1, worker.pendingCount)
        worker.runDue()
        main.runAll()

        val snapshots = main.savedBytes.map { AnalysisCodec.decode(it) }
        assertEquals(listOf(16L, 32L, 48L, 64L), snapshots.map { snapshot -> snapshot.observations.sumOf { it.count } })
        snapshots.forEachIndexed { index, snapshot ->
            assertEquals(listOf(REJECTION), snapshot.observations.map { it.key })
            assertContentEquals(AnalysisCodec.encode(snapshot), main.savedBytes[index])
        }
        assertEquals(snapshots.last(), assertNotNull(AnalysisStore(directory).load()))
    }

    @Test
    fun `disable ACK includes all accepted observations and overflow in the actual final OFF file`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)
        repeat(65) { trace.reject() }
        var reply: Reply? = null
        var bytesAtAck: ByteArray? = null

        h.controller.disable {
            reply = it
            bytesAtAck = h.finalFile.readBytes()
        }
        assertFalse(h.controller.state.captureEnabled)
        assertNull(reply, "the barrier must not ACK before the worker saves the final OFF snapshot")
        h.settle()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        val acknowledgedBytes = assertNotNull(bytesAtAck)
        assertContentEquals(AnalysisCodec.encode(saved), acknowledgedBytes,
            "the Saved reply must describe the actual file when that ACK is delivered")
        assertFalse(saved.control.enabled)
        assertEquals(64L, saved.observations.sumOf { it.count }, "revocation cannot silently lose previously accepted facts")
        assertEquals(1L, saved.control.dropped)
        assertEquals(saved, h.read())
        h.worker.advanceBy(1_000L)
        h.main.runAll()

        assertContentEquals(acknowledgedBytes, h.finalFile.readBytes(), "no old write may land after successful disable ACK")
        assertEquals(0, h.worker.pendingCount)
        assertFalse(h.controller.state.captureEnabled)
    }

    @Test
    fun `a rejected worker schedule reports NOT SAVED without escaping and permits explicit start retry`() {
        val directory = File(temporary.newFolder(), "analysis")
        val delegate = ManualWorker()
        var reject = true
        val worker = object : AnalysisWorker {
            override fun schedule(delayMs: Long, action: () -> Unit): AnalysisWorker.Cancellation {
                if (reject) throw RejectedExecutionException("synthetic schedule rejection")
                return delegate.schedule(delayMs, action)
            }
        }
        val main = ManualMain()
        val controller = AndroidAnalysisController(AnalysisStore(directory), main, worker) { EVENT_TIME }
        var reply: Reply? = null

        val escaped = runCatching { controller.start { reply = it } }.exceptionOrNull()

        assertNull(escaped, "scheduler rejection must become an analysis failure rather than escape to the caller")
        main.runAll()
        assertEquals(Reply.NotSaved(Failure.ANALYSIS), reply)
        assertEquals(Failure.ANALYSIS, controller.state.lastNotSaved)
        assertFalse(controller.state.captureEnabled)
        assertFalse(controller.state.pending)
        assertFalse(directory.exists())
        reject = false
        reply = null

        controller.start { reply = it }
        delegate.runDue()
        main.runAll()

        assertEquals(Reply.Viewed(AnalysisSnapshot()), reply)
        assertTrue(controller.state.ready)
        assertFalse(controller.state.pending)
        assertFalse(controller.state.captureEnabled)
        assertFalse(directory.exists())
    }

    @Test
    fun `disable preserves an accepted batch dequeued immediately before RAM revocation`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)
        repeat(64) { trace.reject() }

        // ManualWorker has no seam inside drain. Replay the actual private worker phases only
        // at this dequeue/disable boundary; the DTOs come from real Engine offers and takeBatch.
        val dequeue = h.controller.javaClass.getDeclaredMethod("takeBatch").apply { isAccessible = true }
        val held = assertIs<Pair<*, *>>(dequeue.invoke(h.controller))
        val heldEvents = assertIs<List<*>>(held.first)
        val heldLoss = assertIs<Long>(held.second)
        assertEquals(16, heldEvents.size)
        assertEquals(0L, heldLoss)
        var reply: Reply? = null
        var bytesAtAck: ByteArray? = null

        h.controller.disable {
            reply = it
            bytesAtAck = h.finalFile.readBytes()
        }
        assertFalse(h.controller.state.captureEnabled)
        val saveDequeued = h.controller.javaClass.getDeclaredMethod("saveBatch", List::class.java, java.lang.Long.TYPE)
            .apply { isAccessible = true }
        saveDequeued.invoke(h.controller, heldEvents, heldLoss)
        h.settle()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertEquals(64L, saved.observations.sumOf { it.count },
            "RAM revocation cannot discard the 16 facts already dequeued by the prior serial worker phase")
        assertFalse(saved.control.enabled)
        assertEquals(0L, saved.control.dropped)
        val acknowledgedBytes = assertNotNull(bytesAtAck)
        assertContentEquals(AnalysisCodec.encode(saved), acknowledgedBytes)
        assertEquals(saved, h.read())
        h.worker.advanceBy(1_000L)
        h.main.runAll()

        assertContentEquals(acknowledgedBytes, h.finalFile.readBytes())
        assertEquals(0, h.worker.pendingCount)
        assertFalse(h.controller.state.captureEnabled)
    }

    @Test
    fun `real Store failure latches before main notice and prevents the next actual rejection lease`() {
        val h = phaseHarness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val before = h.finalFile.readBytes()
        val trace = ControlledTrace(h.controller)
        trace.reject()
        File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }

        h.worker.advanceBy(250L)
        assertTrue(h.main.pendingCount > 0, "the failure notice is deliberately still pending")
        trace.reject()

        assertTrue(trace.hooks.takeLast(2).all { it == null }, "atomic fault must stop leases before main consumes the notice")
        assertEquals(0, h.worker.pendingCount)
        assertContentEquals(before, h.finalFile.readBytes())
        h.main.runAll()
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        assertFalse(h.controller.state.pending)
    }

    @Test
    fun `an acquired lease preserves original rejection after worker fault but cannot offer its DTO`() {
        val h = phaseHarness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        ControlledTrace(h.controller).reject()
        File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        val original = engine()
        val observed = engine()
        assertEquals(original.handle(ImeEvent.Key('a')), observed.handle(ImeEvent.Key('a')))
        val expected = original.handle(ImeEvent.Key('!'))

        val actual = h.controller.withEngineObservation(observed) {
            assertNotNull(observed.analysisObserver, "this lease begins before the worker fails")
            h.worker.advanceBy(250L)
            observed.handle(ImeEvent.Key('!'))
        }

        assertEquals(expected, actual)
        assertEngineState(original, observed)
        assertNull(observed.analysisObserver)
        assertEquals(0, h.worker.pendingCount, "the in-flight observer cannot publish after the atomic fault")
        val next = ControlledTrace(h.controller)
        next.reject()
        assertTrue(next.hooks.all { it == null })
        h.main.runAll()
        assertFalse(h.controller.state.captureEnabled)
    }

    @Test
    fun `a held old generation fault notice cannot close a successfully enabled newer generation`() {
        val h = phaseHarness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        ControlledTrace(h.controller).reject()
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        h.worker.advanceBy(250L)
        val oldFaultNotice = h.main.removeNext()
        val oldGeneration = h.controller.state.generation
        assertTrue(obstacle.delete())
        var enabled: Reply? = null

        h.controller.enable(1) { enabled = it }
        h.worker.runDue()
        h.main.runAll()
        val saved = assertIs<Reply.Saved>(enabled).snapshot
        assertTrue(saved.control.generation > oldGeneration)
        assertTrue(h.controller.state.captureEnabled)
        oldFaultNotice.run()

        assertTrue(h.controller.state.captureEnabled)
        assertEquals(saved.control.generation, h.controller.state.generation)
        assertEquals(saved, h.controller.state.savedSnapshot)
        assertEquals(saved, h.read())
        val next = ControlledTrace(h.controller)
        next.reject()
        assertTrue(next.hooks.all { it != null }, "the older fault latch cannot poison the new generation")
    }

    @Test
    fun `automatic offer schedule rejection keeps original input and permits an explicit durable disable retry`() {
        val h = phaseHarness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val before = h.finalFile.readBytes()
        h.worker.rejectNext = true
        val trace = ControlledTrace(h.controller)

        val escaped = runCatching { trace.reject() }.exceptionOrNull()

        assertNull(escaped)
        assertContentEquals(before, h.finalFile.readBytes())
        val next = ControlledTrace(h.controller)
        next.reject()
        assertTrue(next.hooks.all { it == null })
        h.main.runAll()
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved)
        var reply: Reply? = null
        h.controller.disable { reply = it }
        h.settle()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertFalse(saved.control.enabled)
        assertEquals(1L, saved.observations.sumOf { it.count })
        assertEquals(saved, h.read())
    }

    @Test
    fun `drain tail schedule rejection is visible without escape and disable settles the remaining accepted facts`() {
        val h = phaseHarness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = ControlledTrace(h.controller)
        repeat(64) { trace.reject() }
        h.worker.rejectNext = true

        val escaped = runCatching { h.worker.runDue() }.exceptionOrNull()

        assertNull(escaped, "a failed drain-tail schedule cannot escape its serial worker task")
        assertEquals(16L, h.read().observations.sumOf { it.count }, "only the first batch was actually saved")
        h.main.runAll()
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved)
        assertFalse(h.controller.state.pending)
        var reply: Reply? = null
        h.controller.disable { reply = it }
        h.settle()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertFalse(saved.control.enabled)
        assertEquals(64L, saved.observations.sumOf { it.count })
        assertEquals(saved, h.read())
        assertEquals(0, h.worker.pendingCount)
    }

    @Test
    fun `BUSY clear revokes immediately without cancelling the active enable or letting its ACK reopen capture`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        var enableReply: Reply? = null
        h.controller.enable(1) { enableReply = it }
        val previous = h.controller.state.generation
        var clearReply: Reply? = null

        h.controller.clearAndDisable { clearReply = it }

        assertTrue(h.controller.state.generation > previous, "even BUSY clear must invalidate the current generation")
        assertFalse(h.controller.state.captureEnabled)
        assertTrue(h.controller.state.pending, "BUSY does not finish the active enable")
        assertEquals(Reply.NotSaved(Failure.BUSY), clearReply)
        h.settle()
        assertIs<Reply.Saved>(enableReply)
        assertFalse(h.controller.state.captureEnabled)
        assertFalse(h.controller.state.pending)
        assertEquals(Failure.BUSY, h.controller.state.lastNotSaved)
    }

    @Test
    fun `clear discards queued content loss and both stored sections before its exact empty OFF ACK`() {
        val h = harness(contentSnapshot()).also { it.start() }
        val foreign = File(h.directory, "foreign.txt").apply { writeText("synthetic foreign") }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)
        repeat(65) { trace.reject() }
        val oldHook = assertNotNull(trace.hooks.last())
        var reply: Reply? = null
        var bytesAtAck: ByteArray? = null

        h.controller.clearAndDisable { reply = it; bytesAtAck = h.finalFile.readBytes() }
        assertFalse(h.controller.state.captureEnabled)
        h.settle()

        val result = assertIs<Reply.Saved>(reply)
        val saved = result.snapshot
        assertEquals(ClearResult.CLEARED, result.clearResult)
        assertEquals(emptyList(), saved.pairs)
        assertEquals(emptyList(), saved.observations)
        assertFalse(saved.control.enabled)
        assertEquals(0, saved.control.consentVersion)
        assertEquals(0L, saved.control.dropped)
        assertEquals(0L, saved.control.pruned)
        assertEquals(0L, saved.control.clockRollback)
        assertTrue(saved.control.generation > 7L)
        val acknowledgedBytes = assertNotNull(bytesAtAck)
        assertContentEquals(AnalysisCodec.encode(saved), acknowledgedBytes)
        oldHook(REJECTION)
        h.worker.advanceBy(1_000L)
        h.main.runAll()
        assertContentEquals(acknowledgedBytes, h.finalFile.readBytes())
        assertEquals("synthetic foreign", foreign.readText())
    }

    @Test
    fun `explicit clear before start strictly loads MAX and never wraps or enables that generation`() {
        val initial = contentSnapshot().let { it.copy(control = it.control.copy(generation = Long.MAX_VALUE)) }
        val h = harness(initial)
        var reply: Reply? = null

        h.controller.clearAndDisable { reply = it }
        h.settle()

        val result = assertIs<Reply.Saved>(reply)
        assertEquals(Long.MAX_VALUE, result.snapshot.control.generation)
        assertFalse(result.snapshot.control.enabled)
        assertEquals(0, result.snapshot.control.consentVersion)
        assertEquals(ClearResult.CLEARED_AT_GENERATION_LIMIT, result.clearResult)
        assertEquals(result.snapshot, h.read())
        assertTrue(h.controller.state.ready)
        assertEquals(Long.MAX_VALUE, h.controller.state.generation)
        var enable: Reply? = null
        h.controller.enable(1) { enable = it }
        h.settle()
        assertEquals(Reply.NotSaved(Failure.GENERATION_LIMIT), enable)
        assertEquals(result.snapshot, h.read())
    }

    @Test
    fun `explicit clear recovers typed incomplete or corrupt owned state without deleting foreign data`() {
        for (incomplete in listOf(true, false)) {
            val h = harness(contentSnapshot())
            val foreign = File(h.directory, "foreign.txt").apply { writeText("synthetic foreign") }
            if (incomplete) File(h.directory, "snapshot.pending").writeText("PENDING\n")
            else h.finalFile.writeText("synthetic invalid TSV")
            h.start()
            assertFalse(h.controller.state.captureEnabled)
            val knownGeneration = h.controller.state.generation
            var reply: Reply? = null

            h.controller.clearAndDisable { reply = it }
            h.settle()

            val saved = assertIs<Reply.Saved>(reply).snapshot
            assertEquals(emptyList(), saved.pairs)
            assertEquals(emptyList(), saved.observations)
            assertFalse(saved.control.enabled)
            assertEquals(0, saved.control.consentVersion)
            assertTrue(saved.control.generation > knownGeneration)
            assertEquals(saved, h.read())
            assertTrue(h.controller.state.ready)
            assertFalse(h.controller.state.captureEnabled)
            assertFalse(File(h.directory, "snapshot.pending").exists())
            assertFalse(File(h.directory, "snapshot.tsv.tmp").exists())
            assertEquals("synthetic foreign", foreign.readText())
        }
    }

    @Test
    fun `real clear save failure stays NOT SAVED and an explicit repaired retry preserves foreign bytes`() {
        val initial = contentSnapshot()
        val h = harness(initial).also { it.start() }
        val before = h.finalFile.readBytes()
        val foreign = File(h.directory, "foreign.txt").apply { writeText("synthetic foreign") }
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        val sentinel = File(obstacle, "sentinel.txt").apply { writeText("synthetic obstacle") }
        var reply: Reply? = null

        h.controller.clearAndDisable { reply = it }
        assertFalse(h.controller.state.captureEnabled)
        h.settle()

        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), reply)
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertContentEquals(before, h.finalFile.readBytes())
        assertEquals("synthetic obstacle", sentinel.readText())
        assertEquals("synthetic foreign", foreign.readText())
        assertTrue(sentinel.delete()) // Repair only this test's owned-path obstacle.
        assertTrue(obstacle.delete())
        reply = null
        h.controller.clearAndDisable { reply = it }
        h.settle()
        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertEquals(emptyList(), saved.pairs)
        assertEquals(emptyList(), saved.observations)
        assertFalse(saved.control.enabled)
        assertEquals(saved, h.read())
        assertEquals("synthetic foreign", foreign.readText())
    }

    @Test
    fun `clear cannot turn a real IO load failure into an empty saved success`() {
        val parent = temporary.newFile().apply { writeText("synthetic foreign parent") }
        val h = Harness(File(parent, "analysis"))
        var reply: Reply? = null

        h.controller.clearAndDisable { reply = it }
        h.settle()

        assertEquals(Reply.NotSaved(Failure.IO), reply)
        assertEquals("synthetic foreign parent", parent.readText())
        assertFalse(h.directory.exists())
        assertFalse(h.controller.state.captureEnabled)
        assertFalse(h.controller.state.pending)
        assertNull(h.controller.state.savedSnapshot)
    }

    @Test
    fun `private form permits explicit pair confirmation twice with event time while category edit adds no occurrence`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(DoctorEditorState(1, 0x1000000), true)
        Trace(h).reject()
        val key = PairKey("synthetic wrong", "synthetic correct")
        var reply: Reply? = null

        h.controller.confirmPair(key) { reply = it }
        h.nowUtcMs = 5_000L
        h.settle()
        var saved = h.read()
        assertEquals(listOf(key), saved.pairs.map { it.key })
        assertEquals(Reply.Saved(saved), reply)
        assertEquals(EVENT_TIME, saved.pairs.single().firstSeenUtcMs)
        assertEquals(EVENT_TIME, saved.pairs.single().lastSeenUtcMs)
        h.nowUtcMs = 2_000L
        h.controller.confirmPair(key) { reply = it }
        h.nowUtcMs = 9_000L
        h.settle()
        h.controller.editCategory(key, PairCategory.TYPO) { reply = it }
        h.nowUtcMs = 10_000L
        h.settle()

        saved = h.read()
        val pair = saved.pairs.single()
        assertEquals(2L, pair.count)
        assertEquals(EVENT_TIME, pair.firstSeenUtcMs)
        assertEquals(2_000L, pair.lastSeenUtcMs)
        assertEquals(PairCategory.TYPO, pair.category)
        assertEquals(emptyList(), saved.observations)
        assertEquals(Reply.Saved(saved), reply)
    }

    @Test
    fun `confirmation clock failure stops observation before its main notice and preserves durable content`() {
        val initial = contentSnapshot()
        val h = harness(initial).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val beforeBytes = h.finalFile.readBytes()
        h.clockFailure = IllegalStateException("synthetic confirmation clock failure")
        var reply: Reply? = null

        h.controller.confirmPair(PairKey("synthetic clock wrong", "synthetic clock correct")) { reply = it }

        assertEquals(Reply.NotSaved(Failure.ANALYSIS), reply)
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved)
        assertFalse(h.controller.state.pending)
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertContentEquals(beforeBytes, h.finalFile.readBytes())
        assertEquals(0, h.worker.pendingCount, "a failed event timestamp cannot enqueue a pair or save")
        assertEquals(1, h.main.pendingCount)
        val whileNoticeIsPending = Trace(h)
        whileNoticeIsPending.reject()
        assertTrue(whileNoticeIsPending.hooks.all { it == null },
            "the atomic fault must stop real Engine observation before main receives its notice")
        assertEquals(0, h.worker.pendingCount)
        h.main.runAll()

        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved)
        assertContentEquals(beforeBytes, h.finalFile.readBytes())
        h.clockFailure = null
        var disabled: Reply? = null
        h.controller.disable { disabled = it }
        h.settle()

        val recovered = assertIs<Reply.Saved>(disabled).snapshot
        assertEquals(initial.copy(control = initial.control.copy(enabled = false,
            generation = initial.control.generation + 1L)), recovered)
        assertContentEquals(AnalysisCodec.encode(recovered), h.finalFile.readBytes())
        assertEquals(recovered, h.read())
        assertEquals(recovered, h.controller.state.savedSnapshot)
        assertFalse(h.controller.state.captureEnabled)
        assertNull(h.controller.state.lastNotSaved, "only the successful explicit control retires this fault")
    }

    @Test
    fun `OFF inspection category edit and deletion remain available but a new pair is denied`() {
        val initial = contentSnapshot(enabled = false)
        val h = harness(initial).also { it.start() }
        var reply: Reply? = null
        h.controller.inspect { reply = it }
        h.settle()
        assertEquals(initial, assertIs<Reply.Viewed>(reply).snapshot)
        val before = h.finalFile.readBytes()
        h.controller.confirmPair(PairKey("new wrong", "new correct")) { reply = it }
        h.settle()
        assertEquals(Reply.NotSaved(Failure.NOT_ENABLED), reply)
        assertContentEquals(before, h.finalFile.readBytes())

        h.controller.editCategory(initial.pairs.single().key, PairCategory.MISSED_INPUT) { reply = it }
        h.settle()
        val edited = assertIs<Reply.Saved>(reply).snapshot
        assertEquals(initial.pairs.single().copy(category = PairCategory.MISSED_INPUT), edited.pairs.single())
        assertFalse(edited.control.enabled)
        h.controller.deletePair(initial.pairs.single().key) { reply = it }
        h.settle()
        assertEquals(emptyList(), assertIs<Reply.Saved>(reply).snapshot.pairs)
        h.controller.deleteObservation(initial.observations.single().key) { reply = it }
        h.settle()
        val deleted = assertIs<Reply.Saved>(reply).snapshot
        assertEquals(emptyList(), deleted.pairs)
        assertEquals(emptyList(), deleted.observations)
        assertFalse(deleted.control.enabled)
        assertEquals(deleted, h.read())
    }

    @Test
    fun `manual BUSY preserves the accepted confirmation and its later ACK preserves the newer failure`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        val firstKey = PairKey("first wrong", "first correct")
        var first: Reply? = null
        var second: Reply? = null
        h.controller.confirmPair(firstKey) { first = it }
        h.controller.confirmPair(PairKey("second wrong", "second correct")) { second = it }

        assertTrue(h.controller.state.pending)
        assertEquals(Reply.NotSaved(Failure.BUSY), second)
        assertNull(first)
        h.settle()

        val saved = assertIs<Reply.Saved>(first).snapshot
        assertEquals(listOf(firstKey), saved.pairs.map { it.key })
        assertEquals(1L, saved.pairs.single().count)
        assertEquals(saved, h.read())
        assertFalse(h.controller.state.pending)
        assertEquals(Failure.BUSY, h.controller.state.lastNotSaved)
    }

    @Test
    fun `invalid manual text returns static failure without content in diagnostics or persisted bytes`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        val before = h.finalFile.readBytes()
        val marker = "SYNTHETIC_PRIVATE"
        for (key in listOf(PairKey("$marker\twrong", "correct"), PairKey(marker, marker),
            PairKey(marker + "x".repeat(65), "correct"))) {
            var reply: Reply? = null

            val escaped = runCatching { h.controller.confirmPair(key) { reply = it } }.exceptionOrNull()
            assertNull(escaped)
            h.settle()

            assertEquals(Reply.NotSaved(Failure.INVALID_COMMAND), reply)
            assertEquals(Failure.INVALID_COMMAND, h.controller.state.lastNotSaved)
            assertFalse(reply.toString().contains(marker))
            assertFalse(h.controller.state.toString().contains(marker))
            assertContentEquals(before, h.finalFile.readBytes())
            assertTrue(h.controller.state.captureEnabled)
            assertFalse(h.controller.state.pending)
        }
    }

    @Test
    fun `inspect flushes accepted facts applies TTL and rankings and returns an immutable stable preview source`() {
        val now = 30L * 24L * 60L * 60L * 1_000L
        val low = ConfirmedPair(PairKey("fresh low", "correct low"), PairCategory.UNKNOWN, 1L, now - 2L, now - 2L)
        val high = ConfirmedPair(PairKey("fresh high", "correct high"), PairCategory.UNKNOWN, 3L, now - 1L, now - 1L)
        val expired = ConfirmedPair(PairKey("expired", "correct expired"), PairCategory.UNKNOWN, 9L, 0L, 0L)
        val oldObservation = EngineObservation(REJECTION.copy(codeSnapshot = "x"), 1L, 0L, 0L)
        val initial = enabledSnapshot().copy(pairs = listOf(low, expired, high), observations = listOf(oldObservation))
        val h = harness(initial).also { it.start() }
        h.nowUtcMs = now
        h.controller.editorChanged(ORDINARY, true)
        Trace(h).reject()
        var reply: Reply? = null

        h.controller.inspect { reply = it }
        h.settle()

        val view = assertIs<Reply.Viewed>(reply).snapshot
        assertEquals(listOf(high, low), view.pairs)
        assertEquals(listOf(REJECTION), view.observations.map { it.key })
        assertEquals(1L, view.observations.single().count)
        assertEquals(2L, view.control.pruned)
        assertFailsWith<UnsupportedOperationException> { (view.pairs as MutableList<ConfirmedPair>).clear() }
        assertFailsWith<UnsupportedOperationException> { (view.observations as MutableList<EngineObservation>).clear() }
        val previewBytes = AnalysisCodec.encode(view)
        h.nowUtcMs = now + 10L
        h.controller.confirmPair(PairKey("later wrong", "later correct")) { reply = it }
        h.settle()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertEquals(3, saved.pairs.size)
        assertEquals(1L, saved.observations.single().count)
        assertContentEquals(previewBytes, AnalysisCodec.encode(view))
        assertEquals(listOf(high, low), view.pairs)
        assertContentEquals(AnalysisCodec.encode(saved), h.finalFile.readBytes())
    }

    @Test
    fun `explicit clear before start preserves a valid larger generation before writing the empty OFF state`() {
        val h = harness(contentSnapshot())
        var reply: Reply? = null

        h.controller.clearAndDisable { reply = it }
        h.settle()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertTrue(saved.control.generation > 7L)
        assertFalse(saved.control.enabled)
        assertEquals(0, saved.control.consentVersion)
        assertEquals(emptyList(), saved.pairs)
        assertEquals(emptyList(), saved.observations)
        assertEquals(saved.control.generation, h.controller.state.generation)
        assertTrue(h.controller.state.ready)
        assertEquals(saved, h.read())
    }

    @Test
    fun `inspect cannot strand accepted observations and overflow after replacing their automatic wakeup`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val trace = Trace(h)
        repeat(65) { trace.reject() }
        var reply: Reply? = null

        h.controller.inspect { reply = it }
        h.settle()
        h.worker.advanceBy(250L)
        h.main.runAll()

        val view = assertIs<Reply.Viewed>(reply).snapshot
        assertEquals(64L, view.observations.sumOf { it.count })
        assertEquals(1L, view.control.dropped)
        val expectedBytes = AnalysisCodec.encode(view)
        assertContentEquals(expectedBytes, h.finalFile.readBytes(),
            "inspection must preserve the cancelled automatic batch's durability work")
        val independentlyReloaded = assertNotNull(AnalysisStore(h.directory).load())
        assertContentEquals(expectedBytes, AnalysisCodec.encode(independentlyReloaded))
        assertEquals(0, h.worker.pendingCount)
    }

    @Test
    fun `inspection clock failure is isolated on the worker and acknowledged without changing durable content`() {
        val initial = contentSnapshot()
        val h = harness(initial).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val beforeBytes = h.finalFile.readBytes()
        h.clockFailure = IllegalStateException("synthetic inspection clock failure")
        val replies = mutableListOf<Reply>()

        h.controller.inspect { replies += it }
        assertTrue(h.controller.state.pending)
        assertEquals(emptyList(), replies, "inspection must wait for its worker result")
        assertEquals(1, h.worker.pendingCount)
        assertEquals(0, h.main.pendingCount)
        assertNull(runCatching { h.worker.runDue() }.exceptionOrNull(),
            "an analysis calculation failure cannot escape its serial worker task")

        assertEquals(emptyList(), replies, "worker failure must still acknowledge through main")
        assertTrue(h.controller.state.pending)
        assertEquals(2, h.main.pendingCount, "the fault notice and failed command ACK are separate")
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertContentEquals(beforeBytes, h.finalFile.readBytes())
        val beforeMainNotice = Trace(h)
        beforeMainNotice.reject()
        assertTrue(beforeMainNotice.hooks.all { it == null },
            "the atomic worker fault must revoke observation before main sees its notice")
        assertEquals(0, h.worker.pendingCount, "the fault cannot reschedule automatic work")
        h.main.runAll()

        assertEquals(listOf<Reply>(Reply.NotSaved(Failure.ANALYSIS)), replies)
        assertFalse(h.controller.state.pending)
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved)
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertContentEquals(beforeBytes, h.finalFile.readBytes())
        h.clockFailure = null
        val afterClockRepair = Trace(h)
        afterClockRepair.reject()
        assertTrue(afterClockRepair.hooks.all { it == null }, "repairing the clock alone cannot reopen collection")
        assertEquals(0, h.worker.pendingCount)
        var disabled: Reply? = null
        h.controller.disable { disabled = it }
        h.settle()

        val recovered = assertIs<Reply.Saved>(disabled).snapshot
        assertEquals(initial.copy(control = initial.control.copy(enabled = false,
            generation = initial.control.generation + 1L)), recovered)
        assertContentEquals(AnalysisCodec.encode(recovered), h.finalFile.readBytes())
        assertEquals(recovered, h.read())
        assertEquals(recovered, h.controller.state.savedSnapshot)
        assertFalse(h.controller.state.captureEnabled)
        assertNull(h.controller.state.lastNotSaved, "explicit durable disable retires the worker fault")
    }

    @Test
    fun `faulted inspection remains a RAM view after storage repair without saving or clearing the latch`() {
        val h = phaseHarness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val originalBytes = h.finalFile.readBytes()
        val originalSavedSnapshot = h.controller.state.savedSnapshot
        ControlledTrace(h.controller).reject()
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        h.worker.advanceBy(250L)
        h.main.runAll()
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        assertTrue(obstacle.delete()) // Repair only the empty obstacle created by this test.
        var reply: Reply? = null

        h.controller.inspect { reply = it }
        h.settle()

        val view = assertIs<Reply.Viewed>(reply).snapshot
        assertEquals(1L, view.observations.sumOf { it.count })
        assertContentEquals(originalBytes, h.finalFile.readBytes(), "a faulted view must not implicitly save the latched ON control")
        assertContentEquals(originalBytes, AnalysisCodec.encode(h.read()))
        assertEquals(originalSavedSnapshot, h.controller.state.savedSnapshot)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        assertFalse(h.controller.state.captureEnabled)
        val next = ControlledTrace(h.controller)
        next.reject()
        assertTrue(next.hooks.all { it == null })
        assertEquals(0, h.worker.pendingCount)
    }

    @Test
    fun `command generation fault keeps older records readonly until explicit control recovery`() {
        val initial = contentSnapshot()
        val key = initial.pairs.single().key
        val h = harness(initial).also { it.start() }
        h.controller.enable(1) {}
        var busyDisable: Reply? = null
        h.controller.disable { busyDisable = it }
        h.settle()
        assertEquals(Reply.NotSaved(Failure.BUSY), busyDisable)
        assertEquals(9L, h.controller.state.generation)
        assertEquals(8L, h.read().control.generation)
        assertFalse(h.controller.state.captureEnabled)
        val beforeBytes = h.finalFile.readBytes()
        val beforeSaved = assertNotNull(h.controller.state.savedSnapshot)
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        var edit: Reply? = null

        h.controller.editCategory(key, PairCategory.TYPO) { edit = it }
        h.settle()
        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), edit)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        assertContentEquals(beforeBytes, h.finalFile.readBytes())
        assertEquals(beforeSaved, h.controller.state.savedSnapshot)
        assertTrue(obstacle.delete()) // Repair only the empty obstacle created by this test.
        var inspected: Reply? = null
        h.controller.inspect { inspected = it }
        h.settle()

        val view = assertIs<Reply.Viewed>(inspected).snapshot
        assertEquals(PairCategory.TYPO, view.pairs.single().category, "the failed edit remains visible only in working RAM")
        assertContentEquals(beforeBytes, h.finalFile.readBytes(),
            "fault in command generation 9 must protect records generation 8 from implicit inspection save")
        assertEquals(beforeSaved, h.controller.state.savedSnapshot)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        assertFalse(h.controller.state.captureEnabled)
        h.controller.editCategory(key, PairCategory.CANDIDATE_SELECTION) { edit = it }
        h.settle()
        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), edit)
        assertContentEquals(beforeBytes, h.finalFile.readBytes())
        assertEquals(beforeSaved, h.controller.state.savedSnapshot)
        var recovered: Reply? = null

        h.controller.disable { recovered = it }
        h.settle()
        val recoveredSnapshot = assertIs<Reply.Saved>(recovered).snapshot
        assertEquals(10L, recoveredSnapshot.control.generation)
        assertFalse(recoveredSnapshot.control.enabled)
        h.controller.editCategory(key, PairCategory.CANDIDATE_SELECTION) { edit = it }
        h.settle()

        val saved = assertIs<Reply.Saved>(edit).snapshot
        assertEquals(10L, saved.control.generation)
        assertEquals(PairCategory.CANDIDATE_SELECTION, saved.pairs.single().category)
        assertContentEquals(AnalysisCodec.encode(saved), h.finalFile.readBytes())
        assertFalse(h.controller.state.captureEnabled)
    }

    @Test
    fun `successful disable at MAX retires the old fault and its held notice while preserving OFF management`() {
        val initial = contentSnapshot(enabled = false).let { it.copy(control = it.control.copy(generation = Long.MAX_VALUE)) }
        val directory = File(temporary.newFolder(), "analysis")
        AnalysisStore(directory).save(initial)
        val worker = ManualWorker()
        val main = ControlledMain()
        val controller = AndroidAnalysisController(AnalysisStore(directory), main, worker) { EVENT_TIME }
        controller.start {}
        worker.runDue()
        main.runAll()
        val finalFile = File(directory, "snapshot.tsv")
        val beforeBytes = finalFile.readBytes()
        val key = initial.pairs.single().key
        val obstacle = File(directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        var failedEdit: Reply? = null

        controller.editCategory(key, PairCategory.TYPO) { failedEdit = it }
        worker.runDue()
        val oldFaultNotice = main.removeNext()
        main.runAll() // Deliver the failed command's reply while its original fault notice is held.
        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), failedEdit)
        assertFalse(controller.state.pending)
        assertContentEquals(beforeBytes, finalFile.readBytes())
        assertEquals(initial, controller.state.savedSnapshot)
        assertTrue(obstacle.delete()) // Repair only this test's empty owned-path obstacle.
        var disabled: Reply? = null

        controller.disable { disabled = it }
        worker.runDue()
        main.runAll()
        val recovered = assertIs<Reply.Saved>(disabled).snapshot
        assertEquals(Long.MAX_VALUE, recovered.control.generation)
        assertFalse(recovered.control.enabled)
        assertEquals(initial.pairs.single().copy(category = PairCategory.TYPO), recovered.pairs.single())
        assertEquals(initial.observations, recovered.observations)
        assertContentEquals(AnalysisCodec.encode(recovered), finalFile.readBytes())
        assertNull(controller.state.lastNotSaved)
        oldFaultNotice.run()

        assertNull(controller.state.lastNotSaved, "a retired pre-recovery fault notice cannot restore failure at the same MAX generation")
        assertFalse(controller.state.captureEnabled)
        var edited: Reply? = null
        controller.editCategory(key, PairCategory.CANDIDATE_SELECTION) { edited = it }
        worker.runDue()
        main.runAll()
        val saved = assertIs<Reply.Saved>(edited).snapshot
        assertEquals(Long.MAX_VALUE, saved.control.generation)
        assertEquals(PairCategory.CANDIDATE_SELECTION, saved.pairs.single().category)
        assertFalse(saved.control.enabled)
        assertContentEquals(AnalysisCodec.encode(saved), finalFile.readBytes())
        var enable: Reply? = null
        controller.enable(1) { enable = it }
        worker.runDue()
        main.runAll()
        assertEquals(Reply.NotSaved(Failure.GENERATION_LIMIT), enable)
        assertEquals(Long.MAX_VALUE, controller.state.generation)
        assertFalse(controller.state.captureEnabled)
        assertContentEquals(AnalysisCodec.encode(saved), finalFile.readBytes())
    }

    @Test
    fun `startup retry cannot bypass its unresolved load fault by adopting a larger valid ON generation`() {
        val initial = contentSnapshot()
        val h = harness(initial)
        val originalBytes = h.finalFile.readBytes()
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        var firstStart: Reply? = null
        h.controller.start { firstStart = it }
        h.settle()
        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), firstStart)
        assertFalse(h.controller.state.ready)
        assertFalse(h.controller.state.captureEnabled)
        assertTrue(obstacle.delete()) // Repair only the empty obstacle created for the failed strict load.
        h.controller.start {}
        h.settle()

        assertFalse(h.controller.state.captureEnabled, "a successful read is not explicit control recovery from the prior load fault")
        assertTrue(h.controller.state.ready)
        assertTrue(h.controller.state.generation >= initial.control.generation)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        h.controller.editorChanged(ORDINARY, true)
        val beforeRecovery = Trace(h)
        beforeRecovery.reject()
        assertTrue(beforeRecovery.hooks.all { it == null })
        h.flush()
        assertContentEquals(originalBytes, h.finalFile.readBytes())
        var inspected: Reply? = null
        h.controller.inspect { inspected = it }
        h.settle()
        val view = assertIs<Reply.Viewed>(inspected).snapshot
        assertEquals(initial.pairs, view.pairs)
        assertEquals(initial.observations, view.observations)
        assertContentEquals(originalBytes, h.finalFile.readBytes())
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        var edited: Reply? = null
        val key = initial.pairs.single().key
        h.controller.editCategory(key, PairCategory.TYPO) { edited = it }
        h.settle()
        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), edited)
        assertContentEquals(originalBytes, h.finalFile.readBytes())
        var disabled: Reply? = null

        h.controller.disable { disabled = it }
        h.settle()
        val recovered = assertIs<Reply.Saved>(disabled).snapshot
        assertFalse(recovered.control.enabled)
        assertTrue(recovered.control.generation > initial.control.generation)
        assertEquals(initial.pairs, recovered.pairs)
        assertEquals(initial.observations, recovered.observations)
        assertNull(h.controller.state.lastNotSaved)
        h.controller.editCategory(key, PairCategory.TYPO) { edited = it }
        h.settle()
        assertEquals(PairCategory.TYPO, assertIs<Reply.Saved>(edited).snapshot.pairs.single().category)
        var enabled: Reply? = null
        h.controller.enable(1) { enabled = it }
        h.settle()
        assertTrue(assertIs<Reply.Saved>(enabled).snapshot.control.enabled)
        assertTrue(h.controller.state.captureEnabled)
        val afterRecovery = Trace(h)
        afterRecovery.reject()
        assertTrue(afterRecovery.hooks.all { it != null })
        h.flush()
        assertEquals(initial.observations.single().count + 1L, h.read().observations.single().count)
    }

    @Test
    fun `operations before the first load report NOT READY without scheduling work or creating a file`() {
        val h = harness()
        val key = PairKey("wrong", "correct")
        val operations = listOf<((Reply) -> Unit) -> Unit>(
            { h.controller.enable(1, it) },
            { h.controller.inspect(it) },
            { h.controller.confirmPair(key, it) },
            { h.controller.editCategory(key, PairCategory.TYPO, it) },
            { h.controller.deletePair(key, it) },
            { h.controller.deleteObservation(REJECTION, it) },
        )

        for (operation in operations) {
            var reply: Reply? = null
            operation { reply = it }
            assertEquals(Reply.NotSaved(Failure.NOT_READY), reply)
        }

        assertEquals(0, h.worker.pendingCount)
        assertFalse(h.directory.exists())
    }

    @Test
    fun `inspect after a fresh start works without any previously saved snapshot`() {
        val h = harness().also { it.start() }
        assertNull(h.controller.state.savedSnapshot)
        var reply: Reply? = null

        h.controller.inspect { reply = it }
        h.settle()

        val viewed = assertIs<Reply.Viewed>(reply).snapshot
        assertEquals(emptyList(), viewed.pairs)
        assertEquals(emptyList(), viewed.observations)
        assertFalse(viewed.control.enabled)
        assertEquals(viewed, h.controller.state.savedSnapshot)
        assertFalse(h.controller.state.pending)
    }

    @Test
    fun `clear before start with no file saves an empty OFF state`() {
        val h = harness()
        var reply: Reply? = null

        h.controller.clearAndDisable { reply = it }
        h.settle()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertFalse(saved.control.enabled)
        assertEquals(emptyList(), saved.pairs)
        assertEquals(emptyList(), saved.observations)
        assertEquals(saved, h.read())
    }

    @Test
    fun `a negative event time stops collection without changing input or durable content`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val before = h.finalFile.readBytes()
        h.nowUtcMs = -1L

        Trace(h).reject()
        h.nowUtcMs = EVENT_TIME
        h.flush()

        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved)
        assertContentEquals(before, h.finalFile.readBytes())
    }

    @Test
    fun `leaving the field while an observation is being accepted discards that observation`() {
        val h = ClockHarness(File(temporary.newFolder(), "analysis"))
        h.controller.editorChanged(ORDINARY, true)
        h.onClock = { h.controller.finishInput() }

        ControlledTrace(h.controller).reject()
        h.onClock = null
        h.flush()

        assertEquals(emptyList(), h.read().observations)
        assertTrue(h.controller.state.captureEnabled, "leaving a field must not turn the saved consent off")
        assertNull(h.controller.state.lastNotSaved)
    }

    @Test
    fun `disable requested during an automatic save still runs and keeps the accepted observation`() {
        val h = ClockHarness(File(temporary.newFolder(), "analysis"))
        h.controller.editorChanged(ORDINARY, true)
        ControlledTrace(h.controller).reject()
        var reply: Reply? = null
        h.onClock = { h.controller.disable { reply = it } }

        h.flush()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertFalse(saved.control.enabled)
        assertEquals(listOf(REJECTION), saved.observations.map { it.key })
        assertEquals(1L, saved.observations.single().count)
        assertEquals(saved, h.read())
        assertFalse(h.controller.state.captureEnabled)
    }

    @Test
    fun `a pair cannot be confirmed once the worker has failed even before main hears about it`() {
        val h = phaseHarness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        ControlledTrace(h.controller).reject()
        assertTrue(h.finalFile.delete() && h.finalFile.mkdir())
        h.worker.advanceBy(250L)
        assertTrue(h.controller.state.captureEnabled, "the failure notice must still be waiting on main")
        var reply: Reply? = null

        h.controller.confirmPair(PairKey("wrong", "correct")) { reply = it }

        assertEquals(Reply.NotSaved(Failure.NOT_ENABLED), reply)
        assertEquals(0, h.worker.pendingCount)
    }

    @Test
    fun `a failed batch leaves the remaining accepted facts queued without retrying until disable settles them`() {
        val h = phaseHarness().also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        val before = h.finalFile.readBytes()
        val trace = ControlledTrace(h.controller)
        repeat(64) { trace.reject() }
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }

        h.worker.runDue()

        assertEquals(0, h.worker.pendingCount, "a latched failure cannot keep rescheduling the same queue")
        assertContentEquals(before, h.finalFile.readBytes())
        h.main.runAll()
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        assertTrue(obstacle.delete())
        var reply: Reply? = null
        h.controller.disable { reply = it }
        h.settle()

        val saved = assertIs<Reply.Saved>(reply).snapshot
        assertEquals(64L, saved.observations.sumOf { it.count })
        assertEquals(saved, h.read())
    }

    @Test
    fun `a batch held past a durable generation change keeps only its loss count`() {
        for (overflow in 0..1) {
            val h = harness(enabledSnapshot()).also { it.start() }
            h.controller.editorChanged(ORDINARY, true)
            val trace = Trace(h)
            repeat(64 + overflow) { trace.reject() }
            // 與「disable preserves an accepted batch」相同，以真正的私有階段重現取出後才換世代的時機。
            val held = h.controller.javaClass.getDeclaredMethod("takeBatch").apply { isAccessible = true }
                .invoke(h.controller) as Pair<*, *>
            h.controller.disable {}
            h.settle()
            val disabled = h.read()
            assertEquals(48L, disabled.observations.single().count)
            val bytes = h.finalFile.readBytes()

            h.controller.javaClass.getDeclaredMethod("saveBatch", List::class.java, java.lang.Long.TYPE)
                .apply { isAccessible = true }.invoke(h.controller, held.first, held.second)
            h.main.runAll()

            if (overflow == 0) assertContentEquals(bytes, h.finalFile.readBytes(), "nothing changed, nothing is written")
            val expected = disabled.copy(control = disabled.control.copy(dropped = overflow.toLong()))
            assertEquals(expected, h.read(), "facts of an older generation cannot enter the newer one")
            assertEquals(expected, h.controller.state.savedSnapshot)
        }
    }

    @Test
    fun `a failure on main while a batch is being prepared keeps that batch out of the file`() {
        val directory = File(temporary.newFolder(), "analysis")
        val h = ClockHarness(directory)
        h.controller.editorChanged(ORDINARY, true)
        ControlledTrace(h.controller).reject()
        val before = File(directory, "snapshot.tsv").readBytes()
        var confirmed: Reply? = null
        h.onClock = {
            h.onClock = { throw IllegalStateException("synthetic confirmation clock failure") }
            h.controller.confirmPair(PairKey("wrong", "correct")) { confirmed = it }
        }

        h.flush()

        assertEquals(Reply.NotSaved(Failure.ANALYSIS), confirmed)
        assertContentEquals(before, File(directory, "snapshot.tsv").readBytes())
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved)
        var disabled: Reply? = null
        h.controller.disable { disabled = it }
        h.flush()
        assertEquals(1L, assertIs<Reply.Saved>(disabled).snapshot.observations.single().count)
    }

    @Test
    fun `a later failure of the same generation cannot replace the first reason`() {
        val directory = File(temporary.newFolder(), "analysis")
        val h = ClockHarness(directory)
        h.controller.editorChanged(ORDINARY, true)
        ControlledTrace(h.controller).reject()
        assertTrue(File(directory, "snapshot.tsv.tmp").mkdir())
        h.onClock = {
            h.worker.advanceBy(250L)
            throw IllegalStateException("synthetic acceptance clock failure")
        }

        ControlledTrace(h.controller).reject()
        h.main.runAll()

        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
    }

    @Test
    fun `a failure of a newer generation replaces the older one`() {
        val initial = contentSnapshot()
        val h = harness(initial).also { it.start() }
        val before = h.finalFile.readBytes()
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        val replies = mutableListOf<Reply>()
        h.controller.editCategory(initial.pairs.single().key, PairCategory.TYPO) { replies += it }
        h.settle()
        assertTrue(obstacle.delete())
        h.clockFailure = IllegalStateException("synthetic disable clock failure")

        h.controller.disable { replies += it }
        h.settle()
        h.clockFailure = null
        h.controller.inspect { replies += it }
        h.settle()

        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), replies[0])
        assertEquals(Reply.NotSaved(Failure.ANALYSIS), replies[1])
        assertIs<Reply.Viewed>(replies[2])
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved, "the unresolved failure is the newer one")
        assertContentEquals(before, h.finalFile.readBytes())
    }

    @Test
    fun `a newer failure latched while recovery is being saved survives that recovery`() {
        val directory = File(temporary.newFolder(), "analysis")
        val h = ClockHarness(directory)
        h.controller.editorChanged(ORDINARY, true)
        ControlledTrace(h.controller).reject()
        val obstacle = File(directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        h.flush()
        assertTrue(obstacle.delete())
        var reply: Reply? = null
        h.controller.disable { reply = it }
        val generation = h.controller.state.generation
        // 第一次讀時鐘是整理已接受的事件，第二次是存檔前，此時已決定要解除哪個失敗。
        h.onClock = { h.onClock = { latchFailure(h.controller, generation, Failure.IO) } }

        h.flush()

        assertIs<Reply.Saved>(reply)
        assertEquals(Failure.IO, h.controller.state.lastNotSaved)
        h.controller.deleteObservation(REJECTION) { reply = it }
        h.flush()
        assertEquals(Reply.NotSaved(Failure.IO), reply, "only the older failure was retired")
        h.controller.enable(1) { reply = it }
        h.flush()
        assertIs<Reply.Saved>(reply)
        assertTrue(h.controller.state.captureEnabled)
    }

    @Test
    fun `a failure latched after enable is saved keeps collection off when its ACK arrives`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)
        var reply: Reply? = null
        var openedAtReply = true
        h.controller.enable(1) {
            reply = it
            openedAtReply = h.controller.state.captureEnabled
        }
        h.worker.runDue()

        latchFailure(h.controller, h.controller.state.generation, Failure.ANALYSIS)
        h.main.runAll()

        assertTrue(assertIs<Reply.Saved>(reply).snapshot.control.enabled)
        assertFalse(openedAtReply, "the ACK itself must not open collection until the failure notice arrives")
        assertFalse(h.controller.state.captureEnabled)
        assertEquals(Failure.ANALYSIS, h.controller.state.lastNotSaved)
        val trace = Trace(h)
        trace.reject()
        assertTrue(trace.hooks.all { it == null })
    }

    @Test
    fun `recovery at the generation limit clears its own delayed failure notice but not a newer failure`() {
        val initial = contentSnapshot(enabled = false).let { it.copy(control = it.control.copy(generation = Long.MAX_VALUE)) }
        for (newer in listOf(null, Failure.IO)) {
            val directory = File(temporary.newFolder(), "analysis")
            AnalysisStore(directory).save(initial)
            val h = PhaseHarness(directory).also { it.start() }
            val obstacle = File(directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
            h.controller.editCategory(initial.pairs.single().key, PairCategory.TYPO) {}
            h.worker.runDue()
            val delayedNotice = h.main.removeNext()
            h.main.runAll()
            assertTrue(obstacle.delete())
            var atReply: Failure? = Failure.BUSY
            h.controller.disable {
                assertIs<Reply.Saved>(it)
                atReply = h.controller.state.lastNotSaved
            }

            delayedNotice.run()
            assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved, "the generation cannot advance any further")
            h.worker.runDue()
            if (newer != null) latchFailure(h.controller, Long.MAX_VALUE, newer)
            h.main.runAll()

            assertEquals(if (newer == null) null else Failure.UNSAFE_PATH, atReply)
            assertEquals(newer, h.controller.state.lastNotSaved)
        }
    }

    @Test
    fun `recovery cannot erase the BUSY result of an operation requested while it was being saved`() {
        val later = listOf<(AndroidAnalysisController, (Reply) -> Unit) -> Unit>(
            { controller, reply -> controller.disable(reply) },
            { controller, reply -> controller.inspect(reply) },
        )
        for (request in later) {
            val h = phaseHarness().also { it.start() }
            h.controller.editorChanged(ORDINARY, true)
            ControlledTrace(h.controller).reject()
            val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
            h.worker.advanceBy(250L)
            h.main.runAll()
            assertTrue(obstacle.delete())
            val replies = mutableListOf<Reply>()
            h.controller.disable { replies += it }

            request(h.controller) { replies += it }
            val generation = h.controller.state.generation
            h.settle()

            assertEquals(Reply.NotSaved(Failure.BUSY), replies[0])
            assertFalse(assertIs<Reply.Saved>(replies[1]).snapshot.control.enabled)
            assertEquals(Failure.BUSY, h.controller.state.lastNotSaved)
            assertEquals(generation, h.controller.state.generation, "the ACK cannot take back a later revocation")
            assertFalse(h.controller.state.captureEnabled)
        }
    }

    @Test
    fun `a late failure of a revoked lease cannot stop the generation enabled after it`() {
        val h = ClockHarness(File(temporary.newFolder(), "analysis"))
        h.controller.editorChanged(ORDINARY, true)
        h.onClock = {
            h.controller.disable {}
            h.flush()
            h.controller.enable(1) {}
            h.flush()
            throw IllegalStateException("synthetic acceptance clock failure")
        }

        ControlledTrace(h.controller).reject()
        h.main.runAll()

        assertTrue(h.controller.state.captureEnabled)
        assertNull(h.controller.state.lastNotSaved)
        ControlledTrace(h.controller).reject()
        h.flush()
        assertEquals(1L, h.read().observations.single().count)
    }

    @Test
    fun `a command failing after another revocation keeps the later BUSY result`() {
        val h = harness(enabledSnapshot()).also { it.start() }
        val before = h.finalFile.readBytes()
        assertTrue(File(h.directory, "snapshot.tsv.tmp").mkdir())
        var enabled: Reply? = null
        h.controller.enable(1) { enabled = it }

        h.controller.disable {}
        h.settle()

        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), enabled, "the caller still learns why its own command failed")
        assertEquals(Failure.BUSY, h.controller.state.lastNotSaved)
        assertFalse(h.controller.state.captureEnabled)
        assertFalse(h.controller.state.pending)
        assertContentEquals(before, h.finalFile.readBytes())
    }

    @Test
    fun `a failure older than the stored content cannot block collection enabled after clearing`() {
        val h = harness(contentSnapshot())
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        h.start()
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        assertTrue(obstacle.delete())
        val replies = mutableListOf<Reply>()

        h.controller.clearAndDisable { replies += it }
        h.settle()
        h.controller.enable(1) { replies += it }
        h.settle()

        assertEquals(listOf(8L, 9L), replies.map { assertIs<Reply.Saved>(it).snapshot.control.generation })
        assertNull(h.controller.state.lastNotSaved)
        assertTrue(h.controller.state.captureEnabled)
        h.assertOrdinaryPositiveControl()
    }

    @Test
    fun `a failed first read stays unresolved when the stored generation is not newer`() {
        val initial = contentSnapshot().let { it.copy(control = it.control.copy(generation = 1L)) }
        val h = harness(initial)
        val obstacle = File(h.directory, "snapshot.tsv.tmp").apply { assertTrue(mkdir()) }
        h.start()
        assertTrue(obstacle.delete())

        h.start()

        assertTrue(h.controller.state.ready)
        assertFalse(h.controller.state.captureEnabled, "reading alone cannot resolve the earlier failure")
        assertEquals(Failure.UNSAFE_PATH, h.controller.state.lastNotSaved)
        var reply: Reply? = null
        h.controller.editCategory(initial.pairs.single().key, PairCategory.TYPO) { reply = it }
        h.settle()
        assertEquals(Reply.NotSaved(Failure.UNSAFE_PATH), reply)
        h.controller.disable { reply = it }
        h.settle()
        assertIs<Reply.Saved>(reply)
        assertNull(h.controller.state.lastNotSaved)
    }

    @Test
    fun `stored ON at the generation limit does not resume because it could not be revoked`() {
        val initial = enabledSnapshot().let { it.copy(control = it.control.copy(generation = Long.MAX_VALUE)) }
        val h = harness(initial).also { it.start() }
        h.controller.editorChanged(ORDINARY, true)

        assertTrue(h.controller.state.ready)
        assertEquals(initial, h.controller.state.savedSnapshot)
        assertFalse(h.controller.state.captureEnabled)
        assertNull(h.controller.state.lastNotSaved)
        val trace = Trace(h)
        trace.reject()
        assertTrue(trace.hooks.all { it == null })
        var reply: Reply? = null
        h.controller.disable { reply = it }
        h.settle()
        assertFalse(assertIs<Reply.Saved>(reply).snapshot.control.enabled)
    }

    @Test
    fun `stored ON without its consent is refused as a whole and never collects`() {
        val h = harness(enabledSnapshot())
        val forged = h.finalFile.readText().replace("CONTROL\t1\t1\t", "CONTROL\t1\t0\t")
        assertFalse(forged == h.finalFile.readText())
        h.finalFile.writeText(forged)
        var reply: Reply? = null

        h.controller.start { reply = it }
        h.settle()
        h.controller.editorChanged(ORDINARY, true)

        assertEquals(Reply.NotSaved(Failure.INVALID_CONTENT), reply)
        assertFalse(h.controller.state.ready)
        assertFalse(h.controller.state.captureEnabled)
        val trace = Trace(h)
        trace.reject()
        assertTrue(trace.hooks.all { it == null })
        assertEquals(forged, h.finalFile.readText())
    }

    /** 直接記下一筆失敗，重現另一條執行緒剛好在這個時間點失敗。 */
    private fun latchFailure(controller: AndroidAnalysisController, generation: Long, failure: Failure) {
        controller.javaClass.getDeclaredMethod("failAnalysis", java.lang.Long.TYPE, Failure::class.java)
            .apply { isAccessible = true }.invoke(controller, generation, failure)
    }

    private fun phaseHarness(): PhaseHarness {
        val directory = File(temporary.newFolder(), "analysis")
        AnalysisStore(directory).save(enabledSnapshot())
        return PhaseHarness(directory)
    }

    private fun contentSnapshot(enabled: Boolean = true) = AnalysisSnapshot(
        pairs = listOf(ConfirmedPair(PairKey("stored wrong", "stored correct"), PairCategory.UNKNOWN, 2L, 100L, 200L)),
        observations = listOf(EngineObservation(REJECTION, 3L, 100L, 200L)),
        control = AnalysisControl(enabled = enabled, consentVersion = if (enabled) 1 else 0, generation = 7L,
            dropped = 5L, pruned = 6L, clockRollback = 7L),
    )

    private fun harness(initial: AnalysisSnapshot? = null): Harness {
        val directory = File(temporary.newFolder(), "analysis")
        if (initial != null) AnalysisStore(directory).save(initial)
        return Harness(directory)
    }

    private class Harness(val directory: File) {
        val worker = ManualWorker()
        val main = ManualMain()
        var nowUtcMs = EVENT_TIME
        var clockFailure: Throwable? = null
        val controller = AndroidAnalysisController(AnalysisStore(directory), main, worker) {
            clockFailure?.let { throw it }
            nowUtcMs
        }
        val finalFile get() = File(directory, "snapshot.tsv")

        fun start() { controller.start {}; settle() }
        fun settle() { worker.runDue(); main.runAll() }
        fun flush() { worker.advanceBy(250L); main.runAll() }
        fun read(): AnalysisSnapshot = assertNotNull(AnalysisStore(directory).load(), "expected an actual saved snapshot")

        fun assertOrdinaryPositiveControl() {
            controller.editorChanged(ORDINARY, true)
            Trace(this).reject()
            flush()
            val saved = read()
            assertEquals(emptyList(), saved.pairs)
            assertEquals(listOf(REJECTION), saved.observations.map { it.key })
            assertEquals(1L, saved.observations.single().count, "only the ordinary positive control may be saved")
        }
    }

    /** No clock advancement or callback delivery happens implicitly. This never fakes Store I/O. */
    private class ManualWorker : AnalysisWorker {
        private data class Task(val dueMs: Long, val sequence: Long, val action: () -> Unit, var cancelled: Boolean = false)
        private val tasks = mutableListOf<Task>()
        private var elapsedMs = 0L
        private var nextSequence = 0L
        val pendingCount get() = tasks.count { !it.cancelled }

        override fun schedule(delayMs: Long, action: () -> Unit): AnalysisWorker.Cancellation {
            require(delayMs >= 0L)
            val task = Task(elapsedMs + delayMs, nextSequence++, action)
            tasks += task
            return AnalysisWorker.Cancellation { task.cancelled = true }
        }

        fun advanceBy(deltaMs: Long) { elapsedMs += deltaMs; runDue() }

        fun runDue() {
            repeat(1000) {
                val next = tasks.filter { !it.cancelled && it.dueMs <= elapsedMs }
                    .minWithOrNull(compareBy<Task> { it.dueMs }.thenBy { it.sequence }) ?: return
                tasks.remove(next)
                next.action()
            }
            throw AssertionError("analysis worker did not become idle after 1000 deterministic tasks")
        }
    }

    private class ManualMain : Executor {
        private val tasks = ArrayDeque<Runnable>()
        val pendingCount get() = tasks.size
        override fun execute(command: Runnable) { tasks.addLast(command) }
        fun runAll() {
            repeat(1000) {
                if (tasks.isEmpty()) return
                tasks.removeFirst().run()
            }
            throw AssertionError("main replies did not become idle after 1000 tasks")
        }
    }

    /** Records actual file bytes at the worker-to-main post boundary, without a production hook. */
    private class RecordingMain(private val directory: File) : Executor {
        private val tasks = ArrayDeque<Runnable>()
        val savedBytes = mutableListOf<ByteArray>()

        override fun execute(command: Runnable) {
            val file = File(directory, "snapshot.tsv")
            if (file.isFile) savedBytes.add(file.readBytes())
            tasks.addLast(command)
        }

        fun runAll() {
            repeat(1000) {
                if (tasks.isEmpty()) return
                tasks.removeFirst().run()
            }
            throw AssertionError("recorded main replies did not become idle after 1000 tasks")
        }
    }

    /** One-shot rejection and held main notices give deterministic worker/fault boundaries. */
    private class RejectableWorker : AnalysisWorker {
        private val delegate = ManualWorker()
        var rejectNext = false
        val pendingCount get() = delegate.pendingCount
        override fun schedule(delayMs: Long, action: () -> Unit): AnalysisWorker.Cancellation {
            if (rejectNext) {
                rejectNext = false
                throw RejectedExecutionException("synthetic one-shot rejection")
            }
            return delegate.schedule(delayMs, action)
        }
        fun runDue() = delegate.runDue()
        fun advanceBy(deltaMs: Long) = delegate.advanceBy(deltaMs)
    }

    private class ControlledMain : Executor {
        private val tasks = ArrayDeque<Runnable>()
        val pendingCount get() = tasks.size
        override fun execute(command: Runnable) { tasks.addLast(command) }
        fun removeNext(): Runnable = tasks.removeFirst()
        fun runAll() {
            repeat(1000) {
                if (tasks.isEmpty()) return
                tasks.removeFirst().run()
            }
            throw AssertionError("controlled main did not become idle after 1000 tasks")
        }
    }

    private class PhaseHarness(val directory: File) {
        val worker = RejectableWorker()
        val main = ControlledMain()
        val controller = AndroidAnalysisController(AnalysisStore(directory), main, worker) { EVENT_TIME }
        val finalFile get() = File(directory, "snapshot.tsv")
        fun start() { controller.start {}; settle() }
        fun settle() { worker.runDue(); main.runAll() }
        fun read() = assertNotNull(AnalysisStore(directory).load())
    }

    /** 讀取時鐘時先執行一次 [onClock]，用來重現操作與背景工作交錯的時機。 */
    private class ClockHarness(directory: File) {
        val worker = ManualWorker()
        val main = ManualMain()
        var onClock: (() -> Unit)? = null
        private val store = AnalysisStore(directory).also { it.save(enabledSnapshot()) }
        val controller = AndroidAnalysisController(store, main, worker) {
            val action = onClock
            onClock = null
            action?.invoke()
            EVENT_TIME
        }.also { it.start {} }
        init { worker.runDue(); main.runAll() }
        fun flush() { worker.advanceBy(250L); main.runAll() }
        fun read() = assertNotNull(store.load())
    }

    private class ControlledTrace(private val controller: AndroidAnalysisController) {
        private val original = engine()
        val observed = engine()
        val hooks = mutableListOf<((ObservationKey) -> Unit)?>()
        fun reject() {
            for (event in listOf(ImeEvent.Key('a'), ImeEvent.Key('!'))) {
                val expected = original.handle(event)
                val actual = controller.withEngineObservation(observed) {
                    hooks += observed.analysisObserver
                    observed.handle(event)
                }
                assertEquals(expected, actual)
                assertEngineState(original, observed)
                assertNull(observed.analysisObserver)
            }
            assertTrue(observed.failed)
        }
    }

    /** The unobserved real engine is only an input/output oracle, not a fake analysis producer. */
    private class Trace(private val h: Harness) {
        private val original = engine()
        val observed = engine()
        val hooks = mutableListOf<((ObservationKey) -> Unit)?>()

        fun step(event: EngineEvent): EngineResult {
            val expected = original.handle(event)
            val actual = h.controller.withEngineObservation(observed) {
                hooks += observed.analysisObserver
                observed.handle(event)
            }
            assertEquals(expected, actual, "original EngineResult changed for $event")
            assertEngineState(original, observed)
            return actual
        }

        fun reject() {
            assertEquals(EngineResult.CONSUMED, step(ImeEvent.Key('a')))
            assertEquals(EngineResult.CONSUMED, step(ImeEvent.Key('!')))
            assertTrue(observed.failed)
        }
    }

    private companion object {
        const val EVENT_TIME = 1_000L
        val ORDINARY = DoctorEditorState(1, 0)
        val REJECTION = ObservationKey(ObservationKind.REJECTED, ObservationReason.INVALID_CODE_KEY,
            CodeKind.LIU, Language.TRADITIONAL, "a", null)

        fun enabledSnapshot() = AnalysisSnapshot(control = AnalysisControl(enabled = true, consentVersion = 1, generation = 7L))
        fun engine() = LiuEngine(CompiledTable.build(listOf(TableEntry("a", "合成甲"), TableEntry("ab", "合成乙"))))

        fun assertEngineState(expected: LiuEngine, actual: LiuEngine) {
            assertEquals(expected.mode, actual.mode)
            assertEquals(expected.language, actual.language)
            assertEquals(expected.languages, actual.languages)
            assertEquals(expected.composing, actual.composing)
            assertEquals(expected.displayComposing, actual.displayComposing)
            assertEquals(expected.isComposing, actual.isComposing)
            assertEquals(expected.candidates, actual.candidates)
            assertEquals(expected.pageStart, actual.pageStart)
            assertEquals(expected.homophoneOf, actual.homophoneOf)
            assertEquals(expected.failed, actual.failed)
            assertEquals(expected.codeHint, actual.codeHint)
            assertEquals(expected.zhuyinStage, actual.zhuyinStage)
            assertEquals(expected.zhuyinText, actual.zhuyinText)
            assertEquals(expected.nextKeys, actual.nextKeys)
        }
    }
}
