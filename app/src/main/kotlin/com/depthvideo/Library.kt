package com.depthvideo

import android.app.Activity
import android.content.ContentUris
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.net.Uri
import android.provider.MediaStore
import android.util.Size

/**
 * The home screen, drawn into the big screen's surface: every video on the headset (Movies, Download, DCIM, …)
 * as a grid of thumbnails. Pinch a tile to play it, or use the thumb: swipe left / right to pick, tap to play.
 */
class Library(private val activity: Activity, private val app: Player) : CanvasPanel() {
    data class Video(val uri: Uri, val name: String, val duration: Long, val w: Int, val h: Int)

    var videos: List<Video> = emptyList()
        private set
    var selected = 0
        private set
    private var hover = -1
    private var pressed = -1
    private var scroll = 0  // first visible row
    private val thumbs = HashMap<Uri, Bitmap?>()
    private val tiles = ArrayList<Pair<Int, RectF>>()
    private var message = ""
    private var refreshing = false
    /** The Settings screen replaces the grid (⋯ menu or the gear in the header). */
    var settings = false
        private set

    fun showSettings(on: Boolean) { settings = on; hover = -1; pressed = -1; invalidate() }

    private val cols = 4
    private val pad get() = width * 0.035f
    private val tileW get() = (width - pad * (cols + 1)) / cols
    private val tileH get() = tileW * 9f / 16f + 110f
    private val headerH get() = 170f
    private val visibleRows get() = ((height - headerH - 120f) / (tileH + pad)).toInt().coerceAtLeast(1)

    /** [announce]: the refresh button was pressed, so say what was found (otherwise it looks like nothing happened). */
    fun reload(announce: Boolean = false) {
        refreshing = true
        invalidate()
        Thread {
            val list = ArrayList<Video>()
            val message = try {
                val cols = arrayOf(MediaStore.Video.Media._ID, MediaStore.Video.Media.DISPLAY_NAME,
                    MediaStore.Video.Media.DURATION, MediaStore.Video.Media.WIDTH, MediaStore.Video.Media.HEIGHT)
                activity.contentResolver.query(MediaStore.Video.Media.EXTERNAL_CONTENT_URI, cols, null, null,
                    "${MediaStore.Video.Media.DATE_ADDED} DESC")?.use { c ->
                    while (c.moveToNext()) {
                        val uri = ContentUris.withAppendedId(MediaStore.Video.Media.EXTERNAL_CONTENT_URI, c.getLong(0))
                        list += Video(uri, c.getString(1) ?: "video", c.getLong(2), c.getInt(3), c.getInt(4))
                    }
                }
                android.util.Log.i("DepthVideo", "Library: ${list.size} videos")
                if (list.isEmpty()) "頭顯裡還沒有影片。把影片放進 Movies 或 Download 資料夾後，按「重新整理」。" else ""
            } catch (e: SecurityException) {
                "需要「檔案與媒體」權限才能列出影片。"
            }
            activity.runOnUiThread {
                videos = list
                this.message = message
                refreshing = false
                if (announce) toast(if (list.isEmpty()) tr(message) else tr("%d 部影片").format(list.size))
                selected = selected.coerceIn(0, (list.size - 1).coerceAtLeast(0))
                invalidate()
            }
        }.start()
    }

    private var toastText = ""
    private val clearToast = Runnable { toastText = ""; invalidate() }

    fun toast(s: String) {
        toastText = s
        handler.removeCallbacks(clearToast)
        handler.postDelayed(clearToast, 2500)
        invalidate()
    }

    fun resize(w: Int, h: Int) { width = w; height = h; invalidate() }

    // ---------------------------------------------------------------- thumb gestures

    fun step(d: Int) {
        if (videos.isEmpty()) return
        selected = (selected + d).coerceIn(0, videos.size - 1)
        val row = selected / cols
        if (row < scroll) scroll = row
        if (row >= scroll + visibleRows) scroll = row - visibleRows + 1
        invalidate()
    }

    /** Up (−1) / down (+1) a row, staying in the same column; the last row may be shorter. */
    fun stepRow(d: Int) {
        if (videos.isEmpty()) return
        val next = selected + d * cols
        if (next < 0 || next >= videos.size) {
            // Down from a row above a short last row: land on its last video.
            if (d > 0 && selected / cols < (videos.size - 1) / cols) step(videos.size - 1 - selected)
            return
        }
        step(next - selected)
    }

    fun playSelected() { videos.getOrNull(selected)?.let { app.play(it) } }

    // ---------------------------------------------------------------- pointer (page pixels)

    // Header buttons: Refresh (icon + label) and Settings (gear), top right.
    private val settingsRect get() = RectF(width - pad - 100f, 40f, width - pad, 130f)
    private val refreshRect: RectF get() {
        text.textSize = 38f
        val w = text.measureText(tr("重新整理")) + 130f
        return RectF(settingsRect.left - 20f - w, 40f, settingsRect.left - 20f, 130f)
    }

    override fun pointer(action: Int, x: Float, y: Float) {
        if (settings) { settingsPointer(action, x, y); return }
        val hit = when {
            refreshRect.contains(x, y) -> -2
            settingsRect.contains(x, y) -> -3
            else -> tiles.firstOrNull { it.second.contains(x, y) }?.first ?: -1
        }
        when (action) {
            0 -> pressed = hit
            2 -> {
                if (hit == pressed) when {
                    hit == -2 -> reload(announce = true)
                    hit == -3 -> showSettings(true)
                    hit >= 0 -> { selected = hit; playSelected() }
                }
                pressed = -1
            }
        }
        if (hit != hover || action == 0 || action == 2) { hover = hit; invalidate() }
    }

    /** Scroll by whole rows (thumb push / pull is the distance; this is for the ray's drag). */
    fun scrollBy(rows: Int) {
        val maxScroll = ((videos.size + cols - 1) / cols - visibleRows).coerceAtLeast(0)
        scroll = (scroll + rows).coerceIn(0, maxScroll)
        invalidate()
    }

    // ---------------------------------------------------------------- drawing

    private fun thumb(v: Video): Bitmap? {
        if (thumbs.containsKey(v.uri)) return thumbs[v.uri]
        thumbs[v.uri] = null
        Thread {
            val b = try { activity.contentResolver.loadThumbnail(v.uri, Size(640, 360), null) } catch (e: Exception) { null }
            activity.runOnUiThread { thumbs[v.uri] = b; invalidate() }
        }.start()
        return null
    }

    override fun draw(c: Canvas) {
        c.drawColor(Color.rgb(18, 19, 23))
        tiles.clear()
        if (settings) { drawSettings(c); return }
        text.textAlign = Paint.Align.LEFT
        text.color = Color.WHITE
        text.textSize = 72f
        c.drawText("Depth Video Player", pad, 110f, text)
        text.textSize = 36f
        text.color = Color.argb(150, 255, 255, 255)
        c.drawText(if (videos.isEmpty()) "" else tr("%d 部影片").format(videos.size), pad + 700f, 108f, text)
        val rr = refreshRect
        pill(c, rr, Ui.fillAlpha(hover == -2, pressed == -2, false))
        refreshIcon(c, rr.left + 52f, rr.centerY())
        text.textAlign = Paint.Align.LEFT; text.color = Color.WHITE; text.textSize = 38f
        c.drawText(tr("重新整理"), rr.left + 92f, rr.centerY() - (text.descent() + text.ascent()) / 2f, text)
        val sr = settingsRect
        pill(c, sr, Ui.fillAlpha(hover == -3, pressed == -3, false))
        gearIcon(c, sr.centerX(), sr.centerY())

        if (message.isNotEmpty()) {
            text.textSize = 44f; text.color = Color.argb(200, 255, 255, 255)
            centerText(c, Ui.fit(tr(message), text, width - pad * 2), width / 2f, height / 2f)
        }
        val first = scroll * cols
        val last = minOf(videos.size, first + visibleRows * cols)
        for (i in first until last) {
            val v = videos[i]
            val col = (i - first) % cols
            val row = (i - first) / cols
            val x = pad + col * (tileW + pad)
            val y = headerH + row * (tileH + pad)
            val r = RectF(x, y, x + tileW, y + tileH)
            tiles += i to r
            val sel = i == selected
            fill.color = Color.argb(if (hover == i || pressed == i) 60 else if (sel) 40 else 18, 255, 255, 255)
            c.drawRoundRect(r, 28f, 28f, fill)
            val img = RectF(x + 14f, y + 14f, x + tileW - 14f, y + 14f + (tileW - 28f) * 9f / 16f)
            val b = thumb(v)
            if (b != null) {
                c.save()
                val path = android.graphics.Path().apply { addRoundRect(img, 18f, 18f, android.graphics.Path.Direction.CW) }
                c.clipPath(path)
                // Center-crop the thumbnail into the 16:9 slot.
                val s = maxOf(img.width() / b.width, img.height() / b.height)
                val sw = img.width() / s; val sh = img.height() / s
                val src = Rect(((b.width - sw) / 2).toInt(), ((b.height - sh) / 2).toInt(),
                    ((b.width + sw) / 2).toInt(), ((b.height + sh) / 2).toInt())
                c.drawBitmap(b, src, img, null)
                c.restore()
            } else {
                fill.color = Color.argb(30, 255, 255, 255)
                c.drawRoundRect(img, 18f, 18f, fill)
            }
            if (sel) {
                stroke.color = Color.rgb(96, 160, 255); stroke.strokeWidth = 8f
                c.drawRoundRect(RectF(r.left + 3f, r.top + 3f, r.right - 3f, r.bottom - 3f), 26f, 26f, stroke)
            }
            text.textAlign = Paint.Align.LEFT; text.color = Color.WHITE; text.textSize = 36f
            c.drawText(Ui.fit(v.name.substringBeforeLast('.'), text, tileW - 200f), x + 22f, r.bottom - 34f, text)
            text.textAlign = Paint.Align.RIGHT; text.color = Color.argb(160, 255, 255, 255); text.textSize = 32f
            val tag = VideoFormat.guess(v.name, -1).let { if (it >= 0 && VideoFormat.isImmersive(it)) "VR · " else "" }
            c.drawText(tag + fmt(v.duration / 1000), r.right - 22f, r.bottom - 34f, text)
        }
        // A thin scroll hint when there are more rows.
        val rows = (videos.size + cols - 1) / cols
        if (rows > visibleRows) {
            val track = RectF(width - 18f, headerH, width - 10f, height - pad)
            fill.color = Color.argb(30, 255, 255, 255); c.drawRoundRect(track, 4f, 4f, fill)
            val h = track.height() * visibleRows / rows
            val top = track.top + (track.height() - h) * scroll / (rows - visibleRows)
            fill.color = Color.argb(140, 255, 255, 255); c.drawRoundRect(RectF(track.left, top, track.right, top + h), 4f, 4f, fill)
        }
        // Footer: what the thumb does, or a short message.
        val foot = RectF(width * 0.2f, height - 96f, width * 0.8f, height - 24f)
        fill.color = Color.argb(if (toastText.isEmpty()) 0 else 200, 40, 42, 48)
        c.drawRoundRect(foot, 36f, 36f, fill)
        text.textAlign = Paint.Align.CENTER; text.textSize = 36f
        text.color = if (toastText.isEmpty()) Color.argb(130, 255, 255, 255) else Color.WHITE
        centerText(c, Ui.fit(toastText.ifEmpty { tr("拇指：左右滑＝左右　前推／後拉＝上下　點一下＝播放") }, text, foot.width() - 40f),
            foot.centerX(), foot.centerY())
    }

    // ---------------------------------------------------------------- icons

    private val icon = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE; strokeWidth = 6f; strokeCap = Paint.Cap.ROUND; color = Color.WHITE
    }

    /** Refresh: an open circle with an arrowhead; it turns while a scan runs. */
    private fun refreshIcon(c: Canvas, cx: Float, cy: Float) {
        val r = 18f
        c.save()
        if (refreshing) { c.rotate((android.os.SystemClock.uptimeMillis() % 1000) * 0.36f, cx, cy); handler.postDelayed({ invalidate() }, 33) }
        c.drawArc(RectF(cx - r, cy - r, cx + r, cy + r), -60f, 290f, false, icon)
        // Arrowhead at the arc's open end (-60°), pointing along the turn.
        val a = Math.toRadians(-60.0)
        val ex = cx + r * Math.cos(a).toFloat(); val ey = cy + r * Math.sin(a).toFloat()
        val p = android.graphics.Path()
        p.moveTo(ex + 11f, ey - 2f); p.lineTo(ex - 3f, ey - 12f); p.lineTo(ex - 4f, ey + 7f); p.close()
        fill.color = Color.WHITE
        c.drawPath(p, fill)
        c.restore()
    }

    /** Settings: a toothed wheel (blunt square teeth, so it doesn't read as the brightness sun). */
    private fun gearIcon(c: Canvas, cx: Float, cy: Float) {
        fill.color = Color.WHITE
        val path = android.graphics.Path()
        val teeth = 8
        for (k in 0 until teeth * 2) {
            val a0 = (k - 0.5) * Math.PI / teeth
            val a1 = (k + 0.5) * Math.PI / teeth
            val r = if (k % 2 == 0) 26.0 else 19.0
            val x0 = cx + r * Math.cos(a0); val y0 = cy + r * Math.sin(a0)
            val x1 = cx + r * Math.cos(a1); val y1 = cy + r * Math.sin(a1)
            if (k == 0) path.moveTo(x0.toFloat(), y0.toFloat()) else path.lineTo(x0.toFloat(), y0.toFloat())
            path.lineTo(x1.toFloat(), y1.toFloat())
        }
        path.close()
        path.addCircle(cx, cy, 8f, android.graphics.Path.Direction.CCW)
        path.fillType = android.graphics.Path.FillType.EVEN_ODD
        c.drawPath(path, fill)
    }

    // ---------------------------------------------------------------- settings

    private val settingsHits = LinkedHashMap<String, RectF>()
    private var qr: Bitmap? = null

    private fun qrBitmap(): Bitmap {
        qr?.let { return it }
        val m = com.google.zxing.qrcode.QRCodeWriter().encode(PROJECT_URL, com.google.zxing.BarcodeFormat.QR_CODE, 0, 0,
            mapOf(com.google.zxing.EncodeHintType.MARGIN to 1))
        val b = Bitmap.createBitmap(m.width, m.height, Bitmap.Config.ARGB_8888)
        for (y in 0 until m.height) for (x in 0 until m.width) b.setPixel(x, y, if (m.get(x, y)) Color.BLACK else Color.WHITE)
        qr = b
        return b
    }

    private fun settingsPointer(action: Int, x: Float, y: Float) {
        val hit = settingsHits.entries.firstOrNull { it.value.contains(x, y) }?.key
        val h = hit?.hashCode() ?: -1
        when (action) {
            0 -> pressed = h
            2 -> {
                if (h == pressed && hit != null) when {
                    hit == "back" -> showSettings(false)
                    hit.startsWith("lang:") -> app.setLanguage(hit.removePrefix("lang:"))
                }
                pressed = -1
            }
        }
        if (h != hover || action == 0 || action == 2) { hover = h; invalidate() }
    }

    private fun drawSettings(c: Canvas) {
        settingsHits.clear()
        val back = RectF(pad, 40f, pad + 100f, 130f)
        settingsHits["back"] = back
        pill(c, back, Ui.fillAlpha(hover == "back".hashCode(), pressed == "back".hashCode(), false))
        icon.strokeWidth = 7f
        c.drawLine(back.centerX() + 8f, back.centerY() - 18f, back.centerX() - 10f, back.centerY(), icon)
        c.drawLine(back.centerX() - 10f, back.centerY(), back.centerX() + 8f, back.centerY() + 18f, icon)
        icon.strokeWidth = 6f
        text.textAlign = Paint.Align.LEFT; text.color = Color.WHITE; text.textSize = 64f
        c.drawText(tr("設定"), back.right + 36f, 110f, text)
        text.textAlign = Paint.Align.RIGHT; text.textSize = 32f; text.color = Color.argb(140, 255, 255, 255)
        c.drawText("Depth Video Player · " + tr("版本 %s").format(BuildConfig.VERSION_NAME), width - pad, 104f, text)

        // Language: Auto and the four languages, each in its own name.
        var y = 230f
        text.textAlign = Paint.Align.LEFT; text.textSize = 44f; text.color = Color.WHITE
        c.drawText(tr("語言"), pad, y, text)
        y += 40f
        val choice = app.store.language
        val opts = listOf(I18n.AUTO) + I18n.languages
        val gap = 20f
        val ow = (width - 2 * pad - gap * (opts.size - 1)) / opts.size
        opts.forEachIndexed { i, l ->
            val r = RectF(pad + i * (ow + gap), y, pad + i * (ow + gap) + ow, y + 100f)
            settingsHits["lang:$l"] = r
            val on = l == choice
            val k = "lang:$l".hashCode()
            pill(c, r, if (on) 235 else Ui.fillAlpha(hover == k, pressed == k, false), if (on) Color.rgb(64, 132, 255) else Color.WHITE)
            text.textAlign = Paint.Align.CENTER; text.textSize = 40f; text.color = Color.WHITE
            centerText(c, if (l == I18n.AUTO) tr("自動") else I18n.nativeNames[l]!!, r.centerX(), r.centerY())
        }

        // Two cards: the open-source project (QR + link) and support (placeholder until the tip link exists).
        val top = y + 170f
        val cw = (width - 2 * pad - 40f) / 2
        val cardH = height - top - pad
        for (k in 0..1) {
            val card = RectF(pad + k * (cw + 40f), top, pad + k * (cw + 40f) + cw, top + cardH)
            fill.color = Color.argb(22, 255, 255, 255)
            c.drawRoundRect(card, 40f, 40f, fill)
            val q = minOf(cardH - 120f, cw * 0.42f)
            val qrRect = RectF(card.left + 50f, card.top + 60f, card.left + 50f + q, card.top + 60f + q)
            val tx = qrRect.right + 50f
            val tw = card.right - 50f - tx
            text.textAlign = Paint.Align.LEFT; text.color = Color.WHITE; text.textSize = 48f
            c.drawText(tr(if (k == 0) "開源專案" else "支持開發"), tx, card.top + 120f, text)
            if (k == 0) {
                fill.color = Color.WHITE
                c.drawRoundRect(qrRect, 18f, 18f, fill)
                val inset = q * 0.04f
                c.drawBitmap(qrBitmap(), null, RectF(qrRect.left + inset, qrRect.top + inset, qrRect.right - inset, qrRect.bottom - inset), null)
                val y1 = wrap(c, PROJECT_URL.removePrefix("https://").replace("/", "/\u200B"), tx, card.top + 190f, tw,
                    Color.rgb(120, 176, 255))
                wrap(c, tr("免費、開源（MIT 授權）。用手機掃描 QR code 開啟專案頁。"), tx, y1 + 30f, tw)
            } else {
                // Placeholder: a dashed square where the tip QR code will go.
                val dash = Paint(icon).apply { strokeWidth = 4f; color = Color.argb(110, 255, 255, 255)
                    pathEffect = android.graphics.DashPathEffect(floatArrayOf(18f, 14f), 0f) }
                c.drawRoundRect(qrRect, 18f, 18f, dash)
                wrap(c, tr("打賞連結即將推出。"), tx, card.top + 200f, tw)
            }
        }
    }

    /** Left-aligned text wrapped to [w] pixels (no hyphenation; CJK breaks anywhere). */
    private fun wrap(c: Canvas, s: String, x: Float, y0: Float, w: Float, color: Int = Color.argb(190, 255, 255, 255)): Float {
        text.textAlign = Paint.Align.LEFT; text.textSize = 34f; text.color = color
        var y = y0
        var rest = s
        while (rest.isNotEmpty()) {
            var n = text.breakText(rest, true, w, null).coerceAtLeast(1)
            if (n < rest.length) {
                val sp = maxOf(rest.lastIndexOf(' ', n), rest.lastIndexOf('\u200B', n))
                if (sp > 0) n = sp + 1
            }
            c.drawText(rest.substring(0, n).replace("\u200B", "").trim(), x, y, text)
            rest = rest.substring(n)
            y += 50f
        }
        return y
    }

    companion object {
        const val PROJECT_URL = "https://github.com/pttangent/DepthVideoPlayer"
    }

    private fun fmt(s: Long): String =
        if (s >= 3600) "%d:%02d:%02d".format(s / 3600, s / 60 % 60, s % 60) else "%d:%02d".format(s / 60, s % 60)
}
