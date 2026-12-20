package com.depthvideo

import android.graphics.Canvas
import android.graphics.Color
import android.graphics.RectF

/** The slim bar under the library: what the thumb does, and short messages. Hidden while a video plays. */
class Toolbar : CanvasPanel() {
    private var message = ""
    private val clear = Runnable { message = ""; invalidate() }

    fun toast(s: String) {
        message = s
        handler.removeCallbacks(clear)
        handler.postDelayed(clear, 2500)
        invalidate()
    }

    override fun pointer(action: Int, x: Float, y: Float) = Unit

    override fun draw(c: Canvas) {
        fill.color = Color.argb(150, 20, 21, 25)
        c.drawRoundRect(RectF(0f, 0f, width.toFloat(), height.toFloat()), height / 2f, height / 2f, fill)
        text.color = Color.WHITE
        text.textSize = 56f
        val s = message.ifEmpty { "拇指：左右滑＝選擇　點一下＝播放　前推／後拉＝畫面遠近" }
        if (message.isEmpty()) text.color = Color.argb(170, 255, 255, 255)
        centerText(c, Ui.fit(s, text, width - 120f), width / 2f, height / 2f)
    }
}
