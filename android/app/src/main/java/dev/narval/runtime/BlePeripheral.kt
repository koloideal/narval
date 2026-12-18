package dev.narval.runtime

import android.app.Activity
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothGattServer
import android.bluetooth.BluetoothGattServerCallback
import android.bluetooth.BluetoothGattService
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.AdvertiseCallback
import android.bluetooth.le.AdvertiseData
import android.bluetooth.le.AdvertiseSettings
import android.bluetooth.le.BluetoothLeAdvertiser
import android.os.Build
import android.os.ParcelUuid
import java.util.UUID
import java.util.concurrent.TimeUnit
import java.util.concurrent.locks.ReentrantLock

/**
 * Bridges the flipper serial gatt profile onto the phone's real ble radio:
 * the guest's furi_hal_bt advertising calls drive a genuine le peripheral
 * that flipper companion software can pair with. The threading model is the
 * hardware bridge rule — binder callbacks only call the native inject
 * functions, which record field state host-side; everything guest-visible
 * materializes on the runtime thread in the service pump.
 *
 * sendIndication is the one blocking surface: the runtime thread waits for
 * the central's acknowledgement because air-interface round trips cost the
 * same milliseconds on flipper hardware, exactly like live nfc frames.
 */
class BlePeripheral(
    private val runtime: () -> NarvalRuntime?,
) {
    companion object {
        val SERVICE_UUID: UUID = UUID.fromString("8fe5b3d5-2e7f-4a98-2a48-7acc60fe0000")
        // Central writes to the flipper.
        val RX_UUID: UUID = UUID.fromString("19ed82ae-ed21-4c9d-4145-228e62fe0000")
        // Flipper indicates to the central.
        val TX_UUID: UUID = UUID.fromString("19ed82ae-ed21-4c9d-4145-228e61fe0000")
        // Big-endian uint32 credit the central may consume with rx writes.
        val FLOW_CONTROL_UUID: UUID = UUID.fromString("19ed82ae-ed21-4c9d-4145-228e63fe0000")
        // uint32 0/1; a central write of 0 is the rpc session reset request.
        val RPC_STATUS_UUID: UUID = UUID.fromString("19ed82ae-ed21-4c9d-4145-228e64fe0000")
        val CCCD_UUID: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

        /** Permissions the radio operations need on api 31+; install-time
         *  normal below that, where the check trivially passes. */
        fun requiredPermissions(): Array<String> =
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                arrayOf(
                    android.Manifest.permission.BLUETOOTH_ADVERTISE,
                    android.Manifest.permission.BLUETOOTH_CONNECT,
                )
            } else {
                emptyArray()
            }

        fun hasPermissions(context: android.content.Context): Boolean =
            requiredPermissions().all {
                androidx.core.content.ContextCompat.checkSelfPermission(context, it) ==
                    android.content.pm.PackageManager.PERMISSION_GRANTED
            }
    }

    private val stateLock = ReentrantLock()

    // Indication serialization: exactly one in flight. The runtime thread
    // blocks on the condition; the binder thread delivering
    // onNotificationSent signals it. Disable/disconnect release the waiter
    // with failure so the pump never wedges behind a dead link.
    //
    // onNotificationSent fires for plain notifications too — including the
    // flow-control ones this class itself emits — so completions are matched
    // by sequence number: every successfully launched notify/indicate gets
    // a monotonically increasing launch sequence, and the per-connection
    // transmit queue completes them in that order. Without the match a flow
    // credit update interleaved with an indication would fabricate a tx
    // confirmation for the guest.
    private val indicationLock = ReentrantLock()
    private val indicationDone = indicationLock.newCondition()
    private var indicationInFlight = false
    private var indicationOk = false
    private var launchSeq = 0L
    private var completeSeq = 0L
    private var pendingIndicationSeq = -1L

    // Written on binder threads, read on the runtime thread driving the
    // bridge — every field the pair of them shares is volatile.
    @Volatile
    private var gattServer: BluetoothGattServer? = null
    @Volatile
    private var advertiser: BluetoothLeAdvertiser? = null
    @Volatile
    private var connectedDevice: BluetoothDevice? = null
    @Volatile
    private var txIndicationsEnabled = false
    @Volatile
    private var flowNotificationsEnabled = false
    @Volatile
    private var advertising = false

    private var rxCharacteristic: BluetoothGattCharacteristic? = null
    private var txCharacteristic: BluetoothGattCharacteristic? = null
    private var flowControlCharacteristic: BluetoothGattCharacteristic? = null
    private var rpcStatusCharacteristic: BluetoothGattCharacteristic? = null

    private fun cccd() = BluetoothGattDescriptor(
        CCCD_UUID,
        BluetoothGattDescriptor.PERMISSION_READ_ENCRYPTED or
            BluetoothGattDescriptor.PERMISSION_WRITE_ENCRYPTED,
    )

    private fun buildService(): BluetoothGattService {
        val rx = BluetoothGattCharacteristic(
            RX_UUID,
            BluetoothGattCharacteristic.PROPERTY_WRITE or
                BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE or
                BluetoothGattCharacteristic.PROPERTY_READ,
            BluetoothGattCharacteristic.PERMISSION_WRITE_ENCRYPTED or
                BluetoothGattCharacteristic.PERMISSION_READ_ENCRYPTED,
        )
        val tx = BluetoothGattCharacteristic(
            TX_UUID,
            BluetoothGattCharacteristic.PROPERTY_READ or
                BluetoothGattCharacteristic.PROPERTY_INDICATE,
            BluetoothGattCharacteristic.PERMISSION_READ_ENCRYPTED,
        )
        tx.addDescriptor(cccd())
        val flow = BluetoothGattCharacteristic(
            FLOW_CONTROL_UUID,
            BluetoothGattCharacteristic.PROPERTY_READ or
                BluetoothGattCharacteristic.PROPERTY_NOTIFY,
            BluetoothGattCharacteristic.PERMISSION_READ_ENCRYPTED,
        )
        flow.addDescriptor(cccd())
        flow.value = encodeU32(0)
        val rpc = BluetoothGattCharacteristic(
            RPC_STATUS_UUID,
            BluetoothGattCharacteristic.PROPERTY_READ or
                BluetoothGattCharacteristic.PROPERTY_WRITE or
                BluetoothGattCharacteristic.PROPERTY_NOTIFY,
            BluetoothGattCharacteristic.PERMISSION_READ_ENCRYPTED or
                BluetoothGattCharacteristic.PERMISSION_WRITE_ENCRYPTED,
        )
        rpc.addDescriptor(cccd())
        rpc.value = encodeU32(0)
        rxCharacteristic = rx
        txCharacteristic = tx
        flowControlCharacteristic = flow
        rpcStatusCharacteristic = rpc
        return BluetoothGattService(SERVICE_UUID, BluetoothGattService.SERVICE_TYPE_PRIMARY).apply {
            addCharacteristic(rx)
            addCharacteristic(tx)
            addCharacteristic(flow)
            addCharacteristic(rpc)
        }
    }

    private fun failIndicationWaiter() {
        indicationLock.lock()
        try {
            if (indicationInFlight) {
                indicationOk = false
                indicationInFlight = false
                indicationDone.signal()
            }
        } finally {
            indicationLock.unlock()
        }
    }

    private val serverCallback = object : BluetoothGattServerCallback() {
        override fun onConnectionStateChange(device: BluetoothDevice, status: Int, newState: Int) {
            when (newState) {
                BluetoothProfile.STATE_CONNECTED -> {
                    var adopted = false
                    stateLock.lock()
                    try {
                        if (connectedDevice == null) {
                            connectedDevice = device
                            adopted = true
                        }
                    } finally {
                        stateLock.unlock()
                    }
                    if (!adopted) {
                        // The serial profile is a single-link service; a
                        // second central is told honestly to go away rather
                        // than shadow-sharing the channel.
                        dev.narval.diagnostics.NarvalLog.i(
                            "ble",
                            "second central ${device.address} rejected — single link",
                        )
                        try {
                            gattServer?.cancelConnection(device)
                        } catch (e: Exception) {
                            dev.narval.diagnostics.NarvalLog.e("ble", "cancelConnection failed", e)
                        }
                        return
                    }
                    dev.narval.diagnostics.NarvalLog.i("ble", "central connected: ${device.address}")
                    // 23 is the pre-negotiation att mtu every link starts
                    // with; onMtuChanged refines it if the central asks.
                    runtime()?.bleConnected(23)
                }
                BluetoothProfile.STATE_DISCONNECTED -> {
                    var ours = false
                    stateLock.lock()
                    try {
                        if (connectedDevice?.address == device.address) {
                            connectedDevice = null
                            txIndicationsEnabled = false
                            flowNotificationsEnabled = false
                            ours = true
                        }
                    } finally {
                        stateLock.unlock()
                    }
                    if (ours) {
                        dev.narval.diagnostics.NarvalLog.i("ble", "central disconnected")
                        failIndicationWaiter()
                        runtime()?.bleDisconnected()
                    }
                }
            }
        }

        override fun onMtuChanged(device: BluetoothDevice, mtu: Int) {
            dev.narval.diagnostics.NarvalLog.i("ble", "mtu $mtu")
            runtime()?.bleMtuChanged(mtu)
        }

        override fun onCharacteristicReadRequest(
            device: BluetoothDevice,
            requestId: Int,
            offset: Int,
            characteristic: BluetoothGattCharacteristic,
        ) {
            val value = characteristic.value ?: byteArrayOf()
            try {
                gattServer?.sendResponse(
                    device,
                    requestId,
                    BluetoothGatt.GATT_SUCCESS,
                    offset,
                    if (offset == 0) value else value.copyOfRange(offset.coerceAtMost(value.size), value.size),
                )
            } catch (e: Exception) {
                dev.narval.diagnostics.NarvalLog.e("ble", "read response failed", e)
            }
        }

        override fun onCharacteristicWriteRequest(
            device: BluetoothDevice,
            requestId: Int,
            characteristic: BluetoothGattCharacteristic,
            preparedWrite: Boolean,
            responseNeeded: Boolean,
            offset: Int,
            value: ByteArray,
        ) {
            if (responseNeeded) {
                try {
                    gattServer?.sendResponse(
                        device, requestId, BluetoothGatt.GATT_SUCCESS, offset, value,
                    )
                } catch (e: Exception) {
                    dev.narval.diagnostics.NarvalLog.e("ble", "write response failed", e)
                }
            }
            // Copy before injecting: the framework may reuse the buffer, and
            // the host side queues the bytes for the runtime thread.
            val bytes = value.copyOf()
            when (characteristic.uuid) {
                RX_UUID -> runtime()?.bleRx(bytes)
                RPC_STATUS_UUID -> {
                    if (decodeU32(bytes) == 0) {
                        dev.narval.diagnostics.NarvalLog.i("ble", "rpc reset requested by central")
                        runtime()?.bleRpcReset()
                    }
                }
                else -> {}
            }
        }

        override fun onDescriptorWriteRequest(
            device: BluetoothDevice,
            requestId: Int,
            descriptor: BluetoothGattDescriptor,
            preparedWrite: Boolean,
            responseNeeded: Boolean,
            offset: Int,
            value: ByteArray,
        ) {
            var accepted = false
            if (descriptor.uuid == CCCD_UUID) {
                descriptor.value = value
                when (descriptor.characteristic.uuid) {
                    TX_UUID -> {
                        txIndicationsEnabled =
                            value.contentEquals(BluetoothGattDescriptor.ENABLE_INDICATION_VALUE)
                        accepted = true
                    }
                    FLOW_CONTROL_UUID, RPC_STATUS_UUID -> {
                        if (descriptor.characteristic.uuid == FLOW_CONTROL_UUID) {
                            flowNotificationsEnabled =
                                value.contentEquals(BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
                        }
                        accepted = true
                    }
                    else -> {
                        // Dynamic gatt characteristics: subscriptions track
                        // per-characteristic so input reports notify only
                        // after the central arms them — hogp hosts depend on
                        // it during bonding rediscovery.
                        val enable = value.contentEquals(
                            BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE,
                        )
                        dynamicLock.lock()
                        try {
                            for ((handle, characteristic) in dynamicCharacteristics) {
                                if (characteristic.uuid == descriptor.characteristic.uuid) {
                                    dynamicSubscriptions[handle] = enable
                                    accepted = true
                                }
                            }
                        } finally {
                            dynamicLock.unlock()
                        }
                    }
                }
            }
            if (responseNeeded) {
                try {
                    gattServer?.sendResponse(
                        device,
                        requestId,
                        if (accepted) BluetoothGatt.GATT_SUCCESS else BluetoothGatt.GATT_FAILURE,
                        offset,
                        value,
                    )
                } catch (e: Exception) {
                    dev.narval.diagnostics.NarvalLog.e("ble", "descriptor response failed", e)
                }
            }
        }

        override fun onNotificationSent(device: BluetoothDevice, status: Int) {
            var confirmed = false
            indicationLock.lock()
            try {
                completeSeq += 1
                // In-order completion: the callback belongs to the in-flight
                // indication exactly when its sequence is the indication's
                // own; earlier ones are plain notifications completing first.
                if (indicationInFlight && completeSeq == pendingIndicationSeq) {
                    indicationOk = status == BluetoothGatt.GATT_SUCCESS
                    indicationInFlight = false
                    pendingIndicationSeq = -1L
                    indicationDone.signal()
                    confirmed = indicationOk
                }
            } finally {
                indicationLock.unlock()
            }
            // Only a genuine radio acknowledgement confirms tx to the guest —
            // a failed indication must never fabricate a data-sent event.
            if (confirmed) {
                runtime()?.bleTxConfirmed()
            }
        }
    }

    private val advertiseCallback = object : AdvertiseCallback() {
        override fun onStartSuccess(settingsInEffect: AdvertiseSettings) {
            advertising = true
            dev.narval.diagnostics.NarvalLog.i("ble", "advertising started")
        }

        override fun onStartFailure(errorCode: Int) {
            advertising = false
            dev.narval.diagnostics.NarvalLog.w("ble", "advertising failed to start: error $errorCode")
        }
    }

    // ------------------------------------------------------------------
    // Bridge surface, called synchronously from the runtime thread.

    fun startAdvertising() {
        val activityContext = serverContext
        val adv = advertiser
        if (adv == null || activityContext == null) {
            dev.narval.diagnostics.NarvalLog.i("ble", "startAdvertising with no live peripheral — inert")
            return
        }
        if (advertising) return
        flushDynamicServices()
        if (!hasPermissions(activityContext)) {
            dev.narval.diagnostics.NarvalLog.w("ble", "advertising requested without permissions — inert")
            return
        }
        val settings = AdvertiseSettings.Builder()
            .setAdvertiseMode(AdvertiseSettings.ADVERTISE_MODE_BALANCED)
            .setTxPowerLevel(AdvertiseSettings.ADVERTISE_TX_POWER_MEDIUM)
            .setConnectable(true)
            .build()
        // The 128-bit service uuid nearly fills the legacy 31-byte payload,
        // so the name goes to the scan response like the firmware does.
        val data = AdvertiseData.Builder()
            .addServiceUuid(ParcelUuid(SERVICE_UUID))
            .setIncludeDeviceName(false)
            .build()
        val scanResponse = AdvertiseData.Builder()
            .setIncludeDeviceName(true)
            .build()
        try {
            adv.startAdvertising(settings, data, scanResponse, advertiseCallback)
        } catch (e: Exception) {
            dev.narval.diagnostics.NarvalLog.e("ble", "startAdvertising failed", e)
        }
    }

    fun stopAdvertising() {
        val adv = advertiser ?: return
        try {
            adv.stopAdvertising(advertiseCallback)
        } catch (e: Exception) {
            dev.narval.diagnostics.NarvalLog.e("ble", "stopAdvertising failed", e)
        }
        advertising = false
    }

    /**
     * Serializes guest tx chunks onto the radio: exactly one indication in
     * flight, blocking until the central acknowledges or the wait times
     * out. False means the chunk did not reach the central — no peer, no
     * subscription, radio failure — never a fabricated success.
     */
    fun sendIndication(bytes: ByteArray): Boolean {
        indicationLock.lock()
        try {
            val server = gattServer
            val device = connectedDevice
            val tx = txCharacteristic
            if (server == null || device == null || tx == null) return false
            if (!txIndicationsEnabled) return false
            indicationInFlight = true
            indicationOk = false
            val initiated = try {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    server.notifyCharacteristicChanged(device, tx, true, bytes) ==
                        android.bluetooth.BluetoothStatusCodes.SUCCESS
                } else {
                    @Suppress("DEPRECATION")
                    tx.value = bytes
                    @Suppress("DEPRECATION")
                    server.notifyCharacteristicChanged(device, tx, true)
                }
            } catch (e: Exception) {
                dev.narval.diagnostics.NarvalLog.e("ble", "indication launch failed", e)
                false
            }
            if (!initiated) {
                indicationInFlight = false
                return false
            }
            launchSeq += 1
            pendingIndicationSeq = launchSeq
            val deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(2)
            while (indicationInFlight) {
                val remaining = deadline - System.nanoTime()
                if (remaining <= 0L) {
                    indicationInFlight = false
                    dev.narval.diagnostics.NarvalLog.w("ble", "indication timed out — treating as failure")
                    return false
                }
                try {
                    indicationDone.await(remaining, TimeUnit.NANOSECONDS)
                } catch (_: InterruptedException) {
                    indicationInFlight = false
                    return false
                }
            }
            return indicationOk
        } finally {
            indicationLock.unlock()
        }
    }

    fun updateFlowCredit(credit: Int) {
        val encoded = encodeU32(credit)
        val flow = flowControlCharacteristic ?: return
        flow.value = encoded
        val server = gattServer
        val device = connectedDevice
        if (server == null || device == null || !flowNotificationsEnabled) return
        // Notifications share the per-connection completion stream with
        // indications, so launches serialize through the same lock — the
        // sequence match in onNotificationSent depends on it.
        indicationLock.lock()
        try {
            val initiated = try {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    server.notifyCharacteristicChanged(device, flow, false, encoded) ==
                        android.bluetooth.BluetoothStatusCodes.SUCCESS
                } else {
                    @Suppress("DEPRECATION")
                    server.notifyCharacteristicChanged(device, flow, false)
                }
            } catch (e: Exception) {
                dev.narval.diagnostics.NarvalLog.e("ble", "flow credit notify failed", e)
                false
            }
            if (initiated) launchSeq += 1
        } finally {
            indicationLock.unlock()
        }
    }

    fun setRpcActive(active: Boolean) {
        rpcStatusCharacteristic?.value = encodeU32(if (active) 1 else 0)
    }

    fun disconnect() {
        val server = gattServer
        val device = connectedDevice
        if (server == null || device == null) return
        try {
            server.cancelConnection(device)
        } catch (e: Exception) {
            dev.narval.diagnostics.NarvalLog.e("ble", "disconnect failed", e)
        }
    }

    // ------------------------------------------------------------------
    // Dynamic gatt materialization — the generic-services half of the
    // firmware ble model. Extra-service profiles (hid, custom) register
    // services through the captured ble_gatt_* api; the runtime thread
    // forwards them here and they materialize as real server services.
    //
    // Firmware registration order is service first, then its
    // characteristics, then the next service — a pending service flushes
    // into the gatt server when the next service arrives or advertising
    // starts. Report-reference synthesis: hid input reports need the
    // 0x2908 descriptor carrying {report id, type}, which the firmware
    // registers through descriptor params the host capture does not model
    // yet; the firmware hid service assigns input report ids positionally
    // from 1, so the same ids are synthesized here — exact for every
    // firmware-shaped hid registration, documented as a heuristic for
    // exotic custom profiles.

    private val dynamicLock = java.util.concurrent.locks.ReentrantLock()
    private val dynamicServices = mutableMapOf<Int, BluetoothGattService>()
    private val dynamicCharacteristics = mutableMapOf<Int, BluetoothGattCharacteristic>()
    private val dynamicSubscriptions = mutableMapOf<Int, Boolean>()
    private var materializedServiceHandle = -1
    private var hidReportCounter = 0

    private fun bleUuid(bytes: ByteArray): java.util.UUID {
        if (bytes.size == 2) {
            val short = (bytes[0].toInt() and 0xff) or ((bytes[1].toInt() and 0xff) shl 8)
            return java.util.UUID.fromString(
                "%08x-0000-1000-8000-00805f9b34fb".format(short),
            )
        }
        // 128-bit little-endian on the wire — flip into canonical order.
        val reversed = bytes.copyOf().reversedArray()
        val bb = java.nio.ByteBuffer.wrap(reversed)
        return java.util.UUID(bb.long, bb.long)
    }

    fun gattReset() {
        dynamicLock.lock()
        try {
            val server = gattServer
            if (server != null) {
                for ((_, service) in dynamicServices) {
                    try {
                        server.removeService(service)
                    } catch (_: Exception) {
                    }
                }
            }
            dynamicServices.clear()
            dynamicCharacteristics.clear()
            dynamicSubscriptions.clear()
            materializedServiceHandle = -1
            hidReportCounter = 0
        } finally {
            dynamicLock.unlock()
        }
    }

    private fun flushPendingServiceLocked() {
        val server = gattServer ?: return
        val pendingHandle = materializedServiceHandle
        if (pendingHandle < 0) return
        val service = dynamicServices[pendingHandle] ?: return
        try {
            if (!server.addService(service)) {
                dev.narval.diagnostics.NarvalLog.w(
                    "ble",
                    "dynamic service add rejected uuid=${service.uuid}",
                )
            } else {
                dev.narval.diagnostics.NarvalLog.i(
                    "ble",
                    "dynamic service materialized uuid=${service.uuid} chars=${service.characteristics.size}",
                )
            }
        } catch (e: Exception) {
            dev.narval.diagnostics.NarvalLog.e("ble", "dynamic service add failed", e)
        }
        materializedServiceHandle = -1
    }

    fun gattAddService(uuid: ByteArray, handle: Int) {
        dynamicLock.lock()
        try {
            flushPendingServiceLocked()
            val service = BluetoothGattService(
                bleUuid(uuid),
                BluetoothGattService.SERVICE_TYPE_PRIMARY,
            )
            dynamicServices[handle] = service
            materializedServiceHandle = handle
            if (uuid.contentEquals(byteArrayOf(0x12, 0x18))) hidReportCounter = 0
        } finally {
            dynamicLock.unlock()
        }
    }

    fun gattAddCharacteristic(
        svcHandle: Int,
        charHandle: Int,
        uuid: ByteArray,
        properties: Int,
        initialValue: ByteArray,
    ) {
        dynamicLock.lock()
        try {
            val service = dynamicServices[svcHandle] ?: return
            // Ble stack property bits to android: read 0x02, write-no-resp
            // 0x04, write 0x08, notify 0x10, indicate 0x20.
            var androidProps = 0
            var androidPerms = 0
            if (properties and 0x02 != 0) {
                androidProps = androidProps or BluetoothGattCharacteristic.PROPERTY_READ
                androidPerms = androidPerms or BluetoothGattCharacteristic.PERMISSION_READ_ENCRYPTED
            }
            if (properties and 0x04 != 0) {
                androidProps = androidProps or BluetoothGattCharacteristic.PROPERTY_WRITE_NO_RESPONSE
                androidPerms = androidPerms or BluetoothGattCharacteristic.PERMISSION_WRITE_ENCRYPTED
            }
            if (properties and 0x08 != 0) {
                androidProps = androidProps or BluetoothGattCharacteristic.PROPERTY_WRITE
                androidPerms = androidPerms or BluetoothGattCharacteristic.PERMISSION_WRITE_ENCRYPTED
            }
            if (properties and 0x10 != 0) {
                androidProps = androidProps or BluetoothGattCharacteristic.PROPERTY_NOTIFY
            }
            if (properties and 0x20 != 0) {
                androidProps = androidProps or BluetoothGattCharacteristic.PROPERTY_INDICATE
            }
            if (androidProps == 0) return
            val charUuid = bleUuid(uuid)
            val characteristic = BluetoothGattCharacteristic(charUuid, androidProps, androidPerms)
            if (initialValue.isNotEmpty()) {
                @Suppress("DEPRECATION")
                characteristic.value = initialValue
            }
            if (androidProps and (
                    BluetoothGattCharacteristic.PROPERTY_NOTIFY or
                        BluetoothGattCharacteristic.PROPERTY_INDICATE
                    ) != 0
            ) {
                characteristic.addDescriptor(cccd())
            }
            // Hid input reports: synthesize the report reference descriptor
            // positionally — see the design note above.
            if (service.uuid == java.util.UUID.fromString("00001812-0000-1000-8000-00805f9b34fb") &&
                charUuid == java.util.UUID.fromString("00002a4d-0000-1000-8000-00805f9b34fb")
            ) {
                hidReportCounter += 1
                val reportRef = BluetoothGattDescriptor(
                    java.util.UUID.fromString("00002908-0000-1000-8000-00805f9b34fb"),
                    BluetoothGattDescriptor.PERMISSION_READ_ENCRYPTED,
                )
                @Suppress("DEPRECATION")
                reportRef.value = byteArrayOf(hidReportCounter.toByte(), 1)
                characteristic.addDescriptor(reportRef)
            }
            service.addCharacteristic(characteristic)
            dynamicCharacteristics[charHandle] = characteristic
        } finally {
            dynamicLock.unlock()
        }
    }

    fun gattUpdateCharacteristic(charHandle: Int, value: ByteArray) {
        val characteristic: BluetoothGattCharacteristic
        dynamicLock.lock()
        try {
            characteristic = dynamicCharacteristics[charHandle] ?: return
            @Suppress("DEPRECATION")
            characteristic.value = value
        } finally {
            dynamicLock.unlock()
        }
        val server = gattServer ?: return
        val device = connectedDevice ?: return
        val subscribed = dynamicSubscriptions[charHandle] == true
        if (!subscribed) return
        if (characteristic.properties and BluetoothGattCharacteristic.PROPERTY_NOTIFY == 0) return
        indicationLock.lock()
        try {
            val initiated = try {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                    server.notifyCharacteristicChanged(device, characteristic, false, value) ==
                        android.bluetooth.BluetoothStatusCodes.SUCCESS
                } else {
                    @Suppress("DEPRECATION")
                    server.notifyCharacteristicChanged(device, characteristic, false)
                }
            } catch (e: Exception) {
                dev.narval.diagnostics.NarvalLog.e("ble", "dynamic notify failed", e)
                false
            }
            if (initiated) launchSeq += 1
        } finally {
            indicationLock.unlock()
        }
    }

    private fun flushDynamicServices() {
        dynamicLock.lock()
        try {
            flushPendingServiceLocked()
        } finally {
            dynamicLock.unlock()
        }
    }

    // ------------------------------------------------------------------
    // Lifecycle, mirroring the nfc reader's enable/disable pairing.

    @Volatile
    private var serverContext: android.content.Context? = null

    fun enable(activity: Activity) {
        try {
            if (!hasPermissions(activity)) {
                dev.narval.diagnostics.NarvalLog.i(
                    "ble",
                    "bluetooth permissions not granted — peripheral disabled",
                )
                return
            }
            val manager = activity.getSystemService(android.content.Context.BLUETOOTH_SERVICE)
                as? BluetoothManager
            if (manager == null) {
                dev.narval.diagnostics.NarvalLog.i("ble", "no bluetooth service — peripheral disabled")
                return
            }
            val adapter = manager.adapter
            if (adapter == null) {
                dev.narval.diagnostics.NarvalLog.i("ble", "no bluetooth hardware — peripheral disabled")
                return
            }
            if (!adapter.isEnabled) {
                dev.narval.diagnostics.NarvalLog.i("ble", "bluetooth off in system — peripheral disabled")
                return
            }
            if (!adapter.isMultipleAdvertisementSupported) {
                dev.narval.diagnostics.NarvalLog.i(
                    "ble",
                    "le advertising unsupported on this controller — peripheral disabled",
                )
                return
            }
            val adv = adapter.bluetoothLeAdvertiser
            if (adv == null) {
                dev.narval.diagnostics.NarvalLog.i("ble", "no le advertiser — peripheral disabled")
                return
            }
            val server = manager.openGattServer(activity, serverCallback)
            if (server == null) {
                dev.narval.diagnostics.NarvalLog.e("ble", "openGattServer returned null")
                return
            }
            if (!server.addService(buildService())) {
                dev.narval.diagnostics.NarvalLog.e("ble", "addService rejected — peripheral disabled")
                try {
                    server.close()
                } catch (_: Exception) {
                }
                return
            }
            gattServer = server
            advertiser = adv
            serverContext = activity.applicationContext
            dev.narval.diagnostics.NarvalLog.i("ble", "gatt server up — awaiting guest advertising")
        } catch (e: Exception) {
            // Permission revocation via appops, vendor stack quirks — hardware
            // bridges degrade, they never crash the shell.
            dev.narval.diagnostics.NarvalLog.e("ble", "enable failed", e)
        }
    }

    fun disable(activity: Activity) {
        try {
            advertiser?.stopAdvertising(advertiseCallback)
        } catch (e: Exception) {
            dev.narval.diagnostics.NarvalLog.e("ble", "stopAdvertising on disable failed", e)
        }
        advertising = false
        try {
            gattServer?.close()
        } catch (e: Exception) {
            dev.narval.diagnostics.NarvalLog.e("ble", "gatt server close failed", e)
        }
        gattServer = null
        advertiser = null
        serverContext = null
        connectedDevice = null
        txIndicationsEnabled = false
        flowNotificationsEnabled = false
        // A runtime thread blocked in sendIndication must not wait out the
        // two seconds behind a server nobody will ever answer again.
        failIndicationWaiter()
    }

    private fun encodeU32(value: Int): ByteArray = byteArrayOf(
        (value ushr 24).toByte(),
        (value ushr 16).toByte(),
        (value ushr 8).toByte(),
        value.toByte(),
    )

    private fun decodeU32(bytes: ByteArray): Int {
        if (bytes.size < 4) return 0
        return ((bytes[0].toInt() and 0xff) shl 24) or
            ((bytes[1].toInt() and 0xff) shl 16) or
            ((bytes[2].toInt() and 0xff) shl 8) or
            (bytes[3].toInt() and 0xff)
    }
}
