package com.osuvkb.client

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.util.AttributeSet
import android.view.InputDevice
import android.view.MotionEvent
import android.view.View

class TouchPadView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    var visualFeedbackEnabled: Boolean = true
        set(value) {
            field = value
            invalidate()
        }

    var onKeyStateChanged: ((mask: Int) -> Unit)? = null

    private var currentMask: Int = 0
    private val bgPaint = Paint().apply { color = Color.BLACK }
    private val k1BorderPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 4f
    }
    private val k2BorderPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 4f
    }
    private val k1FillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val k2FillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
        textAlign = Paint.Align.CENTER
        textSize = 64f
    }
    private val k1Rect = RectF()
    private val k2Rect = RectF()

    init {
        isClickable = true
        isFocusable = true
        isFocusableInTouchMode = true
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        val action = event.actionMasked
        if (action == MotionEvent.ACTION_DOWN) {
            // Bypass VSync touch batching for lowest possible input latency
            requestUnbufferedDispatch(InputDevice.SOURCE_TOUCHSCREEN)
        }

        when (action) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                val pointerId = event.getPointerId(0)
                dispatchToNative(action, pointerId, event.eventTime * 1_000_000L)
            }
            MotionEvent.ACTION_POINTER_DOWN, MotionEvent.ACTION_POINTER_UP -> {
                val idx = event.actionIndex
                val pointerId = event.getPointerId(idx)
                dispatchToNative(action, pointerId, event.eventTime * 1_000_000L)
            }
        }
        return true
    }

    private fun dispatchToNative(actionMasked: Int, pointerId: Int, eventTimeNs: Long) {
        val nextMask = NativeEngine.nativeOnTouch(actionMasked, pointerId, eventTimeNs)
        if (nextMask != currentMask) {
            currentMask = nextMask
            onKeyStateChanged?.invoke(nextMask)
            if (visualFeedbackEnabled) {
                invalidate()
            }
        }
    }

    fun clearVisualState() {
        if (currentMask != 0) {
            currentMask = 0
            invalidate()
        }
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawRect(0f, 0f, width.toFloat(), height.toFloat(), bgPaint)
        if (!visualFeedbackEnabled) return

        val cx = width * 0.5f
        val cy = height * 0.5f
        val box = 220f
        val gap = 48f

        k1Rect.set(cx - gap * 0.5f - box, cy - box * 0.5f, cx - gap * 0.5f, cy + box * 0.5f)
        k2Rect.set(cx + gap * 0.5f, cy - box * 0.5f, cx + gap * 0.5f + box, cy + box * 0.5f)

        val k1On = (currentMask and 1) != 0
        val k2On = (currentMask and 2) != 0

        k1FillPaint.color = if (k1On) Color.argb(90, 255, 94, 168) else Color.argb(18, 255, 255, 255)
        k2FillPaint.color = if (k2On) Color.argb(90, 76, 194, 255) else Color.argb(18, 255, 255, 255)
        k1BorderPaint.color = if (k1On) Color.rgb(255, 94, 168) else Color.argb(60, 255, 255, 255)
        k2BorderPaint.color = if (k2On) Color.rgb(76, 194, 255) else Color.argb(60, 255, 255, 255)

        canvas.drawRoundRect(k1Rect, 36f, 36f, k1FillPaint)
        canvas.drawRoundRect(k1Rect, 36f, 36f, k1BorderPaint)
        canvas.drawRoundRect(k2Rect, 36f, 36f, k2FillPaint)
        canvas.drawRoundRect(k2Rect, 36f, 36f, k2BorderPaint)

        val textY = cy - (textPaint.descent() + textPaint.ascent()) * 0.5f
        canvas.drawText("Z", k1Rect.centerX(), textY, textPaint)
        canvas.drawText("X", k2Rect.centerX(), textY, textPaint)
    }
}
