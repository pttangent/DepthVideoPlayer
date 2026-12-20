package com.depthvideo

/** Calls into libdepthvideo.so (native render thread state; all thread-safe). */
object NativeBridge {
    /**
     * Visible media on the page, 7 floats each: id, isVideo, isPlaying, x, y, w, h (page pixels, top-left origin).
     */
    @JvmStatic external fun nativeSetMedia(data: FloatArray, count: Int)

    /** Page surface size in pixels; theater = cinema mode (panel takes the video's aspect, toolbar shrinks). */
    @JvmStatic external fun nativeSetPageLayout(width: Int, height: Int, theater: Boolean)

    /** Stereo tuning: strength (x), convergence 0..1, depth smoothing (mip LOD), near curve (gamma), edge fade. */
    @JvmStatic external fun nativeSetStereo(strength: Float, convergence: Float, smooth: Float, curve: Float, edge: Float)

    /** A submitted job finished without producing depth (plain 2D / missing source). */
    @JvmStatic external fun nativeDepthIdle()

    /** 8-bit depth for media `id`, row 0 = top, 255 = near. */
    @JvmStatic external fun nativeDepthResult(id: Int, depth: ByteArray, width: Int, height: Int)

    @JvmStatic external fun nativeSetKeyboardVisible(visible: Boolean)

    /** 0 passthrough, 1 black, 2 panorama photo, 3 procedural valley. */
    @JvmStatic external fun nativeSetEnvironment(mode: Int)

    /** 3D conversion: 0 all images and videos, 1 fullscreen video only, 2 off. */
    @JvmStatic external fun nativeSetDepthMode(mode: Int)

    /** Player bar and adjust panel (0 hidden, 1 docked, 2 in front of the hand). */
    @JvmStatic external fun nativeSetPlayerPanels(player: Boolean, adjustMode: Int)

    /** VideoFormat.* for cinema mode / stream. */
    @JvmStatic external fun nativeSetVideoFormat(format: Int)

    /** Cinema view: screen size scale, SBS/TB disparity shift, VR zoom, yaw/pitch (degrees), swapped eyes. */
    @JvmStatic external fun nativeSetView(size: Float, shift: Float, zoom: Float, yaw: Float, pitch: Float, swap: Boolean)

    /** Performance: refresh rate (Hz, 0 = highest), foveation 0-3, overlay, page as a compositor layer. */
    @JvmStatic external fun nativeSetPerformance(refreshHz: Int, foveation: Int, overlay: Boolean, pageLayer: Boolean)

    /** The video MediaPlayer decodes into the video surface (0 x 0 = none). */
    @JvmStatic external fun nativeSetExternalVideo(on: Boolean, width: Int, height: Int)

    /** Thumb gestures (and the thumb press-and-hold) on or off. */
    @JvmStatic external fun nativeSetMicrogestures(on: Boolean)

    @JvmStatic external fun nativeDebugNudge(dy: Float)

    /** Window mode (0 window, 1 Focus, 2 Theater) and the theater lamps' brightness 0-1. */
    @JvmStatic external fun nativeSetWindowMode(mode: Int, lamp: Float)

    /** Cinema style: curved screen, passthrough dimming 0-0.95, picture brightness, quick menu shown. */
    @JvmStatic external fun nativeSetCinemaStyle(curve: Boolean, passDim: Float, bright: Float, menu: Boolean)

    /** Cinema picture turned by quarter turns clockwise (0-3). */
    @JvmStatic external fun nativeSetRotation(quarterTurns: Int)

    /** Push the window away from (+) or toward (−) the head, metres. */
    @JvmStatic external fun nativeMoveWindow(delta: Float)

    /** Show stereo regardless of the depth mode (the 3D tuning page). */
    @JvmStatic external fun nativeSetDepthForce(force: Boolean)

    /** Equirectangular RGBA panorama for environment 2. */
    @JvmStatic external fun nativeSetPanorama(rgba: ByteArray, width: Int, height: Int)

}
