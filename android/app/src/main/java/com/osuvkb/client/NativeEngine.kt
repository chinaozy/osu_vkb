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
    external fun nativeDisconnect()
    external fun nativeGetStats(outArray: LongArray)
}
