package com.hamanpaul.liukai.analysis

import java.io.File
import java.net.URI
import java.nio.channels.FileChannel
import java.nio.file.CopyOption
import java.nio.file.DirectoryStream
import java.nio.file.FileSystem
import java.nio.file.LinkOption
import java.nio.file.OpenOption
import java.nio.file.Path
import java.nio.file.attribute.BasicFileAttributes
import java.nio.file.attribute.FileAttribute
import java.nio.file.attribute.FileAttributeView
import java.nio.file.spi.FileSystemProvider

/**
 * 重現其他程式在讀寫途中改動同一個目錄：[after] 指定的操作之後，第一次檢查檔案狀態前執行一次 [interfere]。
 * 操作寫成「動詞 檔名」：mkdir、read、write、move、delete；所有操作仍由真正的檔案系統執行。
 */
internal class InterferedDirectory(
    directory: File,
    private val after: String,
    private val interfere: () -> Unit,
) : File(directory.path) {
    private var armed = false
    var interfered = false
        private set

    override fun toPath(): Path = Watched(super.toPath(), Files(super.toPath().fileSystem))

    private fun done(action: String, path: Path) {
        if (!interfered && "$action ${path.fileName}" == after) armed = true
    }

    private fun checking() {
        if (!armed) return
        armed = false
        interfered = true
        interfere()
    }

    private class Watched(val real: Path, private val files: FileSystem) : Path by real {
        override fun getFileSystem() = files
        override fun resolve(other: String): Path = Watched(real.resolve(other), files)
        override fun toString() = real.toString()
    }

    private inner class Files(private val real: FileSystem) : FileSystem() {
        private val provider = Provider(real.provider())
        override fun provider(): FileSystemProvider = provider
        override fun close() = real.close()
        override fun isOpen() = real.isOpen
        override fun isReadOnly() = real.isReadOnly
        override fun getSeparator(): String = real.separator
        override fun getRootDirectories() = real.rootDirectories
        override fun getFileStores() = real.fileStores
        override fun supportedFileAttributeViews() = real.supportedFileAttributeViews()
        override fun getPath(first: String, vararg more: String): Path = real.getPath(first, *more)
        override fun getPathMatcher(syntaxAndPattern: String) = real.getPathMatcher(syntaxAndPattern)
        override fun getUserPrincipalLookupService() = real.userPrincipalLookupService
        override fun newWatchService() = real.newWatchService()
    }

    private inner class Provider(private val real: FileSystemProvider) : FileSystemProvider() {
        private val Path.real get() = (this as Watched).real

        override fun <A : BasicFileAttributes> readAttributes(path: Path, type: Class<A>, vararg options: LinkOption): A {
            checking()
            return real.readAttributes(path.real, type, *options)
        }

        override fun createDirectory(dir: Path, vararg attrs: FileAttribute<*>) {
            real.createDirectory(dir.real, *attrs)
            done("mkdir", dir)
        }

        override fun newInputStream(path: Path, vararg options: OpenOption) =
            real.newInputStream(path.real, *options).also { done("read", path) }

        override fun newFileChannel(path: Path, options: Set<OpenOption>, vararg attrs: FileAttribute<*>): FileChannel =
            real.newFileChannel(path.real, options, *attrs).also { done("write", path) }

        override fun move(source: Path, target: Path, vararg options: CopyOption) {
            real.move(source.real, target.real, *options)
            done("move", source)
        }

        override fun delete(path: Path) {
            real.delete(path.real)
            done("delete", path)
        }

        override fun getScheme(): String = real.scheme
        override fun newFileSystem(uri: URI, env: Map<String, *>) = real.newFileSystem(uri, env)
        override fun getFileSystem(uri: URI) = real.getFileSystem(uri)
        override fun getPath(uri: URI) = real.getPath(uri)
        override fun newByteChannel(path: Path, options: Set<OpenOption>, vararg attrs: FileAttribute<*>) =
            real.newByteChannel(path.real, options, *attrs)
        override fun newDirectoryStream(dir: Path, filter: DirectoryStream.Filter<in Path>) =
            real.newDirectoryStream(dir.real, filter)
        override fun copy(source: Path, target: Path, vararg options: CopyOption) =
            real.copy(source.real, target.real, *options)
        override fun isSameFile(path: Path, path2: Path) = real.isSameFile(path.real, path2.real)
        override fun isHidden(path: Path) = real.isHidden(path.real)
        override fun getFileStore(path: Path) = real.getFileStore(path.real)
        override fun checkAccess(path: Path, vararg modes: java.nio.file.AccessMode) = real.checkAccess(path.real, *modes)
        override fun <V : FileAttributeView> getFileAttributeView(path: Path, type: Class<V>, vararg options: LinkOption): V? =
            real.getFileAttributeView(path.real, type, *options)
        override fun readAttributes(path: Path, attributes: String, vararg options: LinkOption): Map<String, Any> =
            real.readAttributes(path.real, attributes, *options)
        override fun setAttribute(path: Path, attribute: String, value: Any?, vararg options: LinkOption) =
            real.setAttribute(path.real, attribute, value, *options)
    }
}
