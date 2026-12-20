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

    private val cols = 4
    private val pad get() = width * 0.035f
    private val tileW get() = (width - pad * (cols + 1)) / cols
    private val tileH get() = tileW * 9f / 16f + 110f
    private val headerH get() = 170f
    private val visibleRows get() = ((height - headerH - 120f) / (tileH + pad)).toInt().coerceAtLeast(1)

    fun reload() {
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
                if (list.isEmpty()) "頭顯裡還沒有影片。把影片放進 Movies 或 Download 資料夾後，捏一下「重新整理」。" else ""
            } catch (e: SecurityException) {
                "需要「檔案與媒體」權限才能列出影片。"
            }
            activity.runOnUiThread {
                videos = list
                this.message = message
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

    private val refreshRect get() = RectF(width - pad - 300f, 40f, width - pad, 130f)

    override fun pointer(action: Int, x: Float, y: Float) {
        val hit = when {
            refreshRect.contains(x, y) -> -2
            else -> tiles.firstOrNull { it.second.contains(x, y) }?.first ?: -1
        }
        when (action) {
            0 -> pressed = hit
            2 -> {
                if (hit == pressed) when {
                    hit == -2 -> reload()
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
        text.textAlign = Paint.Align.LEFT
        text.color = Color.WHITE
        text.textSize = 72f
        c.drawText("Depth Video Player", pad, 110f, text)
        text.textSize = 36f
        text.color = Color.argb(150, 255, 255, 255)
        c.drawText(if (videos.isEmpty()) "" else "${videos.size} 部影片", pad + 700f, 108f, text)
        val rr = refreshRect
        pill(c, rr, Ui.fillAlpha(hover == -2, pressed == -2, false))
        text.textAlign = Paint.Align.CENTER; text.color = Color.WHITE; text.textSize = 38f
        centerText(c, "重新整理", rr.centerX(), rr.centerY())

        if (message.isNotEmpty()) {
            text.textSize = 44f; text.color = Color.argb(200, 255, 255, 255)
            centerText(c, Ui.fit(message, text, width - pad * 2), width / 2f, height / 2f)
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
        centerText(c, toastText.ifEmpty { "拇指：左右滑＝左右　前推／後拉＝上下　點一下＝播放" }, foot.centerX(), foot.centerY())
    }

    private fun fmt(s: Long): String =
        if (s >= 3600) "%d:%02d:%02d".format(s / 3600, s / 60 % 60, s % 60) else "%d:%02d".format(s / 60, s % 60)
}
