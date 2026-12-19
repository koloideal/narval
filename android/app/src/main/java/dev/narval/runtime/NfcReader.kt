package dev.narval.runtime

import android.app.Activity
import android.nfc.NfcAdapter
import android.nfc.Tag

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

    private class UltralightProbe {
        var memory: ByteArray = byteArrayOf()
        var version: ByteArray = byteArrayOf()
        var signature: ByteArray = byteArrayOf()
    }

    /**
     * Captures everything the guest txrx emulator will later replay: memory
     * pages with plain READ (0x30) — four pages per call, stopping at the
     * first error (end of memory, classic auth wall, non-ultralight silicon) —
     * plus the one-shot GET_VERSION (0x60) and READ_SIGNATURE (0x3C) answers.
     * Replaying the silicon's own answers beats inferring types from memory
     * size: a genuine original Ultralight simply never answers 0x60, and the
     * emulator then truthfully times out on it exactly like the real card.
     */
    private fun probeUltralightCard(nfcA: android.nfc.tech.NfcA): UltralightProbe {
        val probe = UltralightProbe()
        val out = java.io.ByteArrayOutputStream()
        try {
            nfcA.connect()
            try {
                val answer = nfcA.transceive(byteArrayOf(0x60.toByte()))
                if(answer != null && answer.size >= 8) {
                    probe.version = answer.copyOf(8)
                }
            } catch(_: Exception) {
            }
            try {
                val answer = nfcA.transceive(byteArrayOf(0x3c.toByte(), 0x00.toByte()))
                if(answer != null && answer.size >= 32) {
                    probe.signature = answer.copyOf(32)
                }
            } catch(_: Exception) {
            }
            // 60 pages covers ntag213/215 fully read boundaries in practice;
            // a smaller card simply errors out at its boundary, which is the
            // normal end condition rather than a failure.
            var page = 0
            while(page < 60) {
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
        }
        probe.memory = out.toByteArray()
        return probe
    }

    // Live tag session: the same connection the probe opened stays alive for
    // the runtime's frame forwarding. Interactive commands (crypto1 auth,
    // writes) are dynamic by nature — no detection-time snapshot can answer
    // them, this channel is what makes mifare classic honest.
    @Volatile
    private var liveNfcA: android.nfc.tech.NfcA? = null

    // iso14443-4 cards get an IsoDep session instead of the raw NfcA one:
    // android allows only one connected technology per tag, and the apdu
    // transport is the channel interactive applications actually use.
    @Volatile
    private var liveIsoDep: android.nfc.tech.IsoDep? = null

    // Mifare Classic session: android exposes classic exclusively through
    // the high-level tech api — the crypto1 handshake runs inside the nfc
    // controller, so auth/read/write operations are the only honest channel
    // that exists. Raw frame forwarding is impossible for classic anyway
    // (encrypted parity bits), so losing the NfcA session on classic cards
    // costs nothing real.
    @Volatile
    private var liveMifareClassic: android.nfc.tech.MifareClassic? = null

    @Volatile
    private var liveTagId: ByteArray? = null

    fun transceive(bytes: ByteArray): ByteArray {
        val nfcA = liveNfcA ?: return byteArrayOf()
        return try {
            nfcA.transceive(bytes) ?: byteArrayOf()
        } catch(_: Exception) {
            // Tag loss or radio failure: close the session so subsequent
            // frames honestly time out instead of wedging the poller.
            closeLiveSession()
            byteArrayOf()
        }
    }

    /**
     * iso14443-4 block exchange: payload semantics match the firmware
     * send_block exactly — the block protocol (pcb, chaining, wtx) is
     * invisible to the caller on both sides. Empty answer means timeout
     * or no isodep card, the same truth the raw transceive reports.
     */
    fun transceiveIsoDep(bytes: ByteArray): ByteArray {
        val isoDep = liveIsoDep ?: return byteArrayOf()
        return try {
            isoDep.transceive(bytes) ?: byteArrayOf()
        } catch(_: Exception) {
            closeLiveSession()
            byteArrayOf()
        }
    }

    /**
     * keyType 0 = key A, 1 = key B — the flipper MfClassicKeyType enum
     * values, mapped onto authenticateSectorWithKeyA/B one-to-one. Android
     * runs the whole crypto1 handshake inside the controller; the boolean
     * is exactly the firmware auth verdict.
     */
    fun mfClassicAuth(sector: Int, keyType: Int, key: ByteArray): Boolean {
        val mfc = liveMifareClassic ?: return false
        if(key.size < 6) return false
        return try {
            val key6 = key.copyOf(6)
            if(keyType == 1) mfc.authenticateSectorWithKeyB(sector, key6)
            else mfc.authenticateSectorWithKeyA(sector, key6)
        } catch(_: Exception) {
            closeLiveSession()
            false
        }
    }

    fun mfClassicReadBlock(block: Int): ByteArray {
        val mfc = liveMifareClassic ?: return byteArrayOf()
        return try {
            mfc.readBlock(block) ?: byteArrayOf()
        } catch(_: Exception) {
            closeLiveSession()
            byteArrayOf()
        }
    }

    fun mfClassicWriteBlock(block: Int, data: ByteArray): Boolean {
        val mfc = liveMifareClassic ?: return false
        if(data.size < 16) return false
        return try {
            mfc.writeBlock(block, data.copyOf(16))
            true
        } catch(_: Exception) {
            closeLiveSession()
            false
        }
    }

    private fun openLiveSession(mfc: android.nfc.tech.MifareClassic, tagId: ByteArray) {
        closeLiveSession()
        liveMifareClassic = mfc
        liveTagId = tagId.copyOf()
    }

    private fun openLiveSession(nfcA: android.nfc.tech.NfcA, tagId: ByteArray) {
        closeLiveSession()
        liveNfcA = nfcA
        liveTagId = tagId.copyOf()
    }

    private fun openLiveSession(isoDep: android.nfc.tech.IsoDep, tagId: ByteArray) {
        closeLiveSession()
        liveIsoDep = isoDep
        liveTagId = tagId.copyOf()
    }

    private fun closeLiveSession() {
        val nfcA = liveNfcA
        val isoDep = liveIsoDep
        val mfc = liveMifareClassic
        liveNfcA = null
        liveIsoDep = null
        liveMifareClassic = null
        liveTagId = null
        if(nfcA != null) {
            try { nfcA.close() } catch(_: Exception) {
            }
        }
        if(isoDep != null) {
            try { isoDep.close() } catch(_: Exception) {
            }
        }
        if(mfc != null) {
            try { mfc.close() } catch(_: Exception) {
            }
        }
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
        var version = byteArrayOf()
        var signature = byteArrayOf()
        var historicalBytes = byteArrayOf()
        try {
            val nfcA = android.nfc.tech.NfcA.get(tag)
            if(nfcA != null) {
                val rawAtqa = nfcA.atqa
                if(rawAtqa != null && rawAtqa.size >= 2) {
                    atqa = (rawAtqa[0].toInt() and 0xff) or ((rawAtqa[1].toInt() and 0xff) shl 8)
                }
                sak = nfcA.sak.toInt() and 0xff
            }
            val isoDep = android.nfc.tech.IsoDep.get(tag)
            if(isoDep != null) {
                // T=CL card: the interactive channel is apdu-level, and one
                // technology connection per tag means isodep wins over the
                // raw frame session. Ultralight/classic cards never carry
                // isodep, so the probing path below is mutually exclusive
                // in practice rather than a loss.
                try {
                    isoDep.connect()
                    isoDep.historicalBytes?.let { historicalBytes = it }
                    openLiveSession(isoDep, id)
                } catch(_: Exception) {
                }
            } else {
                val mfc = android.nfc.tech.MifareClassic.get(tag)
                if(mfc != null) {
                    // Classic card: the high-level session is the only honest
                    // channel android offers for it. No memory probing — the
                    // auth wall makes plaintext reads meaningless anyway, and
                    // the guest's sync operations drive the real flow.
                    try {
                        mfc.connect()
                        openLiveSession(mfc, id)
                    } catch(_: Exception) {
                    }
                } else if(nfcA != null) {
                    val probe = probeUltralightCard(nfcA)
                    memory = probe.memory
                    version = probe.version
                    signature = probe.signature
                    openLiveSession(nfcA, id)
                }
            }
        } catch(_: Exception) {
        }
        runtime()?.injectNfcTag(protocols, id, atqa, sak, memory, version, signature, historicalBytes)
        dev.narval.diagnostics.NarvalLog.i(
            "nfc",
            "tag injected: protocols=${protocols.joinToString()} uid=${id.joinToString("") { "%02x".format(it) }} mem=${memory.size}b ver=${version.size} sig=${signature.size} atqa=$atqa sak=$sak",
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
        // The connected live-tag channel must not outlive the screen that
        // owns it — otherwise the radio stays held until the next tag error.
        closeLiveSession()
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
