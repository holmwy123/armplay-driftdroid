package com.driftdroid.android

import android.content.Context
import java.io.File

/**
 * Which release of Mario Kart Wii this install plays: PAL (RMCP01), NTSC-U (RMCE01) or NTSC-J
 * (RMCJ01). The game code only runs with a disc of its own region (the native extractor and
 * dvd.cpp check that), so the extracted disc says which one it is; before a disc is extracted
 * the PAL release is assumed. The save, the Riivolution config and Retro Rewind's save folder
 * are named after it.
 */
internal object GameRegion {
    val SUPPORTED = listOf("RMCP01", "RMCE01", "RMCJ01")

    /** The extracted disc's game ID, "RMCP01" when there is none (yet). */
    fun gameId(context: Context): String {
        val boot = File(context.filesDir, "WiiCompiled/DiscData/sys/boot.bin")
        val id = runCatching {
            boot.inputStream().use { input ->
                val bytes = ByteArray(6)
                if (input.read(bytes) == 6) String(bytes, Charsets.US_ASCII) else null
            }
        }.getOrNull()
        return if (id != null && id in SUPPORTED) id else "RMCP01"
    }

    /** "RMCP", "RMCE" or "RMCJ": the Riivolution config name and Retro Rewind's save folder. */
    fun id4(context: Context): String = gameId(context).substring(0, 4)

    /** The title's low half as the NAND writes it: "524d4350" for RMCP. */
    fun titleHex(context: Context): String =
        id4(context).toByteArray(Charsets.US_ASCII).joinToString("") { "%02x".format(it) }
}
