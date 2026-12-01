package com.quest360.ambiplayer

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Bundle
import android.os.Environment
import android.widget.ArrayAdapter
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

        // Simple vertical layout: status line + list
        statusView = TextView(this).apply { textSize = STATUS_TEXT_SIZE_SP; setPadding(PADDING_PX, PADDING_PX, PADDING_PX, PADDING_PX) }
        listView = ListView(this)
        val root = android.widget.LinearLayout(this).apply {
            orientation = android.widget.LinearLayout.VERTICAL
            addView(statusView)
            addView(listView)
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
        listView.adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, entries)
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
        private const val STATUS_TEXT_SIZE_SP = 20f
        private const val PADDING_PX = 24
    }
}
