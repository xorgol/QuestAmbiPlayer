package com.quest360.ambiplayer

import android.app.NativeActivity

/**
 * Immersive OpenXR player. All work happens in native code (libambiplayer.so);
 * this class only hands the selected file paths to C++ via JNI getters.
 */
class PlayerActivity : NativeActivity() {

    /** Called from native code. */
    @Suppress("unused")
    fun getVideoPath(): String = intent?.getStringExtra(EXTRA_VIDEO_PATH).orEmpty()

    /** Called from native code. Empty when the video has no AmbiX sidecar. */
    @Suppress("unused")
    fun getAudioPath(): String = intent?.getStringExtra(EXTRA_AUDIO_PATH).orEmpty()

    /** Called from native code. "paused" starts cued; anything else auto-plays. */
    @Suppress("unused")
    fun getStartMode(): String = intent?.getStringExtra(EXTRA_START_MODE).orEmpty()

    companion object {
        const val EXTRA_VIDEO_PATH = "video_path"
        const val EXTRA_AUDIO_PATH = "audio_path"
        const val EXTRA_START_MODE = "start_mode"
    }
}
