package hu.codingo.priuscan

import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.media.AudioManager
import android.media.MediaMetadata
import android.media.browse.MediaBrowser
import android.media.session.MediaController
import android.media.session.PlaybackState
import android.net.ConnectivityManager
import android.net.Network
import android.net.NetworkCapabilities
import android.net.NetworkRequest
import android.os.Handler
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.util.Log
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Starts the music again after the head unit wakes up, if it was playing when the car was left.
 *
 * The Music Assistant app plays through its own player on this device, and that player exists on the
 * server only while the app is connected. After a wake-up the queue is still there but nothing presses
 * play. The app exports a media browser service (its Android Auto entry); binding to it starts the app
 * in the background and hands out its media session, which is all that is used here: the playback
 * state is watched, and one "play" is sent.
 *
 * Two things the session does not tell, and how they are covered:
 *  - A stop by the user and a stop caused by the car going off look the same. A stop counts as the
 *    user's only when the screen stays on and Wi-Fi stays up for a while after it; everything else
 *    leaves the "was playing" mark in place.
 *  - The session may present another player of the server (a speaker at home) instead of the local
 *    one, and "play" goes to whichever is presented. So "playing" is believed only together with sound
 *    on this device, play is sent only once the session shows the track that was last heard here, and
 *    if no sound follows the play it is taken back with a pause.
 */
class MediaResume(private val ctx: Context, private val prefs: Prefs) {
    // own file: written while driving, and the power may be cut at any moment (see Prefs)
    private val st = ctx.getSharedPreferences("priuscan_media", Context.MODE_PRIVATE)
    private val h = Handler(Looper.getMainLooper())
    private val audio = ctx.getSystemService(AudioManager::class.java)
    private val cm = ctx.getSystemService(ConnectivityManager::class.java)
    private val power = ctx.getSystemService(PowerManager::class.java)

    private var started = false
    private var browser: MediaBrowser? = null
    private var ctl: MediaController? = null
    private var fails = 0
    private val nets = HashSet<Network>()

    private var armed = false      // sound from the local player was heard in this wake / Wi-Fi period
    private var stopAt = 0L        // when the session left "playing" (elapsedRealtime), 0 = it did not
    private var tried = false      // one resume per wake / Wi-Fi period
    private var tryFrom = 0L       // waiting for the saved track to show up since, 0 = not waiting
    private var sentAt = 0L        // play sent at, 0 = nothing to verify
    private var matches = 0
    private var savedAt = 0L

    private val tick = object : Runnable {
        override fun run() {
            if (!started) return
            try { step() } catch (e: Exception) { Log.w(TAG, "step", e) }
            h.postDelayed(this, STEP_MS)
        }
    }

    private val connCb = object : MediaBrowser.ConnectionCallback() {
        override fun onConnected() {
            val b = browser ?: return
            try { ctl = MediaController(ctx, b.sessionToken); fails = 0; kick() }
            catch (e: Exception) { Log.w(TAG, "controller", e); reconnect() }
        }
        override fun onConnectionSuspended() { ctl = null; reconnect() }   // the other app went away
        override fun onConnectionFailed() { ctl = null; reconnect() }      // not installed / not up yet
    }

    private val netCb = object : ConnectivityManager.NetworkCallback() {
        override fun onAvailable(n: Network) { h.post { nets.add(n); kick() } }
        override fun onLost(n: Network) { h.post { nets.remove(n); if (nets.isEmpty()) newPeriod() } }
    }

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            if (i.action == Intent.ACTION_SCREEN_OFF) newPeriod() else kick()
        }
    }

    /** Follows the setting: safe to call again whenever it changes. */
    fun apply() { if (prefs.musicResume) start() else stop() }

    private fun start() {
        if (started) return
        started = true
        val f = IntentFilter(Intent.ACTION_SCREEN_ON).apply { addAction(Intent.ACTION_SCREEN_OFF) }
        ctx.registerReceiver(receiver, f)      // both are protected system broadcasts
        try {
            cm?.registerNetworkCallback(
                NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI).build(), netCb)
        } catch (_: Exception) {}
        connect()
        h.postDelayed(tick, STEP_MS)
    }

    fun stop() {
        if (!started) return
        started = false
        h.removeCallbacksAndMessages(null)
        try { ctx.unregisterReceiver(receiver) } catch (_: Exception) {}
        try { cm?.unregisterNetworkCallback(netCb) } catch (_: Exception) {}
        try { browser?.disconnect() } catch (_: Exception) {}
        browser = null; ctl = null; nets.clear()
        newPeriod()
    }

    private fun connect() {
        if (!started) return
        try { browser?.disconnect() } catch (_: Exception) {}
        ctl = null
        try {
            browser = MediaBrowser(ctx, ComponentName(PLAYER_PKG, PLAYER_SVC), connCb, null).also { it.connect() }
        } catch (e: Exception) { Log.w(TAG, "connect", e); reconnect() }
    }

    private fun reconnect() {
        if (!started) return
        fails++
        h.postDelayed({ connect() }, if (fails <= 20) RETRY_MS else RETRY_SLOW_MS)
    }

    /** The screen went off or Wi-Fi went away: whatever stops now was not stopped by the user, and the
     *  next wake-up / connection gets its own resume. */
    private fun newPeriod() { armed = false; stopAt = 0L; tried = false; tryFrom = 0L; sentAt = 0L; matches = 0 }

    /** A moment a resume may start from: Wi-Fi came up, the screen came on, the session got connected. */
    private fun kick() {
        if (!started || tried || tryFrom != 0L || sentAt != 0L) return
        if (nets.isEmpty() || ctl == null) return
        if (!st.getBoolean(K_WANT, false)) return
        val limitH = prefs.musicResumeHours
        val age = System.currentTimeMillis() - st.getLong(K_AT, 0L)     // negative = the clock was set back
        if (limitH > 0 && age > limitH * 3_600_000L) { tried = true; log("not resumed: last played %d h ago".format(Locale.US, age / 3_600_000L)); return }
        tryFrom = SystemClock.elapsedRealtime(); matches = 0
    }

    private fun step() {
        val c = ctl ?: return
        val now = SystemClock.elapsedRealtime()
        val ps = c.playbackState
        val state = ps?.state ?: PlaybackState.STATE_NONE
        val playing = state == PlaybackState.STATE_PLAYING
        val sound = audio?.isMusicActive == true

        if (playing && sound) {                 // the local player is audible
            if (sentAt != 0L) log("resumed")
            sentAt = 0L; tryFrom = 0L; stopAt = 0L; tried = true; armed = true
            remember(c.metadata)
            return
        }
        if (sentAt != 0L) {                     // play was sent: sound has to follow
            if (now - sentAt > VERIFY_MS) {
                if (playing) { c.transportControls.pause(); log("playing but silent here: paused again") }
                else log("play had no effect")
                sentAt = 0L
            }
            return
        }
        if (tryFrom != 0L) { await(c, now, ps, sound); return }

        // was it stopped by the user?
        if (!armed || playing) return           // playing without sound yet: undecided
        if (state != PlaybackState.STATE_PAUSED && state != PlaybackState.STATE_STOPPED &&
            state != PlaybackState.STATE_NONE) { stopAt = 0L; return }      // buffering, connection error
        if (stopAt == 0L) { stopAt = now; return }
        if (now - stopAt < CONFIRM_MS) return
        if (nets.isEmpty() || power?.isInteractive != true) return
        if (audio?.mode != AudioManager.MODE_NORMAL) { stopAt = now; return }   // a call holds it, not the user
        st.edit().putBoolean(K_WANT, false).apply()
        armed = false; stopAt = 0L
        log("stopped by the user")
    }

    /** Waits until the session presents the track last heard here, then sends one play. */
    private fun await(c: MediaController, now: Long, ps: PlaybackState?, sound: Boolean) {
        if (now - tryFrom > WAIT_MS) { tried = true; tryFrom = 0L; log("not resumed: the saved track did not show up"); return }
        val state = ps?.state ?: PlaybackState.STATE_NONE
        val idle = state == PlaybackState.STATE_PAUSED || state == PlaybackState.STATE_STOPPED ||
            state == PlaybackState.STATE_NONE
        val canPlay = ps != null && ps.actions and (PlaybackState.ACTION_PLAY or PlaybackState.ACTION_PLAY_PAUSE) != 0L
        // sound = something else is playing on this device; it is not interrupted
        if (sound || !idle || !canPlay || !sameTrack(c.metadata)) { matches = 0; return }
        if (++matches < 2) return               // the presented player may still change right after connecting
        c.transportControls.play()
        log("play sent %.1f s after Wi-Fi + session".format(Locale.US, (now - tryFrom) / 1000.0))
        sentAt = now; tryFrom = 0L; tried = true
    }

    private fun remember(md: MediaMetadata?) {
        val title = md?.getString(MediaMetadata.METADATA_KEY_TITLE) ?: ""
        val wall = System.currentTimeMillis()
        val same = st.getBoolean(K_WANT, false) && title == st.getString(K_TITLE, null)
        if (same && wall - savedAt in 0 until REFRESH_MS) return
        savedAt = wall
        st.edit().putBoolean(K_WANT, true).putLong(K_AT, wall).putString(K_TITLE, title)
            .putString(K_ALBUM, md?.getString(MediaMetadata.METADATA_KEY_ALBUM) ?: "")
            .putLong(K_DUR, md?.getLong(MediaMetadata.METADATA_KEY_DURATION) ?: 0L).apply()
    }

    /** A track is recognised by its title. A live stream changes its title with every song, so there
     *  the album line (the station) has to do. */
    private fun sameTrack(md: MediaMetadata?): Boolean {
        md ?: return false
        val title = md.getString(MediaMetadata.METADATA_KEY_TITLE) ?: ""
        if (title.isNotEmpty() && title == st.getString(K_TITLE, null)) return true
        val album = md.getString(MediaMetadata.METADATA_KEY_ALBUM) ?: ""
        return st.getLong(K_DUR, 0L) <= 0L && md.getLong(MediaMetadata.METADATA_KEY_DURATION) <= 0L &&
            album.isNotEmpty() && album == st.getString(K_ALBUM, null)
    }

    private fun log(what: String) {
        val line = "%s %s, uptime %d s".format(Locale.US,
            SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(Date()), what, SystemClock.elapsedRealtime() / 1000)
        Log.i(TAG, line)
        Thread {
            try {
                val f = File(ctx.getExternalFilesDir(null) ?: return@Thread, "media.log")
                if (f.length() > 64_000) f.delete()
                f.appendText(line + "\n")
            } catch (_: Exception) {}
        }.start()
    }

    private companion object {
        const val TAG = "PCmedia"
        const val PLAYER_PKG = "io.music_assistant.client"
        const val PLAYER_SVC = "io.music_assistant.client.services.AndroidAutoPlaybackService"
        const val K_WANT = "want"; const val K_AT = "at"; const val K_TITLE = "title"
        const val K_ALBUM = "album"; const val K_DUR = "dur"
        const val STEP_MS = 2_000L
        const val CONFIRM_MS = 30_000L      // a stop has to outlive this, screen on and Wi-Fi up, to be the user's
        const val WAIT_MS = 120_000L        // for the saved track to show up after a wake-up
        const val VERIFY_MS = 20_000L       // for sound after the play
        const val REFRESH_MS = 300_000L     // "still playing" time stamp, for the age limit
        const val RETRY_MS = 15_000L
        const val RETRY_SLOW_MS = 300_000L
    }
}
