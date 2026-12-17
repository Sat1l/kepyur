package com.kepyur.app

import org.json.JSONArray
import kotlin.math.abs
import kotlin.math.roundToLong

data class Channel(val name: String, val mhz: Int)

fun parseChannels(json: String): List<Channel> =
    JSONArray(json).let { a -> List(a.length()) { Channel(a.getJSONObject(it).optString("name"), a.getJSONObject(it).optInt("mhz")) } }

fun nearestChannel(list: List<Channel>, mhz: Double): Channel? =
    list.minByOrNull { abs(it.mhz - mhz) }?.takeIf { abs(it.mhz - mhz) <= 4 }

fun channelLabel(name: String, mhz: Double): String =
    (if (name.isBlank()) "" else "$name · ") + "${mhz.roundToLong()} MHz"

// The channels an HDZero VTX can be set to: Raceband, the Lowband, E1, F1, F2, F4 (the radio's kHdzChannels).
fun hdzeroUses(name: String) = Regex("[LR][1-8]").matches(name) || name in setOf("E1", "F1", "F2", "F4")

data class Tuned(val hz: Double, val kind: Int)

fun pushRecent(list: List<Tuned>, t: Tuned): List<Tuned> =
    (listOf(t) + list.filterNot { it.kind == t.kind && abs(it.hz - t.hz) <= 1e6 }).take(3)

fun encodeRecent(list: List<Tuned>) = list.joinToString(",") { "${it.hz.roundToLong()}:${it.kind}" }

fun decodeRecent(s: String): List<Tuned> = s.split(",").mapNotNull {
    val p = it.split(":")
    val hz = p.getOrNull(0)?.toDoubleOrNull()
    val kind = p.getOrNull(1)?.toIntOrNull()
    if (hz == null || kind == null) null else Tuned(hz, kind)
}

// Rows of the channel table in the order pilots read them; other bands (L) have no row.
fun bandGrid(channels: List<Channel>): List<Pair<Char, List<Channel>>> =
    "RFEBA".mapNotNull { b ->
        channels.filter { it.name.firstOrNull() == b }.sortedBy { it.name.drop(1).toIntOrNull() ?: 0 }
            .takeIf { it.isNotEmpty() }?.let { b to it }
    }
