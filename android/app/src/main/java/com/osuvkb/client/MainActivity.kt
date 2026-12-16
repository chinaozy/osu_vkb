package com.osuvkb.client

import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.widget.Button
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.RadioButton
import android.widget.RadioGroup
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import java.util.concurrent.Executors

class MainActivity : AppCompatActivity() {

    private lateinit var touchPad: TouchPadView
    private lateinit var statusDot: View
    private lateinit var statusText: TextView
    private lateinit var metricsText: TextView
    private lateinit var settingsTrigger: TextView
    private lateinit var settingsDrawer: LinearLayout

    private lateinit var radioTcp: RadioButton
    private lateinit var radioUdp: RadioButton
    private lateinit var hostInput: EditText
    private lateinit var portInput: EditText
    private lateinit var debounceInput: EditText
    private lateinit var feedbackCheck: CheckBox

    private var tcpHost: String = "127.0.0.1"
    private var tcpPort: Int = 29290
    private var udpHost: String = "192.168.1.100"
    private var udpPort: Int = 29291
    private var manualMode: String = "tcp"
    private var selectedDrawerMode: String = "tcp"
    private var updatingDrawerFields: Boolean = false
    @Volatile
    private var usbAoaActive: Boolean = false

    private lateinit var usbAoaManager: UsbAoaManager
    private val ioExecutor = Executors.newSingleThreadExecutor()
    private val mainHandler = Handler(Looper.getMainLooper())
    private val statsBuf = LongArray(6)
    private var prevTotalPresses: Long = 0
    private val pressTimesMs = ArrayDeque<Long>()
    private var drawerOpen = false

    private val prefs by lazy { getSharedPreferences("osu_vkb_prefs", MODE_PRIVATE) }

    private val longPressRunnable = Runnable { openDrawer() }

    private val statsTicker = object : Runnable {
        override fun run() {
            NativeEngine.nativeGetStats(statsBuf)
            val mode = statsBuf[0].toInt()
            val connected = statsBuf[1] == 1L
            val rttUs = statsBuf[2]
            val sendLatUs = statsBuf[3]
            val totalPresses = statsBuf[4]

            val now = SystemClock.uptimeMillis()
            if (totalPresses > prevTotalPresses) {
                val delta = (totalPresses - prevTotalPresses).toInt()
                repeat(delta) { pressTimesMs.addLast(now) }
                prevTotalPresses = totalPresses
            }
            while (pressTimesMs.isNotEmpty() && now - pressTimesMs.first() > 1000L) {
                pressTimesMs.removeFirst()
            }

            val modeLabel = when (mode) {
                1 -> "ADB TCP"
                2 -> "LAN UDP"
                3 -> "USB AOA"
                else -> "OFFLINE"
            }
            if (usbAoaActive && mode == 3 && !connected && !usbAoaManager.hasConnectedAccessory()) {
                usbAoaActive = false
                connectManualMode()
            }
            statusDot.setBackgroundColor(
                if (connected) Color.rgb(61, 220, 151) else Color.rgb(255, 92, 119)
            )
            statusText.text = if (connected) "$modeLabel CONNECTED" else "$modeLabel DISCONNECTED"

            val rttStr = if (rttUs >= 0) String.format("%.2fms", rttUs / 1000.0) else "--"
            metricsText.text = "RTT $rttStr | TX ${sendLatUs}us | ${pressTimesMs.size} KPS"

            mainHandler.postDelayed(this, 100L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        applyImmersiveFullscreen()

        buildUi()
        usbAoaManager = UsbAoaManager(
            context = this,
            onAttachedFd = { fd ->
                ioExecutor.execute {
                    val ok = NativeEngine.nativeAttachUsbFd(fd)
                    usbAoaActive = ok
                    if (!ok) {
                        connectManualModeSync()
                    }
                }
            },
            onDetached = {
                usbAoaActive = false
                ioExecutor.execute {
                    NativeEngine.nativeDisconnect()
                    connectManualModeSync()
                }
            }
        )
        usbAoaManager.register()
        val usbLaunched = usbAoaManager.handleIntent(intent)

        loadSettingsAndAutoConnect(intent, usbLaunched)
        mainHandler.post(statsTicker)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        if (usbAoaManager.handleIntent(intent)) {
            return
        }
        handleAutoConnectIntent(intent)
    }

    override fun onResume() {
        super.onResume()
        applyImmersiveFullscreen()
    }

    override fun onPause() {
        super.onPause()
        NativeEngine.nativeResetKeys()
        touchPad.clearVisualState()
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (!hasFocus) {
            NativeEngine.nativeResetKeys()
            touchPad.clearVisualState()
        } else {
            applyImmersiveFullscreen()
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        mainHandler.removeCallbacksAndMessages(null)
        usbAoaManager.unregister()
        ioExecutor.execute { NativeEngine.nativeDisconnect() }
        ioExecutor.shutdown()
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN) {
            if (drawerOpen) closeDrawer() else openDrawer()
            return true
        }
        return super.onKeyDown(keyCode, event)
    }

    private fun applyImmersiveFullscreen() {
        WindowCompat.setDecorFitsSystemWindows(window, false)
        val controller = WindowInsetsControllerCompat(window, window.decorView)
        controller.hide(WindowInsetsCompat.Type.systemBars())
        controller.systemBarsBehavior =
            WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
    }

    private fun buildUi() {
        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
        }

        touchPad = TouchPadView(this)
        root.addView(
            touchPad,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        )

        // Non-interactive top status bar
        val statusBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(16), dp(10), dp(56), dp(10))
            isClickable = false
            isFocusable = false
        }
        statusDot = View(this).apply {
            setBackgroundColor(Color.rgb(255, 179, 71))
        }
        statusBar.addView(statusDot, LinearLayout.LayoutParams(dp(8), dp(8)).apply {
            marginEnd = dp(8)
        })
        statusText = TextView(this).apply {
            text = "INIT"
            setTextColor(Color.rgb(160, 170, 188))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            typeface = Typeface.MONOSPACE
        }
        statusBar.addView(statusText, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        metricsText = TextView(this).apply {
            text = "RTT -- | 0 KPS"
            setTextColor(Color.rgb(160, 170, 188))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            typeface = Typeface.MONOSPACE
        }
        statusBar.addView(metricsText)
        root.addView(
            statusBar,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT,
                Gravity.TOP
            )
        )

        // Corner long-press settings icon (600ms hold prevents accidental hits during osu! play)
        settingsTrigger = TextView(this).apply {
            text = "⚙"
            gravity = Gravity.CENTER
            setTextColor(Color.argb(140, 232, 236, 244))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f)
            setOnTouchListener { _, ev ->
                when (ev.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        setTextColor(Color.WHITE)
                        mainHandler.postDelayed(longPressRunnable, 600L)
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        setTextColor(Color.argb(140, 232, 236, 244))
                        mainHandler.removeCallbacks(longPressRunnable)
                    }
                }
                true
            }
        }
        root.addView(
            settingsTrigger,
            FrameLayout.LayoutParams(dp(44), dp(44), Gravity.TOP or Gravity.END).apply {
                topMargin = dp(4)
                marginEnd = dp(8)
            }
        )

        settingsDrawer = buildSettingsDrawer()
        settingsDrawer.visibility = View.GONE
        root.addView(
            settingsDrawer,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        )

        setContentView(root)
    }

    private fun buildSettingsDrawer(): LinearLayout {
        val overlay = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
            setBackgroundColor(Color.argb(215, 8, 10, 14))
            setPadding(dp(24), dp(24), dp(24), dp(24))
            isClickable = true
        }

        val card = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.rgb(20, 24, 34))
            setPadding(dp(18), dp(18), dp(18), dp(18))
        }

        val title = TextView(this).apply {
            text = "osu! vkb 连接与设置 (音量键可开关)"
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f)
            setTypeface(null, Typeface.BOLD)
        }
        card.addView(title)

        val radioGroup = RadioGroup(this).apply {
            orientation = RadioGroup.HORIZONTAL
            setPadding(0, dp(10), 0, dp(6))
        }
        radioTcp = RadioButton(this).apply { text = "ADB TCP"; setTextColor(Color.WHITE) }
        radioUdp = RadioButton(this).apply { text = "LAN UDP"; setTextColor(Color.WHITE) }
        radioGroup.addView(radioTcp)
        radioGroup.addView(radioUdp)
        radioGroup.setOnCheckedChangeListener { _, checkedId ->
            if (updatingDrawerFields) return@setOnCheckedChangeListener
            syncCurrentFieldsToMemory(selectedDrawerMode)
            selectedDrawerMode = if (checkedId == radioUdp.id) "udp" else "tcp"
            populateDrawerFieldsForMode(selectedDrawerMode)
        }
        card.addView(radioGroup)

        val usbHint = TextView(this).apply {
            text = "USB AOA 为最高优先级：检测到电脑 USB AOA 时自动切换并锁定，断开后自动回滚至下方手动模式"
            setTextColor(Color.rgb(140, 152, 174))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            setPadding(0, 0, 0, dp(6))
        }
        card.addView(usbHint)

        hostInput = EditText(this).apply {
            hint = "Host IP (ADB用 127.0.0.1)"
            setTextColor(Color.WHITE)
            setHintTextColor(Color.GRAY)
        }
        card.addView(hostInput)

        portInput = EditText(this).apply {
            hint = "Port (TCP 29290 / UDP 29291)"
            setTextColor(Color.WHITE)
            setHintTextColor(Color.GRAY)
        }
        card.addView(portInput)

        debounceInput = EditText(this).apply {
            hint = "软件防抖 ms (默认 0 关闭)"
            setTextColor(Color.WHITE)
            setHintTextColor(Color.GRAY)
        }
        card.addView(debounceInput)

        feedbackCheck = CheckBox(this).apply {
            text = "开启按键视觉反馈 (关闭可纯黑零重绘)"
            setTextColor(Color.WHITE)
            isChecked = true
        }
        card.addView(feedbackCheck)

        val btnRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(12), 0, 0)
        }
        val btnConnect = Button(this).apply {
            text = "保存并连接"
            setOnClickListener {
                saveAndApplySettings()
                closeDrawer()
            }
        }
        val btnClose = Button(this).apply {
            text = "关闭"
            setOnClickListener { closeDrawer() }
        }
        val btnReset = Button(this).apply {
            text = "释放按键"
            setOnClickListener {
                NativeEngine.nativeResetKeys()
                touchPad.clearVisualState()
            }
        }
        btnRow.addView(btnConnect)
        btnRow.addView(btnClose)
        btnRow.addView(btnReset)
        card.addView(btnRow)

        overlay.addView(
            card,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            )
        )
        return overlay
    }

    private fun openDrawer() {
        drawerOpen = true
        NativeEngine.nativeResetKeys()
        touchPad.clearVisualState()
        settingsDrawer.visibility = View.VISIBLE
    }

    private fun closeDrawer() {
        drawerOpen = false
        settingsDrawer.visibility = View.GONE
        applyImmersiveFullscreen()
    }

    private fun syncCurrentFieldsToMemory(mode: String) {
        val rawHost = hostInput.text.toString().trim()
        val rawPort = portInput.text.toString().trim().toIntOrNull()
        if (mode == "udp") {
            if (rawHost.isNotEmpty()) udpHost = rawHost
            if (rawPort != null && rawPort in 1..65535) udpPort = rawPort
        } else {
            if (rawHost.isNotEmpty()) tcpHost = rawHost
            if (rawPort != null && rawPort in 1..65535) tcpPort = rawPort
        }
    }

    private fun populateDrawerFieldsForMode(mode: String) {
        updatingDrawerFields = true
        try {
            if (mode == "udp") {
                radioUdp.isChecked = true
                hostInput.setText(udpHost)
                portInput.setText(udpPort.toString())
            } else {
                radioTcp.isChecked = true
                hostInput.setText(tcpHost)
                portInput.setText(tcpPort.toString())
            }
        } finally {
            updatingDrawerFields = false
        }
    }

    private fun loadSettingsAndAutoConnect(intent: Intent?, usbLaunched: Boolean) {
        val savedMode = prefs.getString("mode", "tcp") ?: "tcp"
        val mode = if (savedMode == "udp") "udp" else "tcp"
        val legacyHost = prefs.getString("host", null)
        val legacyPort = if (prefs.contains("port")) prefs.getInt("port", 29290) else null

        tcpHost = prefs.getString(
            "tcp_host",
            if (savedMode == "tcp" && !legacyHost.isNullOrBlank()) legacyHost else "127.0.0.1"
        ) ?: "127.0.0.1"
        tcpPort = prefs.getInt(
            "tcp_port",
            if (savedMode == "tcp" && legacyPort != null) legacyPort else 29290
        )
        udpHost = prefs.getString(
            "udp_host",
            if (savedMode == "udp" && !legacyHost.isNullOrBlank()) legacyHost else "192.168.1.100"
        ) ?: "192.168.1.100"
        udpPort = prefs.getInt(
            "udp_port",
            if (savedMode == "udp" && legacyPort != null) legacyPort else 29291
        )

        val debounceMs = prefs.getFloat("debounce_ms", 0f)
        val feedback = prefs.getBoolean("feedback", true)

        manualMode = mode
        selectedDrawerMode = mode
        populateDrawerFieldsForMode(mode)
        debounceInput.setText(debounceMs.toString())
        feedbackCheck.isChecked = feedback
        touchPad.visualFeedbackEnabled = feedback
        NativeEngine.nativeSetDebounceUs((debounceMs * 1000f).toLong())

        if (usbLaunched || usbAoaManager.probeConnectedAccessories()) {
            return
        }
        if (handleAutoConnectIntent(intent)) {
            return
        }
        connectManualMode()
    }

    private fun handleAutoConnectIntent(intent: Intent?): Boolean {
        if (intent == null) return false
        if (intent.getBooleanExtra("auto_connect_usb", false)) {
            usbAoaManager.probeConnectedAccessories()
            return true
        }
        val tcpTarget = intent.getStringExtra("auto_connect_tcp")
        if (!tcpTarget.isNullOrBlank()) {
            val parts = tcpTarget.split(":")
            val host = parts[0]
            val port = parts.getOrNull(1)?.toIntOrNull() ?: 29290
            tcpHost = host
            tcpPort = port
            manualMode = "tcp"
            selectedDrawerMode = "tcp"
            populateDrawerFieldsForMode("tcp")
            if (!usbAoaActive) {
                ioExecutor.execute { NativeEngine.nativeConnectTcp(host, port) }
            }
            return true
        }
        val udpTarget = intent.getStringExtra("auto_connect_udp")
        if (!udpTarget.isNullOrBlank()) {
            val parts = udpTarget.split(":")
            val host = parts[0]
            val port = parts.getOrNull(1)?.toIntOrNull() ?: 29291
            udpHost = host
            udpPort = port
            manualMode = "udp"
            selectedDrawerMode = "udp"
            populateDrawerFieldsForMode("udp")
            if (!usbAoaActive) {
                ioExecutor.execute { NativeEngine.nativeConnectUdp(host, port) }
            }
            return true
        }
        return false
    }

    private fun saveAndApplySettings() {
        val mode = if (radioUdp.isChecked) "udp" else "tcp"
        manualMode = mode
        selectedDrawerMode = mode
        syncCurrentFieldsToMemory(mode)

        val debounceMs = (debounceInput.text.toString().trim().toFloatOrNull() ?: 0f).coerceIn(0f, 50f)
        val feedback = feedbackCheck.isChecked

        prefs.edit()
            .putString("mode", mode)
            .putString("tcp_host", tcpHost)
            .putInt("tcp_port", tcpPort)
            .putString("udp_host", udpHost)
            .putInt("udp_port", udpPort)
            .putFloat("debounce_ms", debounceMs)
            .putBoolean("feedback", feedback)
            .apply()

        touchPad.visualFeedbackEnabled = feedback
        NativeEngine.nativeSetDebounceUs((debounceMs * 1000f).toLong())
        if (!usbAoaActive) {
            connectManualMode()
        }
    }

    private fun connectManualMode() {
        val mode = manualMode
        val host = if (mode == "udp") udpHost else tcpHost
        val port = if (mode == "udp") udpPort else tcpPort
        ioExecutor.execute {
            if (!usbAoaActive) {
                connectWithCurrentSelectionSync(mode, host, port)
            }
        }
    }

    private fun connectManualModeSync() {
        val mode = manualMode
        val host = if (mode == "udp") udpHost else tcpHost
        val port = if (mode == "udp") udpPort else tcpPort
        if (!usbAoaActive) {
            connectWithCurrentSelectionSync(mode, host, port)
        }
    }

    private fun connectWithCurrentSelectionSync(mode: String, host: String, port: Int) {
        when (mode) {
            "udp" -> NativeEngine.nativeConnectUdp(host, port)
            else -> NativeEngine.nativeConnectTcp(host, port)
        }
    }

    private fun dp(v: Int): Int = (v * resources.displayMetrics.density).toInt()
}
