package com.depthvideo

import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Path
import android.graphics.PorterDuff
import android.graphics.RectF
import android.graphics.Typeface
import android.os.Handler
import android.os.Looper
import android.view.Surface

/** Video formats the player can show (must match xr_app.cpp). */
object VideoFormat {
    const val FLAT = 0          // plain 2D
    const val CONVERT = 1       // 2D -> 3D (depth model, Meta-style stereo)
    const val SBS = 2           // side-by-side 3D
    const val TB = 3            // top-bottom 3D
    const val VR180 = 4         // 180° equirect, side-by-side stereo
    const val PANO360 = 5       // 360° equirect, mono
    const val PANO360_TB = 6    // 360° equirect, top-bottom stereo
    const val PANO360_SBS = 7   // 360° equirect, side-by-side stereo
    const val VR180_TB = 8      // 180° equirect, top-bottom stereo

    val names = mapOf(
        FLAT to "2D", CONVERT to "2D→3D", SBS to "3D 左右", TB to "3D 上下", VR180 to "VR180",
        VR180_TB to "VR180 上下", PANO360 to "360°", PANO360_TB to "360° 上下", PANO360_SBS to "360° 左右",
    )

    fun isImmersive(f: Int) = f >= VR180

    /** Best guess from the page title / URL (Many VR sites put the format in the name). */
    fun guess(text: String, fallback: Int): Int {
        val t = text.lowercase()
        return when {
            Regex("vr ?180|180 ?vr|180°|_180_|180x180").containsMatchIn(t) ->
                if (Regex("\\b(tb|ou|over.?under|top.?bottom)\\b").containsMatchIn(t)) VR180_TB else VR180
            Regex("360 ?(3d|stereo)|3d ?360|360.*\\b(tb|ou|over.?under)\\b").containsMatchIn(t) -> PANO360_TB
            Regex("\\b360\\b|360°|360 ?video|360vr").containsMatchIn(t) -> PANO360
            Regex("\\b(sbs|side.?by.?side|3d ?lr|half.?sbs|hsbs)\\b").containsMatchIn(t) -> SBS
            Regex("\\b(tb|htb|top.?bottom|over.?under)\\b.*3d|3d.*\\b(tb|htb|top.?bottom|over.?under)\\b").containsMatchIn(t) -> TB
            else -> fallback
        }
    }
}

/** A canvas-drawn floating panel whose Surface the native renderer shows in space. */
abstract class CanvasPanel {
    private var surface: Surface? = null
    protected var width = 0
    protected var height = 0
    protected val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    protected val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = 6f
        strokeCap = Paint.Cap.ROUND
        strokeJoin = Paint.Join.ROUND
    }
    protected val text = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Typeface.create(Typeface.DEFAULT, Typeface.BOLD)
        textAlign = Paint.Align.CENTER
        textSize = 40f
    }
    protected val handler = Handler(Looper.getMainLooper())

    fun attachSurface(surface: Surface, width: Int, height: Int) {
        this.surface = surface
        this.width = width
        this.height = height
        invalidate()
    }

    fun invalidate() {
        val s = surface ?: return
        val c = try { s.lockHardwareCanvas() } catch (e: Exception) { return }
        try {
            c.drawColor(Color.TRANSPARENT, PorterDuff.Mode.CLEAR)
            draw(c)
        } finally {
            s.unlockCanvasAndPost(c)
        }
    }

    protected abstract fun draw(c: Canvas)

    /** action: 0 down, 1 move, 2 up, 3 hover, 4 leave. Coordinates in panel pixels. */
    abstract fun pointer(action: Int, x: Float, y: Float)

    protected fun centerText(c: Canvas, s: String, x: Float, y: Float) =
        c.drawText(s, x, y - (text.descent() + text.ascent()) / 2f, text)

    protected fun pill(c: Canvas, r: RectF, alpha: Int, color: Int = Color.WHITE) {
        fill.color = Color.argb(alpha, Color.red(color), Color.green(color), Color.blue(color))
        c.drawRoundRect(r, r.height() / 2, r.height() / 2, fill)
    }
}

/**
 * Shared look (docs/DESIGN.md §3): one set of fills, sizes and states for every canvas panel.
 * Sizes are in panel pixels at about 50 px per degree (player bar, adjust panel at 1.35 m).
 */
object Ui {
    const val BODY = 38f        // 0.75°
    const val CAPTION = 30f     // 0.6°, the smallest text anywhere
    const val TITLE = 54f       // 1.1°
    const val HIT = 120f        // 2.4°: minimum hit size, even when the visible control is smaller
    const val REST = 40
    const val HOVER = 86
    const val PRESS = 130
    const val SELECTED = 200
    val DANGER = Color.rgb(255, 69, 58)

    fun fillAlpha(hover: Boolean, pressed: Boolean, selected: Boolean) = when {
        pressed -> PRESS
        selected -> SELECTED
        hover -> HOVER
        else -> REST
    }

    /** Adjust: two slider tracks with their knobs (the tune icon). */
    fun tuneIcon(c: Canvas, p: Paint, cx: Float, cy: Float, k: Float, color: Int = Color.WHITE) {
        p.color = color
        val w = 30f * k; val t = 4.5f * k; val r = 8.5f * k; val dy = 11f * k
        c.drawRoundRect(RectF(cx - w, cy - dy - t / 2, cx + w, cy - dy + t / 2), t / 2, t / 2, p)
        c.drawRoundRect(RectF(cx - w, cy + dy - t / 2, cx + w, cy + dy + t / 2), t / 2, t / 2, p)
        c.drawCircle(cx + w * 0.45f, cy - dy, r, p)
        c.drawCircle(cx - w * 0.45f, cy + dy, r, p)
    }

    /** Skip 5 s: a double chevron (not a reload arrow) beside the 5. */
    fun skipIcon(c: Canvas, p: Paint, text: Paint, cx: Float, cy: Float, back: Boolean) {
        p.color = Color.WHITE
        val s = if (back) -1f else 1f
        val x0 = cx + s * 14f
        for (i in 0..1) {
            val tip = x0 + s * (i * 14f + 14f)
            val path = android.graphics.Path()
            path.moveTo(tip, cy); path.lineTo(tip - s * 15f, cy - 13f); path.lineTo(tip - s * 15f, cy + 13f); path.close()
            c.drawPath(path, p)
        }
        text.textAlign = Paint.Align.CENTER
        c.drawText("5", cx - s * 16f, cy - (text.descent() + text.ascent()) / 2f, text)
    }

    /** Fits [s] into [w] pixels with the paint's current size, cutting with … rather than overlapping. */
    fun fit(s: String, paint: Paint, w: Float): String =
        android.text.TextUtils.ellipsize(s, android.text.TextPaint(paint), w, android.text.TextUtils.TruncateAt.END).toString()
}

/**
 * Player controls under the video in cinema mode (and under a desktop stream), two rows so nothing crowds:
 *   ⟲5  ▶/❚❚  5⟳   1:23:45 ━━━━━━━━━━━━━━○───────────── 2:01:10
 *   [ 2D→3D ]  [ 調整 ]                                     [ 退出 ]
 * Hit areas cover the whole row height (≥ 2.4°) even though the pills are drawn smaller.
 */
class PlayerBar(private val app: Player) : CanvasPanel() {

    private class Button(val id: String, val rect: RectF, val hit: RectF)

    private var buttons = listOf<Button>()
    private var hover: String? = null
    private var pressed: String? = null
    private var progressRect = RectF()
    private var progressHit = RectF()
    private var toast = ""
    private val clearToast = Runnable { toast = ""; invalidate() }
    private var timeLeftX = 0f
    private var timeRightX = 0f
    private var statsRect = RectF()

    fun showToast(s: String) {
        toast = s
        handler.removeCallbacks(clearToast)
        handler.postDelayed(clearToast, 1200)
        app.wakePlayer()
        invalidate()
    }

    // A ray resting on a button counts only while it keeps reporting: the "leave" event is lost when the hand
    // drops or tracking stops, and a stale hover kept the bar up for good.
    private var lastPointerAt = 0L
    val interacting get() = pressed != null && android.os.SystemClock.uptimeMillis() - lastPointerAt < 10_000 ||
        hover != null && android.os.SystemClock.uptimeMillis() - lastPointerAt < 1_500

    private fun layout() {
        val rowH = height / 2f
        val pillH = 100f
        val gap = 20f
        fun row(i: Int) = rowH * i + rowH / 2f
        fun btn(id: String, x0: Float, x1: Float, rowI: Int): Button {
            val cy = row(rowI)
            return Button(id, RectF(x0, cy - pillH / 2, x1, cy + pillH / 2),
                RectF(x0 - gap / 2, rowH * rowI, x1 + gap / 2, rowH * (rowI + 1)))
        }
        text.textSize = Ui.BODY
        val labelW = { t: String -> maxOf(text.measureText(t) + 72f, Ui.HIT) }
        val list = ArrayList<Button>()
        // Row 1: transport + progress (video), or the stream statistics.
        var x = 28f
        val right = width - 28f
        if (!app.streaming) {
            for (id in listOf("back5", "play", "fwd5")) { list += btn(id, x, x + 128f, 0); x += 128f + gap }
            text.textSize = Ui.CAPTION + 2
            val timeW = text.measureText("88:88:88") + 32f
            timeLeftX = x + timeW / 2
            timeRightX = right - timeW / 2
            val cy = row(0)
            progressRect = RectF(x + timeW + gap, cy - 8f, right - timeW - gap, cy + 8f)
            progressHit = RectF(progressRect.left - 16f, 0f, progressRect.right + 16f, rowH)
            statsRect = RectF()
        } else {
            progressRect = RectF(); progressHit = RectF()
            statsRect = RectF(x, 0f, right, rowH)
        }
        // Row 2: format and adjust on the left, exit on the right.
        text.textSize = Ui.BODY
        val formatW = maxOf(VideoFormat.names.values.maxOf { text.measureText(tr(it)) } + 72f, Ui.HIT)
        var x2 = 28f
        list += btn("format", x2, x2 + formatW, 1); x2 += formatW + gap
        val adjW = Ui.HIT  // icon button
        list += btn("adjust", x2, x2 + adjW, 1); x2 += adjW + gap
        if (!VideoFormat.isImmersive(app.videoFormat)) { val rW = labelW(tr("旋轉")); list += btn("rotate", x2, x2 + rW, 1); x2 += rW + gap }
        val exitW = labelW(tr("影片庫"))
        list += btn("exit", right - exitW, right, 1)
        // 浮動 / 固定: the player (and its adjustments) at the hand, or under the screen. VR is always at the hand.
        if (!app.vrPlayer && !app.streaming) {
            val fW = labelW(tr("浮動")) + 70f
            list += btn("float", right - exitW - gap - fW, right - exitW - gap, 1)
        }
        buttons = list
    }

    override fun pointer(action: Int, x: Float, y: Float) {
        if (buttons.isEmpty()) layout()
        val hit = if (action == 4) null else buttons.firstOrNull { it.hit.contains(x, y) }?.id
            ?: if (progressHit.width() > 0 && progressHit.contains(x, y)) "progress" else null
        when (action) {
            0 -> {
                pressed = hit
                if (hit == "progress") seekTo(x)
            }
            1 -> if (pressed == "progress") seekTo(x)
            2 -> {
                if (pressed == hit && hit != null && hit != "progress") activate(hit)
                pressed = null
            }
        }
        lastPointerAt = android.os.SystemClock.uptimeMillis()
        if (action != 3 || hit != hover) app.wakePlayer()  // a still hover doesn't keep waking it
        if (hit != hover || action == 0 || action == 2 || pressed == "progress") {
            hover = hit
            invalidate()
        }
    }

    private fun seekTo(x: Float) {
        val f = ((x - progressRect.left) / progressRect.width()).coerceIn(0f, 1f)
        app.mediaCommand("seekTo", f.toDouble())
    }

    private fun activate(id: String) {
        when (id) {
            "back5" -> { app.mediaCommand("seek", -5.0); showToast(tr("−%d 秒").format(5)) }
            "fwd5" -> { app.mediaCommand("seek", 5.0); showToast(tr("+%d 秒").format(5)) }
            "play" -> app.mediaCommand("toggle", 0.0)
            "format", "adjust" -> app.toggleAdjust()
            "rotate" -> app.rotateVideo()
            "float" -> app.toggleAdjustFloating()
            "exit" -> app.exitTheater()
        }
    }

    private fun fmt(s: Double): String {
        val t = s.toInt().coerceAtLeast(0)
        return if (t >= 3600) "%d:%02d:%02d".format(t / 3600, t / 60 % 60, t % 60) else "%d:%02d".format(t / 60, t % 60)
    }

    override fun draw(c: Canvas) {
        layout()
        val pb = app.playback
        for (b in buttons) {
            val isHover = hover == b.id
            val selected = b.id == "adjust" && app.adjustMode != 0
            val danger = b.id == "exit" && isHover
            pill(c, b.rect, if (danger) 205 else Ui.fillAlpha(isHover, pressed == b.id, selected),
                if (danger) Ui.DANGER else Color.WHITE)
            if (isHover) {  // hover: a little larger, brighter rim
                stroke.color = Color.argb(120, 255, 255, 255); stroke.strokeWidth = 3f
                c.drawRoundRect(RectF(b.rect.left - 4, b.rect.top - 4, b.rect.right + 4, b.rect.bottom + 4),
                    b.rect.height() / 2 + 4, b.rect.height() / 2 + 4, stroke)
                stroke.strokeWidth = 6f
            }
            stroke.color = Color.WHITE
            text.color = if (selected) Color.rgb(20, 22, 26) else Color.WHITE
            text.textSize = Ui.BODY
            val cx = b.rect.centerX(); val cy = b.rect.centerY()
            when (b.id) {
                "play" -> if (pb.paused) {
                    val p = Path(); p.moveTo(cx - 14f, cy - 24f); p.lineTo(cx + 22f, cy); p.lineTo(cx - 14f, cy + 24f); p.close()
                    fill.color = Color.WHITE; c.drawPath(p, fill)
                } else {
                    fill.color = Color.WHITE
                    c.drawRoundRect(RectF(cx - 17f, cy - 22f, cx - 5f, cy + 22f), 3f, 3f, fill)
                    c.drawRoundRect(RectF(cx + 5f, cy - 22f, cx + 17f, cy + 22f), 3f, 3f, fill)
                }
                "back5" -> Ui.skipIcon(c, fill, text, cx, cy, back = true)
                "fwd5" -> Ui.skipIcon(c, fill, text, cx, cy, back = false)
                "format" -> centerText(c, tr(VideoFormat.names[app.videoFormat] ?: "2D"), cx, cy)
                "adjust" -> Ui.tuneIcon(c, fill, cx, cy, 1f, text.color)  // dark on the selected (white) pill
                "rotate" -> centerText(c, tr("旋轉"), cx, cy)
                "float" -> {
                    // Label plus a small switch.
                    val on = app.store.adjustFloating
                    text.textAlign = Paint.Align.LEFT
                    c.drawText(tr("浮動"), b.rect.left + 30f, cy - (text.descent() + text.ascent()) / 2f, text)
                    text.textAlign = Paint.Align.CENTER
                    val sw = RectF(b.rect.right - 96f, cy - 20f, b.rect.right - 26f, cy + 20f)
                    fill.color = if (on) Color.rgb(64, 132, 255) else Color.argb(90, 255, 255, 255)
                    c.drawRoundRect(sw, 20f, 20f, fill)
                    fill.color = Color.WHITE
                    c.drawCircle(if (on) sw.right - 20f else sw.left + 20f, cy, 15f, fill)
                }
                "exit" -> centerText(c, tr("影片庫"), cx, cy)
            }
        }
        val cy = height / 4f
        text.textSize = Ui.CAPTION + 2
        text.color = Color.argb(225, 255, 255, 255)
        if (progressRect.width() > 0) {
            centerText(c, fmt(pb.t), timeLeftX, cy)
            centerText(c, fmt(pb.d), timeRightX, cy)
            fill.color = Color.argb(70, 255, 255, 255)
            c.drawRoundRect(progressRect, 8f, 8f, fill)
            val f = if (pb.d > 0) (pb.t / pb.d).toFloat().coerceIn(0f, 1f) else 0f
            fill.color = Color.WHITE
            c.drawRoundRect(RectF(progressRect.left, progressRect.top, progressRect.left + progressRect.width() * f,
                progressRect.bottom), 8f, 8f, fill)
            c.drawCircle(progressRect.left + progressRect.width() * f, cy,
                if (hover == "progress" || pressed == "progress") 22f else 14f, fill)
        } else if (statsRect.width() > 0) {
            text.textSize = Ui.BODY
            centerText(c, Ui.fit(app.streamStatsLine(), text, statsRect.width()), statsRect.centerX(), cy)
        }
        if (toast.isNotEmpty()) {
            text.textSize = Ui.TITLE
            val tw = text.measureText(toast) + 96f
            val r = RectF(width / 2f - tw / 2, 14f, width / 2f + tw / 2, height / 2f - 14f)
            pill(c, r, 238, Color.rgb(30, 32, 38))
            text.color = Color.WHITE
            centerText(c, toast, r.centerX(), r.centerY())
        }
    }
}

/**
 * Expandable adjustment panel: format choice + the controls that matter for that format. Docked under the
 * player bar, or floating just beyond the fingertip (switchable).
 */
class AdjustPanel(private val app: Player) : CanvasPanel() {

    private class Slider(val id: String, val label: String, val min: Float, val max: Float, val step: Float,
                         val def: Float, val fmt: (Float) -> String, val ends: Pair<String, String>) {
        val track = RectF(); val minus = RectF(); val plus = RectF()
        var left = 0f; var right = 0f  // its column
    }

    private val stereo = listOf(
        Slider("strength", "立體強度", 0f, 4f, 0.05f, 0.7f, { "${(it * 100).toInt()}%" }, "平" to "強"),
        Slider("conv", "螢幕平面", 0f, 1f, 0.05f, 1.0f, { "%.2f".format(it) }, "凸出" to "退後"),
        Slider("smooth", "深度平滑", 0f, 4f, 0.25f, 4.0f, { "%.2f".format(it) }, "細節" to "柔和"),
        Slider("curve", "近景曲線", 0.5f, 2.5f, 0.1f, 1.5f, { "%.1f".format(it) }, "近景誇張" to "近景收斂"),
        Slider("edge", "邊緣過渡", 0.02f, 0.2f, 0.01f, 0.02f, { "${(it * 100).toInt()}%" }, "窄" to "寬"),
    )
    private val size = Slider("size", "畫面大小", 0.5f, 2.0f, 0.05f, 1f, { "${(it * 100).toInt()}%" }, "小" to "大")
    private val distance = Slider("distance", "距離", 0.6f, 5f, 0.1f, 1.35f, { "%.1f m".format(it) }, "近" to "遠")
    private val shift = Slider("shift", "視差偏移", -0.04f, 0.04f, 0.0025f, 0f, { "%+.1f%%".format(it * 100) }, "凸出" to "退後")
    private val zoom = Slider("zoom", "視野縮放", 0.5f, 2f, 0.05f, 1f, { "${(it * 100).toInt()}%" }, "廣" to "近")
    private val yaw = Slider("yaw", "水平旋轉", -180f, 180f, 5f, 0f, { "%d°".format(it.toInt()) }, "左" to "右")
    private val pitch = Slider("pitch", "上下傾斜", -60f, 60f, 5f, 0f, { "%d°".format(it.toInt()) }, "下" to "上")

    private fun controls(): Pair<List<Slider>, List<String>> = when (app.videoFormat) {
        VideoFormat.FLAT -> listOf(size, distance) to listOf("rotate")
        VideoFormat.CONVERT -> stereo to listOf("rotate")
        VideoFormat.SBS, VideoFormat.TB -> listOf(shift, size, distance) to listOf("swap", "rotate")
        else -> listOf(zoom, yaw, pitch) to listOf("swap", "resetView")
    }

    private val formats = listOf(
        VideoFormat.FLAT, VideoFormat.CONVERT, VideoFormat.SBS, VideoFormat.TB,
        VideoFormat.VR180, VideoFormat.VR180_TB, VideoFormat.PANO360, VideoFormat.PANO360_TB,
    )
    private val formatRects = HashMap<Int, RectF>()
    private val buttons = LinkedHashMap<String, RectF>()
    private var sliders = listOf<Slider>()
    private var hover: String? = null
    private var dragging: Slider? = null

    private fun value(s: Slider): Float = app.adjustValue(s.id)

    /**
     * Two layouts on one surface (xr_app.cpp kAdjNarrowPxW / kAdjWidePxH): docked under the player bar it is as wide
     * as the bar, sliders in two columns; floating at the hand (and in VR) one column, as before.
     */
    var wide = false
        set(v) { if (field != v) { field = v; formatRects.clear(); invalidate() } }
    private val lw get() = if (wide) width.toFloat() else 1536f
    private val lh get() = if (wide) 860f else height.toFloat()

    private fun layout() {
        formatRects.clear(); buttons.clear()
        val pad = 40f
        val video = !app.streaming
        text.textSize = 38f
        var x = pad
        // Floating at the hand it carries its own playback row; docked, the player bar right above has it.
        if (video && !wide) {
            for (id in listOf("back5", "play", "fwd5")) { buttons[id] = RectF(x, 28f, x + 130f, 118f); x += 146f }
        }
        var rx = lw - pad
        buttons["close"] = RectF(rx - 90f, 28f, rx, 118f); rx -= 106f
        val resetW = text.measureText(tr("恢復預設")) + 60f
        buttons["reset"] = RectF(rx - resetW, 28f, rx, 118f)
        // Formats: one row of eight when wide, two rows of four in a column.
        val cols = if (wide) 8 else 4
        val fw = (lw - 2 * pad - (cols - 1) * 16f) / cols
        formats.forEachIndexed { i, f ->
            val fx = pad + (i % cols) * (fw + 16f)
            val fy = 150f + (i / cols) * 104f
            formatRects[f] = RectF(fx, fy, fx + fw, fy + 88f)
        }
        val (list, toggles) = controls()
        sliders = list
        val top = if (wide) 330f else 400f
        val sliderCols = if (wide) 2 else 1
        val gap = 80f
        val cw = (lw - 2 * pad - (sliderCols - 1) * gap) / sliderCols
        list.forEachIndexed { i, sl ->
            val col = i % sliderCols
            val y = top + (i / sliderCols) * 128f
            sl.left = pad + col * (cw + gap); sl.right = sl.left + cw
            sl.minus.set(sl.left + 220f, y - 40f, sl.left + 300f, y + 40f)
            sl.plus.set(sl.right - 210f, y - 40f, sl.right - 130f, y + 40f)
            sl.track.set(sl.minus.right + 40f, y - 8f, sl.plus.left - 40f, y + 8f)
        }
        val y = top + ((list.size + sliderCols - 1) / sliderCols) * 128f
        var tx = pad
        for (t in toggles) {
            val label = tr(when (t) { "swap" -> "對調左右眼"; "rotate" -> "旋轉 90°"; else -> "重設視角" })
            val w = text.measureText(label) + 70f
            buttons[t] = RectF(tx, y - 44f, tx + w, y + 44f)
            tx += w + 16f
        }
    }

    override fun pointer(action: Int, x: Float, y: Float) {
        app.wakePlayer()
        if (formatRects.isEmpty()) layout()
        var hit: String? = null
        if (action != 4) {
            hit = buttons.entries.firstOrNull { it.value.contains(x, y) && (it.key !in listOf("back5", "play", "fwd5") || !app.streaming) }?.key
                ?: formatRects.entries.firstOrNull { it.value.contains(x, y) }?.let { "f${it.key}" }
                ?: sliders.firstNotNullOfOrNull { s ->
                    when {
                        s.minus.contains(x, y) -> "-${s.id}"
                        s.plus.contains(x, y) -> "+${s.id}"
                        y in s.track.top - 50..s.track.bottom + 50 && x in s.track.left - 20..s.track.right + 20 -> "t${s.id}"
                        else -> null
                    }
                }
        }
        when (action) {
            0 -> if (hit?.startsWith("t") == true) {
                dragging = sliders.first { it.id == hit.substring(1) }
                drag(x)
            } else if (hit != null) activate(hit)
            1 -> if (dragging != null) drag(x)
            2 -> dragging = null
        }
        if (hit != hover || action != 1 || dragging != null) {
            hover = hit
            invalidate()
        }
    }

    private fun drag(x: Float) {
        val s = dragging ?: return
        val f = ((x - s.track.left) / s.track.width()).coerceIn(0f, 1f)
        set(s, s.min + f * (s.max - s.min))
    }

    private fun set(s: Slider, v: Float) {
        val q = (Math.round(v / s.step) * s.step).coerceIn(s.min, s.max)
        app.setAdjustValue(s.id, q)
        invalidate()
    }

    private fun activate(id: String) {
        when {
            id == "close" -> app.hideAdjust()
            id == "floating" -> app.toggleAdjustFloating()
            id == "reset" -> { for (s in sliders) app.setAdjustValue(s.id, s.def); invalidate() }
            id == "play" -> app.mediaCommand("toggle", 0.0)
            id == "back5" -> app.mediaCommand("seek", -5.0)
            id == "fwd5" -> app.mediaCommand("seek", 5.0)
            id == "swap" -> app.setAdjustValue("swap", if (app.adjustValue("swap") > 0.5f) 0f else 1f)
            id == "rotate" -> app.rotateVideo()
            id == "resetView" -> { for (s in listOf(zoom, yaw, pitch)) app.setAdjustValue(s.id, s.def) }
            id.startsWith("f") -> app.chooseVideoFormat(id.substring(1).toInt())
            id.startsWith("-") -> sliders.first { it.id == id.substring(1) }.let { set(it, value(it) - it.step) }
            id.startsWith("+") -> sliders.first { it.id == id.substring(1) }.let { set(it, value(it) + it.step) }
        }
        invalidate()
    }

    override fun draw(c: Canvas) {
        layout()
        fill.color = Color.argb(150, 20, 22, 26)
        c.drawRoundRect(RectF(0f, 0f, lw, lh), 48f, 48f, fill)
        text.color = Color.WHITE
        for ((id, r) in buttons) {
            if (app.streaming && id in listOf("back5", "play", "fwd5")) continue
            val on = (id == "swap" && app.adjustValue("swap") > 0.5f) || (id == "floating" && app.store.adjustFloating)
            pill(c, r, if (on) 235 else if (hover == id) 90 else 40, if (on) Color.rgb(64, 132, 255) else Color.WHITE)
            text.textSize = 38f
            val label = when (id) {
                "close" -> "✕"
                "reset" -> tr("恢復預設")
                "floating" -> tr(if (app.store.adjustFloating) "浮動在手前" else "固定在底部")
                "play" -> if (app.playback.paused) "▶" else "❚❚"
                "back5" -> "−5"
                "fwd5" -> "+5"
                "swap" -> tr("對調左右眼")
                "resetView" -> tr("重設視角")
                "rotate" -> tr("旋轉 90°")
                else -> ""
            }
            centerText(c, label, r.centerX(), r.centerY())
        }
        for ((f, r) in formatRects) {
            val on = app.videoFormat == f
            pill(c, r, if (on) 235 else if (hover == "f$f") 80 else 36, if (on) Color.rgb(64, 132, 255) else Color.WHITE)
            text.textSize = 36f
            centerText(c, Ui.fit(tr(VideoFormat.names[f] ?: ""), text, r.width() - 24f), r.centerX(), r.centerY())
        }
        for (s in sliders) {
            val v = value(s)
            text.textSize = 36f
            text.color = Color.WHITE
            val cy = s.track.centerY() - (text.descent() + text.ascent()) / 2f
            text.textAlign = Paint.Align.LEFT
            c.drawText(tr(s.label), s.left, cy, text)
            text.textAlign = Paint.Align.RIGHT
            c.drawText(s.fmt(v), s.right, cy, text)
            text.textAlign = Paint.Align.CENTER
            pill(c, s.minus, if (hover == "-${s.id}") 90 else 40); centerText(c, "−", s.minus.centerX(), s.minus.centerY())
            pill(c, s.plus, if (hover == "+${s.id}") 90 else 40); centerText(c, "+", s.plus.centerX(), s.plus.centerY())
            fill.color = Color.argb(60, 255, 255, 255)
            c.drawRoundRect(s.track, 8f, 8f, fill)
            val f = ((v - s.min) / (s.max - s.min)).coerceIn(0f, 1f)
            val kx = s.track.left + s.track.width() * f
            fill.color = Color.WHITE
            c.drawRoundRect(RectF(s.track.left, s.track.top, kx, s.track.bottom), 8f, 8f, fill)
            c.drawCircle(kx, s.track.centerY(), if (dragging == s || hover == "t${s.id}") 30f else 24f, fill)
            text.textSize = 26f
            text.color = Color.argb(150, 255, 255, 255)
            text.textAlign = Paint.Align.LEFT
            c.drawText(tr(s.ends.first), s.track.left, s.track.bottom + 44f, text)
            text.textAlign = Paint.Align.RIGHT
            c.drawText(tr(s.ends.second), s.track.right, s.track.bottom + 44f, text)
            text.textAlign = Paint.Align.CENTER
        }
        if (VideoFormat.isImmersive(app.videoFormat)) {
            text.textSize = 28f
            text.color = Color.argb(170, 255, 255, 255)
            centerText(c, tr("雙手捏住：拉開＝放大、旋轉＝轉動畫面"), lw / 2f, lh - 36f)
        }
    }
}

/** Performance overlay (docs/DESIGN.md §8.1): frame timings per stage, refreshed once a second. */
class PerfOverlay(private val app: Player) : CanvasPanel() {
    private var stats = org.json.JSONObject()
    private var depthRate = 0f
    private var lastDepthCount = 0
    private var lastUpdate = 0L

    fun update(json: String) {
        stats = try { org.json.JSONObject(json) } catch (e: Exception) { return }
        val now = android.os.SystemClock.uptimeMillis()
        val d = app.depthEngine
        if (d != null && lastUpdate > 0) depthRate = (d.perfCount - lastDepthCount) * 1000f / (now - lastUpdate)
        lastDepthCount = d?.perfCount ?: 0
        lastUpdate = now
        invalidate()
    }

    override fun pointer(action: Int, x: Float, y: Float) = Unit

    override fun draw(c: Canvas) {
        fill.color = Color.argb(150, 16, 18, 22)
        c.drawRoundRect(RectF(0f, 0f, width.toFloat(), height.toFloat()), 40f, 40f, fill)
        val gpu = stats.optJSONArray("gpu")
        val g = FloatArray(5) { (gpu?.optDouble(it, 0.0) ?: 0.0).toFloat() }
        val gpuTotal = g.sum()
        val hz = stats.optDouble("hz", 0.0)
        val budget = if (hz > 0) 1000.0 / hz else 11.1
        val cpu = stats.optDouble("cpuLogic", 0.0) + stats.optDouble("cpuRender", 0.0)
        val drops = stats.optInt("drops")
        val timers = stats.optBoolean("timers")
        val lines = ArrayList<Pair<String, Int>>()
        val ok = Color.rgb(120, 220, 140)
        val warn = Color.rgb(255, 200, 90)
        val bad = Color.rgb(255, 110, 100)
        val gpuColor = if (!timers) Color.WHITE else if (gpuTotal < budget * 0.8) ok else if (gpuTotal < budget) warn else bad
        lines += (if (timers) "GPU %.1f ms".format(gpuTotal) else "GPU —") + "  ·  CPU %.1f ms  ·  %.0f Hz  ·  drops %d"
            .format(cpu, hz, drops) to (if (drops > 0) bad else gpuColor)
        if (timers) lines += "surface %.1f · env %.1f · window %.1f · ui %.1f · hands %.1f"
            .format(g[0], g[1], g[2], g[3], g[4]) to Color.argb(220, 255, 255, 255)
        val fov = arrayOf("off", "low", "mid", "high").getOrElse(stats.optInt("fov", -1)) { "—" }
        lines += "layer %s  ·  foveation %s  ·  scale %d%%".format(
            if (stats.optBoolean("layer")) "on" else "off", fov, (stats.optDouble("scale", 1.0) * 100).toInt()) to
            Color.argb(200, 255, 255, 255)
        val d = app.depthEngine
        val depthLine = if (d != null && android.os.SystemClock.uptimeMillis() - d.lastRunAt < 2000)
            "depth %d ms (%.0f/s)".format(d.lastMs, depthRate) else "depth idle"
        val streamLine = if (app.streaming) "" else ""
        lines += depthLine + streamLine to Color.argb(200, 255, 255, 255)
        text.textAlign = Paint.Align.LEFT
        var y = 72f
        for ((i, l) in lines.withIndex()) {
            text.textSize = if (i == 0) 44f else 34f
            text.color = l.second
            val s = android.text.TextUtils.ellipsize(l.first, android.text.TextPaint(text), width - 80f,
                android.text.TextUtils.TruncateAt.END).toString()
            c.drawText(s, 40f, y, text)
            y += if (i == 0) 72f else 60f
        }
        text.textAlign = Paint.Align.CENTER
    }
}

/**
 * The ⋯ window menu beside the grab bar (Quest-app style): window / Focus / Theater, then what the current mode
 * offers (curve and passthrough dimming in Focus, lamps in Theater, picture brightness), then the video shortcuts.
 * The list grows upward from the bottom of the surface, so it sits just above the ⋯ button.
 */
class CinemaMenu(private val app: Player) : CanvasPanel() {
    private data class Row(val id: String, val label: String, val kind: Int)  // 0 action, 1 mode, 2 stepper, 4 divider, 5 slider
    private var hover: String? = null
    private var pressed: String? = null
    private var dragging = false
    private val rects = LinkedHashMap<String, RectF>()
    private val rowH = 112f

    // Environment brightness: the passthrough around a Focus screen (or a cinema video), the lamps in the Theater.
    private val lampMode = false
    private fun envLevel() = if (lampMode) app.store.lampLevel else 1f - app.store.passDim
    private fun setEnv(v: Float) = if (lampMode) app.setLamp(v) else app.setPassDim(1f - v)

    private fun rows(): List<Row> {
        val s = app.store
        val video = app.theater
        val list = mutableListOf(Row("curve", tr(if (s.cinemaCurve) "平面畫面" else "曲面畫面"), 0), Row("env", tr("環境亮度"), 5))
        if (video) {
            list += Row("rotate", tr("旋轉 90°"), 0)
            list += Row("adjust", tr("調整畫面"), 0)
            list += Row("div", "", 4)
            list += Row("library", tr("回到影片庫"), 0)
        } else {
            list += Row("div", "", 4)
            list += Row("settings", tr("設定"), 0)
        }
        return list
    }

    private fun layout(): List<Row> {
        val list = rows()
        rects.clear()
        val total = list.sumOf { (if (it.kind == 4) 24.0 else rowH.toDouble()) } + 32
        var y = height - total.toFloat() + 16f
        for (r in list) {
            val h = if (r.kind == 4) 24f else rowH
            rects[r.id] = RectF(16f, y, width - 16f, y + h)
            if (r.kind == 2) {
                rects["${r.id}-"] = RectF(width - 330f, y + 12f, width - 222f, y + h - 12f)
                rects["${r.id}+"] = RectF(width - 124f, y + 12f, width - 16f, y + h - 12f)
            }
            if (r.kind == 5) rects["${r.id}Track"] = RectF(width - 440f, y + 16f, width - 40f, y + h - 16f)
            y += h
        }
        return list
    }

    override fun pointer(action: Int, x: Float, y: Float) {
        val list = layout()
        val passive = list.filter { it.kind == 2 || it.kind == 5 }.map { it.id }.toSet() + "div"
        val track = rects["envTrack"]
        // Slider: press on the track (or its row) and drag.
        if (action == 0 && track != null && rects["env"]?.contains(x, y) == true) dragging = true
        if (dragging && track != null && (action == 0 || action == 1 || action == 2)) {
            setEnv(((x - track.left - 20f) / (track.width() - 40f)).coerceIn(0f, 1f))
            if (action == 2) dragging = false
            invalidate()
            return
        }
        if (action == 2 || action == 4) dragging = false
        val hit = if (action == 4) null else rects.entries
            .filter { it.key !in passive && !it.key.endsWith("Track") }
            .firstOrNull { it.value.contains(x, y) }?.key
        when (action) {
            0 -> pressed = hit
            2 -> { if (hit != null && hit == pressed) activate(hit); pressed = null }
        }
        if (hit != hover || action == 0 || action == 2) { hover = hit; invalidate() }
    }

    private fun activate(id: String) {
        val s = app.store
        when (id) {
            "curve" -> app.setCurve(!s.cinemaCurve)
            "library" -> { app.setCinemaMenu(false); app.exitTheater() }
            "settings" -> { app.setCinemaMenu(false); app.library.showSettings(true) }
            "rotate" -> app.rotateVideo()
            "adjust" -> { app.setCinemaMenu(false); app.toggleAdjust() }
        }
        invalidate()
    }

    private fun icon(c: Canvas, id: String, cx: Float, cy: Float) {
        val p = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE; style = Paint.Style.STROKE; strokeWidth = 5f }
        when (id) {
            "mode0" -> c.drawRoundRect(RectF(cx - 24, cy - 17, cx + 24, cy + 17), 6f, 6f, p)
            "mode1" -> { c.drawRoundRect(RectF(cx - 28, cy - 16, cx + 28, cy + 16), 4f, 4f, p); c.drawLine(cx - 34, cy - 22, cx - 34, cy + 22, p); c.drawLine(cx + 34, cy - 22, cx + 34, cy + 22, p) }
            "mode2" -> { c.drawRect(cx - 26, cy - 18, cx + 26, cy + 10, p); c.drawLine(cx - 30, cy + 20, cx + 30, cy + 20, p) }
            "curve" -> { val r = RectF(cx - 30, cy - 30, cx + 30, cy + 50); c.drawArc(r, 220f, 100f, false, p) }
            "env", "pass", "bright" -> { c.drawCircle(cx, cy, 11f, p); for (k in 0 until 8) { val a = k * Math.PI / 4; c.drawLine(cx + 18 * Math.cos(a).toFloat(), cy + 18 * Math.sin(a).toFloat(), cx + 25 * Math.cos(a).toFloat(), cy + 25 * Math.sin(a).toFloat(), p) } }
            "lamp" -> { c.drawRect(cx - 9, cy - 20, cx + 9, cy + 14, p); c.drawLine(cx - 18, cy - 26, cx - 10, cy - 20, p); c.drawLine(cx + 18, cy - 26, cx + 10, cy - 20, p); c.drawLine(cx - 18, cy + 22, cx - 10, cy + 14, p); c.drawLine(cx + 18, cy + 22, cx + 10, cy + 14, p) }
            "zoom" -> { c.drawCircle(cx - 4, cy - 4, 16f, p); c.drawLine(cx + 8, cy + 8, cx + 22, cy + 22, p); c.drawLine(cx - 12, cy - 4, cx + 4, cy - 4, p); c.drawLine(cx - 4, cy - 12, cx - 4, cy + 4, p) }
            "download" -> { c.drawLine(cx, cy - 22, cx, cy + 10, p); c.drawLine(cx - 12, cy - 2, cx, cy + 10, p); c.drawLine(cx + 12, cy - 2, cx, cy + 10, p); c.drawLine(cx - 20, cy + 22, cx + 20, cy + 22, p) }
            "rotate" -> { c.drawArc(RectF(cx - 20, cy - 20, cx + 20, cy + 20), 30f, 290f, false, p); c.drawLine(cx + 17, cy - 10, cx + 22, cy + 2, p) }
            "library" -> { for (k in 0..1) for (j in 0..1) c.drawRoundRect(RectF(cx - 22 + j * 24, cy - 20 + k * 22, cx - 4 + j * 24, cy - 4 + k * 22), 4f, 4f, p) }
            "adjust" -> Ui.tuneIcon(c, fill, cx, cy, 0.85f)
            "settings" -> { c.drawCircle(cx, cy, 10f, p); for (k in 0 until 8) { val a = k * Math.PI / 4; c.drawLine(cx + 16 * Math.cos(a).toFloat(), cy + 16 * Math.sin(a).toFloat(), cx + 24 * Math.cos(a).toFloat(), cy + 24 * Math.sin(a).toFloat(), p) } }
        }
    }

    override fun draw(c: Canvas) {
        val list = layout()
        val s = app.store
        c.drawColor(Color.TRANSPARENT, android.graphics.PorterDuff.Mode.CLEAR)
        val top = rects[list.first().id]!!.top - 16f
        fill.color = Color.rgb(36, 37, 41)
        c.drawRoundRect(RectF(0f, top, width.toFloat(), height.toFloat()), 44f, 44f, fill)
        fun label(r: RectF, t: String) {
            text.textSize = 40f; text.color = Color.WHITE; text.textAlign = Paint.Align.LEFT
            c.drawText(t, r.left + 104f, r.centerY() - (text.descent() + text.ascent()) / 2f, text)
        }
        for (row in list) {
            val r = rects[row.id] ?: continue
            if (row.kind == 4) {
                fill.color = Color.argb(46, 255, 255, 255)
                c.drawRect(r.left + 20f, r.centerY() - 1f, r.right - 20f, r.centerY() + 1f, fill)
                continue
            }
            if (row.kind != 2 && (hover == row.id || pressed == row.id)) {
                fill.color = Color.argb(if (pressed == row.id) 70 else 40, 255, 255, 255)
                c.drawRoundRect(r, 28f, 28f, fill)
            }
            icon(c, row.id, r.left + 54f, r.centerY())
            label(r, row.label)
            when (row.kind) {
                1 -> if (s.winMode == row.id.last() - '0') {
                    // Current mode: a check on the right.
                    val p = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.rgb(96, 160, 255); style = Paint.Style.STROKE; strokeWidth = 7f; strokeCap = Paint.Cap.ROUND }
                    val x = r.right - 70f; val y = r.centerY()
                    c.drawLine(x - 18, y, x - 4, y + 14, p); c.drawLine(x - 4, y + 14, x + 22, y - 14, p)
                }
                5 -> {
                    val t = rects["envTrack"]!!
                    val v = envLevel()
                    fill.color = Color.argb(60, 255, 255, 255)
                    c.drawRoundRect(RectF(t.left + 20f, t.centerY() - 7f, t.right - 20f, t.centerY() + 7f), 7f, 7f, fill)
                    val kx = t.left + 20f + (t.width() - 40f) * v
                    fill.color = if (lampMode) Color.rgb(255, 184, 107) else Color.rgb(96, 160, 255)
                    c.drawRoundRect(RectF(t.left + 20f, t.centerY() - 7f, kx, t.centerY() + 7f), 7f, 7f, fill)
                    fill.color = Color.WHITE
                    c.drawCircle(kx, t.centerY(), if (dragging) 30f else 25f, fill)
                }
            }
        }
        text.textAlign = Paint.Align.CENTER
    }
}
