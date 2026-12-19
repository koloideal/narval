package dev.narval.library

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.launch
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

data class CatalogCategory(
    val id: String,
    val name: String,
    val priority: Int,
)

object CatalogClient {
    private const val BASE = "https://catalog.flipperzero.one/api/v0/0"
    // Narval targets the current stable firmware api line; catalog entries
    // carry their own sdk api, the runtime cares about imports not labels.
    private const val TARGET = "f7"
    private const val API = "80.0"

    // Catalog listing is cached both in memory and on disk: the data changes
    // upstream at most a few times a day, and refetching two hundred entries
    // on every tab switch made the catalog feel broken. Pull-to-refresh is the
    // explicit escape hatch.
    private var memoryCache: List<CatalogApp>? = null
    private var diskCacheFile: java.io.File? = null
    private val detailsCache = java.util.concurrent.ConcurrentHashMap<String, CatalogDetail>()
    private val iconCacheDir = java.util.concurrent.ConcurrentHashMap<String, ByteArray>()

    /** Hands the client a cache directory; called once from the library owner. */
    fun initDiskCache(cacheDir: java.io.File) {
        diskCacheFile = java.io.File(cacheDir, "catalog_listing.json")
        categoriesDiskFile = java.io.File(cacheDir, "catalog_categories.json")
        if (memoryCache == null) {
            memoryCache = readDiskCache()
        }
        if (categoriesCache == null) {
            categoriesCache = readCategoriesDisk()
        }
    }

    private fun readDiskCache(): List<CatalogApp>? {
        val file = diskCacheFile ?: return null
        return runCatching {
            if (!file.exists()) return null
            val array = JSONArray(file.readText())
            (0 until array.length()).map { i ->
                val o = array.getJSONObject(i)
                CatalogApp(
                    uid = o.getString("uid"),
                    alias = o.getString("alias"),
                    name = o.getString("name"),
                    author = o.getString("author"),
                    shortDescription = o.getString("shortDescription"),
                    versionName = o.getString("versionName"),
                    versionUid = o.getString("versionUid"),
                    category = o.getString("category"),
                    sdkTarget = o.getString("sdkTarget"),
                    sdkApi = o.getString("sdkApi"),
                )
            }.takeIf { it.isNotEmpty() }
        }.getOrNull()
    }

    private fun writeDiskCache(apps: List<CatalogApp>) {
        val file = diskCacheFile ?: return
        runCatching {
            val array = JSONArray()
            for (app in apps) {
                array.put(
                    JSONObject()
                        .put("uid", app.uid)
                        .put("alias", app.alias)
                        .put("name", app.name)
                        .put("author", app.author)
                        .put("shortDescription", app.shortDescription)
                        .put("versionName", app.versionName)
                        .put("versionUid", app.versionUid)
                        .put("category", app.category)
                        .put("sdkTarget", app.sdkTarget)
                        .put("sdkApi", app.sdkApi),
                )
            }
            val tmp = java.io.File(file.parentFile, file.name + ".tmp")
            tmp.writeText(array.toString())
            if (!tmp.renameTo(file)) {
                file.writeText(array.toString())
                tmp.delete()
            }
        }
    }

    private var categoriesCache: List<CatalogCategory>? = null
    private var categoriesDiskFile: java.io.File? = null

    private fun readCategoriesDisk(): List<CatalogCategory>? {
        val file = categoriesDiskFile ?: return null
        return runCatching {
            if (!file.exists()) return null
            val array = JSONArray(file.readText())
            (0 until array.length()).map { i ->
                val o = array.getJSONObject(i)
                CatalogCategory(
                    id = o.getString("id"),
                    name = o.getString("name"),
                    priority = o.getInt("priority"),
                )
            }.takeIf { it.isNotEmpty() }
        }.getOrNull()
    }

    private fun writeCategoriesDisk(categories: List<CatalogCategory>) {
        val file = categoriesDiskFile ?: return
        runCatching {
            val array = JSONArray()
            for (category in categories) {
                array.put(
                    JSONObject()
                        .put("id", category.id)
                        .put("name", category.name)
                        .put("priority", category.priority),
                )
            }
            val tmp = java.io.File(file.parentFile, file.name + ".tmp")
            tmp.writeText(array.toString())
            if (!tmp.renameTo(file)) {
                file.writeText(array.toString())
                tmp.delete()
            }
        }
    }

    suspend fun fetchCategories(): List<CatalogCategory> = withContext(Dispatchers.IO) {
        categoriesCache?.let { return@withContext it }
        val json = httpGet("$BASE/category")
        if (json == null) {
            dev.narval.diagnostics.NarvalLog.w("catalog", "categories fetch failed — offline?")
            return@withContext emptyList()
        }
        val array = JSONArray(json)
        val result = mutableListOf<CatalogCategory>()
        for (i in 0 until array.length()) {
            val obj = array.getJSONObject(i)
            result.add(
                CatalogCategory(
                    id = obj.optString("_id"),
                    name = obj.optString("name").lowercase(),
                    priority = obj.optInt("priority"),
                ),
            )
        }
        categoriesCache = result.sortedBy { it.priority }
        writeCategoriesDisk(categoriesCache!!)
        dev.narval.diagnostics.NarvalLog.i("catalog", "categories loaded: ${categoriesCache!!.size}")
        categoriesCache!!
    }

    /** Null means the network failed — an empty catalog is never a valid
     *  answer, so callers can tell "offline" apart from "no entries". A
     *  failed refresh keeps the stale cache instead of erasing it, which is
     *  what made the catalog look broken the moment connectivity dropped. */
    suspend fun fetchApplications(forceRefresh: Boolean = false): List<CatalogApp>? = withContext(Dispatchers.IO) {
        if (!forceRefresh) {
            memoryCache?.let { return@withContext it }
        }
        val fresh = fetchApplicationsRemote()
        if (fresh != null) {
            memoryCache = fresh
            writeDiskCache(fresh)
            dev.narval.diagnostics.NarvalLog.i("catalog", "listing refreshed: ${fresh.size} entries")
            fresh
        } else {
            dev.narval.diagnostics.NarvalLog.w(
                "catalog",
                "listing fetch failed — ${if (memoryCache != null) "keeping stale cache" else "no cache"}",
            )
            memoryCache
        }
    }

    // Pagination self-terminates: the api answers a short or empty page at
    // the end of the listing. An earlier revision capped the walk at 200
    // entries — a third of the real catalog — and the store silently showed
    // only the most recently updated slice.
    private suspend fun fetchApplicationsRemote(): List<CatalogApp>? = withContext(Dispatchers.IO) {
        val apps = mutableListOf<CatalogApp>()
        var offset = 0
        val pageSize = 100
        while (true) {
            val json = httpGet("$BASE/application?limit=$pageSize&offset=$offset&sort_by=updated_at&sort_order=-1")
                ?: return@withContext null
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
            }
            offset += array.length()
            if (array.length() < pageSize) break
        }
        apps
    }

    // Detail prefetch: opening a store page used to cost a full network
    // roundtrip for the json plus one per asset, so the first tap on every
    // row felt broken. Once a listing lands, a single background pass walks
    // it in display order — the same order the user scrolls — warming detail
    // json, icon and screenshots through the very caches the detail screen
    // reads. Chunks of three are deliberate: gentle on the radio and on the
    // catalog api, yet fast enough that a deliberate tap is almost always a
    // cache hit. A detail failure means the network is gone, so the pass
    // abandons instead of burning the rest of the list; the next refresh
    // re-arms whatever is still cold.
    private val prefetchScope = kotlinx.coroutines.CoroutineScope(
        Dispatchers.IO + kotlinx.coroutines.SupervisorJob(),
    )
    private val prefetchRunning = java.util.concurrent.atomic.AtomicBoolean(false)

    /** Starts a background warm-up over the listing; safe to call again on
     *  every refresh — one pass runs at a time and cached entries cost
     *  nothing. */
    fun prefetchDetails(apps: List<CatalogApp>) {
        if (!prefetchRunning.compareAndSet(false, true)) return
        prefetchScope.launch {
            try {
                // The warm horizon is bounded deliberately: detail payloads
                // carry every screenshot, and walking the full catalog would
                // burn hundreds of megabytes of metered traffic on entries
                // nobody scrolls to. Sixty rows covers real browsing depth
                // in display order; anything colder warms through the lazy
                // path at a one-roundtrip cost on first tap.
                val cold = apps.take(60).filter { !detailsCache.containsKey(it.uid) }
                for (chunk in cold.chunked(3)) {
                    val results = chunk.map { app ->
                        async { fetchDetail(app) }
                    }.map { it.await() }
                    if (results.any { it == null }) break
                    for (detail in results) {
                        detail ?: continue
                        if (detail.iconUri.isNotBlank()) downloadAsset(detail.iconUri)
                        for (shot in detail.screenshots) downloadAsset(shot)
                    }
                }
            } finally {
                prefetchRunning.set(false)
            }
        }
    }

    /** Full store-page information for one application: long description,
     *  changelog, screenshots and icon, everything the official catalog page
     *  shows. Detail json and assets are normally warm already thanks to the
     *  listing prefetch; the lazy path remains for the cold-start tap. */
    suspend fun fetchDetail(app: CatalogApp): CatalogDetail? = withContext(Dispatchers.IO) {
        detailsCache[app.uid]?.let { return@withContext it }
        val json = httpGet("$BASE/application/${app.uid}") ?: return@withContext null
        val obj = JSONObject(json)
        val version = obj.optJSONObject("current_version") ?: return@withContext null
        val screenshots = mutableListOf<String>()
        val array = version.optJSONArray("screenshots")
        if (array != null) {
            for (i in 0 until array.length()) screenshots.add(array.optString(i))
        }
        val detail = CatalogDetail(
            description = version.optString("description"),
            changelog = version.optString("changelog"),
            iconUri = version.optString("icon_uri"),
            screenshots = screenshots.filter { it.isNotBlank() },
            downloads = obj.optLong("downloads", 0),
        )
        detailsCache[app.uid] = detail
        detail
    }

    /** Raw bytes of a catalog asset (screenshot or icon); null on failure. */
    suspend fun downloadAsset(url: String): ByteArray? = withContext(Dispatchers.IO) {
        iconCacheDir[url]?.let { return@withContext it }
        val bytes = httpGetBytes(url)
        if (bytes != null) iconCacheDir[url] = bytes
        bytes
    }

    /** Downloads the fap bytes for a catalog version. Returns null on failure
     *  or when the payload is not a fap ELF container. */
    suspend fun downloadFap(app: CatalogApp): ByteArray? = withContext(Dispatchers.IO) {
        // Builds exist only for the sdk coordinates the catalog compiled
        // against; anything else answers a json detail error, not a fap.
        val bytes = httpGetBytes("$BASE/application/version/${app.versionUid}/build/${app.sdkTarget}/${app.sdkApi}")
        if (bytes == null) {
            dev.narval.diagnostics.NarvalLog.w("catalog", "download failed: ${app.alias}")
            return@withContext null
        }
        // Direct fap: ELF magic. Bundles (tar) are not unpacked yet.
        if (bytes.size > 4 && bytes[0] == 0x7f.toByte() && bytes[1] == 'E'.code.toByte()) {
            dev.narval.diagnostics.NarvalLog.i("catalog", "downloaded ${app.alias}: ${bytes.size} bytes")
            bytes
        } else {
            dev.narval.diagnostics.NarvalLog.w(
                "catalog",
                "download payload is not a fap: ${app.alias} (${bytes.size} bytes)",
            )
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
                    // Catalog payloads are small json/icons — a hostile or
                    // broken response must not be able to exhaust memory.
                    connection.inputStream.use { stream ->
                        val cap = 32 * 1024 * 1024
                        val out = java.io.ByteArrayOutputStream()
                        val buf = ByteArray(16384)
                        var total = 0
                        while (true) {
                            val n = stream.read(buf)
                            if (n < 0) break
                            total += n
                            if (total > cap) return@use null
                            out.write(buf, 0, n)
                        }
                        out.toByteArray()
                    }
                }
            } finally {
                connection.disconnect()
            }
        } catch (e: Exception) {
            null
        }
    }
}
