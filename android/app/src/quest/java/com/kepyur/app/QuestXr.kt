package com.kepyur.app

import android.app.Activity

/** The Quest's OpenXR scene (native/quest/quest_jni.cpp). Its thread calls QuestActivity's onXr* methods. */
object QuestXr {
    /** Starts the scene's thread; false if one runs already. */
    @JvmStatic external fun start(activity: Activity): Boolean
    /** Ends the session and joins the thread. */
    @JvmStatic external fun stop()
    @JvmStatic external fun setView(passthrough: Boolean, sizeDeg: Float, distanceM: Float)
    /** The camera's rate (0: not known): the headset's refresh follows it. wide: its picture is 16:9, not 4:3. */
    @JvmStatic external fun followVideo(fps: Int, wide: Boolean)
    /** Known once the scene is made (onXrSurfaces). */
    @JvmStatic external fun passthroughAvailable(): Boolean
}
