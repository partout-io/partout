// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

package io.partout

import android.util.Log
import io.partout.models.LogLevel
import io.partout.models.LogLine
import io.partout.models.LogOptions
import java.io.File
import java.io.IOException
import java.util.Date
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlinx.serialization.json.Json

/** Process-wide logging. Messages must be redacted before appending. */
object PartoutLog {
    @Volatile private var runtime: PartoutRuntimeProtocol? = null
    internal val isConfigured: Boolean get() = runtime != null
    private var file: File? = null
    private var persists = false
    private var level = LogLevel.debug
    @Volatile var logsPrivateData = false
        private set
    private val coder = Json { ignoreUnknownKeys = true }
    private val flusher = Executors.newSingleThreadScheduledExecutor { task ->
        Thread(task, "Partout logs").apply { isDaemon = true }
    }

    init {
        flusher.scheduleWithFixedDelay({ flush() }, 5, 5, TimeUnit.SECONDS)
    }

    @Synchronized
    fun configure(
        runtime: PartoutRuntimeProtocol,
        tag: String,
        file: File,
        options: LogOptions,
        privateData: Boolean
    ) {
        if (this.runtime === runtime && this.file == file) {
            update(options.maxLevel, privateData)
            return
        }
        flush()
        require(listOf(options.maxSize, options.maxAge, options.maxHistoryLines,
            options.maxHistoryBytes, options.maxPendingBytes).all { it >= 0 })
        persists = runCatching {
            file.parentFile?.mkdirs()
        }.onFailure {
            Log.e("Partout", "Unable to create log directory; persistence disabled", it)
        }.isSuccess
        runtime.partoutLogInit(tag, privateData, options.maxLevel.value, options.format,
            options.maxSize, options.maxAge, options.maxHistoryLines.coerceAtLeast(1),
            options.maxHistoryBytes, options.maxPendingBytes)
        this.runtime = runtime
        this.file = file
        this.level = options.maxLevel
        this.logsPrivateData = privateData
        flush()
    }

    @Synchronized
    fun update(level: LogLevel = this.level, privateData: Boolean = logsPrivateData) {
        if (level == this.level && privateData == this.logsPrivateData) return
        this.level = level
        this.logsPrivateData = privateData
        check(runtime?.partoutLogUpdate(level.value, privateData) != false) { "Unable to update logging" }
    }

    @Synchronized
    fun append(level: LogLevel, category: String, message: String, error: Throwable? = null) {
        if (level.value > this.level.value) return
        val text = if (error == null) message else if (logsPrivateData) {
            "$message\n${error.stackTraceToString()}"
        } else "$message (${error.javaClass.name})"
        val runtime = runtime
        if (runtime != null) {
            runtime.partoutLogAppend(level.value, null, category, text.toByteArray(Charsets.UTF_8))
        } else {
            // Startup messages before the runtime is configured still reach logcat.
            Log.println(when (level) {
                LogLevel.debug -> Log.DEBUG
                LogLevel.info -> Log.INFO
                LogLevel.notice -> Log.WARN
                LogLevel.error -> Log.ERROR
                LogLevel.fault -> Log.ASSERT
            }, category, text)
        }
    }

    @Synchronized
    fun live(sinceMs: Long, maxLevel: LogLevel = level): List<LogLine> =
        runtime?.partoutLogLive(sinceMs, maxLevel.value)?.let {
            coder.decodeFromString<List<LogLine>>(it.toString(Charsets.UTF_8))
        } ?: emptyList()

    @Synchronized
    fun flush() {
        if (!persists) return
        val path = file ?: return
        if (runtime?.partoutLogFlush(path.absolutePath) == false) {
            Log.e("Partout", "Unable to flush log")
        }
    }

    fun d(tag: String, message: String, error: Throwable? = null) = append(LogLevel.debug, tag, message, error)
    fun i(tag: String, message: String, error: Throwable? = null) = append(LogLevel.info, tag, message, error)
    fun w(tag: String, message: String, error: Throwable? = null) = append(LogLevel.notice, tag, message, error)
    fun e(tag: String, message: String, error: Throwable? = null) = append(LogLevel.error, tag, message, error)

    /** Atomically empties an existing current log; a missing file is left alone. */
    fun reset(file: File) {
        if (!file.exists()) return
        val temporary = File.createTempFile("log", ".tmp", file.absoluteFile.parentFile)
        try {
            if (!temporary.renameTo(file)) throw IOException("Unable to reset log: $file")
        } finally {
            temporary.delete()
        }
    }

    /** Current and archived logs sharing the supplied filename prefix, keyed by modification date. */
    fun availableLogs(file: File): Map<Date, File> = runCatching {
        file.absoluteFile.parentFile?.listFiles()
            ?.filter { it.name.startsWith(file.name) }
            ?.associate { Date(it.lastModified()) to it } ?: emptyMap()
    }.getOrDefault(emptyMap())

    /** Purges matching files older than [maxAge] seconds, or all files when omitted. */
    fun purgeLogs(file: File, maxAge: Long? = null, includingCurrent: Boolean = true) {
        val minDate = maxAge?.let { System.currentTimeMillis() - TimeUnit.SECONDS.toMillis(it) }
        availableLogs(file).forEach { (date, logFile) ->
            if (!includingCurrent && logFile.absoluteFile.normalize() == file.absoluteFile.normalize()) return@forEach
            if (minDate != null && date.time >= minDate) return@forEach
            runCatching { logFile.deleteRecursively() }
        }
    }

}
