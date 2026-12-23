package com.hamanpaul.liukai.doctor

import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.locks.LockSupport
import kotlin.concurrent.thread
import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

class DoctorWriterParkTest {
    private val park = DoctorWriterPark(System::nanoTime)

    @Test
    fun `work published after the last check always wakes the writer`() = onWriter {
        // 佇列看起來是空的之後、真正停住之前才發布的工作，是最容易漏掉喚醒的時刻。
        park.await({ 0L }) {
            thread { park.wake() }.join()
            Long.MAX_VALUE
        }
    }

    @Test
    fun `queued work never parks and never asks for a deadline`() = onWriter {
        park.await({ 1L }) { error("deadline must not be read while work is queued") }
    }

    @Test
    fun `a wake without a parked writer leaves nothing behind`() = onWriter {
        // LockSupport 允許偶爾無故醒來，但忙碌時的 wake 不能每次都讓下一次停不住。
        val early = (1..20).count {
            park.wake()
            val started = System.nanoTime()
            park.await({ 0L }) { started + 3_000_000L }
            System.nanoTime() - started < 3_000_000L
        }
        assertTrue(early < 10, "$early of 20 waits returned early")
    }

    @Test
    fun `a passed deadline returns immediately and a distant one is woken early`() = onWriter {
        park.await({ 0L }) { System.nanoTime() - 1L }
        val writer = Thread.currentThread()
        val waker = thread {
            while (LockSupport.getBlocker(writer) !== park) Thread.sleep(1L)
            park.wake()
        }
        park.await({ 0L }) { System.nanoTime() + TimeUnit.HOURS.toNanos(1L) }
        waker.join()
    }

    @Test
    fun `no event is stranded while a real ring is fed by a racing producer`() {
        val events = 40_000L
        val ring = DoctorSpscRing(16)
        val consumed = AtomicLong()
        var parks = 0
        val writer = thread(isDaemon = true) {
            while (consumed.get() < events) {
                if (ring.poll { assertEquals(consumed.get(), it.sequence) }) {
                    consumed.incrementAndGet()
                } else {
                    // 沒有期限：只要漏掉一次喚醒，這個測試就會停在這裡。
                    park.await({ ring.depth }) { parks += 1; Long.MAX_VALUE }
                }
            }
        }
        val random = Random(7)
        val limit = System.nanoTime() + 60_000_000_000L
        for (index in 0 until events) {
            assertTrue(ring.tryWrite { it.sequence = index })
            park.wake()
            // 讓寫入端常常剛好在決定要停的時候收到下一筆；每 8 筆等它全部取走，漏掉的喚醒就不會被下一筆補上。
            repeat(random.nextInt(400)) { consumed.get() }
            while (index % 8L == 7L && consumed.get() <= index) {
                assertTrue(System.nanoTime() < limit, "event $index was stranded")
                Thread.yield()
            }
        }
        writer.join(10_000L)
        assertEquals(events, consumed.get())
        assertTrue(parks >= events / 100L, "parked only $parks times")
    }

    private fun onWriter(block: () -> Unit) {
        val done = CountDownLatch(1)
        var failure: Throwable? = null
        thread(isDaemon = true) {
            try {
                block()
            } catch (error: Throwable) {
                failure = error
            } finally {
                done.countDown()
            }
        }
        assertTrue(done.await(10L, TimeUnit.SECONDS), "writer stayed parked")
        failure?.let { throw it }
    }
}
