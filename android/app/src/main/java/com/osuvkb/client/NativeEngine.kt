package com.osuvkb.client

object NativeEngine {
    init {
        System.loadLibrary("osuvkb")
    }

    external fun nativeOnTouch(actionMasked: Int, pointerId: Int, eventTimeNs: Long): Int
    external fun nativeResetKeys()
    external fun nativeSetDebounceUs(debounceUs: Long)
    external fun nativeConnectTcp(host: String, port: Int): Boolean
    external fun nativeConnectUdp(host: String, port: Int): Boolean
    external fun nativeAttachUsbFd(fd: Int): Boolean
    external fun nativeOpenHidDevice(devPath: String, helperPath: String, udcStatePath: String): Boolean
    external fun nativeSetHidKeys(k1Usage: Int, k2Usage: Int)
    external fun nativeDisconnect()
    external fun nativeDisconnectQuiet()
    external fun nativeGetStats(outArray: LongArray)
}
