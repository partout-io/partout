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
    private var logFile: File? = null
    private var maxLevel = LogLevel.debug
    @Volatile var logsPrivateData = false
        private set
    private val json = Json { ignoreUnknownKeys = true }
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
        // Service setup may configure logging before runtime startup; only update level and privacy on repeat calls.
        if (this.runtime === runtime && this.logFile == file) {
            update(options.maxLevel, privateData)
            return
        }
        flush()
        require(listOf(
            options.maxSize,
            options.maxAge,
            options.maxHistoryLines,
            options.maxHistoryBytes,
            options.maxPendingBytes
        ).all { it >= 0 })
        runtime.partoutLogInit(
            tag,
            privateData,
            options.maxLevel.value,
            options.format,
            options.maxSize,
            options.maxAge,
            options.maxHistoryLines,
            options.maxHistoryBytes,
            options.maxPendingBytes
        )
        this.runtime = runtime
        this.logFile = file
        this.maxLevel = options.maxLevel
        this.logsPrivateData = privateData
        flush()
    }

    @Synchronized
    fun update(level: LogLevel = this.maxLevel, privateData: Boolean = logsPrivateData) {
        if (level == this.maxLevel && privateData == this.logsPrivateData) return
        this.maxLevel = level
        this.logsPrivateData = privateData
        check(runtime?.partoutLogUpdate(level.value, privateData) != false) { "Unable to update logging" }
    }

    @Synchronized
    fun append(level: LogLevel, category: String, message: String, error: Throwable? = null) {
        if (level.value > this.maxLevel.value) return
        val text = when {
            error == null -> message
            logsPrivateData -> "$message\n${error.stackTraceToString()}"
            else -> "$message (${error.javaClass.name})"
        }
        val runtime = runtime
        if (runtime == null) {
            // Startup messages before the runtime is configured still reach logcat.
            Log.println(when (level) {
                LogLevel.debug -> Log.DEBUG
                LogLevel.info -> Log.INFO
                LogLevel.notice -> Log.WARN
                LogLevel.error -> Log.ERROR
                LogLevel.fault -> Log.ASSERT
            }, category, text)
            return
        }
        runtime.partoutLogAppend(level.value, null, category, text.toByteArray(Charsets.UTF_8))
    }

    @Synchronized
    fun live(sinceMs: Long, maxLevel: LogLevel = this.maxLevel): List<LogLine> =
        runtime?.partoutLogLive(sinceMs, maxLevel.value)?.let {
            json.decodeFromString<List<LogLine>>(it.toString(Charsets.UTF_8))
        } ?: emptyList()

    @Synchronized
    fun flush() {
        val path = logFile ?: return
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

    /** Current and archived logs sharing the supplied filename prefix, paired with modification dates. */
    fun availableLogs(file: File): List<Pair<Date, File>> = runCatching {
        file.absoluteFile.parentFile?.listFiles()
            ?.filter { it.name.startsWith(file.name) }
            ?.map { Date(it.lastModified()) to it } ?: emptyList()
    }.getOrDefault(emptyList())

    /** Purges matching files older than [maxAge] seconds, or all files when omitted. */
    fun purgeLogs(file: File, maxAge: Long? = null, includingCurrent: Boolean = true) {
        val minDate = maxAge?.let { System.currentTimeMillis() - TimeUnit.SECONDS.toMillis(it) }
        val currentPath = if (includingCurrent) null else file.absoluteFile.normalize()
        availableLogs(file).forEach { (date, logFile) ->
            if (currentPath != null && logFile.absoluteFile.normalize() == currentPath) return@forEach
            if (minDate != null && date.time >= minDate) return@forEach
            runCatching { logFile.deleteRecursively() }
        }
    }
}
