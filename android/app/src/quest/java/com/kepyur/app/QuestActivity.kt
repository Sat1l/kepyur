package com.kepyur.app

import android.app.Presentation
import android.content.Context
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Surface
import android.view.View
import android.widget.FrameLayout

/**
 * Kepyur on the Quest: MainActivity's logic and views in an immersive scene (QuestXr). The picture is a
 * head-locked layer the radio draws into; the phone's screen (readout, edges, static, OSD, status card),
 * transparent, is a second layer over it, drawn by a Presentation on a VirtualDisplay whose surface is
 * that layer's. Nothing in the scene takes input.
 */
class QuestActivity : MainActivity() {
    companion object {
        /** The running scene, for the menu window (main thread). */
        var live: QuestActivity? = null
    }

    private val main = Handler(Looper.getMainLooper())
    internal lateinit var basePanel: ChannelPanel   // the hidden one in the overlay; the window swaps in its own
    private var overlayRoot: FrameLayout? = null
    private var display: VirtualDisplay? = null
    private var presentation: Presentation? = null
    private var fps = -1
    private var wide = false  // the picture is 16:9 (pictureAspect)

    // The overlay display is 1920 x 1080 at 240 dpi: the views are made at its density (160 dp letterboxes).
    override fun attachBaseContext(base: Context) {
        val c = Configuration(base.resources.configuration).apply { densityDpi = OVERLAY_DPI }
        super.attachBaseContext(base.createConfigurationContext(c))
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        live = this
        super.onCreate(savedInstanceState)
        basePanel = panel
        xrView()
        QuestXr.start(this)
    }

    override fun onDestroy() {
        Native.setSurface(null, false)   // before the layers go
        presentation?.dismiss(); presentation = null
        display?.release(); display = null
        QuestXr.stop()
        if (live === this) live = null
        super.onDestroy()
    }

    override fun makeVideo(): View = View(this)   // the picture is its own layer

    override fun showRoot(root: FrameLayout) {
        root.setBackgroundColor(Color.TRANSPARENT)
        overlayRoot = root   // shown once the scene gives its surface
    }

    override fun layoutPanel() {}   // the picture never slides here

    override fun settingChanged(key: String) {
        super.settingChanged(key)
        if (key == "passthrough" || key == "picture_size" || key == "distance_cm") xrView()
    }

    override fun rendered(rs: RadioStatus) {
        val f = videoFps(rs)
        val w = pictureAspect > 1.5f
        if (f != fps || w != wide) { fps = f; wide = w; QuestXr.followVideo(f, w) }
    }

    internal fun xrView() = QuestXr.setView(prefs.passthrough, prefs.pictureDeg.toFloat(), prefs.distanceCm / 100f)

    // ---- the menu window (QuestMenuActivity) in place of the phone's sheets

    internal var lastCard: CardSpec? = null
    private var inFront = false   // no window is opened while the scene is not in front

    // Back in front (the start, Home and back): the window that was wanted meanwhile.
    override fun onStart() {
        super.onStart()
        inFront = true
        if (panelShown) menu(QuestMenuActivity.Page.CHANNELS)
        else if (cardButtons()) menu(QuestMenuActivity.Page.CARD)
    }

    override fun onStop() {
        inFront = false
        QuestMenuActivity.close()   // no window left behind without the scene
        super.onStop()
    }

    private fun menu(p: QuestMenuActivity.Page) {
        if (inFront) QuestMenuActivity.open(this, p) else Native.log("quest: menu not opened, the scene is not in front")
    }

    override fun showPanel(show: Boolean) {
        panelShown = show
        if (!show) QuestMenuActivity.close()
        else if (panelMayTake(QuestMenuActivity.shownPage)) menu(QuestMenuActivity.Page.CHANNELS)
    }

    private fun cardButtons() = state != AppState.RUNNING && lastCard?.buttons?.isNotEmpty() == true

    /** The window went (its ✕, Horizon's, a re-attach): closed on the start screen it stays closed until asked for. */
    internal fun menuClosed() { panelShown = panelAfterMenuClosed(panelShown, panelHeld) }

    override fun openTune() { if (state == AppState.RUNNING) menu(QuestMenuActivity.Page.TUNE) }
    override fun openSettings() = menu(QuestMenuActivity.Page.SETTINGS)   // radio or not: the Quest view lives there

    override fun closeTune() {
        super.closeTune()
        if (QuestMenuActivity.shownPage == QuestMenuActivity.Page.TUNE) QuestMenuActivity.page(QuestMenuActivity.Page.CHANNELS)
    }

    // A state change closes the phone's Settings; the window's stays open (it is left by its Back).
    override fun closeSettings() {}

    override fun settingsBack() {
        pageAfterSettings(state == AppState.RUNNING, cardButtons())?.let { QuestMenuActivity.page(it) } ?: QuestMenuActivity.close()
    }

    // The scene shows the card without buttons; a card with buttons opens the window with them.
    override fun showCard(c: CardSpec) {
        card.show(c.icon, c.tone, c.ring, c.title, c.body, c.detail, emptyList())
        lastCard = c
        if (c.buttons.isNotEmpty()) menu(QuestMenuActivity.Page.CARD)
        else if (QuestMenuActivity.shownPage == QuestMenuActivity.Page.CARD) QuestMenuActivity.page(QuestMenuActivity.Page.CARD)
    }

    // ---- from the scene's thread (native/quest/quest_jni.cpp): Unit, as JNI looks them up with ()V

    fun onXrSurfaces(picture: Surface, overlay: Surface) {
        main.post {
            if (isDestroyed) return@post
            val vd = getSystemService(DisplayManager::class.java)
                .createVirtualDisplay("kepyur-overlay", OVERLAY_W, OVERLAY_H, OVERLAY_DPI, overlay, 0)
            display = vd
            presentation = Presentation(this, vd.display).apply {
                window?.setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
                setContentView(overlayRoot!!)
                show()
            }
            Native.setSurface(picture, false)   // an XR layer: the CPU copy
            Native.setLayerStrips(true)         // of each strip as it comes (Settings' Low latency)
            Native.log("quest: scene up, overlay ${OVERLAY_W}x$OVERLAY_H at $OVERLAY_DPI dpi")
        }
    }

    fun onXrMenu() {
        main.post {
            Native.log("quest: menu asked")
            menu(pageOnMenuAsk(state == AppState.RUNNING, cardButtons()))
        }
    }

    fun onXrEnded() {
        main.post { if (!isFinishing) finish() }
    }
}

private const val OVERLAY_W = 1920
private const val OVERLAY_H = 1080
private const val OVERLAY_DPI = 240
