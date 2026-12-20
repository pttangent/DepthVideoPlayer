package com.depthvideo

import android.content.Context
import android.media.AudioAttributes
import android.media.MediaPlayer
import android.net.Uri
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.view.Surface

/**
 * A web page's video played by the app itself (Aloha-style "open in player"): the file's URL goes to the
 * system MediaPlayer (hardware decoding, any resolution, HLS too), which draws into the stream surface the
 * renderer already shows as the cinema screen / VR sphere. The page's own player (WebGL 3D viewers included)
 * is bypassed.
 */
class NativeVideo(
    context: Context,
    surface: Surface,
    url: String,
    pageUrl: String,
    startAt: Double,
    private val listener: Listener,
) {
    interface Listener {
        fun onVideoSize(w: Int, h: Int)
        fun onProgress(t: Double, d: Double, paused: Boolean)
        fun onFailed(what: String)
    }

    private val player = MediaPlayer()
    private val handler = Handler(Looper.getMainLooper())
    private var prepared = false
    private var released = false
    // Paused means the user paused it (or it ended): buffering and seeking also stop isPlaying, and must not bring
    // up the paused-state controls.
    private var wantPlay = true
    private val paused get() = !wantPlay

    private val tick = object : Runnable {
        override fun run() {
            if (released) return
            if (prepared) listener.onProgress(position, duration, paused)
            handler.postDelayed(this, 500)
        }
    }

    val position: Double get() = if (prepared) player.currentPosition / 1000.0 else 0.0
    val duration: Double get() = if (prepared && player.duration > 0) player.duration / 1000.0 else 0.0

    init {
        player.setAudioAttributes(
            AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA)
                .setContentType(AudioAttributes.CONTENT_TYPE_MOVIE).build(),
        )
        player.setSurface(surface)
        player.setOnVideoSizeChangedListener { _, w, h -> if (w > 0 && h > 0) listener.onVideoSize(w, h) }
        player.setOnPreparedListener {
            prepared = true
            if (startAt > 1) player.seekTo((startAt * 1000).toLong(), MediaPlayer.SEEK_CLOSEST)
            player.start()
        }
        player.setOnCompletionListener { wantPlay = false; report() }
        player.setOnErrorListener { _, what, extra ->
            Log.w(TAG, "MediaPlayer error $what/$extra")
            if (!released) listener.onFailed("$what/$extra")
            true
        }
        // The CDN usually checks where the request comes from; cookies of the page are not available here.
        val headers = mapOf("Referer" to pageUrl, "User-Agent" to DESKTOP_UA)
        try {
            player.setDataSource(context, Uri.parse(url), headers)
            player.prepareAsync()
        } catch (e: Exception) {
            Log.w(TAG, "Cannot open $url", e)
            handler.post { listener.onFailed(e.message ?: "open") }
        }
        handler.post(tick)
    }

    fun toggle() { if (!prepared) return; if (wantPlay) pause() else play() }
    fun play() { if (prepared) { wantPlay = true; player.start(); report() } }
    fun pause() { if (prepared) { wantPlay = false; player.pause(); report() } }

    fun seekBy(s: Double) = seekTo(position + s)

    fun seekTo(s: Double) {
        if (!prepared) return
        val t = s.coerceIn(0.0, maxOf(duration - 0.5, 0.0))
        player.seekTo((t * 1000).toLong(), MediaPlayer.SEEK_CLOSEST)
        report()
    }

    private fun report() = listener.onProgress(position, duration, paused)

    fun release() {
        if (released) return
        released = true
        handler.removeCallbacks(tick)
        try { player.stop() } catch (_: Exception) {}
        player.release()
    }

    companion object {
        private const val TAG = "DepthVideo"
        const val DESKTOP_UA = "Mozilla/5.0 (X11; Linux x86_64; rv:153.0) Gecko/20100101 Firefox/153.0"
    }
}
