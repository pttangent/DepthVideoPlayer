package com.depthvideo

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject

/** Settings, bookmarks and history, persisted in SharedPreferences. UI thread only. */
class Store(context: Context) {
    private val prefs = context.getSharedPreferences("depthvideo", Context.MODE_PRIVATE)

    // ---- settings
    var environment: Int
        get() = prefs.getInt("environment", 0)
        set(v) = prefs.edit().putInt("environment", v).apply()
    // 1 = fullscreen video only (default), 2 = off. ("Everywhere" was removed; the 3D tuning page always shows 3D.)
    var depthMode: Int
        get() = prefs.getInt("depthMode", 1).coerceIn(1, 2)
        set(v) = prefs.edit().putInt("depthMode", v).apply()
    var searchEngine: String
        get() = prefs.getString("searchEngine", "google")!!
        set(v) = prefs.edit().putString("searchEngine", v).apply()
    var homePage: String
        get() = prefs.getString("homePage", "")!!  // empty = new tab page
        set(v) = prefs.edit().putString("homePage", v).apply()
    /** UI language: "auto" (the system's) or en / ja / ko / zh. */
    var language: String
        get() = prefs.getString("language", I18n.AUTO)!!
        set(v) = prefs.edit().putString("language", v).apply()
    var microgestures: Boolean
        get() = prefs.getBoolean("microgestures", true)
        set(v) = prefs.edit().putBoolean("microgestures", v).apply()
    var pageW: Int
        get() = prefs.getInt("pageW", 2560)
        set(v) = prefs.edit().putInt("pageW", v).apply()
    var pageH: Int
        get() = prefs.getInt("pageH", 1536)
        set(v) = prefs.edit().putInt("pageH", v).apply()
    // ---- performance (docs/DESIGN.md §8)
    var refreshRate: Int
        get() = prefs.getInt("refreshRate", 90)
        set(v) = prefs.edit().putInt("refreshRate", v).apply()
    var foveation: Int
        get() = prefs.getInt("foveation", 2)
        set(v) = prefs.edit().putInt("foveation", v.coerceIn(0, 3)).apply()
    var perfOverlay: Boolean
        get() = prefs.getBoolean("perfOverlay", false)
        set(v) = prefs.edit().putBoolean("perfOverlay", v).apply()
    var pageLayer: Boolean
        get() = prefs.getBoolean("pageLayer", true)
        set(v) = prefs.edit().putBoolean("pageLayer", v).apply()
    // Video rotation (quarter turns) per page.
    fun rotationFor(url: String): Int = org.json.JSONObject(prefs.getString("rotation", "{}") ?: "{}").optInt(url, 0)

    fun rememberRotation(url: String, r: Int) {
        val o = org.json.JSONObject(prefs.getString("rotation", "{}") ?: "{}")
        if (r == 0) o.remove(url) else o.put(url, r)
        while (o.length() > 200) o.remove(o.keys().next())
        prefs.edit().putString("rotation", o.toString()).apply()
    }

    // Page zoom per site (host).
    fun zoomFor(url: String): Float {
        val host = android.net.Uri.parse(url).host ?: return 1f
        return org.json.JSONObject(prefs.getString("zoom", "{}") ?: "{}").optDouble(host, 1.0).toFloat()
    }

    fun rememberZoom(url: String, z: Float) {
        val host = android.net.Uri.parse(url).host ?: return
        val o = org.json.JSONObject(prefs.getString("zoom", "{}") ?: "{}")
        if (z == 1f) o.remove(host) else o.put(host, z.toDouble())
        prefs.edit().putString("zoom", o.toString()).apply()
    }

    // Downloads: newest first, at most 100.
    val downloads: org.json.JSONArray get() = org.json.JSONArray(prefs.getString("downloads", "[]"))

    @Synchronized
    fun addDownload(name: String, uri: String, bytes: Long) {
        val a = downloads
        val n = org.json.JSONArray().put(org.json.JSONObject().put("name", name).put("uri", uri).put("bytes", bytes)
            .put("time", System.currentTimeMillis()))
        for (i in 0 until minOf(a.length(), 99)) n.put(a.get(i))
        prefs.edit().putString("downloads", n.toString()).apply()
    }

    // H9: format chosen per page (host + path), at most 200 entries.
    fun formatFor(url: String): Int? {
        val o = org.json.JSONObject(prefs.getString("formats", "{}") ?: "{}")
        val k = formatKey(url)
        return if (o.has(k)) o.getInt(k) else null
    }

    fun rememberFormat(url: String, f: Int) {
        val o = org.json.JSONObject(prefs.getString("formats", "{}") ?: "{}")
        o.put(formatKey(url), f)
        while (o.length() > 200) o.remove(o.keys().next())
        prefs.edit().putString("formats", o.toString()).apply()
    }

    private fun formatKey(url: String): String = try {
        val u = android.net.Uri.parse(url)
        // YouTube and similar keep the video in the query: keep it, drop the time and tracking bits.
        val v = u.getQueryParameter("v")
        (u.host ?: "") + (u.path ?: "") + (if (v != null) "?v=$v" else "")
    } catch (e: Exception) { url }

    // Videos that start playing open in the Depth player (Aloha-style).
    var autoPlayer: Boolean
        get() = prefs.getBoolean("autoPlayer", true)
        set(v) = prefs.edit().putBoolean("autoPlayer", v).apply()
    // Cinema quick menu: curved screen, passthrough brightness while watching (0 = full, 0.95 = almost black), picture brightness.
    // Window mode: 0 window, 1 Focus, 2 Theater. Theater lamp brightness.
    var winMode: Int
        get() = prefs.getInt("winMode", 0)
        set(v) = prefs.edit().putInt("winMode", v.coerceIn(0, 2)).apply()
    var lampLevel: Float
        get() = prefs.getFloat("lampLevel", 0.7f)
        set(v) = prefs.edit().putFloat("lampLevel", v.coerceIn(0f, 1f)).apply()
    // Page size (pixels) in Focus (1) and Theater (2): the user drags the corners to change its shape.
    fun modeW(m: Int) = prefs.getInt("modeW$m", 2304)
    fun modeH(m: Int) = prefs.getInt("modeH$m", 1296)
    fun setModeSize(m: Int, w: Int, h: Int) = prefs.edit().putInt("modeW$m", w).putInt("modeH$m", h).apply()
    var cinemaCurve: Boolean
        get() = prefs.getBoolean("cinemaCurve", false)
        set(v) = prefs.edit().putBoolean("cinemaCurve", v).apply()
    var passDim: Float
        get() = prefs.getFloat("passDim", 0.6f)
        set(v) = prefs.edit().putFloat("passDim", v.coerceIn(0f, 0.95f)).apply()
    var screenBright: Float
        get() = prefs.getFloat("screenBright", 1f)
        set(v) = prefs.edit().putFloat("screenBright", v.coerceIn(0.4f, 1.5f)).apply()
    var adBlock: Boolean
        get() = prefs.getBoolean("adBlock", false)
        set(v) = prefs.edit().putBoolean("adBlock", v).apply()
    var adjustFloating: Boolean
        get() = prefs.getBoolean("adjustFloating", false)
        set(v) = prefs.edit().putBoolean("adjustFloating", v).apply()
    var renderScale: Float
        get() = prefs.getFloat("renderScale", 1.2f)
        set(v) = prefs.edit().putFloat("renderScale", v).apply()

    data class Stereo(val strength: Float, val conv: Float, val smooth: Float, val curve: Float, val edge: Float)

    var stereo: Stereo
        get() = Stereo(
            prefs.getFloat("st.strength", 0.7f), prefs.getFloat("st.conv", 1.0f), prefs.getFloat("st.smooth", 4.0f),
            prefs.getFloat("st.curve", 1.5f), prefs.getFloat("st.edge", 0.02f),
        )
        set(s) = prefs.edit().putFloat("st.strength", s.strength).putFloat("st.conv", s.conv)
            .putFloat("st.smooth", s.smooth).putFloat("st.curve", s.curve).putFloat("st.edge", s.edge).apply()

    fun settingsJson(): JSONObject {
        val s = stereo
        return JSONObject()
            .put("environment", environment).put("depthMode", depthMode).put("searchEngine", searchEngine)
            .put("homePage", homePage).put("renderScale", renderScale.toDouble()).put("microgestures", microgestures)
            .put("strength", s.strength.toDouble()).put("conv", s.conv.toDouble()).put("smooth", s.smooth.toDouble())
            .put("curve", s.curve.toDouble()).put("edge", s.edge.toDouble())
            .put("refreshRate", refreshRate).put("foveation", foveation).put("perfOverlay", perfOverlay)
            .put("pageLayer", pageLayer).put("adjustFloating", adjustFloating).put("adBlock", adBlock).put("autoPlayer", autoPlayer)
    }

    fun searchUrl(query: String): String {
        val q = android.net.Uri.encode(query)
        return when (searchEngine) {
            "bing" -> "https://www.bing.com/search?q=$q"
            "duckduckgo" -> "https://duckduckgo.com/?q=$q"
            "baidu" -> "https://www.baidu.com/s?wd=$q"
            else -> "https://www.google.com/search?q=$q"
        }
    }

    // ---- bookmarks and history: JSON arrays of {url, title, time}
    private fun list(key: String) = JSONArray(prefs.getString(key, "[]"))
    private fun save(key: String, a: JSONArray) = prefs.edit().putString(key, a.toString()).apply()

    val bookmarks: JSONArray get() = list("bookmarks")
    val history: JSONArray get() = list("history")

    fun isBookmarked(url: String): Boolean {
        val a = bookmarks
        for (i in 0 until a.length()) if (a.getJSONObject(i).optString("url") == url) return true
        return false
    }

    fun toggleBookmark(url: String, title: String): Boolean {
        val a = bookmarks
        for (i in 0 until a.length()) {
            if (a.getJSONObject(i).optString("url") == url) {
                a.remove(i)
                save("bookmarks", a)
                return false
            }
        }
        a.put(JSONObject().put("url", url).put("title", title).put("time", System.currentTimeMillis()))
        save("bookmarks", a)
        return true
    }

    fun removeBookmark(url: String) {
        val a = bookmarks
        for (i in a.length() - 1 downTo 0) if (a.getJSONObject(i).optString("url") == url) a.remove(i)
        save("bookmarks", a)
    }

    fun addHistory(url: String, title: String) {
        if (!url.startsWith("http")) return
        val old = history
        val a = JSONArray().put(JSONObject().put("url", url).put("title", title).put("time", System.currentTimeMillis()))
        for (i in 0 until old.length()) {
            if (a.length() >= 300) break
            val o = old.getJSONObject(i)
            if (o.optString("url") != url) a.put(o)
        }
        save("history", a)
    }

    fun updateHistoryTitle(url: String, title: String) {
        val a = history
        if (a.length() > 0 && a.getJSONObject(0).optString("url") == url) {
            a.getJSONObject(0).put("title", title)
            save("history", a)
        }
    }

    fun clearHistory() = save("history", JSONArray())
}
