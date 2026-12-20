package com.quest360.ambiplayer

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.os.Environment
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.ArrayAdapter
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.TextView
import java.io.File

/**
 * 2D panel listing the 360 videos in /sdcard/Movies/AmbiPlayer.
 * A video is playable with ambisonics when "<name>.ambix.wav" sits next to it.
 */
class FileListActivity : Activity() {

    private data class Entry(val video: File, val sidecar: File?) {
        override fun toString(): String {
            val tag = if (sidecar != null) "AmbiX" else "no ambisonics"
            return "${video.name}   [$tag]"
        }
    }

    private lateinit var listView: ListView
    private lateinit var statusView: TextView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        // Branded E-MUSE dark architectural header
        val logoView = ImageView(this).apply {
            setImageResource(R.drawable.ic_emuse_mark)
            contentDescription = BRAND_CONTENT_DESC
            layoutParams = LinearLayout.LayoutParams(ICON_WIDTH_PX, ICON_HEIGHT_PX).apply {
                marginEnd = HEADER_GAP_PX
            }
        }

        val titleView = TextView(this).apply {
            text = BRAND_TITLE
            textSize = TITLE_TEXT_SIZE_SP
            typeface = Typeface.DEFAULT_BOLD
            setTextColor(COLOR_TEXT_PRIMARY)
        }

        val subtitleView = TextView(this).apply {
            text = BRAND_SUBTITLE
            textSize = SUBTITLE_TEXT_SIZE_SP
            setTextColor(COLOR_TEXT_MUTED)
        }

        val titleStack = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(titleView)
            addView(subtitleView)
        }

        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundColor(COLOR_SURFACE)
            setPadding(PADDING_PX, HEADER_VERTICAL_PADDING_PX, PADDING_PX, HEADER_VERTICAL_PADDING_PX)
            addView(logoView)
            addView(titleStack)
        }

        val divider = View(this).apply {
            setBackgroundColor(COLOR_DIVIDER)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, DIVIDER_HEIGHT_PX)
        }

        // Status line and dark-themed video list
        statusView = TextView(this).apply {
            textSize = STATUS_TEXT_SIZE_SP
            setTextColor(COLOR_TEXT_MUTED)
            setPadding(PADDING_PX, STATUS_VERTICAL_PADDING_PX, PADDING_PX, STATUS_VERTICAL_PADDING_PX)
        }

        listView = ListView(this).apply {
            this.divider = ColorDrawable(COLOR_DIVIDER)
            dividerHeight = DIVIDER_HEIGHT_PX
        }

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(COLOR_BG)
            addView(header)
            addView(divider)
            addView(statusView)
            addView(listView, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        }
        setContentView(root)

        listView.setOnItemClickListener { parent, _, position, _ ->
            val entry = parent.getItemAtPosition(position) as Entry
            launchPlayer(entry)
        }
    }

    override fun onResume() {
        super.onResume()

        // Storage permission is needed to read /sdcard/Movies
        if (checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.READ_EXTERNAL_STORAGE), REQUEST_STORAGE)
            statusView.text = "Waiting for storage permission…"
            return
        }

        refreshList()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode != REQUEST_STORAGE) return
        refreshList()
    }

    private fun refreshList() {
        val dir = mediaDirectory()

        // Collect videos and pair each with its optional AmbiX sidecar
        val videos = dir.listFiles { f -> f.isFile && f.extension.lowercase() in VIDEO_EXTENSIONS }
            ?.sortedBy { it.name.lowercase() }
            .orEmpty()
        val entries = videos.map { video ->
            val sidecar = File(dir, video.nameWithoutExtension + SIDECAR_SUFFIX)
            Entry(video, sidecar.takeIf { it.isFile })
        }

        statusView.text = if (entries.isEmpty()) "No videos in ${dir.absolutePath}" else "${dir.absolutePath} — pick a video"
        listView.adapter = object : ArrayAdapter<Entry>(this, android.R.layout.simple_list_item_1, entries) {
            override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
                val view = super.getView(position, convertView, parent) as TextView
                view.setTextColor(COLOR_TEXT_PRIMARY)
                view.textSize = ITEM_TEXT_SIZE_SP
                view.setPadding(PADDING_PX, ITEM_VERTICAL_PADDING_PX, PADDING_PX, ITEM_VERTICAL_PADDING_PX)
                return view
            }
        }
    }

    private fun launchPlayer(entry: Entry) {
        val intent = Intent(this, PlayerActivity::class.java).apply {
            putExtra(PlayerActivity.EXTRA_VIDEO_PATH, entry.video.absolutePath)
            putExtra(PlayerActivity.EXTRA_AUDIO_PATH, entry.sidecar?.absolutePath ?: "")
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        }
        startActivity(intent)
    }

    private fun mediaDirectory(): File =
        File(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_MOVIES), MEDIA_SUBDIR)

    companion object {
        private const val REQUEST_STORAGE = 1
        private const val MEDIA_SUBDIR = "AmbiPlayer"
        private const val SIDECAR_SUFFIX = ".ambix.wav"
        private val VIDEO_EXTENSIONS = setOf("mp4", "mov", "mkv")

        private const val BRAND_TITLE = "E-MUSE · AmbiPlayer 360"
        private const val BRAND_SUBTITLE = "e-muse.it"
        private const val BRAND_CONTENT_DESC = "E-MUSE logo"

        private const val COLOR_BG = 0xFF0A0A0A.toInt()
        private const val COLOR_SURFACE = 0xFF141416.toInt()
        private const val COLOR_DIVIDER = 0xFF27272B.toInt()
        private const val COLOR_TEXT_PRIMARY = 0xFFF5F5F5.toInt()
        private const val COLOR_TEXT_MUTED = 0xFF9A9AA0.toInt()

        private const val TITLE_TEXT_SIZE_SP = 22f
        private const val SUBTITLE_TEXT_SIZE_SP = 13f
        private const val STATUS_TEXT_SIZE_SP = 15f
        private const val ITEM_TEXT_SIZE_SP = 18f

        private const val PADDING_PX = 28
        private const val HEADER_VERTICAL_PADDING_PX = 20
        private const val HEADER_GAP_PX = 20
        private const val STATUS_VERTICAL_PADDING_PX = 16
        private const val ITEM_VERTICAL_PADDING_PX = 20
        private const val ICON_WIDTH_PX = 72
        private const val ICON_HEIGHT_PX = 50
        private const val DIVIDER_HEIGHT_PX = 2
    }
}
