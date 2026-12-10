package com.waxcam.app

object NativeBridge {
    interface FrameListener {
        fun onFrameAvailable()
    }

    init {
        System.loadLibrary("waxcam")
    }

    external fun nativeStart(ip: String, streamPort: Int, cmdPort: Int, listener: FrameListener)
    external fun nativeStop()
    external fun nativeCopyLatestFrame(outSeq: LongArray): ByteArray?
    external fun nativeGetTelemetry(): LongArray
}
