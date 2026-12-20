package com.depthvideo

import java.util.Locale

/**
 * UI text in four languages: English, Japanese, Korean and Traditional Chinese. Keys are the Traditional Chinese
 * text (the language the UI was written in), so the code stays readable: tr("影片庫"). Placeholders use %d / %s.
 * The language follows the system unless one is picked in Settings.
 */
object I18n {
    const val AUTO = "auto"
    val languages = listOf("en", "ja", "ko", "zh")
    val nativeNames = mapOf("en" to "English", "ja" to "日本語", "ko" to "한국어", "zh" to "繁體中文")

    /** Language in use: "en", "ja", "ko" or "zh". */
    var lang = "en"
        private set

    fun apply(choice: String) {
        lang = if (choice in languages) choice else systemLanguage()
    }

    private fun systemLanguage(): String = when (Locale.getDefault().language) {
        "zh" -> "zh"
        "ja" -> "ja"
        "ko" -> "ko"
        else -> "en"
    }

    fun tr(zh: String): String {
        if (lang == "zh") return zh
        val row = table[zh] ?: return zh
        return when (lang) { "ja" -> row[1]; "ko" -> row[2]; else -> row[0] }
    }

    // zh -> [en, ja, ko]
    private val table: Map<String, Array<String>> = mapOf(
        // Library
        "頭顯裡還沒有影片。把影片放進 Movies 或 Download 資料夾後，按「重新整理」。" to arrayOf(
            "No videos on this headset yet. Copy videos into Movies or Download, then press Refresh.",
            "ヘッドセットに動画がありません。Movies または Download フォルダに動画を入れて「更新」を押してください。",
            "헤드셋에 동영상이 없습니다. Movies 또는 Download 폴더에 동영상을 넣은 뒤 '새로고침'을 누르세요."),
        "需要「檔案與媒體」權限才能列出影片。" to arrayOf(
            "Allow access to files and media to list your videos.",
            "動画を表示するには「ファイルとメディア」へのアクセスを許可してください。",
            "동영상을 표시하려면 '파일 및 미디어' 접근을 허용하세요."),
        "%d 部影片" to arrayOf("%d videos", "%d 本の動画", "동영상 %d개"),
        "重新整理" to arrayOf("Refresh", "更新", "새로고침"),
        "設定" to arrayOf("Settings", "設定", "설정"),
        "拇指：左右滑＝左右　前推／後拉＝上下　點一下＝播放" to arrayOf(
            "Thumb: swipe left / right · push / pull = up / down · tap = play",
            "親指：左右スワイプ＝左右　前後に押す＝上下　タップ＝再生",
            "엄지: 좌우 스와이프 = 좌우 · 앞뒤로 밀기 = 위아래 · 탭 = 재생"),
        // Formats
        "3D 左右" to arrayOf("3D SBS", "3D 左右", "3D 좌우"),
        "3D 上下" to arrayOf("3D TB", "3D 上下", "3D 상하"),
        "VR180 上下" to arrayOf("VR180 TB", "VR180 上下", "VR180 상하"),
        "360° 上下" to arrayOf("360° TB", "360° 上下", "360° 상하"),
        "360° 左右" to arrayOf("360° SBS", "360° 左右", "360° 좌우"),
        // Player bar
        "旋轉" to arrayOf("Rotate", "回転", "회전"),
        "影片庫" to arrayOf("Library", "ライブラリ", "라이브러리"),
        "浮動" to arrayOf("Float", "フロート", "플로팅"),
        "−%d 秒" to arrayOf("−%d s", "−%d 秒", "−%d초"),
        "+%d 秒" to arrayOf("+%d s", "+%d 秒", "+%d초"),
        // Adjust panel
        "立體強度" to arrayOf("Depth", "立体感", "입체감"),
        "螢幕平面" to arrayOf("Screen plane", "スクリーン面", "화면 평면"),
        "深度平滑" to arrayOf("Smoothing", "なめらかさ", "부드러움"),
        "近景曲線" to arrayOf("Near curve", "近景カーブ", "근경 곡선"),
        "邊緣過渡" to arrayOf("Edge blend", "エッジのぼかし", "가장자리 전환"),
        "畫面大小" to arrayOf("Size", "サイズ", "크기"),
        "距離" to arrayOf("Distance", "距離", "거리"),
        "視差偏移" to arrayOf("Parallax", "視差", "시차"),
        "視野縮放" to arrayOf("Field of view", "視野", "시야"),
        "水平旋轉" to arrayOf("Turn", "水平回転", "수평 회전"),
        "上下傾斜" to arrayOf("Tilt", "上下の傾き", "상하 기울기"),
        "平" to arrayOf("Flat", "フラット", "평평"), "強" to arrayOf("Strong", "強い", "강하게"),
        "凸出" to arrayOf("Pop out", "飛び出す", "튀어나옴"), "退後" to arrayOf("Recede", "奥へ", "들어감"),
        "細節" to arrayOf("Detail", "細部", "디테일"), "柔和" to arrayOf("Soft", "なめらか", "부드럽게"),
        "近景誇張" to arrayOf("Bold near", "近景を強調", "근경 강조"),
        "近景收斂" to arrayOf("Calm near", "近景を抑える", "근경 완화"),
        "窄" to arrayOf("Narrow", "狭い", "좁게"), "寬" to arrayOf("Wide", "広い", "넓게"),
        "小" to arrayOf("Small", "小", "작게"), "大" to arrayOf("Large", "大", "크게"),
        "近" to arrayOf("Near", "近い", "가깝게"), "遠" to arrayOf("Far", "遠い", "멀게"),
        "廣" to arrayOf("Wide", "広い", "넓게"),
        "左" to arrayOf("Left", "左", "왼쪽"), "右" to arrayOf("Right", "右", "오른쪽"),
        "下" to arrayOf("Down", "下", "아래"), "上" to arrayOf("Up", "上", "위"),
        "恢復預設" to arrayOf("Reset", "リセット", "초기화"),
        "對調左右眼" to arrayOf("Swap eyes", "左右の目を入れ替え", "좌우 눈 바꾸기"),
        "重設視角" to arrayOf("Reset view", "視点をリセット", "시점 초기화"),
        "旋轉 90°" to arrayOf("Rotate 90°", "90° 回転", "90° 회전"),
        "浮動在手前" to arrayOf("Floating at your hand", "手元に浮かせる", "손 앞에 띄우기"),
        "固定在底部" to arrayOf("Docked below", "下に固定", "아래에 고정"),
        "雙手捏住：拉開＝放大、旋轉＝轉動畫面" to arrayOf(
            "Pinch with both hands: spread = zoom, twist = turn",
            "両手でつまむ：広げる＝拡大、ひねる＝回転",
            "양손으로 집기: 벌리기 = 확대, 비틀기 = 회전"),
        // ⋯ menu
        "平面畫面" to arrayOf("Flat screen", "フラット画面", "평면 화면"),
        "曲面畫面" to arrayOf("Curved screen", "曲面画面", "곡면 화면"),
        "環境亮度" to arrayOf("Surroundings", "周囲の明るさ", "주변 밝기"),
        "調整畫面" to arrayOf("Adjust picture", "画面を調整", "화면 조정"),
        "回到影片庫" to arrayOf("Back to library", "ライブラリに戻る", "라이브러리로"),
        // Toasts
        "播放器還沒準備好" to arrayOf("The player isn't ready yet", "プレーヤーの準備中です", "플레이어를 준비 중입니다"),
        "無法播放：%s" to arrayOf("Can't play: %s", "再生できません：%s", "재생할 수 없음: %s"),
        "原始方向" to arrayOf("Original orientation", "元の向き", "원래 방향"),
        "旋轉 %d°" to arrayOf("Rotated %d°", "%d° 回転", "%d° 회전"),
        "視野 寬" to arrayOf("Wider view", "視野を広く", "시야 넓게"),
        "視野 窄" to arrayOf("Narrower view", "視野を狭く", "시야 좁게"),
        "畫面 遠" to arrayOf("Farther", "遠くへ", "멀리"),
        "畫面 近" to arrayOf("Nearer", "近くへ", "가깝게"),
        // Settings
        "語言" to arrayOf("Language", "言語", "언어"),
        "自動" to arrayOf("Auto", "自動", "자동"),
        "開源專案" to arrayOf("Open source", "オープンソース", "오픈 소스"),
        "免費、開源（MIT 授權）。用手機掃描 QR code 開啟專案頁。" to arrayOf(
            "Free and open source (MIT license). Scan the QR code with your phone to open the project page.",
            "無料のオープンソース（MIT ライセンス）。スマホで QR コードを読み取るとプロジェクトページが開きます。",
            "무료 오픈 소스(MIT 라이선스). 휴대폰으로 QR 코드를 스캔하면 프로젝트 페이지가 열립니다."),
        "支持開發" to arrayOf("Support development", "開発を応援", "개발 후원"),
        "喜歡的話，可以在 Ko-fi 請我喝杯咖啡。" to arrayOf(
            "If you enjoy it, you can buy me a coffee on Ko-fi.",
            "気に入ったら、Ko-fi でコーヒーをおごってください。",
            "마음에 드셨다면 Ko-fi에서 커피 한 잔 사 주세요."),
        "返回" to arrayOf("Back", "戻る", "뒤로"),
        "版本 %s" to arrayOf("Version %s", "バージョン %s", "버전 %s"),
    )
}

fun tr(zh: String) = I18n.tr(zh)
