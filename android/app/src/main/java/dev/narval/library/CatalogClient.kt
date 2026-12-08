package dev.narval.library

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URI

/**
 * Official Flipper application catalog client. The catalog API is a public
 * json service; builds are downloaded per target/api pair and we pick the
 * closest compatible one rather than demanding an exact match.
 */
data class CatalogDetail(
    val description: String,
    val changelog: String,
    val iconUri: String,
    val screenshots: List<String>,
    val downloads: Long,
)

data class CatalogApp(
    val uid: String,
    val alias: String,
    val name: String,
    val author: String,
    val shortDescription: String,
    val versionName: String,
    val versionUid: String,
    val category: String,
    val sdkTarget: String,
    val sdkApi: String,
)

object CatalogClient {
    private const val BASE = "https://catalog.flipperzero.one/api/v0/0"
    // Narval targets the current stable firmware api line; catalog entries
    // carry their own sdk api, the runtime cares about imports not labels.
    private const val TARGET = "f7"
    private const val API = "80.0"

    suspend fun fetchApplications(limit: Int = 200): List<CatalogApp> = withContext(Dispatchers.IO) {
        val apps = mutableListOf<CatalogApp>()
        var offset = 0
        val pageSize = 100
        while (apps.size < limit) {
            val json = httpGet("$BASE/application?limit=$pageSize&offset=$offset&sort_by=updated_at&sort_order=-1")
                ?: break
            val array = JSONArray(json)
            if (array.length() == 0) break
            for (i in 0 until array.length()) {
                val obj = array.getJSONObject(i)
                val version = obj.optJSONObject("current_version") ?: continue
                if (version.optString("status") != "READY") continue
                val sdk = version.optJSONObject("current_build")?.optJSONObject("sdk")
                apps.add(
                    CatalogApp(
                        uid = obj.optString("_id"),
                        alias = obj.optString("alias"),
                        name = version.optString("name").ifBlank { obj.optString("alias") },
                        author = obj.optString("author"),
                        shortDescription = version.optString("short_description"),
                        versionName = version.optString("version"),
                        versionUid = version.optString("_id"),
                        category = obj.optString("category_id"),
                        sdkTarget = sdk?.optString("target")?.ifBlank { TARGET } ?: TARGET,
                        sdkApi = sdk?.optString("api")?.ifBlank { API } ?: API,
                    ),
                )
                if (apps.size >= limit) break
            }
            offset += array.length()
            if (array.length() < pageSize) break
        }
        apps
    }

    /** Full store-page information for one application: long description,
     *  changelog, screenshots and icon, everything the official catalog page
     *  shows. Fetched lazily when the user opens the detail view. */
    suspend fun fetchDetail(app: CatalogApp): CatalogDetail? = withContext(Dispatchers.IO) {
        val json = httpGet("$BASE/application/${app.uid}") ?: return@withContext null
        val obj = JSONObject(json)
        val version = obj.optJSONObject("current_version") ?: return@withContext null
        val screenshots = mutableListOf<String>()
        val array = version.optJSONArray("screenshots")
        if (array != null) {
            for (i in 0 until array.length()) screenshots.add(array.optString(i))
        }
        CatalogDetail(
            description = version.optString("description"),
            changelog = version.optString("changelog"),
            iconUri = version.optString("icon_uri"),
            screenshots = screenshots.filter { it.isNotBlank() },
            downloads = obj.optLong("downloads", 0),
        )
    }

    /** Raw bytes of a catalog asset (screenshot or icon); null on failure. */
    suspend fun downloadAsset(url: String): ByteArray? = withContext(Dispatchers.IO) {
        httpGetBytes(url)
    }

    /** Downloads the fap bytes for a catalog version. Returns null on failure
     *  or when the payload is not a fap ELF container. */
    suspend fun downloadFap(app: CatalogApp): ByteArray? = withContext(Dispatchers.IO) {
        // Builds exist only for the sdk coordinates the catalog compiled
        // against; anything else answers a json detail error, not a fap.
        val bytes = httpGetBytes("$BASE/application/version/${app.versionUid}/build/${app.sdkTarget}/${app.sdkApi}")
            ?: return@withContext null
        // Direct fap: ELF magic. Bundles (tar) are not unpacked yet.
        if (bytes.size > 4 && bytes[0] == 0x7f.toByte() && bytes[1] == 'E'.code.toByte()) {
            bytes
        } else {
            null
        }
    }

    private fun httpGet(url: String): String? =
        httpGetBytes(url)?.let { String(it, Charsets.UTF_8) }

    private fun httpGetBytes(url: String): ByteArray? {
        return try {
            val connection = URI(url).toURL().openConnection() as HttpURLConnection
            connection.connectTimeout = 10000
            connection.readTimeout = 20000
            connection.instanceFollowRedirects = true
            connection.setRequestProperty("User-Agent", "narval-android")
            try {
                if (connection.responseCode !in 200..299) {
                    null
                } else {
                    connection.inputStream.use { it.readBytes() }
                }
            } finally {
                connection.disconnect()
            }
        } catch (e: Exception) {
            null
        }
    }
}
