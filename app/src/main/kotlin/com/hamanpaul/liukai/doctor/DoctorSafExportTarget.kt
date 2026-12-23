package com.hamanpaul.liukai.doctor

import android.content.Context
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import java.io.OutputStream

internal class DoctorSafExportTarget(context: Context, private val uri: Uri) : DoctorExportTarget {
    private val appContext = context.applicationContext
    private val resolver = appContext.contentResolver

    override fun validate(): Boolean {
        if (!DocumentsContract.isDocumentUri(appContext, uri)) return false
        val columns = arrayOf(OpenableColumns.DISPLAY_NAME, DocumentsContract.Document.COLUMN_FLAGS)
        return try {
            resolver.query(uri, columns, null, null, null)?.use { it.moveToFirst() } ?: false
        } catch (_: SecurityException) {
            false
        }
    }

    override fun open(): OutputStream? = try {
        resolver.openOutputStream(uri, "wt")
    } catch (_: SecurityException) {
        null
    }

    override fun discard() = Unit
}
