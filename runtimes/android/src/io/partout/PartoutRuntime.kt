// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

package io.partout

import io.partout.abi.PartoutResult
import io.partout.models.ModuleImportContext
import io.partout.models.ABIEnvelope
import io.partout.models.PartoutErrorCode
import io.partout.models.TaggedModule
import io.partout.models.TaggedProfile
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.decodeFromJsonElement

interface PartoutRuntimeProtocol {
    fun version(): String
    fun logInit(tag: String, maxLevel: Int, privateData: Boolean, format: String,
                maxSize: Long, maxAge: Long, maxHistoryLines: Long,
                maxHistoryBytes: Long, maxPendingBytes: Long)
    fun logAppend(level: Int, profileId: String?, category: String?, message: ByteArray)
    fun logUpdate(level: Int, privateData: Boolean): Boolean
    fun logFlush(path: String): Boolean
    fun logLive(sinceMs: Long, maxLevel: Int): ByteArray?
    fun importProfile(
        text: String,
        name: String?,
        context: String?
    ): String?
    fun importModule(text: String, context: String?): String?
    fun exportModule(module: String): String?
    // Returns a nonzero opaque handle or throws. Serialize calls on each handle
    // and discard it after daemonStop.
    fun daemonStart(
        profile: String,
        cacheDir: String,
        controller: NativeTunnelControllerJNI,
        minDataCountDelta: Long,
        cryptoBackend: Int,
        featureFlags: Long = 0
    ): Long
    fun daemonHold(daemon: Long)
    fun daemonStop(daemon: Long)
    fun wireGuardGenKey(): String?
    fun wireGuardPubKey(key: String): String?
}

class PartoutRuntime: PartoutRuntimeProtocol {
    init {
        runCatching {
            // JNI shared library built by this module's CMake target.
            System.loadLibrary("partout")
        }.onFailure {
            it.printStackTrace()
            error("Unable to load Partout JNI wrapper")
        }.getOrNull()
    }

    //region Convenience overloads
    suspend fun importProfile(text: String, name: String?, context: ModuleImportContext? = null): TaggedProfile {
        val contextJSON = context?.let { coder.encodeToString<ModuleImportContext>(it) }
        return coder.decodeFromJsonElement(importResult { importProfile(text, name, contextJSON) })
    }

    suspend fun importModule(text: String, context: ModuleImportContext? = null): TaggedModule {
        val contextJSON = context?.let { coder.encodeToString<ModuleImportContext>(it) }
        return coder.decodeFromJsonElement(importResult { importModule(text, contextJSON) })
    }

    fun exportModule(module: TaggedModule): String? {
        return exportModule(coder.encodeToString<TaggedModule>(module))
    }

    private suspend fun importResult(block: () -> String?): JsonElement {
        val result = PartoutResult.await { completion ->
            val json = block()
            if (json != null) {
                val envelope = coder.decodeFromString<ABIEnvelope>(json)
                completion.onComplete(envelope.code, envelope.payload)
            } else {
                completion.onComplete(PartoutErrorCode.unhandled, null)
            }
        }
        return checkNotNull(result.json) { "Import succeeded without payload" }
    }
    //endregion

    //region ABI
    override external fun version(): String
    override external fun logInit(
        tag: String,
        maxLevel: Int,
        privateData: Boolean,
        format: String, maxSize: Long, maxAge: Long,
        maxHistoryLines: Long, maxHistoryBytes: Long, maxPendingBytes: Long
    )
    override external fun logAppend(level: Int, profileId: String?, category: String?, message: ByteArray)
    override external fun logUpdate(level: Int, privateData: Boolean): Boolean
    override external fun logFlush(path: String): Boolean
    override external fun logLive(sinceMs: Long, maxLevel: Int): ByteArray?
    override external fun importProfile(
        text: String,
        name: String?,
        context: String?
    ): String?
    override external fun importModule(text: String, context: String?): String?
    override external fun exportModule(module: String): String?

    override external fun daemonStart(
        profile: String,
        cacheDir: String,
        controller: NativeTunnelControllerJNI,
        minDataCountDelta: Long,
        cryptoBackend: Int,
        featureFlags: Long
    ): Long
    override external fun daemonHold(daemon: Long)
    override external fun daemonStop(daemon: Long)
    override external fun wireGuardGenKey(): String?
    override external fun wireGuardPubKey(key: String): String?
    //endregion

    companion object {
        private val coder = Json {
            ignoreUnknownKeys = true
        }
    }
}
