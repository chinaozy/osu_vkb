package com.osuvkb.client

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbAccessory
import android.hardware.usb.UsbManager
import android.os.Build
import android.os.ParcelFileDescriptor
import android.util.Log

class UsbAoaManager(
    private val context: Context,
    private val onAttachedFd: (Int) -> Unit,
    private val onDetached: () -> Unit
) {
    companion object {
        private const val TAG = "OsuVkbAoa"
        private const val ACTION_USB_PERMISSION = "com.osuvkb.client.USB_PERMISSION"
        private const val EXPECTED_MANUFACTURER = "osu_vkb"
        private const val EXPECTED_MODEL = "osu-vkb-receiver"
    }

    private val usbManager = context.getSystemService(Context.USB_SERVICE) as UsbManager
    private val lock = Any()
    private var activePfd: ParcelFileDescriptor? = null
    private var registered = false

    @Volatile
    var enabled: Boolean = true

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(ctx: Context, intent: Intent) {
            when (intent.action) {
                ACTION_USB_PERMISSION -> {
                    if (!enabled) return
                    val acc = getAccessoryFromIntent(intent) ?: return
                    if (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) {
                        openAccessory(acc)
                    }
                }
                UsbManager.ACTION_USB_ACCESSORY_ATTACHED -> {
                    if (!enabled) return
                    val acc = getAccessoryFromIntent(intent) ?: return
                    if (isMatchingAccessory(acc)) {
                        ensurePermissionAndOpen(acc)
                    }
                }
                UsbManager.ACTION_USB_ACCESSORY_DETACHED -> {
                    closeCurrent()
                    if (enabled) {
                        onDetached()
                    }
                }
            }
        }
    }

    fun register() {
        if (registered) return
        val filter = IntentFilter().apply {
            addAction(ACTION_USB_PERMISSION)
            addAction(UsbManager.ACTION_USB_ACCESSORY_ATTACHED)
            addAction(UsbManager.ACTION_USB_ACCESSORY_DETACHED)
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            context.registerReceiver(receiver, filter, Context.RECEIVER_EXPORTED)
        } else {
            context.registerReceiver(receiver, filter)
        }
        registered = true
    }

    fun unregister() {
        if (!registered) return
        try {
            context.unregisterReceiver(receiver)
        } catch (_: Throwable) {
        }
        registered = false
    }

    fun hasConnectedAccessory(): Boolean {
        return !usbManager.accessoryList.isNullOrEmpty()
    }

    fun probeConnectedAccessories(): Boolean {
        if (!enabled) return false
        synchronized(lock) {
            val list = usbManager.accessoryList ?: return false
            val target = list.firstOrNull { isMatchingAccessory(it) } ?: list.firstOrNull() ?: return false
            Log.i(TAG, "Probing accessory: ${target.manufacturer}/${target.model}")
            ensurePermissionAndOpen(target)
            return true
        }
    }

    fun handleIntent(intent: Intent?): Boolean {
        if (!enabled) return false
        if (intent?.action == UsbManager.ACTION_USB_ACCESSORY_ATTACHED) {
            synchronized(lock) {
                val acc = getAccessoryFromIntent(intent)
                if (acc != null && isMatchingAccessory(acc)) {
                    Log.i(TAG, "Handling USB_ACCESSORY_ATTACHED intent")
                    ensurePermissionAndOpen(acc)
                    return true
                }
                return probeConnectedAccessories()
            }
        }
        return false
    }

    private fun ensurePermissionAndOpen(acc: UsbAccessory) {
        if (usbManager.hasPermission(acc)) {
            openAccessory(acc)
        } else {
            Log.i(TAG, "Requesting USB accessory permission")
            val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
                PendingIntent.FLAG_MUTABLE
            } else {
                0
            }
            val pi = PendingIntent.getBroadcast(
                context,
                0,
                Intent(ACTION_USB_PERMISSION).setPackage(context.packageName),
                flags
            )
            usbManager.requestPermission(acc, pi)
        }
    }

    private fun openAccessory(acc: UsbAccessory) {
        closeCurrent()
        val pfd = try {
            usbManager.openAccessory(acc)
        } catch (t: Throwable) {
            Log.w(TAG, "openAccessory threw: ${t.message}")
            null
        }
        if (pfd == null) {
            Log.w(TAG, "openAccessory returned null (busy or disconnected)")
            return
        }
        activePfd = pfd
        // Detach fd so C++ NativeEngine owns closing it cleanly on disconnect
        val fd = pfd.detachFd()
        activePfd = null
        Log.i(TAG, "openAccessory succeeded fd=$fd")
        onAttachedFd(fd)
    }

    fun closeCurrent() {
        try {
            activePfd?.close()
        } catch (_: Throwable) {
        }
        activePfd = null
    }

    private fun isMatchingAccessory(acc: UsbAccessory): Boolean {
        return acc.manufacturer == EXPECTED_MANUFACTURER && acc.model == EXPECTED_MODEL
    }

    @Suppress("DEPRECATION")
    private fun getAccessoryFromIntent(intent: Intent): UsbAccessory? {
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            intent.getParcelableExtra(UsbManager.EXTRA_ACCESSORY, UsbAccessory::class.java)
        } else {
            intent.getParcelableExtra(UsbManager.EXTRA_ACCESSORY)
        }
    }
}
