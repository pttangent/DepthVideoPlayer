package com.depthvideo

import android.Manifest
import android.app.NativeActivity
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.graphics.SurfaceTexture
import android.os.Bundle
import android.view.Surface
import java.nio.ByteBuffer

/**
 * Hosts the OpenXR render loop (native code in libdepthvideo.so, entry point android_main).
 *
 * The native render thread owns the GL textures. It asks this class for SurfaceTextures bound to them; the
 * library, the panels and the video (MediaPlayer) draw into those surfaces.
 */
class MainActivity : NativeActivity() {

    private lateinit var player: Player
    private lateinit var depth: DepthEngine
    private var debugReceiver: BroadcastReceiver? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        System.loadLibrary("depthvideo")
        instance = this
        super.onCreate(savedInstanceState)

        depth = DepthEngine(this)
        player = Player(this, Store(this), depth)

        if (checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED)
            requestPermissions(arrayOf(Manifest.permission.READ_EXTERNAL_STORAGE), 1)

        // Test hook: adb shell am broadcast -a com.depthvideo.DEBUG --ei gesture 1 | --ei format 1 | --ez library true
        // Debug builds only: a release must not take commands from other apps.
        if (BuildConfig.DEBUG) debugReceiver = object : BroadcastReceiver() {
            override fun onReceive(context: Context, intent: Intent) {
                if (intent.hasExtra("gesture")) player.onMicrogesture(intent.getIntExtra("gesture", 4))
                if (intent.hasExtra("format")) player.setVideoFormat(intent.getIntExtra("format", 0))
                if (intent.getBooleanExtra("rotate", false)) player.rotateVideo()
                if (intent.getBooleanExtra("adjust", false)) player.toggleAdjust()
                intent.getStringExtra("lang")?.let { player.setLanguage(it) }
                if (intent.hasExtra("settings")) player.library.showSettings(intent.getBooleanExtra("settings", true))
                if (intent.hasExtra("tapX")) { val x = intent.getFloatExtra("tapX", 0f); val y = intent.getFloatExtra("tapY", 0f); player.onScreenPointer(0, x, y); player.onScreenPointer(2, x, y) }
                if (intent.hasExtra("cinemacmd")) player.onCinemaCommand(intent.getIntExtra("cinemacmd", 0))
                if (intent.hasExtra("curve")) player.setCurve(intent.getBooleanExtra("curve", false))
                if (intent.getBooleanExtra("library", false)) player.exitTheater()
                if (intent.getBooleanExtra("reload", false)) player.library.reload()
                if (intent.hasExtra("resizeW")) player.onPageResize(intent.getIntExtra("resizeW", 2304), intent.getIntExtra("resizeH", 1296))
            }
        }
        @Suppress("UnspecifiedRegisterReceiverFlag")
        debugReceiver?.let { registerReceiver(it, IntentFilter("com.depthvideo.DEBUG")) }
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, results: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, results)
        player.library.reload()
    }

    override fun onDestroy() {
        debugReceiver?.let { unregisterReceiver(it) }
        player.close()
        super.onDestroy()
    }

    companion object {
        // Surface kinds, must match xr_app.cpp.
        private const val KIND_PAGE = 0
        private const val KIND_TOOLBAR = 1
        private const val KIND_STREAM = 3
        private const val KIND_PLAYER = 4
        private const val KIND_ADJUST = 5
        private const val KIND_PERF = 6
        private const val KIND_CINEMA_MENU = 9

        @Volatile
        private lateinit var instance: MainActivity

        private fun ui(block: (Player) -> Unit) { val a = instance; a.runOnUiThread { block(a.player) } }

        /** Called from the render thread with its GL context current. */
        @JvmStatic
        fun createSurfaceTexture(texture: Int, width: Int, height: Int, kind: Int): SurfaceTexture {
            val st = SurfaceTexture(texture)
            st.setDefaultBufferSize(width, height)
            val surface = Surface(st)
            ui { p ->
                when (kind) {
                    KIND_PAGE -> p.attachPage(surface, st)
                    KIND_TOOLBAR -> p.toolbar.attachSurface(surface, width, height)
                    KIND_STREAM -> p.videoSurface = surface
                    KIND_PLAYER -> p.playerBar.attachSurface(surface, width, height)
                    KIND_ADJUST -> p.adjustPanel.attachSurface(surface, width, height)
                    KIND_PERF -> p.perfOverlay.attachSurface(surface, width, height)
                    KIND_CINEMA_MENU -> p.cinemaMenu.attachSurface(surface, width, height)
                }
            }
            return st
        }

        /** Eye-buffer supersampling, read once by the render thread at start-up. */
        @JvmStatic
        fun renderScale(): Float =
            instance.getSharedPreferences("depthvideo", Context.MODE_PRIVATE).getFloat("renderScale", 1.2f)

        /** Pointer on the big screen, in its pixels. action: 0 down, 1 move, 2 up. */
        @JvmStatic fun onPagePointer(action: Int, x: Float, y: Float) = ui { it.onScreenPointer(action, x, y) }

        @JvmStatic fun onToolbarPointer(action: Int, x: Float, y: Float) = ui { it.toolbar.pointer(action, x, y) }

        /** Pointer on a floating panel, in its pixels. */
        @JvmStatic
        fun onPanelPointer(kind: Int, action: Int, x: Float, y: Float) = ui { p ->
            when (kind) {
                KIND_PLAYER -> p.playerBar.pointer(action, x, y)
                KIND_ADJUST -> p.adjustPanel.pointer(action, x, y)
                KIND_CINEMA_MENU -> p.cinemaMenu.pointer(action, x, y)
            }
        }

        @JvmStatic fun onPerfStats(json: String) = ui { it.perfOverlay.update(json) }
        @JvmStatic fun onPress(where: Int) = ui { it.onPress(where) }
        @JvmStatic fun onCinemaCommand(cmd: Int) = ui { it.onCinemaCommand(cmd) }
        @JvmStatic fun onPageResize(w: Int, h: Int) = ui { it.onPageResize(w, h) }
        @JvmStatic fun onViewChanged(size: Float, zoom: Float, yaw: Float, distance: Float) =
            ui { it.onViewChanged(size, zoom, yaw, distance) }
        @JvmStatic fun onMicrogesture(gesture: Int) = ui { it.onMicrogesture(gesture) }

        // Looked up by the shared native code; this app has no keyboard, side windows or theater lamps.
        @JvmStatic fun onKeyboardPointer(action: Int, x: Float, y: Float) = Unit
        @JvmStatic fun onSidePointer(slot: Int, action: Int, x: Float, y: Float) = Unit
        @JvmStatic fun onSideCommand(slot: Int, cmd: Int) = Unit
        @JvmStatic fun onLampLevel(level: Float) = Unit

        /** Render thread: a width x height RGBA crop of the video (GL row order). False if the engine is busy. */
        @JvmStatic
        fun submitDepth(id: Int, rgba: ByteBuffer, width: Int, height: Int, video: Boolean): Boolean =
            instance.depth.submit(id, rgba, width, height, video)
    }
}
