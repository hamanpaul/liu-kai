package com.hamanpaul.liukai.core.doctor

import java.io.IOException
import java.net.URI
import java.nio.ByteBuffer
import java.nio.channels.FileChannel
import java.nio.channels.ReadableByteChannel
import java.nio.channels.WritableByteChannel
import java.nio.file.AccessMode
import java.nio.file.CopyOption
import java.nio.file.DirectoryStream
import java.nio.file.FileSystem
import java.nio.file.Files
import java.nio.file.LinkOption
import java.nio.file.OpenOption
import java.nio.file.Path
import java.nio.file.attribute.BasicFileAttributes
import java.nio.file.attribute.FileAttribute
import java.nio.file.attribute.FileAttributeView
import java.nio.file.spi.FileSystemProvider
import kotlin.io.path.exists
import kotlin.io.path.fileSize
import kotlin.io.path.isDirectory
import kotlin.io.path.name
import kotlin.io.path.readText
import kotlin.io.path.writeText
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue
import org.junit.Rule
import org.junit.rules.TemporaryFolder

/** 寫到一半才失敗、或目錄落盤失敗之後，回報的結果必須和磁碟上的內容一致。 */
class DoctorDiskFailureTest {
    @get:Rule val temporary = TemporaryFolder()
    private val disk = LimitedDisk()

    private fun context(limits: DoctorStoreLimits = DoctorStoreLimits.DEFAULT) =
        DoctorStoreTestContext(disk.wrap(temporary.newFolder().toPath()), limits = limits)

    private fun DoctorStoreTestContext.events(store: DoctorStore, first: Long, count: Int) =
        List(count) { touchEvent(store, first + it) }

    @Test fun `a full disk keeps the events that fit and leaves no partial line`() {
        for (start in listOf(3, 0)) {
            val context = context()
            val store = context.open()
            store.enable().success()
            store.appendAll(context.events(store, 1, start))
            val before = store.status().rawBytes
            val line = DoctorEventCodec.encodeLine(DOCTOR_TEST_BUILD, context.touchEvent(store, 10)).let {
                (it as DoctorEventEncode.Accepted).line.length + 1L
            }
            disk.free = line * 5 + line / 2
            val result = store.appendAll(context.events(store, 10, 20))
            assertEquals(5, result.sizes.size)
            assertEquals(DoctorStoreFailure.IO_ERROR, result.failure)
            assertEquals(before + line * 5, store.status().rawBytes)
            assertEquals(store.status().rawBytes, context.doctorRecordFiles().sumOf { it.fileSize() })
            // 清出空間後接著寫，之前與之後確認過的事件都要讀得到。
            disk.free = Long.MAX_VALUE
            store.enable().success()
            assertEquals(4, store.appendAll(context.events(store, 40, 4)).sizes.size)
            val expected = (1L..start) + (10L..14L) + (40L..43L)
            assertEquals(expected, store.readRecords().success().map { it.sequence })
            val reopened = context.open()
            assertEquals(null, reopened.status().failure)
            assertEquals(expected, reopened.readRecords().success().map { it.sequence })
        }
    }

    @Test fun `a full disk stops a long batch after a few writes`() {
        val context = context()
        val store = context.open()
        store.enable().success()
        val events = context.events(store, 1_000, 1_024)
        val line = (DoctorEventCodec.encodeLine(DOCTOR_TEST_BUILD, events[0]) as DoctorEventEncode.Accepted).line.length + 1L
        disk.free = line * 1_000 + line / 2
        disk.forced.clear()
        val result = store.appendAll(events)
        assertEquals(1_000, result.sizes.size)
        assertEquals(DoctorStoreFailure.IO_ERROR, result.failure)
        assertEquals(line * 1_000, context.doctorRecordFiles().sumOf { it.fileSize() })
        // 一筆一筆重試會落盤兩千次，寫入端在這段時間內不能處理停用或清除。
        val forces = disk.forced.count { it.startsWith("doctor-record-") }
        assertTrue(forces < 100, "$forces forces")
        disk.free = Long.MAX_VALUE
        assertEquals((1_000L..1_999L).toList(), context.open().readRecords().success().map { it.sequence })
    }

    @Test fun `a partial line that cannot be removed is never continued`() {
        val context = context()
        val store = context.open()
        store.enable().success()
        store.append(context.touchEvent(store, 1)).success()
        disk.free = 10
        disk.truncates = false
        assertEquals(DoctorStoreFailure.IO_ERROR, store.append(context.touchEvent(store, 2)).failure())
        disk.free = Long.MAX_VALUE
        disk.truncates = true
        store.enable().success()
        store.append(context.touchEvent(store, 3)).success()
        assertEquals(2, context.doctorRecordFiles().size)
        assertEquals(listOf(1L, 3L), context.open().readRecords().success().map { it.sequence })
    }

    @Test fun `a directory change that was not forced is forced by the next write`() {
        val limits = DoctorStoreLimits.DEFAULT.copy(maxAgeMs = 1_000)
        val context = context(limits)
        val store = context.open()
        store.enable().success()
        store.append(context.touchEvent(store, 1)).success()
        context.clock.advance(900)
        store.append(context.touchEvent(store, 2)).success()
        // 第一筆到期，改寫分段之後目錄的 force 失敗。
        context.clock.advance(200)
        disk.failingForces = 1
        assertEquals(DoctorStoreFailure.IO_ERROR, store.append(context.touchEvent(store, 3)).failure())
        store.enable().success()
        disk.forced.clear()
        store.append(context.touchEvent(store, 4)).success()
        assertEquals(1, disk.forced.count { it == "records" })
        store.append(context.touchEvent(store, 5)).success()
        assertEquals(1, disk.forced.count { it == "records" })
    }

    @Test fun `a batch whose directory entry was not forced is written once`() {
        for (failures in 1..2) {
            val context = context()
            val store = context.open()
            store.enable().success()
            disk.failingForces = failures
            val result = store.appendAll(context.events(store, 1, 5))
            assertEquals(if (failures == 1) 5 else 0, result.sizes.size)
            store.enable().success()
            assertEquals(3, store.appendAll(context.events(store, 11, 3)).sizes.size)
            val expected = (1L..result.sizes.size) + (11L..13L)
            assertEquals(expected, context.open().readRecords().success().map { it.sequence })
        }
    }

    @Test fun `a new segment never continues a file that already has its name`() {
        val context = context(DoctorStoreLimits.DEFAULT.copy(maxRecordBytes = 1_000))
        val store = context.open()
        store.enable().success()
        store.append(context.touchEvent(store, 1)).success()
        val foreign = context.root.resolve("records").resolve("doctor-record-00000001.jsonl")
        foreign.writeText("someone else\n")
        assertEquals(DoctorStoreFailure.IO_ERROR, store.appendAll(context.events(store, 2, 6)).failure)
        assertEquals("someone else\n", foreign.readText())
    }

    @Test fun `clearing before anything was recorded succeeds`() {
        val context = context()
        val store = context.open()
        store.clear().success()
        assertEquals(1L, store.status().epoch)
        assertFalse(context.root.resolve("records").exists())
    }

    @Test fun `a repeated clear forces the deletions of the failed one`() {
        val context = context()
        val store = context.open()
        store.enable().success()
        store.append(context.touchEvent(store, 1)).success()
        disk.failingForces = 1
        assertEquals(DoctorStoreFailure.CLEAR_INCOMPLETE, store.clear().failure())
        assertTrue(context.doctorRecordFiles().isEmpty())
        disk.forced.clear()
        store.clear().success()
        assertEquals("records", disk.forced.first())
        assertTrue("pendingClear=0" in context.root.resolve("doctor-control-v1").readText())
    }
}

/** 包住真正的檔案系統：空間用完時只寫進剩下的部分，並能讓截斷或 records 目錄的 force 失敗。 */
private class LimitedDisk : FileSystemProvider() {
    var free = Long.MAX_VALUE
    var truncates = true
    var failingForces = 0
    val forced = mutableListOf<String>()
    private val system: FileSystem = System()

    fun wrap(path: Path): Path = Wrapped(path)

    private fun Path.real(): Path = (this as Wrapped).path

    private inner class Wrapped(val path: Path) : Path by path {
        private fun real(other: Path) = if (other is Wrapped) other.path else other
        override fun getFileSystem() = system
        override fun getRoot(): Path? = path.root?.let(::Wrapped)
        override fun getFileName(): Path? = path.fileName?.let(::Wrapped)
        override fun getParent(): Path? = path.parent?.let(::Wrapped)
        override fun getName(index: Int): Path = Wrapped(path.getName(index))
        override fun subpath(begin: Int, end: Int): Path = Wrapped(path.subpath(begin, end))
        override fun startsWith(other: Path) = path.startsWith(real(other))
        override fun endsWith(other: Path) = path.endsWith(real(other))
        override fun normalize(): Path = Wrapped(path.normalize())
        override fun resolve(other: Path): Path = Wrapped(path.resolve(real(other)))
        override fun relativize(other: Path): Path = Wrapped(path.relativize(real(other)))
        override fun toAbsolutePath(): Path = Wrapped(path.toAbsolutePath())
        override fun toRealPath(vararg options: LinkOption): Path = Wrapped(path.toRealPath(*options))
        override fun toFile() = path.toFile()
        override fun compareTo(other: Path) = path.compareTo(real(other))
        override fun equals(other: Any?) = other is Wrapped && path == other.path
        override fun hashCode() = path.hashCode()
        override fun toString() = path.toString()
    }

    private inner class System : FileSystem() {
        private val real = java.nio.file.FileSystems.getDefault()
        override fun provider() = this@LimitedDisk
        override fun getPath(first: String, vararg more: String): Path = Wrapped(real.getPath(first, *more))
        override fun close() = Unit
        override fun isOpen() = true
        override fun isReadOnly() = false
        override fun getSeparator(): String = real.separator
        override fun getRootDirectories(): Iterable<Path> = real.rootDirectories.map(::Wrapped)
        override fun getFileStores() = real.fileStores
        override fun supportedFileAttributeViews() = real.supportedFileAttributeViews()
        override fun getPathMatcher(pattern: String) = real.getPathMatcher(pattern)
        override fun getUserPrincipalLookupService() = real.userPrincipalLookupService
        override fun newWatchService() = throw UnsupportedOperationException()
    }

    private inner class Channel(private val file: Path, private val real: FileChannel) : FileChannel() {
        override fun write(source: ByteBuffer): Int {
            val size = source.remaining()
            val part = source.duplicate().limit(source.position() + minOf(size.toLong(), free).toInt())
            free -= real.write(part)
            if (part.limit() < source.limit()) throw IOException("No space left on device")
            source.position(source.limit())
            return size
        }

        override fun force(metadata: Boolean) {
            if (file.isDirectory() && file.name == "records" && failingForces > 0) {
                failingForces -= 1
                throw IOException("Input/output error")
            }
            forced += file.name
            real.force(metadata)
        }

        override fun truncate(size: Long): FileChannel {
            if (!truncates) throw IOException("Input/output error")
            free += real.size() - size
            real.truncate(size)
            return this
        }

        override fun read(target: ByteBuffer) = real.read(target)
        override fun read(targets: Array<out ByteBuffer>, offset: Int, length: Int) = real.read(targets, offset, length)
        override fun read(target: ByteBuffer, position: Long) = real.read(target, position)
        override fun write(sources: Array<out ByteBuffer>, offset: Int, length: Int) = throw UnsupportedOperationException()
        override fun write(source: ByteBuffer, position: Long) = throw UnsupportedOperationException()
        override fun position() = real.position()
        override fun position(position: Long): FileChannel = apply { real.position(position) }
        override fun size() = real.size()
        override fun transferTo(position: Long, count: Long, target: WritableByteChannel) =
            real.transferTo(position, count, target)
        override fun transferFrom(source: ReadableByteChannel, position: Long, count: Long) =
            throw UnsupportedOperationException()
        override fun map(mode: MapMode, position: Long, size: Long) = real.map(mode, position, size)
        override fun lock(position: Long, size: Long, shared: Boolean) = real.lock(position, size, shared)
        override fun tryLock(position: Long, size: Long, shared: Boolean) = real.tryLock(position, size, shared)
        override fun implCloseChannel() = real.close()
    }

    override fun newFileChannel(path: Path, options: Set<OpenOption>, vararg attributes: FileAttribute<*>): FileChannel =
        Channel(path.real(), FileChannel.open(path.real(), options, *attributes))
    override fun newByteChannel(path: Path, options: Set<OpenOption>, vararg attributes: FileAttribute<*>) =
        newFileChannel(path, options, *attributes)
    override fun newDirectoryStream(directory: Path, filter: DirectoryStream.Filter<in Path>): DirectoryStream<Path> {
        val real = Files.newDirectoryStream(directory.real())
        return object : DirectoryStream<Path> {
            override fun iterator() = real.map(::wrap).filter(filter::accept).toMutableList().iterator()
            override fun close() = real.close()
        }
    }
    override fun createDirectory(directory: Path, vararg attributes: FileAttribute<*>) {
        Files.createDirectory(directory.real(), *attributes)
    }
    override fun delete(path: Path) = Files.delete(path.real())
    override fun copy(source: Path, target: Path, vararg options: CopyOption) {
        Files.copy(source.real(), target.real(), *options)
    }
    override fun move(source: Path, target: Path, vararg options: CopyOption) {
        Files.move(source.real(), target.real(), *options)
    }
    override fun isSameFile(path: Path, other: Path) = Files.isSameFile(path.real(), other.real())
    override fun isHidden(path: Path) = Files.isHidden(path.real())
    override fun getFileStore(path: Path) = Files.getFileStore(path.real())
    override fun checkAccess(path: Path, vararg modes: AccessMode) =
        path.real().fileSystem.provider().checkAccess(path.real(), *modes)
    override fun <V : FileAttributeView> getFileAttributeView(path: Path, type: Class<V>, vararg options: LinkOption): V? =
        Files.getFileAttributeView(path.real(), type, *options)
    override fun <A : BasicFileAttributes> readAttributes(path: Path, type: Class<A>, vararg options: LinkOption): A =
        Files.readAttributes(path.real(), type, *options)
    override fun readAttributes(path: Path, attributes: String, vararg options: LinkOption): Map<String, Any> =
        Files.readAttributes(path.real(), attributes, *options)
    override fun setAttribute(path: Path, attribute: String, value: Any?, vararg options: LinkOption) {
        Files.setAttribute(path.real(), attribute, value, *options)
    }
    override fun getScheme() = "limited"
    override fun newFileSystem(uri: URI, environment: Map<String, *>) = throw UnsupportedOperationException()
    override fun getFileSystem(uri: URI) = system
    override fun getPath(uri: URI) = throw UnsupportedOperationException()
}
