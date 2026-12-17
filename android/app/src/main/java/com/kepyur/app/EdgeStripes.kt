package com.kepyur.app

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.drawable.GradientDrawable
import android.os.SystemClock
import android.view.View
import kotlin.math.PI
import kotlin.math.sin

/** 7 dp bars on all four edges of the screen, one tone (A07-Warnings). Left and right carry a gradient glow; top and
 *  bottom lie over the picture (it fills the height), where the OSD rows are, so they are the bar alone. Only Critical
 *  pulses. */
class EdgeStripes(ctx: Context) : View(ctx) {
    private val d = ctx.dp(1f)
    private val bar = Paint()

    private var tone = Tone.NONE          // what is drawn; stays through the 2 s hold and the fade
    private var alpha = 0f
    private var clearing = false
    private var target = 0f
    private var colour = 0
    private val glowL = GradientDrawable().apply { orientation = GradientDrawable.Orientation.LEFT_RIGHT }
    private val glowR = GradientDrawable().apply { orientation = GradientDrawable.Orientation.RIGHT_LEFT }
    private var anim: ValueAnimator? = null
    private val hold = Runnable { fadeTo(0f, 600) }
    private var pulse = false

    private fun fadeTo(to: Float, ms: Long) {
        anim?.cancel(); target = to
        anim = ValueAnimator.ofFloat(alpha, to).apply {
            duration = dur(ms)
            addUpdateListener { alpha = it.animatedValue as Float; if (alpha == 0f && target == 0f) { tone = Tone.NONE; clearing = false }; invalidate() }
            start()
        }
    }

    fun show(t: Tone, pulse: Boolean) {
        this.pulse = pulse
        if (t != Tone.NONE) {
            removeCallbacks(hold); clearing = false
            if (t != tone) { tone = t; recolour() }
            if (target != 1f) fadeTo(1f, 150)
        } else if (tone != Tone.NONE && !clearing) {
            clearing = true
            if (tone == Tone.ACCENT) hold.run() else postDelayed(hold, 2000)   // "picture back" is 1.5 s already
        }
        invalidate()
    }

    private fun recolour() {
        val c = toneColor(tone)
        if (c == colour) return
        colour = c
        val cs = intArrayOf((c and 0xFFFFFF) or (140 shl 24), c and 0xFFFFFF)   // 55 % to clear
        glowL.colors = cs; glowR.colors = cs
    }

    override fun onDetachedFromWindow() {
        anim?.cancel(); removeCallbacks(hold)
        super.onDetachedFromWindow()
    }

    override fun onDraw(c: Canvas) {
        if (tone == Tone.NONE) return
        // 60-100 % at 1 Hz; no pulse when the user turned animations off
        val pulsing = pulse && tone == Tone.CRITICAL && dur(1) > 0
        val a = alpha * if (pulsing) 0.8f + 0.2f * sin((SystemClock.uptimeMillis() % 1000) / 1000f * 2 * PI.toFloat()) else 1f
        val w = width.toFloat(); val h = height.toFloat(); val b = 7 * d
        bar.color = toneColor(tone); bar.alpha = (255 * a).toInt()
        c.drawRect(0f, 0f, b, h, bar)
        c.drawRect(w - b, 0f, w, h, bar)
        c.drawRect(b, 0f, w - b, b, bar)       // top and bottom between the side bars: no corner drawn twice
        c.drawRect(b, h - b, w - b, h, bar)
        val g = (28 * d).toInt(); val bi = b.toInt()
        glowL.setBounds(bi, 0, bi + g, height); glowR.setBounds(width - bi - g, 0, width - bi, height)
        glowL.alpha = (255 * a).toInt(); glowR.alpha = glowL.alpha
        glowL.draw(c); glowR.draw(c)
        if (pulsing) postInvalidateDelayed(40)   // ~25 fps: a 1 Hz pulse needs no more, and it is a full-screen redraw
    }
}
