package com.waxcam.app

import android.Manifest
import android.app.Activity
import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.LinearGradient
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Shader
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.MediaStore
import android.provider.Settings
import android.view.MotionEvent
import android.view.View
import android.view.WindowInsets
import java.io.File
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.min

class MainActivity : Activity() {

    private lateinit var canvasView: WaxCamView
    private val mainHandler = Handler(Looper.getMainLooper())
    private var wifiCallback: ConnectivityManager.NetworkCallback? = null

    private val frameListener = object : NativeBridge.FrameListener {
        override fun onFrameAvailable() {
            mainHandler.post { canvasView.pullLatestFrame() }
        }
    }

    private val refreshRunnable = object : Runnable {
        override fun run() {
            canvasView.refreshTelemetryOnly()
            mainHandler.postDelayed(this, 500L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        @Suppress("DEPRECATION")
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false)
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility =
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE or
                View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or
                View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
        }

        canvasView = WaxCamView(this)
        setContentView(canvasView)
    }

    override fun onStart() {
        super.onStart()
        bindToWifiNetwork()
        NativeBridge.nativeStart("192.168.0.10", 8032, 50000, frameListener)
        mainHandler.post(refreshRunnable)
    }

    override fun onStop() {
        super.onStop()
        mainHandler.removeCallbacks(refreshRunnable)
        NativeBridge.nativeStop()
        unbindWifiNetwork()
    }

    private fun bindToWifiNetwork() {
        val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager ?: return
        val req = NetworkRequest.Builder()
            .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
            .build()
        val cb = object : ConnectivityManager.NetworkCallback() {
            override fun onAvailable(network: Network) {
                cm.bindProcessToNetwork(network)
            }

            override fun onLost(network: Network) {
                cm.bindProcessToNetwork(null)
            }
        }
        wifiCallback = cb
        try {
            cm.requestNetwork(req, cb)
        } catch (_: Throwable) {
        }
    }

    private fun unbindWifiNetwork() {
        val cm = getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager ?: return
        wifiCallback?.let {
            try {
                cm.unregisterNetworkCallback(it)
            } catch (_: Throwable) {
            }
        }
        wifiCallback = null
        cm.bindProcessToNetwork(null)
    }

    fun saveSnapshot(jpeg: ByteArray?): String {
        if (jpeg == null || jpeg.isEmpty()) return "No video frame yet"
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val filename = "waxcam_$stamp.jpg"

        return try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                val values = ContentValues().apply {
                    put(MediaStore.Images.Media.DISPLAY_NAME, filename)
                    put(MediaStore.Images.Media.MIME_TYPE, "image/jpeg")
                    put(MediaStore.Images.Media.RELATIVE_PATH, "${Environment.DIRECTORY_PICTURES}/WaxCam")
                    put(MediaStore.Images.Media.IS_PENDING, 1)
                }
                val uri = contentResolver.insert(MediaStore.Images.Media.EXTERNAL_CONTENT_URI, values)
                    ?: return "Snapshot save failed"
                contentResolver.openOutputStream(uri)?.use { it.write(jpeg) }
                values.clear()
                values.put(MediaStore.Images.Media.IS_PENDING, 0)
                contentResolver.update(uri, values, null, null)
                "Saved to Pictures/WaxCam"
            } else {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M &&
                    checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED
                ) {
                    requestPermissions(arrayOf(Manifest.permission.WRITE_EXTERNAL_STORAGE), 101)
                    return "Grant storage & retry"
                }
                val dir = File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_PICTURES), "WaxCam")
                if (!dir.exists()) dir.mkdirs()
                FileOutputStream(File(dir, filename)).use { it.write(jpeg) }
                "Saved to Pictures/WaxCam"
            }
        } catch (_: Throwable) {
            "Snapshot save failed"
        }
    }

    fun openWifiSettings() {
        try {
            startActivity(Intent(Settings.ACTION_WIFI_SETTINGS))
        } catch (_: Throwable) {
        }
    }

    private enum class Action {
        NONE, SNAPSHOT, ROTATE, MIRROR, CIRCLE, ZOOM, WIFI
    }

    private data class DockBtn(
        val action: Action,
        val rect: RectF,
        val label: String,
        val primary: Boolean,
        val active: Boolean
    )

    private inner class WaxCamView(context: Context) : View(context) {
        private val density = resources.displayMetrics.density
        private fun dp(v: Float) = v * density

        private var insetTop = 0f
        private var insetBottom = 0f

        private var latestJpeg: ByteArray? = null
        private var latestBitmap: Bitmap? = null
        private var renderedSeq = 0L
        private var telemetry = LongArray(8)

        private var rotateSteps = 0
        private var mirrorX = false
        private var circleMask = true
        private var zoomMode = 0

        private var toastMsg = ""
        private var toastUntil = 0L

        private var pressedAction = Action.NONE
        private val dockButtons = mutableListOf<DockBtn>()

        private val paintFill = Paint(Paint.ANTI_ALIAS_FLAG)
        private val paintStroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
        private val paintText = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            textAlign = Paint.Align.CENTER
            isSubpixelText = true
        }
        private val paintBmp = Paint(Paint.ANTI_ALIAS_FLAG or Paint.FILTER_BITMAP_FLAG)
        private val clipPath = Path()
        private val drawMatrix = Matrix()
        private val launcherIcon = context.applicationInfo.loadIcon(context.packageManager)

        init {
            setOnApplyWindowInsetsListener { _, insets ->
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                    val sys = insets.getInsets(WindowInsets.Type.systemBars())
                    insetTop = sys.top.toFloat()
                    insetBottom = sys.bottom.toFloat()
                } else {
                    @Suppress("DEPRECATION")
                    insetTop = insets.systemWindowInsetTop.toFloat()
                    @Suppress("DEPRECATION")
                    insetBottom = insets.systemWindowInsetBottom.toFloat()
                }
                invalidate()
                insets
            }
        }

        fun pullLatestFrame() {
            val seqOut = LongArray(1)
            val jpeg = NativeBridge.nativeCopyLatestFrame(seqOut)
            if (jpeg != null && seqOut[0] != renderedSeq) {
                val bmp = BitmapFactory.decodeByteArray(jpeg, 0, jpeg.size)
                if (bmp != null && bmp.width > 0 && bmp.height > 0) {
                    latestJpeg = jpeg
                    latestBitmap?.recycle()
                    latestBitmap = bmp
                    renderedSeq = seqOut[0]
                }
            }
            telemetry = NativeBridge.nativeGetTelemetry()
            invalidate()
        }

        fun refreshTelemetryOnly() {
            telemetry = NativeBridge.nativeGetTelemetry()
            invalidate()
        }

        private fun showToast(msg: String) {
            toastMsg = msg
            toastUntil = SystemClock.uptimeMillis() + 2200L
        }

        override fun onTouchEvent(event: MotionEvent): Boolean {
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    pressedAction = hitTest(event.x, event.y)
                    if (pressedAction != Action.NONE) {
                        invalidate()
                        return true
                    }
                }
                MotionEvent.ACTION_UP -> {
                    if (pressedAction != Action.NONE) {
                        val hit = hitTest(event.x, event.y)
                        val fired = if (hit == pressedAction) hit else Action.NONE
                        pressedAction = Action.NONE
                        if (fired != Action.NONE) handleAction(fired)
                        invalidate()
                        return true
                    }
                }
                MotionEvent.ACTION_CANCEL -> {
                    pressedAction = Action.NONE
                    invalidate()
                }
            }
            return super.onTouchEvent(event)
        }

        private fun hitTest(x: Float, y: Float): Action {
            for (b in dockButtons) {
                if (b.rect.contains(x, y)) return b.action
            }
            return Action.NONE
        }

        private fun handleAction(action: Action) {
            when (action) {
                Action.SNAPSHOT -> showToast(saveSnapshot(latestJpeg))
                Action.ROTATE -> {
                    rotateSteps = (rotateSteps + 1) and 3
                    showToast("Rotated ${rotateSteps * 90}°")
                }
                Action.MIRROR -> {
                    mirrorX = !mirrorX
                    showToast(if (mirrorX) "Mirror: On" else "Mirror: Off")
                }
                Action.CIRCLE -> {
                    circleMask = !circleMask
                    showToast(if (circleMask) "View: Circle" else "View: Full")
                }
                Action.ZOOM -> {
                    zoomMode = (zoomMode + 1) % 3
                    showToast(when (zoomMode) { 1 -> "Zoom: 1.5x"; 2 -> "Zoom: 2.0x"; else -> "Zoom: 1.0x" })
                }
                Action.WIFI -> openWifiSettings()
                Action.NONE -> {}
            }
        }

        override fun onDraw(canvas: Canvas) {
            val w = width.toFloat()
            val h = height.toFloat()
            if (w <= 0f || h <= 0f) return

            // 1. Unified obsidian gradient background
            paintFill.shader = LinearGradient(
                0f, 0f, 0f, h,
                Color.rgb(11, 15, 24), Color.rgb(17, 23, 36), Shader.TileMode.CLAMP
            )
            canvas.drawRect(0f, 0f, w, h, paintFill)
            paintFill.shader = null

            val headerTop = insetTop + dp(8f)
            val headerH = dp(42f)
            val connected = telemetry.isNotEmpty() && telemetry[0] == 1L
            val batPct = if (telemetry.size > 1) telemetry[1].toInt() else -1
            val charging = telemetry.size > 2 && telemetry[2] == 1L
            val batFull = telemetry.size > 3 && telemetry[3] == 1L
            val fps = if (telemetry.size > 4) telemetry[4] / 10.0 else 0.0
            val vw = if (telemetry.size > 5) telemetry[5].toInt() else 0
            val vh = if (telemetry.size > 6) telemetry[6].toInt() else 0

            // 2. Top merged HUD: Icon + WaxCam + Status Pill
            val iconSize = dp(24f).toInt()
            val iconX = dp(14f).toInt()
            val iconY = (headerTop + (headerH - iconSize) * 0.5f).toInt()
            launcherIcon.setBounds(iconX, iconY, iconX + iconSize, iconY + iconSize)
            launcherIcon.draw(canvas)

            paintText.textAlign = Paint.Align.LEFT
            paintText.color = Color.rgb(240, 245, 255)
            paintText.textSize = dp(16f)
            paintText.isFakeBoldText = true
            val titleX = iconX + iconSize + dp(8f)
            canvas.drawText("WaxCam", titleX, headerTop + headerH * 0.5f + dp(5.5f), paintText)

            val pillX = titleX + paintText.measureText("WaxCam") + dp(10f)
            val pillW = if (connected) dp(66f) else dp(102f)
            val pillRect = RectF(pillX, headerTop + dp(8f), pillX + pillW, headerTop + dp(34f))
            drawPill(
                canvas, pillRect, dp(13f),
                if (connected) Color.argb(45, 34, 197, 94) else Color.argb(40, 245, 158, 11),
                if (connected) Color.argb(160, 34, 197, 94) else Color.argb(145, 245, 158, 11)
            )
            val dotCol = if (connected) Color.rgb(74, 222, 128) else Color.rgb(251, 191, 36)
            paintFill.color = dotCol
            canvas.drawCircle(pillRect.left + dp(12f), pillRect.centerY(), dp(3.5f), paintFill)
            paintText.color = dotCol
            paintText.textSize = dp(11.5f)
            canvas.drawText(if (connected) "LIVE" else "SEARCHING", pillRect.left + dp(20f), pillRect.centerY() + dp(4f), paintText)

            // Right HUD: Battery + FPS
            var rightX = w - dp(14f)
            val batW = dp(80f)
            val batRect = RectF(rightX - batW, headerTop + dp(8f), rightX, headerTop + dp(34f))
            drawPill(canvas, batRect, dp(13f), Color.argb(200, 22, 29, 44), Color.rgb(42, 54, 76))
            val batBody = RectF(batRect.left + dp(9f), batRect.centerY() - dp(5f), batRect.left + dp(27f), batRect.centerY() + dp(5f))
            paintStroke.color = Color.rgb(148, 163, 184)
            paintStroke.strokeWidth = dp(1.3f)
            canvas.drawRect(batBody, paintStroke)
            paintFill.color = Color.rgb(148, 163, 184)
            canvas.drawRect(batBody.right + dp(1f), batBody.centerY() - dp(2.2f), batBody.right + dp(3f), batBody.centerY() + dp(2.2f), paintFill)

            val frac = if (batPct >= 0) (batPct.coerceIn(0, 100) / 100f) else 0f
            if (frac > 0f) {
                paintFill.color = when {
                    charging -> Color.rgb(56, 189, 248)
                    batPct <= 20 -> Color.rgb(248, 113, 113)
                    else -> Color.rgb(74, 222, 128)
                }
                canvas.drawRect(batBody.left + dp(2f), batBody.top + dp(2f),
                    batBody.left + dp(2f) + (batBody.width() - dp(4f)) * frac, batBody.bottom - dp(2f), paintFill)
            }
            val batLabel = when {
                batFull -> "FULL"
                charging -> "CHG"
                batPct >= 0 -> "$batPct%"
                else -> "--"
            }
            paintText.textAlign = Paint.Align.CENTER
            paintText.color = Color.rgb(226, 232, 240)
            paintText.textSize = dp(11.5f)
            canvas.drawText(batLabel, (batBody.right + batRect.right) * 0.5f, batRect.centerY() + dp(4f), paintText)
            rightX -= batW + dp(6f)

            if (connected) {
                val bmpW = latestBitmap?.width ?: vw
                val bmpH = latestBitmap?.height ?: vh
                val statStr = if (bmpW > 0) "${bmpW}×${bmpH} • ${"%.0f".format(Locale.US, fps)} fps" else "${"%.0f".format(Locale.US, fps)} fps"
                paintText.textSize = dp(11f)
                paintText.isFakeBoldText = false
                val statW = paintText.measureText(statStr) + dp(20f)
                if (rightX - statW > pillRect.right + dp(8f)) {
                    val statRect = RectF(rightX - statW, headerTop + dp(8f), rightX, headerTop + dp(34f))
                    drawPill(canvas, statRect, dp(13f), Color.argb(200, 22, 29, 44), Color.rgb(42, 54, 76))
                    paintText.color = Color.rgb(168, 183, 206)
                    canvas.drawText(statStr, statRect.centerX(), statRect.centerY() + dp(3.8f), paintText)
                }
            }

            // 3. Bottom Dock Layout
            val dockZoneH = dp(76f)
            val dockBottom = h - insetBottom - dp(8f)
            val dockTop = dockBottom - dockZoneH
            buildDockButtons(w, dockTop, dockZoneH)

            // 4. Viewport
            val viewLeft = dp(16f)
            val viewTop = headerTop + headerH + dp(10f)
            val viewRight = w - dp(16f)
            val viewBottom = dockTop - dp(10f)
            val viewW = viewRight - viewLeft
            val viewH = viewBottom - viewTop

            val bmp = latestBitmap
            if (bmp != null && viewW > dp(40f) && viewH > dp(40f)) {
                val rotatedOdd = (rotateSteps and 1) == 1
                val effW = (if (rotatedOdd) bmp.height else bmp.width).toFloat()
                val effH = (if (rotatedOdd) bmp.width else bmp.height).toFloat()
                val baseScale = min(viewW / effW, viewH / effH)
                val zoomMult = when (zoomMode) { 1 -> 1.5f; 2 -> 2.0f; else -> 1.0f }
                val totalScale = baseScale * zoomMult

                val viewCx = (viewLeft + viewRight) * 0.5f
                val viewCy = (viewTop + viewBottom) * 0.5f

                drawMatrix.reset()
                drawMatrix.postTranslate(-bmp.width * 0.5f, -bmp.height * 0.5f)
                if (mirrorX) drawMatrix.postScale(-1f, 1f)
                if (rotateSteps != 0) drawMatrix.postRotate(rotateSteps * 90f)
                drawMatrix.postScale(totalScale, totalScale)
                drawMatrix.postTranslate(viewCx, viewCy)

                if (circleMask) {
                    val side = min(effW * baseScale, effH * baseScale)
                    val r = side * 0.5f
                    paintStroke.color = Color.argb(45, 56, 189, 248)
                    paintStroke.strokeWidth = dp(7f)
                    canvas.drawCircle(viewCx, viewCy, r + dp(2f), paintStroke)

                    canvas.save()
                    clipPath.reset()
                    clipPath.addCircle(viewCx, viewCy, r, Path.Direction.CW)
                    canvas.clipPath(clipPath)
                    canvas.drawBitmap(bmp, drawMatrix, paintBmp)
                    canvas.restore()

                    paintStroke.color = Color.argb(220, 56, 189, 248)
                    paintStroke.strokeWidth = dp(2f)
                    canvas.drawCircle(viewCx, viewCy, r, paintStroke)
                } else {
                    val bw = effW * baseScale
                    val bh = effH * baseScale
                    val box = RectF(viewCx - bw * 0.5f, viewCy - bh * 0.5f, viewCx + bw * 0.5f, viewCy + bh * 0.5f)
                    canvas.save()
                    clipPath.reset()
                    clipPath.addRoundRect(box, dp(14f), dp(14f), Path.Direction.CW)
                    canvas.clipPath(clipPath)
                    canvas.drawBitmap(bmp, drawMatrix, paintBmp)
                    canvas.restore()

                    paintStroke.color = Color.rgb(48, 63, 88)
                    paintStroke.strokeWidth = dp(1.5f)
                    canvas.drawRoundRect(box, dp(14f), dp(14f), paintStroke)
                }
            } else if (viewW > dp(100f) && viewH > dp(100f)) {
                val r = min(viewW, viewH) * 0.34f
                val cx = (viewLeft + viewRight) * 0.5f
                val cy = (viewTop + viewBottom) * 0.5f
                paintFill.color = Color.rgb(17, 23, 36)
                canvas.drawCircle(cx, cy, r, paintFill)
                paintStroke.color = Color.argb(115, 56, 189, 248)
                paintStroke.strokeWidth = dp(2f)
                canvas.drawCircle(cx, cy, r, paintStroke)
                paintStroke.color = Color.argb(45, 56, 189, 248)
                paintStroke.strokeWidth = dp(1.2f)
                canvas.drawCircle(cx, cy, r - dp(14f), paintStroke)

                paintText.textAlign = Paint.Align.CENTER
                paintText.isFakeBoldText = true
                paintText.color = Color.rgb(215, 226, 245)
                paintText.textSize = dp(15f)
                canvas.drawText("Waiting for WaxCam", cx, cy - dp(24f), paintText)

                paintText.isFakeBoldText = false
                paintText.color = Color.rgb(148, 163, 184)
                paintText.textSize = dp(13f)
                canvas.drawText("1. Power on your otoscope", cx, cy + dp(4f), paintText)
                canvas.drawText("2. Connect Wi-Fi to its hotspot", cx, cy + dp(24f), paintText)
                canvas.drawText("3. Stream starts automatically", cx, cy + dp(44f), paintText)
            }

            // 5. Toast pill
            if (toastMsg.isNotEmpty() && SystemClock.uptimeMillis() < toastUntil) {
                paintText.textSize = dp(12.5f)
                paintText.isFakeBoldText = true
                val tw = paintText.measureText(toastMsg) + dp(30f)
                val tr = RectF((w - tw) * 0.5f, viewTop + dp(8f), (w + tw) * 0.5f, viewTop + dp(38f))
                drawPill(canvas, tr, dp(15f), Color.argb(235, 22, 30, 46), Color.argb(200, 56, 189, 248))
                paintText.color = Color.rgb(240, 246, 255)
                canvas.drawText(toastMsg, tr.centerX(), tr.centerY() + dp(4.2f), paintText)
            }

            // 6. Draw bottom control dock
            if (dockButtons.isNotEmpty()) {
                val dockRect = RectF(
                    dockButtons.first().rect.left - dp(8f),
                    dockButtons.first().rect.top - dp(8f),
                    dockButtons.last().rect.right + dp(8f),
                    dockButtons.last().rect.bottom + dp(8f)
                )
                drawPill(canvas, dockRect, dp(16f), Color.argb(240, 18, 24, 36), Color.rgb(38, 49, 69))

                paintText.textAlign = Paint.Align.CENTER
                paintText.textSize = dp(12f)
                paintText.isFakeBoldText = true

                for (b in dockButtons) {
                    val pressed = (pressedAction == b.action)
                    val fill: Int
                    val border: Int
                    val txtCol: Int
                    when {
                        b.primary -> {
                            fill = if (pressed) Color.rgb(29, 78, 216) else Color.rgb(37, 99, 235)
                            border = Color.rgb(96, 165, 250)
                            txtCol = Color.WHITE
                        }
                        b.active -> {
                            fill = if (pressed) Color.rgb(24, 66, 102) else Color.rgb(21, 56, 86)
                            border = Color.rgb(56, 189, 248)
                            txtCol = Color.rgb(186, 230, 253)
                        }
                        else -> {
                            fill = if (pressed) Color.rgb(38, 48, 68) else Color.rgb(29, 37, 54)
                            border = Color.rgb(48, 60, 84)
                            txtCol = Color.rgb(218, 228, 244)
                        }
                    }
                    drawPill(canvas, b.rect, dp(10f), fill, border)
                    paintText.color = txtCol
                    canvas.drawText(b.label, b.rect.centerX(), b.rect.centerY() + dp(4.2f), paintText)
                }
            }
        }

        private fun buildDockButtons(winW: Float, dockTop: Float, dockZoneH: Float) {
            dockButtons.clear()
            val zoomLbl = when (zoomMode) { 1 -> "1.5x"; 2 -> "2.0x"; else -> "1.0x" }
            val specs = listOf(
                Triple(Action.SNAPSHOT, "Snap", true to false),
                Triple(Action.ROTATE, "${rotateSteps * 90}°", false to (rotateSteps != 0)),
                Triple(Action.MIRROR, "Mirror", false to mirrorX),
                Triple(Action.CIRCLE, if (circleMask) "Circle" else "Full", false to circleMask),
                Triple(Action.ZOOM, zoomLbl, false to (zoomMode != 0)),
                Triple(Action.WIFI, "Wi-Fi", false to false),
            )

            val padSide = dp(20f)
            val gap = dp(6f)
            val maxDockW = (winW - padSide * 2f).coerceAtMost(dp(560f))
            val btnW = (maxDockW - gap * (specs.size - 1)) / specs.size
            val btnH = dp(40f)
            val startX = (winW - (btnW * specs.size + gap * (specs.size - 1))) * 0.5f
            val btnY = dockTop + (dockZoneH - btnH) * 0.5f

            var x = startX
            for ((act, lbl, flags) in specs) {
                dockButtons.add(DockBtn(act, RectF(x, btnY, x + btnW, btnY + btnH), lbl, flags.first, flags.second))
                x += btnW + gap
            }
        }

        private fun drawPill(canvas: Canvas, rect: RectF, radius: Float, fillCol: Int, borderCol: Int) {
            paintFill.color = fillCol
            canvas.drawRoundRect(rect, radius, radius, paintFill)
            paintStroke.color = borderCol
            paintStroke.strokeWidth = dp(1f)
            canvas.drawRoundRect(rect, radius, radius, paintStroke)
        }
    }
}
