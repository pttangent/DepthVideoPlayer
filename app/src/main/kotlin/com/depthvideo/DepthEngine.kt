package com.depthvideo

import android.content.Context
import android.graphics.BitmapFactory
import android.os.SystemClock
import android.util.Log
import org.tensorflow.lite.Interpreter
import org.tensorflow.lite.gpu.GpuDelegate
import java.io.FileInputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.channels.FileChannel
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Depth for web media, one job at a time on a background thread.
 *
 * Each media element can name its depth source (data-depth on the page):
 *  - a PNG path: depth computed offline (comparison pages),
 *  - "live:midas" / "live:dav2": an on-device model (LiteRT, GPU delegate),
 *  - "none": no depth (plain 2D).
 * Without one, videos use MiDaS small (fast) and images use Depth Anything V2 Small (better detail).
 *
 * Input: the renderer's RGBA crop at CROP_W x CROP_H (bottom row first, GL order).
 * Output: 8-bit relative inverse depth (255 = near), top row first, at the model's resolution.
 */
class DepthEngine(context: Context) {
    // Read by the performance overlay.
    @Volatile var lastMs = 0L
    @Volatile var lastRunAt = 0L
    @Volatile var perfCount = 0


    private class Model(val name: String, val w: Int, val h: Int, val interpreter: Interpreter, val gpu: Boolean) {
        val input: ByteBuffer = ByteBuffer.allocateDirect(4 * w * h * 3).order(ByteOrder.nativeOrder())
        val output: ByteBuffer = ByteBuffer.allocateDirect(4 * w * h).order(ByteOrder.nativeOrder())
        var resampled: FloatArray? = null
        var runs = 0
        var totalMs = 0L
    }

    private class State(var depth: FloatArray, var lo: Float, var hi: Float)

    private val app = context.applicationContext
    private val executor = Executors.newSingleThreadExecutor { r ->
        Thread(r, "depth").apply { priority = Thread.NORM_PRIORITY - 1 }
    }
    private val busy = AtomicBoolean(false)
    private val models = HashMap<String, Model>()
    private val delegates = ArrayList<GpuDelegate>()
    private val sources = ConcurrentHashMap<Int, String>()
    private val precomputedCache = ConcurrentHashMap<String, Pair<ByteArray, IntArray>>()
    private val history = HashMap<Int, State>()
    private val crop = FloatArray(CROP_W * CROP_H * 3)  // normalised RGB, top row first

    // Models load on first use, not at start-up: compiling the GPU programs takes seconds and competed with the
    // browser's own start (the app stuttered while opening). Only 2D->3D and the 3D tuning page need them.
    private val assets = mapOf("dav2" to "models/depth_anything_v2_small_350x196_fp16.tflite",
        "midas" to "models/midas_small_256_fp16.tflite")
    private val loading = java.util.Collections.newSetFromMap(ConcurrentHashMap<String, Boolean>())

    private fun load(name: String, asset: String) {
        val t0 = SystemClock.uptimeMillis()
        val buf = app.assets.openFd(asset).use { fd ->
            FileInputStream(fd.fileDescriptor).channel.map(FileChannel.MapMode.READ_ONLY, fd.startOffset, fd.declaredLength)
        }
        var gpu = true
        val interp = try {
            val d = GpuDelegate(
                GpuDelegate.Options()
                    .setPrecisionLossAllowed(true)
                    .setInferencePreference(GpuDelegate.Options.INFERENCE_PREFERENCE_SUSTAINED_SPEED)
            )
            delegates += d
            Interpreter(buf, Interpreter.Options().addDelegate(d).setNumThreads(2))
        } catch (t: Throwable) {
            Log.w(TAG, "$name: GPU delegate failed, using CPU", t)
            gpu = false
            Interpreter(buf, Interpreter.Options().setNumThreads(4))
        }
        val shape = interp.getInputTensor(0).shape()  // NHWC
        models[name] = Model(name, shape[2], shape[1], interp, gpu)
        Log.i(TAG, "$name loaded (${shape[2]}x${shape[1]}, ${if (gpu) "GPU" else "CPU"}) in ${SystemClock.uptimeMillis() - t0} ms")
    }

    /** Depth source for media `id`: a PNG asset path, "live:midas", "live:dav2" or "none". */
    fun setSource(id: Int, source: String) {
        sources[id] = source
    }

    /** Render thread. Returns false only when it should try again later (busy / loading). */
    fun submit(id: Int, rgba: ByteBuffer, width: Int, height: Int, video: Boolean): Boolean {
        val source = sources[id] ?: "live:midas"
        when {
            source == "none" -> {  // stays flat
                NativeBridge.nativeDepthIdle()
                return true
            }
            !source.startsWith("live:") -> {
                val d = loadPrecomputed(source) ?: run { NativeBridge.nativeDepthIdle(); return true }
                NativeBridge.nativeDepthResult(id, d.first, d.second[0], d.second[1])
                return true
            }
        }
        if (width != CROP_W || height != CROP_H) return false
        if (!busy.compareAndSet(false, true)) return false
        val name = source.removePrefix("live:")
        val model = models[name]
        if (model == null) {
            // Load it on the depth thread (GPU delegates are bound to the thread that creates them).
            val asset = assets[name]
            if (asset != null && loading.add(name)) executor.execute { load(name, asset); busy.set(false) }
            else busy.set(false)
            if (asset == null) NativeBridge.nativeDepthIdle()
            return false
        }
        // Only copy on the render thread; normalisation and resampling happen on the depth thread.
        rgba.rewind()
        rgba.get(rawCrop, 0, CROP_W * CROP_H * 4)
        executor.execute {
            prepare(model)
            run(id, model, video)
        }
        return true
    }

    private val rawCrop = ByteArray(CROP_W * CROP_H * 4)
    private var rateStart = 0L
    private var rateCount = 0

    /** ImageNet normalisation of the crop (rows flipped: GL readback is bottom-up), then the model's input. */
    private fun prepare(m: Model) {
        var o = 0
        for (y in 0 until CROP_H) {
            var p = (CROP_H - 1 - y) * CROP_W * 4
            for (x in 0 until CROP_W) {
                crop[o++] = ((rawCrop[p].toInt() and 0xff) * INV_STD_R) - MEAN_R
                crop[o++] = ((rawCrop[p + 1].toInt() and 0xff) * INV_STD_G) - MEAN_G
                crop[o++] = ((rawCrop[p + 2].toInt() and 0xff) * INV_STD_B) - MEAN_B
                p += 4
            }
        }
        fillInput(m)
    }

    /** Bilinear resample of the normalised crop into the model's NHWC input. */
    private fun fillInput(m: Model) {
        m.input.rewind()
        val fb = m.input.asFloatBuffer()
        if (m.w == CROP_W && m.h == CROP_H) {
            fb.put(crop)
            return
        }
        val out = m.resampled ?: FloatArray(m.w * m.h * 3).also { m.resampled = it }
        var o = 0
        val sx = (CROP_W - 1).toFloat() / (m.w - 1)
        val sy = (CROP_H - 1).toFloat() / (m.h - 1)
        for (y in 0 until m.h) {
            val fy = y * sy
            val y0 = fy.toInt()
            val y1 = minOf(y0 + 1, CROP_H - 1)
            val wy = fy - y0
            for (x in 0 until m.w) {
                val fx = x * sx
                val x0 = fx.toInt()
                val x1 = minOf(x0 + 1, CROP_W - 1)
                val wx = fx - x0
                for (c in 0 until 3) {
                    val a = crop[(y0 * CROP_W + x0) * 3 + c]
                    val b = crop[(y0 * CROP_W + x1) * 3 + c]
                    val cc = crop[(y1 * CROP_W + x0) * 3 + c]
                    val d = crop[(y1 * CROP_W + x1) * 3 + c]
                    out[o++] = (a + (b - a) * wx) * (1 - wy) + (cc + (d - cc) * wx) * wy
                }
            }
        }
        fb.put(out)
    }

    private fun run(id: Int, m: Model, video: Boolean) {
        try {
            val t0 = SystemClock.uptimeMillis()
            m.input.rewind()
            m.output.rewind()
            m.interpreter.run(m.input, m.output)
            val ms = SystemClock.uptimeMillis() - t0
            m.output.rewind()
            val depth = FloatArray(m.w * m.h)
            m.output.asFloatBuffer().get(depth)
            NativeBridge.nativeDepthResult(id, normalise(id, depth, m.w, m.h, video), m.w, m.h)
            m.runs++
            m.totalMs += ms
            lastMs = ms
            lastRunAt = SystemClock.uptimeMillis()
            perfCount++
            val now = SystemClock.uptimeMillis()
            if (video) {
                if (rateStart == 0L) rateStart = now
                rateCount++
                if (now - rateStart >= 5000) {
                    Log.i(TAG, "${m.name}: ${"%.1f".format(rateCount * 1000f / (now - rateStart))} depth updates/s")
                    rateStart = now; rateCount = 0
                }
            }
            if (m.runs <= 3 || m.runs % 50 == 0)
                Log.i(TAG, "${m.name} ${m.w}x${m.h} in $ms ms (avg ${m.totalMs / m.runs} ms, ${if (m.gpu) "GPU" else "CPU"}, video=$video)")
        } catch (t: Throwable) {
            Log.e(TAG, "Inference failed (${m.name})", t)
        } finally {
            busy.set(false)
        }
    }

    private fun loadPrecomputed(path: String): Pair<ByteArray, IntArray>? = precomputedCache[path] ?: try {
        val bmp = app.assets.open(path).use { BitmapFactory.decodeStream(it) }
        val px = IntArray(bmp.width * bmp.height)
        bmp.getPixels(px, 0, bmp.width, 0, 0, bmp.width, bmp.height)
        val grey = ByteArray(px.size) { (px[it] and 0xff).toByte() }
        Pair(grey, intArrayOf(bmp.width, bmp.height)).also { precomputedCache[path] = it }
    } catch (t: Throwable) {
        Log.e(TAG, "Precomputed depth $path failed", t)
        null
    }

    /**
     * Robust per-element range (2nd..98th percentile from a histogram, no sort); video: exponential
     * moving average over time. Spatial smoothing is done by the renderer (depth mip levels).
     */
    private fun normalise(id: Int, depth: FloatArray, w: Int, h: Int, video: Boolean): ByteArray {
        var mn = Float.MAX_VALUE
        var mx = -Float.MAX_VALUE
        for (v in depth) { if (v < mn) mn = v; if (v > mx) mx = v }
        val span = (mx - mn).coerceAtLeast(1e-6f)
        val hist = IntArray(256)
        var i = 0
        while (i < depth.size) { hist[(((depth[i] - mn) / span) * 255f).toInt().coerceIn(0, 255)]++; i += 3 }
        val total = (depth.size + 2) / 3
        var lo = mn
        var hi = mx
        var acc = 0
        var loSet = false
        for (b in 0 until 256) {
            acc += hist[b]
            if (!loSet && acc >= total * 0.02f) { lo = mn + span * b / 255f; loSet = true }
            if (acc >= total * 0.98f) { hi = mn + span * (b + 1) / 255f; break }
        }
        var d = depth
        if (video) {
            val prev = history[id]
            if (prev != null && prev.depth.size == depth.size) {
                lo = 0.8f * prev.lo + 0.2f * lo
                hi = 0.8f * prev.hi + 0.2f * hi
                val blended = prev.depth
                for (k in depth.indices) blended[k] = 0.6f * blended[k] + 0.4f * depth[k]
                d = blended
                prev.lo = lo; prev.hi = hi
            } else {
                history[id] = State(depth.copyOf(), lo, hi)
            }
        }
        val scale = 255f / (hi - lo).coerceAtLeast(1e-6f)
        return ByteArray(d.size) { ((d[it] - lo) * scale).coerceIn(0f, 255f).toInt().toByte() }
    }

    companion object {
        private const val TAG = "DepthEngine"
        const val CROP_W = 350  // renderer crop (must match DepthStage::kInputW/H)
        const val CROP_H = 196
        private const val INV_STD_R = 1f / (255f * 0.229f)
        private const val INV_STD_G = 1f / (255f * 0.224f)
        private const val INV_STD_B = 1f / (255f * 0.225f)
        private const val MEAN_R = 0.485f / 0.229f
        private const val MEAN_G = 0.456f / 0.224f
        private const val MEAN_B = 0.406f / 0.225f
    }
}
