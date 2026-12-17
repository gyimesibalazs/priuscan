package hu.codingo.priuscan

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.net.wifi.SupplicantState
import android.net.wifi.WifiManager
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.provider.Settings
import android.util.Log
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Helps the head unit find the phone's hotspot sooner after wake-up.
 *
 * While disconnected with the screen on, Android scans for known networks less and less often. A
 * hotspot that appears a little late is then noticed only by a much later scan. Extra scans close that
 * gap: the system evaluates every finished scan and joins a saved network by itself, so nothing here
 * picks a network or touches the saved ones.
 *
 * Scanning shares the 2.4 GHz radio with Bluetooth audio, so it is dense only for the first minutes,
 * stops as soon as Wi-Fi is up, and gives up until the next wake-up / connection loss.
 */
class WifiNudge(private val ctx: Context) {
    private val wifi = ctx.applicationContext.getSystemService(WifiManager::class.java)
    private val cm = ctx.getSystemService(ConnectivityManager::class.java)
    private val h = Handler(Looper.getMainLooper())
    private val networks = HashSet<Network>()
    private var since = 0L                 // start of the current search (elapsedRealtime), 0 = idle
    private var scans = 0
    private var refused = 0
    private val firstSeen = HashMap<String, Long>()   // SSID -> when it first showed up in this search

    private val tick = object : Runnable {
        override fun run() {
            if (since == 0L) return
            val age = SystemClock.elapsedRealtime() - since
            if (age > GIVE_UP_MS) { report("gave up"); since = 0L; return }
            if (wifi?.isWifiEnabled == true && !joining()) {
                @Suppress("DEPRECATION")
                val ok = try { wifi.startScan() } catch (_: Exception) { false }
                if (ok) scans++ else refused++
            }
            h.postDelayed(this, if (age < DENSE_MS) DENSE_STEP_MS else SPARSE_STEP_MS)
        }
    }

    private val netCb = object : ConnectivityManager.NetworkCallback() {
        override fun onAvailable(n: Network) { h.post {
            networks.add(n)
            if (since != 0L) { report("connected"); since = 0L; h.removeCallbacks(tick) }
        } }
        override fun onLost(n: Network) { h.post { networks.remove(n); if (networks.isEmpty()) search() } }
    }

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            if (i.action == Intent.ACTION_SCREEN_ON) { if (networks.isEmpty()) search() }
            else if (since != 0L) noteSeen()
        }
    }

    fun start() {
        // lifts the "4 scans per 2 minutes" limit (Android 10; newer versions ignore the key). Needs
        // WRITE_SECURE_SETTINGS; without it the surplus scans are simply refused.
        try {
            if (Settings.Global.getInt(ctx.contentResolver, THROTTLE, 1) != 0)
                Settings.Global.putInt(ctx.contentResolver, THROTTLE, 0)
        } catch (_: Exception) {}
        val f = IntentFilter(Intent.ACTION_SCREEN_ON).apply { addAction(WifiManager.SCAN_RESULTS_AVAILABLE_ACTION) }
        ctx.registerReceiver(receiver, f)      // both are protected system broadcasts
        try {
            // a default request excludes VPNs, so the WireGuard tunnel doesn't count as Wi-Fi
            cm?.registerNetworkCallback(
                NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI).build(), netCb)
        } catch (_: Exception) {}
        h.postDelayed({ if (networks.isEmpty()) search() }, 1000)   // the callback reports a live network first
    }

    fun stop() {
        since = 0L
        h.removeCallbacksAndMessages(null)
        try { ctx.unregisterReceiver(receiver) } catch (_: Exception) {}
        try { cm?.unregisterNetworkCallback(netCb) } catch (_: Exception) {}
    }

    private fun search() {
        since = SystemClock.elapsedRealtime(); scans = 0; refused = 0; firstSeen.clear()
        h.removeCallbacks(tick); h.post(tick)
    }

    /** An attempt is under way (association .. DHCP): a scan now would only slow it down. */
    @Suppress("DEPRECATION")
    private fun joining(): Boolean = when (try { wifi?.connectionInfo?.supplicantState } catch (_: Exception) { null }) {
        SupplicantState.AUTHENTICATING, SupplicantState.ASSOCIATING, SupplicantState.ASSOCIATED,
        SupplicantState.FOUR_WAY_HANDSHAKE, SupplicantState.GROUP_HANDSHAKE, SupplicantState.COMPLETED -> true
        else -> false
    }

    @Suppress("DEPRECATION")
    private fun noteSeen() {
        try {
            wifi?.scanResults?.forEach { r ->
                val at = r.timestamp / 1000     // us since boot; older = a cached result of an earlier search
                if (at >= since && !r.SSID.isNullOrEmpty()) firstSeen.putIfAbsent(r.SSID, at)
            }
        }
        catch (_: Exception) {}        // no location permission -> only the timing of the hotspot is lost
    }

    /** One line per search: where the time went (waiting for the hotspot to appear vs joining it). */
    @Suppress("DEPRECATION")
    private fun report(what: String) {
        val now = SystemClock.elapsedRealtime()
        val ssid = try { wifi?.connectionInfo?.ssid?.trim('"') } catch (_: Exception) { null }
        val seen = firstSeen[ssid]?.let { "%.1f".format(Locale.US, (it - since) / 1000.0) } ?: "?"
        val line = "%s %s after %.1f s, network visible at %s s, scans %d, refused %d, uptime %d s".format(Locale.US,
            SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date()), what,
            (now - since) / 1000.0, seen, scans, refused, now / 1000)
        Log.i("PCwifi", line)
        Thread {
            try {
                val f = File(ctx.getExternalFilesDir(null) ?: return@Thread, "wifi.log")
                if (f.length() > 64_000) f.delete()
                f.appendText(line + "\n")
            } catch (_: Exception) {}
        }.start()
    }

    private companion object {
        const val THROTTLE = "wifi_scan_throttle_enabled"
        const val DENSE_STEP_MS = 8_000L
        const val DENSE_MS = 180_000L
        const val SPARSE_STEP_MS = 30_000L
        const val GIVE_UP_MS = 1_800_000L
    }
}
