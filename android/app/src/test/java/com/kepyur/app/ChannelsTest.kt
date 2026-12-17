package com.kepyur.app

import org.junit.Assert.*
import org.junit.Test

class ChannelsTest {
    private val list = parseChannels("""[{"name":"R1","mhz":5658},{"name":"R2","mhz":5695},{"name":"R4","mhz":5732}]""")

    @Test fun channel_label_format() {
        assertEquals("R2 · 5695 MHz", channelLabel("R2", 5695.0))
        assertEquals("5700 MHz", channelLabel("", 5700.4))
    }

    @Test fun nearest_channel_within_4mhz() {
        assertEquals("R2", nearestChannel(list, 5697.0)?.name)
        assertNull(nearestChannel(list, 5676.0))
    }

    @Test fun hdzero_channels() {
        for (n in listOf("R1", "R8", "F2", "F4", "L1", "L3", "L8", "E1", "F1")) assertTrue(n, hdzeroUses(n))
        for (n in listOf("A1", "A8", "B2", "E2", "F3", "L9", "R0")) assertFalse(n, hdzeroUses(n))
    }

    private fun t(i: Int, kind: Int = 0) = Tuned(list[i].mhz * 1e6, kind)

    @Test fun recent_dedupes_and_caps() {
        var r = emptyList<Tuned>()
        for (i in listOf(1, 0, 2, 1)) r = pushRecent(r, t(i))
        assertEquals(listOf(t(1), t(2), t(0)), r)
        r = pushRecent(r, Tuned(5800e6, 0))
        assertEquals(3, r.size)
    }

    @Test fun recent_round_trip_and_garbage() {
        val x = listOf(Tuned(5695e6, 0), Tuned(5658e6, 1))
        assertEquals("5695000000:0,5658000000:1", encodeRecent(x))
        assertEquals(x, decodeRecent(encodeRecent(x)))
        assertEquals(emptyList<Tuned>(), decodeRecent("x:y,,"))
    }
}
