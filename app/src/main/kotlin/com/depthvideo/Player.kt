package com.depthvideo

import android.app.Activity
import android.graphics.SurfaceTexture
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.view.Surface
import kotlin.math.roundToInt
import kotlin.math.sqrt

/**
 * The app: a big frameless screen in passthrough showing either the video library or a video, the player bar and
 * adjust panel under it, and the ⋯ menu beside the grab bar. UI thread only.
 *
 * Thumb microgestures drive it: in the library, left / right pick a video and a tap plays it; while playing,
 * left / right seek 5 s and a tap pauses. In the library push / pull move up / down a row (one grid, one logic);
 * while playing they move the screen farther / nearer.
 */
class Player(private val activity: Activity, val store: Store, private val depth: DepthEngine) {
    val toolbar = Toolbar()
    val library = Library(activity, this)
    val playerBar = PlayerBar(this)
    val adjustPanel = AdjustPanel(this)
    val perfOverlay = PerfOverlay(this)
    val cinemaMenu = CinemaMenu(this)

    val depthEngine: DepthEngine? get() = depth
    val streaming = false  // kept for the shared panels; this app has no desktop streaming
    fun streamStatsLine() = ""

    private val handler = Handler(Looper.getMainLooper())

    // ---- playback state
    data class Playback(val t: Double = 0.0, val d: Double = 0.0, val paused: Boolean = true)
    var playback = Playback()
        private set
    var videoFormat = VideoFormat.CONVERT
        private set
    var adjustMode = 0   // 0 hidden, 1 under the player bar, 2 at the hand (VR)
        private set
    /** A video is on the screen (otherwise the library is). */
    var theater = false
        private set
    private var video: NativeVideo? = null
    private var current: Library.Video? = null
    private var videoW = 0
    private var videoH = 0

    init {
        I18n.apply(store.language)
        applySettings()
    }

    /** Settings: the UI language ("auto" follows the system). Every panel redraws in it. */
    fun setLanguage(choice: String) {
        store.language = choice
        I18n.apply(choice)
        library.invalidate(); playerBar.invalidate(); adjustPanel.invalidate(); cinemaMenu.invalidate()
    }

    // ---------------------------------------------------------------- surfaces

    var videoSurface: Surface? = null
    private var pageTexture: SurfaceTexture? = null

    fun attachPage(surface: Surface, st: SurfaceTexture) {
        pageTexture = st
        st.setDefaultBufferSize(pageW, pageH)
        library.attachSurface(surface, pageW, pageH)
        NativeBridge.nativeSetPageLayout(pageW, pageH, false)
        library.reload()
    }

    private val pageW get() = store.modeW(1)
    private val pageH get() = store.modeH(1)

    /** The screen's corners were dragged: the library reflows to the new shape. */
    fun onPageResize(w: Int, h: Int) {
        if (theater) return
        val mw = w.coerceIn(1280, 4096) and 1.inv()
        val mh = h.coerceIn(720, 2600) and 1.inv()
        store.setModeSize(1, mw, mh)
        pageTexture?.setDefaultBufferSize(mw, mh)
        library.resize(mw, mh)
        NativeBridge.nativeSetPageLayout(mw, mh, false)
    }

    // ---------------------------------------------------------------- playing

    fun play(v: Library.Video) {
        val surface = videoSurface ?: run { library.toast(tr("播放器還沒準備好")); return }
        stopVideo()
        Log.i(TAG, "Play ${v.name}")
        current = v
        val key = v.uri.toString()
        video = NativeVideo(activity, surface, key, "", 0.0, object : NativeVideo.Listener {
            override fun onVideoSize(w: Int, h: Int) {
                videoW = w; videoH = h
                NativeBridge.nativeSetExternalVideo(true, w, h)
                layoutForVideo()
                if (store.formatFor(key) == null) setVideoFormat(guessFormat(v.name, w, h))
            }

            override fun onProgress(t: Double, d: Double, paused: Boolean) = onPlayback(Playback(t, d, paused))

            override fun onFailed(what: String) {
                Log.w(TAG, "Playback failed ($what)")
                library.toast(tr("無法播放：%s").format(v.name))
                exitTheater()
            }
        })
        theater = true
        setVideoFormat(store.formatFor(key) ?: guessFormat(v.name, v.w, v.h))
        rotation = store.rotationFor(key)
        NativeBridge.nativeSetRotation(rotation)
        videoW = v.w; videoH = v.h
        layoutForVideo()
        wakePlayer()
        updatePlayerPanels()
    }

    /** The screen takes the video's shape (about 3.7 MP at its aspect ratio). */
    private fun layoutForVideo() {
        val aspect = if (videoW > 0 && videoH > 0) (videoW.toFloat() / videoH).coerceIn(0.4f, 3f) else 16f / 9f
        val w = sqrt(3_686_400f * aspect).roundToInt().coerceAtMost(3200)
        val h = (w / aspect).roundToInt().coerceAtMost(3200)
        NativeBridge.nativeSetPageLayout(w and 1.inv(), h and 1.inv(), true)
    }

    private fun stopVideo() {
        video?.release()
        video = null
        NativeBridge.nativeSetExternalVideo(false, 0, 0)
    }

    /** Back to the library. */
    fun exitTheater() {
        stopVideo()
        current = null
        theater = false
        playback = Playback()
        NativeBridge.nativeSetPageLayout(pageW, pageH, false)
        updatePlayerPanels()
        library.invalidate()
    }

    /** Title tags first (DeoVR-style: _180_sbs, _360_tb, 3d_sbs …); then the frame shape of large videos. */
    private fun guessFormat(name: String, w: Int, h: Int): Int {
        val fallback = if (store.depthMode == 1) VideoFormat.CONVERT else VideoFormat.FLAT
        val g = VideoFormat.guess(name, fallback)
        if (g != fallback || w < 2880 || h <= 0) return g
        val a = w.toFloat() / h
        return when {
            a in 1.9f..2.1f -> VideoFormat.VR180
            a in 0.95f..1.05f -> VideoFormat.PANO360_TB
            else -> g
        }
    }

    fun mediaCommand(action: String, delta: Double) {
        val v = video ?: return
        when (action) {
            "toggle" -> v.toggle()
            "play" -> v.play()
            "pause" -> v.pause()
            "seek" -> v.seekBy(delta)
            "seekTo" -> v.seekTo(delta * v.duration)
        }
    }

    private fun onPlayback(next: Playback) {
        val wasPaused = playback.paused
        playback = next
        if (!theater) return
        if (vrPlayer && next.paused != wasPaused) {
            // Thumb tap / ❚❚: pause shows the controls with the adjustments; play puts everything away.
            adjustMode = if (next.paused) 2 else 0
            playerShown = next.paused
            updatePlayerPanels()
        } else if (next.paused && !wasPaused) { adjustMode = 1; updatePlayerPanels() }
        else if (!next.paused && wasPaused && adjustMode != 0) hideAdjust()
        playerBar.invalidate()
        if (adjustMode != 0) adjustPanel.invalidate()
    }

    // ---------------------------------------------------------------- player bar

    val vrPlayer get() = theater && VideoFormat.isImmersive(videoFormat)

    // The player bar hides 3 s after the last interaction while playing; a tap on the picture or a thumb gesture
    // brings it back.
    var playerShown = true
        private set
    private val autoHide = Runnable {
        if (theater && !playback.paused && adjustMode == 0 && !playerBar.interacting) {
            playerShown = false
            updatePlayerPanels()
        } else if (theater) wakePlayer()
    }

    fun togglePlayer() {
        if (cinemaMenuOpen) { setCinemaMenu(false); return }
        if (vrPlayer) { wakePlayer(); return }
        if (playerShown && adjustMode == 0) {
            handler.removeCallbacks(autoHide)
            playerShown = false
            updatePlayerPanels()
        } else wakePlayer()
    }

    fun wakePlayer() {
        handler.removeCallbacks(autoHide)
        if (vrPlayer) return
        if (!playerShown) { playerShown = true; updatePlayerPanels() }
        if (theater) handler.postDelayed(autoHide, 3000)
    }

    private fun updatePlayerPanels() {
        if (!theater) { adjustMode = 0; playerShown = true }
        // VR: the controls (and the drag ball) show on pause or a pinch on the picture, and stay until a pinch
        // anywhere else or play resumes.
        // 3 / 4: the bar (and the adjustments) float at the hand — always in VR, and when "浮動" is on.
        val mode = when {
            !playerShown -> 0
            vrPlayer || store.adjustFloating -> if (adjustMode == 0) 3 else 4
            else -> if (adjustMode == 0) 0 else 1
        }
        adjustPanel.wide = mode == 1  // docked under the player bar: two columns at its width
        NativeBridge.nativeSetPlayerPanels(theater && playerShown, mode)
        playerBar.invalidate()
        adjustPanel.invalidate()
    }

    /** Adjust from the player bar or the ⋯ menu: the controls come up with it (it lives in the player card). */
    fun toggleAdjust() {
        if (!theater) return
        adjustMode = if (adjustMode == 0) (if (vrPlayer) 2 else 1) else 0
        playerShown = true
        updatePlayerPanels()
        wakePlayer()
    }
    fun hideAdjust() { adjustMode = 0; updatePlayerPanels() }

    fun toggleAdjustFloating() {
        store.adjustFloating = !store.adjustFloating
        playerBar.showToast(tr(if (store.adjustFloating) "浮動在手前" else "固定在底部"))
        updatePlayerPanels()
    }

    // ---------------------------------------------------------------- formats, view, rotation

    fun chooseVideoFormat(f: Int) {
        current?.let { store.rememberFormat(it.uri.toString(), f) }
        setVideoFormat(f)
    }

    fun setVideoFormat(f: Int) {
        if (f != videoFormat) { view.clear(); pushView() }
        val wasVr = VideoFormat.isImmersive(videoFormat)
        videoFormat = f
        val vr = VideoFormat.isImmersive(f)
        NativeBridge.nativeSetVideoFormat(f)
        if (theater && (vr || wasVr)) {
            adjustMode = if (vr && playback.paused) 2 else 0
            playerShown = true
            updatePlayerPanels()
            wakePlayer()
        }
        playerBar.invalidate()
        adjustPanel.invalidate()
    }

    var rotation = 0
        private set

    fun rotateVideo() {
        rotation = (rotation + 1) % 4
        current?.let { store.rememberRotation(it.uri.toString(), rotation) }
        NativeBridge.nativeSetRotation(rotation)
        playerBar.showToast(if (rotation == 0) tr("原始方向") else tr("旋轉 %d°").format(rotation * 90))
        adjustPanel.invalidate()
    }

    fun stereoValue(id: String): Float {
        val s = store.stereo
        return when (id) { "strength" -> s.strength; "conv" -> s.conv; "smooth" -> s.smooth; "curve" -> s.curve; else -> s.edge }
    }

    private val view = HashMap<String, Float>()
    private val viewDefaults = mapOf("size" to 1f, "shift" to 0f, "zoom" to 1f, "yaw" to 0f, "pitch" to 0f, "swap" to 0f)
    private var windowDistance = 2.1f

    fun adjustValue(id: String): Float = when (id) {
        "strength", "conv", "smooth", "curve", "edge" -> stereoValue(id)
        "distance" -> windowDistance
        else -> view[id] ?: viewDefaults[id] ?: 0f
    }

    fun setAdjustValue(id: String, v: Float) {
        val s = store.stereo
        when (id) {
            "strength" -> store.stereo = s.copy(strength = v)
            "conv" -> store.stereo = s.copy(conv = v)
            "smooth" -> store.stereo = s.copy(smooth = v)
            "curve" -> store.stereo = s.copy(curve = v)
            "edge" -> store.stereo = s.copy(edge = v)
            "distance" -> { NativeBridge.nativeMoveWindow(v - windowDistance); windowDistance = v }
            else -> { view[id] = v; pushView() }
        }
        if (id in setOf("strength", "conv", "smooth", "curve", "edge")) applySettings()
        adjustPanel.invalidate()
    }

    private fun pushView() = NativeBridge.nativeSetView(
        adjustValue("size"), adjustValue("shift"), adjustValue("zoom"), adjustValue("yaw"), adjustValue("pitch"),
        adjustValue("swap") > 0.5f,
    )

    fun onViewChanged(size: Float, zoom: Float, yaw: Float, distance: Float) {
        view["size"] = size; view["zoom"] = zoom; view["yaw"] = yaw
        windowDistance = distance
        if (adjustMode != 0) adjustPanel.invalidate()
    }

    // ---------------------------------------------------------------- ⋯ menu beside the grab bar

    var cinemaMenuOpen = false
        private set

    private fun pushStyle() = NativeBridge.nativeSetCinemaStyle(store.cinemaCurve, store.passDim, 1f, cinemaMenuOpen)

    fun setCinemaMenu(open: Boolean) { cinemaMenuOpen = open; pushStyle(); cinemaMenu.invalidate() }
    fun setCurve(on: Boolean) { store.cinemaCurve = on; pushStyle(); cinemaMenu.invalidate() }
    fun setPassDim(v: Float) { store.passDim = v; pushStyle(); cinemaMenu.invalidate() }
    fun setLamp(v: Float) = Unit

    /** From the grab bar: 0 the ⋯ menu, 1 ✕ (leave the video, back to the library). */
    fun onCinemaCommand(cmd: Int) {
        when (cmd) {
            0 -> setCinemaMenu(!cinemaMenuOpen)
            1 -> { setCinemaMenu(false); if (theater) exitTheater() }
        }
    }

    /**
     * A pinch began (native). The menu and the player bar close when it lands anywhere else.
     * where: 0 player bar, 1 adjust, 3 ⋯ menu; 10 screen, 12 the ⋯ button, 13 anything else, 14 nothing.
     */
    fun onPress(where: Int) {
        if (cinemaMenuOpen && where != 3 && where != 12) setCinemaMenu(false)
        // VR video: a pinch on the picture (14) shows the controls and the ball without pausing; with them up, a
        // pinch anywhere but on them or the ball (15) puts them away again.
        if (vrPlayer) {
            if (where in setOf(0, 1, 3, 12, 15)) return
            playerShown = (where == 14 || where == 10) && !playerShown  // 10: the screen, if the ray caught it
            if (!playerShown) adjustMode = 0
            updatePlayerPanels()
            return
        }
        if (theater && playerShown && !vrPlayer && where !in setOf(0, 1, 3, 10, 12)) {
            handler.removeCallbacks(autoHide)
            adjustMode = 0
            playerShown = false
            updatePlayerPanels()
        }
    }

    // ---------------------------------------------------------------- the screen

    /** Pointer on the screen in its pixels: the library, or taps on the picture. */
    fun onScreenPointer(action: Int, x: Float, y: Float) {
        if (!theater) { library.pointer(action, x, y); return }
        if (action == 0) onPictureTap(x)
    }

    // Taps on the picture (not VR): double-tap left third = back 5 s, right third = forward 5 s, centre = play /
    // pause. A single tap shows or hides the controls once it is clear no second tap follows.
    private var lastTapAt = 0L
    private var lastTapZone = -1
    private var tapStreak = 0
    private val singleTap = Runnable { togglePlayer() }

    private fun onPictureTap(x: Float) {
        val w = videoW
        if (vrPlayer || w <= 0) { togglePlayer(); return }
        val zone = when { x < w / 3f -> 0; x > w * 2f / 3f -> 2; else -> 1 }
        val now = SystemClock.uptimeMillis()
        val again = now - lastTapAt < 320 && zone == lastTapZone
        lastTapAt = now
        lastTapZone = zone
        if (!again) {
            tapStreak = 0
            handler.removeCallbacks(singleTap)
            handler.postDelayed(singleTap, 320)
            return
        }
        handler.removeCallbacks(singleTap)
        tapStreak++
        when (zone) {
            0 -> { mediaCommand("seek", -5.0); playerBar.showToast(tr("−%d 秒").format(5 * tapStreak)) }
            2 -> { mediaCommand("seek", 5.0); playerBar.showToast(tr("+%d 秒").format(5 * tapStreak)) }
            else -> if (tapStreak == 1) { mediaCommand("toggle", 0.0); playerBar.showToast(if (playback.paused) "▶" else "❚❚") }
        }
    }

    // ---------------------------------------------------------------- thumb microgestures

    /** 0 left, 1 right, 2 forward (push), 3 backward (pull), 4 tap, 5 controller menu button. */
    fun onMicrogesture(g: Int) {
        if (g == 5) {
            if (!theater) return
            if (vrPlayer) { mediaCommand("toggle", 0.0); return }
            if (playerShown && adjustMode == 0) { playerShown = false; updatePlayerPanels() } else wakePlayer()
            return
        }
        if (!store.microgestures) return
        // The library is a grid: left / right / push (up) / pull (down) move the selection, a tap plays it.
        if (!theater && library.settings) {
            if (g == 4) library.showSettings(false)
            return
        }
        if (!theater) {
            when (g) {
                0 -> library.step(-1)
                1 -> library.step(1)
                2 -> library.stepRow(-1)
                3 -> library.stepRow(1)
                4 -> library.playSelected()
            }
            return
        }
        // Playing: push / pull = the screen farther / nearer (in VR: a wider / narrower view).
        if (g == 2 || g == 3) {
            if (vrPlayer) {
                val z = adjustValue("zoom")
                setAdjustValue("zoom", (if (g == 2) z / 1.15f else z * 1.15f).coerceIn(0.5f, 2f))
                playerBar.showToast(tr(if (g == 2) "視野 寬" else "視野 窄"))
            } else {
                NativeBridge.nativeMoveWindow(if (g == 2) 0.25f else -0.25f)
                val label = tr(if (g == 2) "畫面 遠" else "畫面 近")
                wakePlayer(); playerBar.showToast(label)
            }
            return
        }
        if (g !in 0..4) return
        val wasHidden = !playerShown
        wakePlayer()
        if (wasHidden && g == 4 && !vrPlayer) return  // the first tap only brings the controls back
        when (g) {
            0 -> { mediaCommand("seek", -5.0); playerBar.showToast(tr("−%d 秒").format(5)) }
            1 -> { mediaCommand("seek", 5.0); playerBar.showToast(tr("+%d 秒").format(5)) }
            4 -> { mediaCommand("toggle", 0.0); playerBar.showToast(if (playback.paused) "▶" else "❚❚") }
        }
    }

    // ---------------------------------------------------------------- settings

    fun applySettings() {
        val s = store.stereo
        NativeBridge.nativeSetStereo(s.strength, s.conv, s.smooth, s.curve, s.edge)
        NativeBridge.nativeSetDepthMode(store.depthMode)
        NativeBridge.nativeSetEnvironment(0)  // passthrough
        NativeBridge.nativeSetPerformance(store.refreshRate, store.foveation, store.perfOverlay, store.pageLayer)
        NativeBridge.nativeSetMicrogestures(store.microgestures)
        pushStyle()
        NativeBridge.nativeSetWindowMode(1, 0f)  // the frameless big screen over passthrough
    }

    fun close() = stopVideo()

    companion object {
        private const val TAG = "DepthVideo"
    }
}
