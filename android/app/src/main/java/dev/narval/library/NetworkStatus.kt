package dev.narval.library

import android.content.Context
import android.net.ConnectivityManager
import android.net.NetworkCapabilities

/** One-shot connectivity probe for the catalog screens. The catalog client
 *  itself reports failure with nulls; this answers the "why" so the ui can
 *  say offline instead of a generic error. */
object NetworkStatus {
    fun isOnline(context: Context): Boolean {
        val manager = context.getSystemService(Context.CONNECTIVITY_SERVICE) as? ConnectivityManager
            ?: return false
        val network = manager.activeNetwork ?: return false
        val capabilities = manager.getNetworkCapabilities(network) ?: return false
        return capabilities.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
    }
}
