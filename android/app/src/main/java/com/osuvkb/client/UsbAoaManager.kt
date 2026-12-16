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

class UsbAoaManager(
    private val context: Context,
    private val onAttachedFd: (Int) -> Unit,
    private val onDetached: () -> Unit
) {
    companion object {
        private const val ACTION_USB_PERMISSION = "com.osuvkb.client.USB_PERMISSION"
        private const val EXPECTED_MANUFACTURER = "osu_vkb"
        private const val EXPECTED_MODEL = "osu-vkb-receiver"
    }

    private val usbManager = context.getSystemService(Context.USB_SERVICE) as UsbManager
    private var activePfd: ParcelFileDescriptor? = null
    private var registered = false

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(ctx: Context, intent: Intent) {
            when (intent.action) {
                ACTION_USB_PERMISSION -> {
                    val acc = getAccessoryFromIntent(intent) ?: return
                    if (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) {
                        openAccessory(acc)
                    }
                }
                UsbManager.ACTION_USB_ACCESSORY_ATTACHED -> {
                    val acc = getAccessoryFromIntent(intent) ?: return
                    if (isMatchingAccessory(acc)) {
                        ensurePermissionAndOpen(acc)
                    }
                }
                UsbManager.ACTION_USB_ACCESSORY_DETACHED -> {
                    closeCurrent()
                    onDetached()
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
        val list = usbManager.accessoryList ?: return false
        val target = list.firstOrNull { isMatchingAccessory(it) } ?: list.firstOrNull() ?: return false
        ensurePermissionAndOpen(target)
        return true
    }

    fun handleIntent(intent: Intent?): Boolean {
        if (intent?.action == UsbManager.ACTION_USB_ACCESSORY_ATTACHED) {
            val acc = getAccessoryFromIntent(intent)
            if (acc != null && isMatchingAccessory(acc)) {
                ensurePermissionAndOpen(acc)
                return true
            }
            return probeConnectedAccessories()
        }
        return false
    }

    private fun ensurePermissionAndOpen(acc: UsbAccessory) {
        if (usbManager.hasPermission(acc)) {
            openAccessory(acc)
        } else {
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
        val pfd = usbManager.openAccessory(acc) ?: return
        activePfd = pfd
        // Detach fd so C++ NativeEngine owns closing it cleanly on disconnect
        val fd = pfd.detachFd()
        activePfd = null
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
