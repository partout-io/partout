// SPDX-FileCopyrightText: 2026 Davide De Rosa
//
// SPDX-License-Identifier: GPL-3.0

package io.partout

import android.app.Service
import android.content.Intent
import android.net.VpnService
import io.partout.vpn.VpnPolicy
import android.os.Bundle
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.Message
import android.os.Messenger
import io.partout.PartoutLog
import io.partout.abi.PartoutException
import io.partout.models.CryptoBackend
import io.partout.models.DaemonFeatureFlag
import io.partout.models.PartoutErrorCode
import io.partout.models.TaggedProfile
import io.partout.models.TunnelControllerOptions
import io.partout.models.TunnelSnapshot
import io.partout.models.LogOptions
import io.partout.models.LogLevel
import java.io.File
import io.partout.models.TunnelStatus
import io.partout.vpn.PartoutTunnelController
import io.partout.vpn.TunnelControllerDelegate
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.channels.onFailure
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json

class PartoutVpnServiceRuntime(
    private val logTag: String,
    private val jniLogTag: String,
    val service: VpnService,
    private val wrapper: PartoutRuntimeProtocol,
    private val engine: Engine
): TunnelControllerDelegate {
    // Execute actions in serial queue
    private val serviceScope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private val commandQueue = Channel<suspend () -> Unit>(Channel.UNLIMITED)
    private var isRunning = false
    private var activeProfileId: String? = null
    @Volatile var policy = VpnPolicy()
        private set

    fun refreshPolicy(intent: Intent? = null) {
        updatePolicy(VpnPolicy.read(service, policy, intent))
    }

    private fun updatePolicy(updated: VpnPolicy) {
        engine.onPolicy(updated)
        if (updated == policy) return
        policy = updated
        service.sendBroadcast(Intent(ACTION_SNAPSHOT).apply {
            setPackage(service.packageName)
            policy.alwaysOn?.let { putExtra(VpnPolicy.EXTRA_ALWAYS_ON, it) }
            policy.lockdown?.let { putExtra(VpnPolicy.EXTRA_LOCKDOWN, it) }
        })
    }
    private var logsPrivateData = false

    // C/JNI controller
    private var controller: PartoutTunnelController? = null

    // Deliver snapshots with mutex
    private val snapshotEmitter = SnapshotEmitter(logTag, service)

    init {
        serviceScope.launch {
            for (action in commandQueue) {
                runCatching {
                    action()
                }.onFailure {
                    it.throwIfCancellation()
                    logSensitiveError(logTag, "Unhandled VPN command failure", it, logsPrivateData)
                    stopService()
                }
            }
        }
    }

    //region Lifecycle
    @Suppress("UNUSED_PARAMETER")
    fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        PartoutLog.d(logTag, "PartoutVpnServiceRuntime.onStartCommand()")
        refreshPolicy(intent)
        when (intent?.action) {
            ACTION_STOP_VPN -> {
                // Android owns the lifecycle of an Always-on VPN; ignore app stop requests.
                if (policy.alwaysOn == true) return Service.START_STICKY
                disconnect(intent)
                return Service.START_NOT_STICKY
            }
        }
        connect(intent)
        return Service.START_STICKY
    }

    fun onDestroy() {
        PartoutLog.d(logTag, "PartoutVpnServiceRuntime.onDestroy()")
        launchCommand {
            stopTunnel()
            close()
        }
    }

    fun onRevoke() {
        PartoutLog.d(logTag, "PartoutVpnServiceRuntime.onRevoke()")
        disconnect(null, wasRevoked = true)
    }
    //endregion

    //region Actions (Service)
    private fun connect(intent: Intent?) = launchCommand {
        refreshPolicy(intent)
        if (isRunning) {
            // Android and the boot receiver may both request restoration of the same tunnel.
            if (intent?.getStringExtra(EXTRA_PROFILE_JSON).isNullOrBlank()) return@launchCommand
            // Replacing the profile would disconnect the system-managed tunnel.
            if (policy.alwaysOn == true) return@launchCommand
        }
        logsPrivateData = false
        val profileJSON = runCatching {
            loadOrPersistProfile(intent)
        }.getOrElse {
            it.throwIfCancellation()
            PartoutLog.e(logTag, "Unable to load profile JSON", it)
            stopService()
            return@launchCommand
        }
        val profileId = runCatching {
            decodeProfileId(profileJSON)
        }.getOrElse {
            it.throwIfCancellation()
            logSensitiveError(logTag, "Unable to decode profile JSON", it, logsPrivateData)
            stopService()
            return@launchCommand
        }

        // Stop current tunnel if running
        stopTunnel()

        val startOptions = runCatching {
            engine.prepareStart(wrapper.partoutVersion(), intent, profileJSON)
        }.getOrElse {
            it.throwIfCancellation()
            logSensitiveError(logTag, "Unable to prepare VPN daemon", it, logsPrivateData)
            snapshotEmitter.emitInactive(profileId)
            stopService()
            return@launchCommand
        }
        logsPrivateData = startOptions.logsPrivateData
        initializeLogging(startOptions)

        // Observe snapshots during start attempt
        snapshotEmitter.accept(
            profileId,
            startOptions.controllerOptions.logsSnapshots
        )

        isRunning = true
        activeProfileId = profileId
        PartoutLog.i(logTag, "Starting VPN daemon")
        runCatching {
            val newController = PartoutTunnelController(
                jniLogTag,
                service,
                serviceScope,
                this,
                startOptions.controllerOptions
            )
            val code = withContext(Dispatchers.IO) {
                wrapper.partoutDaemonStart(
                    profileJSON,
                    service.cacheDir.absolutePath,
                    newController,
                    startOptions.minDataCountDelta,
                    startOptions.cryptoBackend?.value ?: 0,
                    startOptions.featureFlags.fold(0L) { mask, flag -> mask or flag.value.toLong() }
                )
            }
            if (code != 0) {
                throw PartoutException(code, PartoutErrorCode.unhandled, null)
            }
            // Does not throw from now
            PartoutLog.i(logTag, "Started VPN daemon")
            controller = newController
            newController.startObserving()
        }.onFailure {
            snapshotEmitter.emitInactive(profileId)
            controller = null
            isRunning = false
            activeProfileId = null
            it.throwIfCancellation()
            PartoutLog.e(logTag, "Unable to start VPN daemon", it)
            stopService()
            return@launchCommand
        }
    }

    override fun onSnapshot(snapshot: TunnelSnapshot) {
        if (snapshotEmitter.emit(snapshot)) {
            engine.onSnapshot(snapshot)
        }
    }

    override fun shouldDisconnect(controller: NativeTunnelControllerJNI) = launchCommand {
        if (controller != this.controller) { return@launchCommand }
        stopTunnel()
        stopService()
    }
    //endregion

    //region Action helpers
    private suspend fun loadOrPersistProfile(intent: Intent?): String {
        val json = intent?.getStringExtra(EXTRA_PROFILE_JSON)
        if (json.isNullOrBlank()) {
            PartoutLog.i(logTag, "No profile from VPN start intent, loading last persisted")
            return engine.readLastProfile()
        }
        PartoutLog.i(logTag, "Profile from VPN start intent, persisting it")
        // Reject malformed profiles before overwriting the saved restoration profile.
        decodeProfileId(json)
        runCatching {
            engine.writeLastProfile(json)
        }.onFailure {
            it.throwIfCancellation()
            PartoutLog.w(logTag, "Unable to persist profile JSON, continuing with intent profile", it)
        }
        return json
    }

    private fun decodeProfileId(profileJSON: String): String {
        return json.decodeFromString<TaggedProfile>(profileJSON).id
    }

    private fun initializeLogging(options: StartOptions) {
        PartoutLog.configure(
            wrapper, jniLogTag,
            options.logFile ?: File(service.filesDir, "partout.log"),
            options.logOptions ?: LogOptions("%m", LogLevel.debug, 0, 0, 5000, 262144, 262144),
            options.logsPrivateData
        )
    }

    private suspend fun stopTunnel() {
        if (!isRunning) {
            activeProfileId = null
            return
        }
        PartoutLog.i(logTag, "Stopping VPN daemon")
        runCatching {
            withContext(Dispatchers.IO) {
                wrapper.partoutDaemonStop()
            }
        }.onFailure {
            PartoutLog.e(logTag, "Unable to stop VPN daemon", it)
        }
        PartoutLog.flush()
        isRunning = false
        controller?.stopObserving()
        controller?.cancelTunnel(null)
        controller = null
        activeProfileId = null
        snapshotEmitter.emitFinal()
    }

    private fun disconnect(intent: Intent?, wasRevoked: Boolean = false) = launchCommand {
        if (wasRevoked) {
            updatePolicy(VpnPolicy(alwaysOn = false, lockdown = false))
        } else {
            refreshPolicy()
            // Recheck queued app requests; system revocation must always allow cleanup.
            if (policy.alwaysOn == true) return@launchCommand
        }
        val forgetId = intent?.getStringExtra(EXTRA_FORGET_ID)
        if (forgetId != null) {
            engine.deleteLastProfile(forgetId)
            if (forgetId != activeProfileId) {
                PartoutLog.i(logTag, "Forgot profile $forgetId without stopping active profile $activeProfileId")
                if (!isRunning) {
                    stopService()
                }
                return@launchCommand
            }
        }
        stopTunnel()
        stopService(wasRevoked)
    }

    private fun stopService(wasRevoked: Boolean = false) {
        service.stopSelf()
        engine.onServiceStopped(wasRevoked)
    }

    private fun close() {
        PartoutLog.d(logTag, "PartoutVpnServiceRuntime.close()")
        PartoutLog.flush()
        commandQueue.close()
        serviceScope.cancel()
    }
    //endregion

    //region Snapshots
    private class SnapshotEmitter(
        private val logTag: String,
        private val service: Service
    ) {
        private val lock = Any()
        private var isAccepting = false
        private var logsSnapshots = false
        private var activeProfileId: String? = null
        @Volatile private var latestSnapshot: TunnelSnapshot? = null

        fun accept(profileId: String, logsSnapshots: Boolean) {
            synchronized(lock) {
                isAccepting = true
                this.logsSnapshots = logsSnapshots
                activeProfileId = profileId
                latestSnapshot = null
            }
        }

        fun emit(snapshot: TunnelSnapshot): Boolean = synchronized(lock) {
            if (!isAccepting) { return@synchronized false }
            if (snapshot.id != activeProfileId) {
                logIfNeeded("Drop stale daemon snapshot: $snapshot")
                return@synchronized false
            }
            broadcast(snapshot)
            return@synchronized true
        }

        fun emitFinal() = synchronized(lock) {
            logIfNeeded("Emit final daemon snapshot")
            val finalSnapshot = if (isAccepting) latestSnapshot?.disabled() else null
            if (finalSnapshot != null) {
                broadcast(finalSnapshot)
            }
            isAccepting = false
            logsSnapshots = false
            activeProfileId = null
        }

        fun emitInactive(profileId: String) = synchronized(lock) {
            broadcast(
                TunnelSnapshot(
                    id = profileId,
                    isEnabled = false,
                    onDemand = false,
                    status = TunnelStatus.inactive
                )
            )
            isAccepting = false
            logsSnapshots = false
            activeProfileId = null
        }

        fun latest(): TunnelSnapshot? = synchronized(lock) {
            latestSnapshot
        }

        private fun broadcast(snapshot: TunnelSnapshot) {
            logIfNeeded("Emit daemon snapshot: $snapshot")
            val intent = Intent(ACTION_SNAPSHOT).apply {
                setPackage(service.packageName)
                putExtra(EXTRA_SNAPSHOT_JSON, json.encodeToString(snapshot))
            }
            latestSnapshot = snapshot
            service.sendBroadcast(intent)
        }

        private fun logIfNeeded(message: String) {
            if (logsSnapshots) {
                PartoutLog.d(logTag, message)
            }
        }

        private fun TunnelSnapshot.disabled() = TunnelSnapshot(
            id,
            false,
            TunnelStatus.inactive,
            false,
            environment
        )
    }
    //endregion

    //region Messaging
    @Suppress("UNUSED_PARAMETER")
    fun onBind(intent: Intent?): IBinder? {
        return messenger.binder
    }

    private val messenger = Messenger(
        object : Handler(Looper.getMainLooper()) {
            override fun handleMessage(msg: Message) {
                when (msg.what) {
                    MSG_GET_STATUS -> {
                        msg.replyTo?.let { client ->
                            launchCommand {
                                replySnapshot(client)
                            }
                        }
                    }
                    MSG_UPDATE_LOG -> {
                        val level = LogLevel.entries.firstOrNull { it.value == msg.data.getInt(MSG_KEY_LOG_LEVEL) } ?: return
                        val privateData = msg.data.getBoolean(MSG_KEY_PRIVATE_DATA)
                        launchCommand {
                            logsPrivateData = privateData
                            engine.onLoggingUpdated(privateData)
                            PartoutLog.update(level, privateData)
                        }
                    }
                    MSG_GET_LOG -> {
                        val client = msg.replyTo ?: return
                        val requestId = msg.data.getInt(MSG_KEY_REQUEST_ID)
                        val sinceMs = msg.data.getLong(MSG_KEY_SINCE_MS)
                        launchCommand {
                            runCatching {
                                PartoutLog.flush()
                                val encoded = json.encodeLogReply(PartoutLog.live(sinceMs))
                                client.send(Message.obtain(null, MSG_GET_LOG).apply {
                                    data = Bundle().apply {
                                        putInt(MSG_KEY_REQUEST_ID, requestId)
                                        putString(MSG_KEY_JSON, if (PartoutLog.isConfigured) encoded else null)
                                    }
                                })
                            }.onFailure { PartoutLog.w(logTag, "Unable to reply with live log", it) }
                        }
                    }
                    MSG_GET_ENVIRONMENT -> {
                        val reqId = msg.data.getInt(MSG_KEY_REQUEST_ID)
                        val name = msg.data?.getString(MSG_KEY_ENV_NAME)
                        if (name == null) {
                            assert(false)
                            return
                        }
                        msg.replyTo?.let { client ->
                            launchCommand {
                                replyEnvironmentValue(client, reqId, name)
                            }
                        }
                    }
                    else -> super.handleMessage(msg)
                }
            }
        }
    )

    private fun replySnapshot(client: Messenger) {
        refreshPolicy()
        val snapshotJSON = snapshotEmitter.latest()?.let {
            json.encodeToString(it)
        }
        val msg = Message.obtain(null, MSG_GET_STATUS).apply {
            data = Bundle().apply {
                policy.alwaysOn?.let { putBoolean(VpnPolicy.EXTRA_ALWAYS_ON, it) }
                policy.lockdown?.let { putBoolean(VpnPolicy.EXTRA_LOCKDOWN, it) }
                snapshotJSON?.let {
                    putString(MSG_KEY_JSON, it)
                }
            }
        }
        runCatching {
            client.send(msg)
        }.onFailure {
            PartoutLog.w(logTag, "Unable to reply with VPN snapshot", it)
        }
    }

    private fun replyEnvironmentValue(client: Messenger, reqId: Int, name: String) {
        val value = controller?.getEnvironmentValue(name)
        val loggedValue = value?.sensitiveDescription(logsPrivateData)
        PartoutLog.i(logTag, "Reply with environment: $name = $loggedValue")
        val msg = Message.obtain(null, MSG_GET_ENVIRONMENT).apply {
            data = Bundle().apply {
                putInt(MSG_KEY_REQUEST_ID, reqId)
                putString(MSG_KEY_ENV_NAME, name)
                putString(MSG_KEY_JSON, value)
            }
        }
        runCatching {
            client.send(msg)
        }.onFailure {
            PartoutLog.w(logTag, "Unable to reply with environment value of '$name'", it)
        }
    }
    //endregion

    //region Engine
    data class StartOptions(
        val logsPrivateData: Boolean,
        val minDataCountDelta: Long,
        val cryptoBackend: CryptoBackend?,
        val controllerOptions: TunnelControllerOptions,
        val featureFlags: Set<DaemonFeatureFlag> = emptySet(),
        val logOptions: LogOptions? = null,
        val logFile: File? = null
    )

    interface Engine {
        suspend fun prepareStart(
            version: String,
            intent: Intent?,
            profileJSON: String
        ): StartOptions
        suspend fun readLastProfile(): String
        suspend fun writeLastProfile(json: String)
        suspend fun deleteLastProfile(id: String)
        fun onSnapshot(snapshot: TunnelSnapshot)
        fun onPolicy(policy: VpnPolicy) {}
        fun onLoggingUpdated(privateData: Boolean) {}
        fun onServiceStopped(wasRevoked: Boolean) {}
    }
    //endregion

    //region Generic helpers
    private fun launchCommand(action: suspend () -> Unit) {
        commandQueue.trySend(action).onFailure {
            PartoutLog.w(logTag, "Unable to enqueue VPN command", it)
        }
    }

    private fun Throwable.throwIfCancellation() {
        if (this is CancellationException) {
            throw this
        }
    }
    //endregion

    //region Constants
    companion object {
        const val ACTION_STOP_VPN = "io.partout.action.STOP_VPN"
        const val ACTION_SNAPSHOT = "io.partout.action.SNAPSHOT"
        const val EXTRA_PROFILE_JSON = "io.partout.extra.PROFILE_JSON"
        const val EXTRA_SNAPSHOT_JSON = "io.partout.extra.SNAPSHOT_JSON"
        const val EXTRA_FORGET_ID = "io.partout.extra.FORGET_ID"

        const val MSG_GET_STATUS = 1
        const val MSG_GET_ENVIRONMENT = 2
        const val MSG_GET_LOG = 3
        const val MSG_UPDATE_LOG = 4
        const val MSG_KEY_JSON = "json"
        const val MSG_KEY_ENV_NAME = "envName"
        const val MSG_KEY_REQUEST_ID = "requestId"
        const val MSG_KEY_LOG_LEVEL = "logLevel"
        const val MSG_KEY_PRIVATE_DATA = "privateData"
        const val MSG_KEY_SINCE_MS = "sinceMs"

        private val json = Json {
            ignoreUnknownKeys = true
        }
    }
    //endregion
}
