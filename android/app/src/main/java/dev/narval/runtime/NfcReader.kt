package dev.narval.runtime

import android.app.Activity
import android.nfc.NfcAdapter
import android.nfc.Tag
import android.util.Log

/**
 * Bridges real tags in the phone's nfc field into the runtime as flipper
 * scanner detections. The mapping is rf-layer truthful: android reports
 * the technology types it discovered, and those map onto the flipper
 * base protocols one-to-one. Higher-level identification (ultralight vs
 * classic vs desfire) belongs to the poller layer, which is the documented
 * next slice — the scanner event honestly carries what the hardware saw.
 */
class NfcReader(
    private val runtime: () -> NarvalRuntime?,
) {
    private var lastTagId: ByteArray? = null
    private var lastTagAtMs = 0L

    /**
     * Reads mifare ultralight-family memory pages with plain transceive
     * READ (0x30) commands — four pages per call, stopping at the first
     * error (end of memory, classic auth wall, non-ultralight silicon).
     * The guest txrx emulator answers poller reads from this image, which
     * is what makes nfc applications see real card content on the phone.
     */
    private fun readUltralightMemory(nfcA: android.nfc.tech.NfcA): ByteArray {
        val out = java.io.ByteArrayOutputStream()
        try {
            nfcA.connect()
            // 48 pages covers ntag216 (the largest common ultralight); a
            // smaller card simply errors out at its boundary.
            var page = 0
            while(page < 48) {
                val response = try {
                    nfcA.transceive(byteArrayOf(0x30.toByte(), page.toByte()))
                } catch(_: Exception) {
                    break
                }
                if(response == null || response.size < 16) break
                out.write(response, 0, 16)
                page += 4
            }
        } catch(_: Exception) {
        } finally {
            try { nfcA.close() } catch(_: Exception) {
            }
        }
        return out.toByteArray()
    }

    private val callback = NfcAdapter.ReaderCallback { tag ->
        val protocols = mapProtocols(tag)
        if(protocols.isEmpty()) return@ReaderCallback
        val id = tag.id ?: byteArrayOf()
        // Android already suppresses rediscovery of a continuously present
        // tag, but rf glitches can retrigger it. A same-id repeat inside the
        // window is noise; a repeat after it is a genuine re-presentation,
        // which applications expect to scan as a new detection.
        val now = android.os.SystemClock.uptimeMillis()
        if(id.contentEquals(lastTagId) && now - lastTagAtMs < 1500) return@ReaderCallback
        lastTagId = id
        lastTagAtMs = now
        var atqa = 0
        var sak = 0
        var memory = byteArrayOf()
        try {
            val nfcA = android.nfc.tech.NfcA.get(tag)
            if(nfcA != null) {
                val rawAtqa = nfcA.atqa
                if(rawAtqa != null && rawAtqa.size >= 2) {
                    atqa = (rawAtqa[0].toInt() and 0xff) or ((rawAtqa[1].toInt() and 0xff) shl 8)
                }
                sak = nfcA.sak.toInt() and 0xff
                memory = readUltralightMemory(nfcA)
            }
        } catch(_: Exception) {
        }
        runtime()?.injectNfcTag(protocols, id, atqa, sak, memory)
        dev.narval.diagnostics.NarvalLog.i(
            "nfc",
            "tag injected: protocols=${protocols.joinToString()} uid=${id.joinToString("") { "%02x".format(it) }}",
        )
    }

    fun enable(activity: Activity) {
        try {
            val adapter = NfcAdapter.getDefaultAdapter(activity)
            if (adapter == null) {
                dev.narval.diagnostics.NarvalLog.i("nfc", "no nfc hardware — reader disabled")
                return
            }
            if(!adapter.isEnabled) {
                dev.narval.diagnostics.NarvalLog.i("nfc", "nfc off in system — reader disabled")
                return
            }
            val flags = NfcAdapter.FLAG_READER_NFC_A or
                NfcAdapter.FLAG_READER_NFC_B or
                NfcAdapter.FLAG_READER_NFC_F or
                NfcAdapter.FLAG_READER_NFC_V or
    NfcAdapter.FLAG_READER_SKIP_NDEF_CHECK or
                NfcAdapter.FLAG_READER_NO_PLATFORM_SOUNDS
            adapter.enableReaderMode(activity, callback, flags, null)
            dev.narval.diagnostics.NarvalLog.i("nfc", "reader mode enabled")
        } catch (e: Exception) {
            // Permission revocation via appops, vendor nfc stack quirks —
            // hardware bridges degrade, they never crash the shell.
            dev.narval.diagnostics.NarvalLog.e("nfc", "enableReaderMode failed", e)
        }
    }

    fun disable(activity: Activity) {
        try {
            NfcAdapter.getDefaultAdapter(activity)?.disableReaderMode(activity)
        } catch (e: Exception) {
            dev.narval.diagnostics.NarvalLog.e("nfc", "disableReaderMode failed", e)
        }
        lastTagId = null
    }

    private fun mapProtocols(tag: Tag): IntArray {
        // flipper protocol enum ordering from nfc_protocol.h
        val out = mutableListOf<Int>()
        for(tech in tag.techList) {
            when(tech) {
                "android.nfc.tech.NfcA" -> if(0 !in out) out.add(0) // iso14443-3a
                "android.nfc.tech.NfcB" -> if(1 !in out) out.add(1) // iso14443-3b
                "android.nfc.tech.NfcV" -> if(4 !in out) out.add(4) // iso15693-3
                "android.nfc.tech.NfcF" -> if(5 !in out) out.add(5) // felica
            }
        }
        return out.toIntArray()
    }
}
