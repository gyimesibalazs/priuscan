#pragma once
// Prius CAN parse logic — PURE C++, no ESPHome dependency.
// Every formula comes from the PriusChat GenIII Torque CSV (verified).
// Sending on can0 and publishing the sensors is done by the YAML; this header
// only decodes and writes into its own value store (prius::V[]).
//
// Phase 2B: a FIXED-INDEX float array (V[]) instead of the old std::map<string,float>.
// On the hot path (parse/emit/compute) there is no string hashing and no heap allocation;
// emit_json is an integer-based formatter (no software double dtoa) -> the C3 doesn't
// drop consecutive frames because of an ill-timed allocation/dtoa spike.

#include <vector>
#include <map>
#include <algorithm>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <fcntl.h>

namespace prius {

// --- Value-store indexes. The [CT .. LOOPS] order is BIT-FOR-BIT the order of
//     the JSON keys (KEYS / FIELDS). B01..B14 is CONTIGUOUS so that V[B01+i] is
//     indexable. RAW0..RAW7 after LOOPS does NOT go into the JSON (only the YAML
//     web UI reads it for G-sensor calibration), hence they come after N_JSON. ---
enum VKey {
  CT, RPM, SPD, SOC, LOAD, MAF, MAP, IAT, THR, PEDAL, VBAT, AMB, RUN, FUEL,
  MG1T, MG1R, MG1Q, MG2T, MG2R, MG2Q, INV1, INV2, BTU, BTL, VL, VH, INVCT, INVWP, ACW,
  HVA, HVDIS, HVCHG, BMIN, BMAX, BLKD, WEAKB, MAXR, THOT, HVAIR, TB1, TB2, TB3,
  B01, B02, B03, B04, B05, B06, B07, B08, B09, B10, B11, B12, B13, B14,
  CABIN, SETT, COMP, EVAP, SOLAR,
  WFL, WFR, WRL, WRR, WDIF, GLAT, GFWD, STEER, BRKP, MG2POW, MG1POW, BRKPOS, HSI,
  ENGNM, INJML, INJUS, BATTFAN, ECUMODE, FANMODE, DTCCUR, DTCHIST,
  ACAMB, BLOWER, ACPRESS, FUELIN, FUELL, FUELGM,
  CTR, WPRUN, WPW, CELLW,
  ELEN, EFF, EOK, LOOPS,
  GEAR, TURN, SETSPD,           // from passive broadcast frames (0x127/0x614/0x1D3)
  CWL, WBLK, WZ,                // self-learning weak-block layer: level / block index / EWMA z
  RASYM, RWBLK,                 // per-block R asymmetry warning: level (0/1/2) / worst block index
  TDIST, TFUEL, TAVG,           // since start: distance (km) / fuel (l) / average (l/100km)
  CAPAH, CAPKWH,                // self-learned pack capacity: Ah / kWh (coulomb counting)
  TMOVE, TSPD,                  // since boot: active moving time (s) / avg speed (km/h)
  TEV,                          // since boot: pure-EV distance (km, engine off + moving)
  ODO,                          // odometer (km), from 0x611 broadcast bytes[5..7]
  GASB,                         // gas pedal %, from 0x245 b2 (0..200 -> /2 = 0..100)
  LIGHTS,                       // exterior lights bitmask, 0x622 b3 (0x10 pos,0x20 low,0x40 high,0x08 fFog,0x04 rFog)
  AMBL,                         // raw ambient light level, 0x620 b2:b3 BE (~31 bright .. ~600 dark, inverted)
  DMODE,                        // drive mode, 0x49B b4: 0=normal, 1=ECO (0x08), 2=PWR (0x04)
  EVMODE,                       // EV mode on/off, 0x49B b4 bit1 (0x02)
  RANGE,                        // distance-to-empty (km) = fuelL / distance-weighted consumption EMA
  CITY,                         // 1 = inside a built-up area (belterület), set by app geofence via "G1"/"G0"
  YAW,                          // yaw rate (deg/s, + = turning right), 0x024 b0-1 (fw >= 3.54)
  PITCH, ROLL,                  // road slope seen by the G sensor, deg (tilt_tick), zero applied
  N_JSON,                       // number of fields that go into the JSON (length of FIELDS)
  RAW0 = N_JSON, RAW1, RAW2, RAW3, RAW4, RAW5, RAW6, RAW7,
  V_COUNT
};

// The single value store. Static init: every field is NAN ("no data yet" -> JSON
// null). The inline lambda runs once at program startup (ESPHome-free).
inline float V[V_COUNT];
inline bool V_inited = []{ for (int i = 0; i < V_COUNT; i++) V[i] = NAN; return true; }();

// Key names for the string getter and the contract check. The [0, N_JSON) part
// is BIT-FOR-BIT the old emit_json KEYS[] array; at the end the non-JSON raw0..raw7.
inline const char *KEYS[V_COUNT] = {
  "ct","rpm","spd","soc","load","maf","map","iat","thr","pedal","vbat","amb","run","fuel",
  "mg1t","mg1r","mg1q","mg2t","mg2r","mg2q","inv1","inv2","btu","btl","vl","vh","invct","invwp","acw",
  "hvA","hvdis","hvchg","bmin","bmax","blkD","weakB","maxR","tHot","hvAir","tb1","tb2","tb3",
  "b01","b02","b03","b04","b05","b06","b07","b08","b09","b10","b11","b12","b13","b14",
  "cabin","setT","comp","evap","solar",
  "wFL","wFR","wRL","wRR","wDif","gLat","gFwd","steer","brkP","mg2Pow","mg1Pow","brkPos","hsi",
  "engNm","injml","injus","battFan","ecuMode","fanMode","dtcCur","dtcHist",
  "acAmb","blower","acPress","fuelIn","fuelL","fuelGm",
  "ctR","wpRun","wpW","cellW",
  "eLen","eFF","eOK","loops",
  "gear","turn","setSpd",
  "cwL","wblk","wz","rasym","rwblk",
  "tDist","tFuel","tAvg",
  "capAh","capKwh",
  "tMove","tSpd","tEv",
  "odo","gasB","lights","ambL","dmode","ev","range","city","yaw","pitch","roll",
  "raw0","raw1","raw2","raw3","raw4","raw5","raw6","raw7",
};

// Thin string getter ONLY for the YAML template lambdas (cold path, not the parse).
// The hot path reads/writes V[VKey] directly. Unknown key -> NAN.
inline float get(const char *k) {
  for (int i = 0; i < V_COUNT; i++)
    if (std::strcmp(KEYS[i], k) == 0) return V[i];
  return NAN;
}

// ===== Non-blocking serial output (shared by emit_json and the CAN dump) =====
// stdout (USB Serial/JTAG) is set non-blocking so a slow/backed-up host can never
// stall the main loop. A bounded residual buffer preserves byte order; overflow is
// counted in out_dropped instead of blocking. ESPHome-free (POSIX write).
inline bool     out_init = false;
inline char     out_res[512]; inline int out_res_n = 0;   // bounded residual
inline uint32_t out_dropped = 0;                          // bytes dropped on FIFO-full
inline void out_write(const char *p, int len) {
  if (!out_init) { int fl = fcntl(1, F_GETFL, 0); fcntl(1, F_SETFL, fl | O_NONBLOCK); out_init = true; }
  if (out_res_n) {                                  // drain the residual first (order!)
    int w = write(1, out_res, out_res_n);
    if (w > 0) { if (w < out_res_n) memmove(out_res, out_res + w, out_res_n - w); out_res_n -= w; }
  }
  if (out_res_n) {                                  // still backed up -> stash if it fits
    if (out_res_n + len <= (int)sizeof(out_res)) { memcpy(out_res + out_res_n, p, len); out_res_n += len; }
    else out_dropped++;
    return;
  }
  int w = write(1, p, len); if (w < 0) w = 0;
  if (w < len) { int rem = len - w;                 // partial -> stash the remainder
    if (rem <= (int)sizeof(out_res)) { memcpy(out_res, p + w, rem); out_res_n = rem; } else out_dropped++; }
}

// ===== Firmware version + serial OTA request =====
// The app bundles a versioned firmware image and offers an update when FW_VERSION
// is older than the bundled one. "O<size>\n" over serial starts a serial OTA: the
// running firmware writes the streamed image to the inactive OTA partition via the
// IDF esp_ota API (preserves NVS), then reboots. The OTA loop runs in the YAML.
inline constexpr int FW_VERSION = 358;   // 3.58: tank anchor learned only while calm + level; refuel seen with the ignition on
// 3.54: gLat/gFwd in m/s2 + yaw rate (deg/s) from the 0x024 kinematics frame
inline bool ota_request = false;         // set by "O" command, consumed by YAML
inline uint32_t ota_size = 0;            // image size to receive

// ===== App-controlled CAN dump (filtered + deduped) =====
// The app toggles this over serial (D1/D0). Frames in [dump_lo, dump_hi] are emitted
// as "#XXX [len] BB BB..\n", deduped (only on change) to keep the rate low.
inline int      dump_cmd = -1;                 // -1 none, 0/1 requested state (consumed by YAML)
inline uint16_t dump_lo = 0x500, dump_hi = 0x6FF;
inline bool     dump_unknown = false;          // D2: dump every frame we DON'T already decode
inline std::map<uint16_t, std::vector<uint8_t>> dump_last;   // dedup state
inline void dump_clear() { dump_last.clear(); }

// IDs we already decode (broadcasts + diag req/resp + our own tx) -> skipped in D2 mode
// so a discovery capture surfaces only the still-unknown frames.
inline bool dump_is_known(uint16_t id) {
  switch (id) {
    case 0x1C4: case 0x0B4: case 0x127: case 0x614: case 0x1D3: case 0x5C8:
    case 0x5A4: case 0x610: case 0x611: case 0x612: case 0x620: case 0x626:
    case 0x4A1: case 0x320: case 0x245: case 0x025: case 0x024: case 0x622: case 0x0AA:  // decoded broadcasts
    case 0x49B: case 0x399: case 0x4A2: case 0x247:                          // drive-mode / cruise / brake-pos / HSI
    case 0x7DF: case 0x7E0: case 0x7E2: case 0x7C4: case 0x7B0:              // our requests
    case 0x7E8: case 0x7EA: case 0x7CC: case 0x7B8:                          // diag responses
      return true;
    default: return false;
  }
}
inline void dump_frame(uint16_t id, const uint8_t *d, int n) {
  if (dump_unknown) { if (dump_is_known(id)) return; }       // D2: only unknown frames
  else if (id < dump_lo || id > dump_hi) return;             // D1: ID range filter
  auto it = dump_last.find(id);                              // dedup: only on change
  if (it != dump_last.end() && (int)it->second.size() == n && !memcmp(it->second.data(), d, n)) return;
  dump_last[id].assign(d, d + n);
  char line[80]; int off = snprintf(line, sizeof(line), "#%03X [%d]", (unsigned)id, n);
  for (int i = 0; i < n; i++) off += snprintf(line + off, sizeof(line) - off, " %02X", d[i]);
  line[off++] = '\n'; out_write(line, off);
}

// ===== Refuel detection + last-refuel timestamp (persisted) =====
// fuelIn (0x5A4 broadcast, ~0..40 scale) jumps up on refuel. We track a slow
// baseline and, when parked, a jump >= REFUEL_DELTA marks a refuel -> record the
// wall-clock epoch. The epoch persists via an ESPHome global (uint32). Declared
// before the host-time block because parse_host_line back-corrects these (#4).
inline float fuel_ref = -1;             // slow-tracked fuel-level baseline
inline uint32_t last_refuel_epoch = 0;  // unix seconds of the last detected refuel
inline float fuel_corr = 1.0f;          // user fuel-consumption correction (calibrate to the pump);
                                        // app sets it via "F<value>", persisted as an ESPHome global

// ===== Power-off (ignition) detection + NVS persistence =====
// TEST stage: on ignition-off we save only the shutdown epoch + a save counter, so the
// Android side can validate persistence (offTs ~= when it was switched off, offN grows
// every power-cycle). Detector = bus-silence: the fast powertrain frame (0x1C4) stops
// within ~1 s of ignition-off. Real learned data will be added once persistence is proven.
inline uint32_t last_pwr_ms = 0;        // millis() of the last 0x1C4 (fast powertrain) frame
inline bool     persist_done = false;   // one save per power-down (re-armed when bus is alive)
inline uint32_t boot_off_epoch = 0;     // restored last-shutdown epoch  -> JSON "offTs"
inline uint32_t boot_off_n = 0;         // restored save counter         -> JSON "offN"
// ---- read-only diagnostic PROBE ("X<reqid> <hex bytes>" from the host) -------------------
// One single-frame request to any diagnostic address 0x700..0x7FF, squeezed in between the
// regular polls (which pause until the answer is complete or PROBE_TIMEOUT_MS passes), the
// answer (any 0x7xx frame that is not one of our polled ECUs, ISO-TP reassembled) goes out as
//   {"xr":{"req":"780","rsp":"788","d":"53 01 ..."}}   or   {"xr":{"req":"780","to":1}}  (no answer)
// HARD RULE: only READ services are let through, enforced HERE in the firmware and not in the
// app -- some of the ECUs on this bus (airbag!) must never get a write / clear / active-test /
// session-change request from us. Rejected: {"xr":{"req":"780","err":"svc"}}.
inline constexpr uint32_t PROBE_TIMEOUT_MS = 400;
inline uint8_t  probe_state = 0;          // 0 idle, 1 queued, 2 waiting for the answer, 3 result ready
inline uint16_t probe_req = 0, probe_rsp = 0;
inline uint8_t  probe_tx[8]; inline uint8_t probe_txn = 0;
inline uint8_t  probe_buf[300]; inline int probe_len = 0, probe_got = 0;
inline uint32_t probe_t = 0;
inline const char *probe_err = nullptr;
inline bool probe_service_ok(uint8_t sid) {
  switch (sid) {
    case 0x01: case 0x02: case 0x03: case 0x07: case 0x09: case 0x0A:   // OBD-II read modes
    case 0x12: case 0x13: case 0x17: case 0x18: case 0x19:             // read DTC / freeze frame (KWP + UDS)
    case 0x1A: case 0x21: case 0x22:                                   // ECU identification / read data
    case 0x3E:                                                         // tester present
      return true;
    default: return false;
  }
}
inline bool probe_is_polled(uint16_t rsp) {   // our regular ECUs: their answers belong to the poll path
  return rsp == 0x7E8 || rsp == 0x7EA || rsp == 0x7CC || rsp == 0x7B8;
}
inline void probe_parse(const char *a) {      // "780 13" / "780 21 01"
  unsigned id = 0; int n = 0;
  if (probe_state == 1 || probe_state == 2) return;                    // one at a time
  if (sscanf(a, " %x%n", &id, &n) != 1) return;
  probe_req = (uint16_t)id; probe_rsp = 0; probe_len = probe_got = 0; probe_err = nullptr; probe_txn = 0;
  a += n;
  unsigned b; uint8_t pl[7]; int k = 0;
  while (k < 7 && sscanf(a, " %x%n", &b, &n) == 1) { pl[k++] = (uint8_t)b; a += n; }
  if (id < 0x700 || id > 0x7FF || id == 0x7DF || probe_is_polled((uint16_t)(id + 8))) probe_err = "id";
  else if (k == 0) probe_err = "len";
  else if (!probe_service_ok(pl[0])) probe_err = "svc";
  if (probe_err) { probe_state = 3; return; }
  std::memset(probe_tx, 0, 8); probe_tx[0] = (uint8_t)k; std::memcpy(probe_tx + 1, pl, k); probe_txn = 8;
  probe_state = 1;
}
// Every received frame passes here (YAML catch-all). Returns the ID to send an ISO-TP flow
// control to (the probe request ID) when a first frame arrived, else 0.
inline uint16_t on_probe_frame(uint16_t id, const uint8_t *x, int n, uint32_t now_ms) {
  if (probe_state != 2 || id < 0x700 || id > 0x7FF || probe_is_polled(id) || n < 2) return 0;
  if (probe_rsp && id != probe_rsp) return 0;
  uint8_t pci = x[0] >> 4;
  if (pci == 0x0) {
    int len = x[0] & 0x0F; if (len == 0 || n < 1 + len) return 0;
    if (len >= 3 && x[1] == 0x7F && x[3] == 0x78) { probe_t = now_ms; return 0; }   // "response pending": keep waiting
    probe_rsp = id; probe_len = probe_got = len; std::memcpy(probe_buf, x + 1, len); probe_state = 3;
  } else if (pci == 0x1) {
    probe_rsp = id; probe_len = ((x[0] & 0x0F) << 8) | x[1];
    if (probe_len > (int)sizeof(probe_buf)) probe_len = (int)sizeof(probe_buf);
    probe_got = 0;
    for (int i = 2; i < n && probe_got < probe_len; i++) probe_buf[probe_got++] = x[i];
    probe_t = now_ms;
    return probe_req;
  } else if (pci == 0x2 && probe_rsp == id) {
    for (int i = 1; i < n && probe_got < probe_len; i++) probe_buf[probe_got++] = x[i];
    probe_t = now_ms;
    if (probe_got >= probe_len) probe_state = 3;
  }
  return 0;
}
inline void emit_probe() {                    // YAML calls it when probe_state == 3
  static char buf[1100]; char *p = buf; char *end = buf + sizeof(buf);
  p += snprintf(p, end - p, "{\"xr\":{\"req\":\"%03X\"", probe_req);
  if (probe_err) p += snprintf(p, end - p, ",\"err\":\"%s\"", probe_err);
  else if (!probe_rsp) p += snprintf(p, end - p, ",\"to\":1");
  else {
    p += snprintf(p, end - p, ",\"rsp\":\"%03X\",\"n\":%d,\"d\":\"", probe_rsp, probe_len);
    for (int i = 0; i < probe_got && end - p > 8; i++) p += snprintf(p, end - p, i ? " %02X" : "%02X", probe_buf[i]);
    *p++ = '"';
  }
  p += snprintf(p, end - p, "}}\n");
  int total = (int)(p - buf), off = 0;
  for (int t = 0; t < 200000 && off < total; t++) { int w = write(1, buf + off, total - off); if (w > 0) off += w; }
  probe_state = 0;
}

inline bool     rblk_request = false;   // app sent "B"  -> emit per-block resistance (YAML consumes)
inline bool     hist_request = false;   // app sent "H"  -> emit refuel history (YAML consumes)
inline bool     ohist_request = false;  // app sent "HO" -> emit oil-change history
inline int      reset_req = -1;         // app sent "R<i>" -> reset slot i (YAML consumes)
inline int      copy_dst  = -1;         // app sent "C<dst><src>" -> copy a live trip into slot dst (YAML consumes)
inline char     copy_src  = 0;          // 'B' = since-boot, 'H' = from-home
inline bool     merge_request = false;  // app sent "M" -> merge the last refuel-history entry into the tank (YAML)
inline bool     force_refuel = false;   // app sent "K" -> manual refuel (auto-detect missed it); YAML commits it
inline uint8_t  tilt_zero_cmd;           // level zero request (defined with the tilt code)
inline bool     persist_request = false; // ask the YAML to flush the NVS blob (refuel / reset / corrected epoch)
inline bool     persist_loaded = false; // true after the boot NVS read -> only THEN may we write
inline uint8_t  city_state = 0;          // geofence: 0=unknown (no fix / not covered), 1=belterület,
                                         // 2=országút. Host "G0/G1/G2"; persisted across key-off.
inline uint32_t last_refuel_ms = 0;     // millis() at refuel (for pending correction)
inline uint32_t refuel_seen_ms = 0;     // when fin first crossed the up-jump (confirm window)
inline bool refuel_pending = false;     // refuel seen BEFORE host time was known -> correct later
inline bool refuel_dirty = false;       // YAML flushes this to the persistent global
inline constexpr float REFUEL_DELTA = 25.0f;   // fuelIn % up-jump for a refuel. 25 (was 12): without the
                                               // "parked" guard, full-tank SLOSH (~±20) must not trip it;
                                               // a real fill is a big jump (near-empty->full ~+90).
inline float    refuel_peak = 0;               // highest fuelIn during the current fill (plateau detect)
inline constexpr uint32_t REFUEL_STABLE_MS = 8000;  // level must stop rising this long = fill finished
inline constexpr uint32_t REFUEL_STABLE_STAND_MS = 30000;  // ... while standing: a pump pause is not the end
// With the ignition on the gauge rises as slowly as the pump fills. A baseline that follows upwards would
// rise along with it and the jump would never add up, so it may not follow up while the car stands, nor
// for this long after a stop / boot (the damped gauge may still be catching up on the road).
inline constexpr uint32_t REFUEL_FREEZE_MS = 600000;
inline uint32_t fuel_stand_ms = 0;                  // last time the car stood (0 = never since boot)
inline constexpr float REFUEL_SETTLE_S = 600.0f;    // no anchor learning right after a fill (gauge catching up)
inline constexpr uint32_t FUEL_WARMUP_MS = 15000;   // minimum: ignore fuelIn for 15 s after boot
inline constexpr uint32_t FUEL_SETTLE_MS = 5000;    // and until 5 s after the last wild fuelIn jump
inline float    fuel_fin_prev = NAN;                // previous raw fuelIn (flap detector)
inline uint32_t fuel_flap_ms = 0;                   // last time fuelIn jumped wildly (boot bounce/glitch)
inline uint8_t  fuel_lowcnt = 0;                    // consecutive samples fuelIn held well below fuel_ref
inline constexpr float G45_SCALE = 0.0359f * 0.70711f;   // one 45-deg accelerometer count -> m/s2 on the car axis
inline constexpr float HSI_REGEN = -12.0f;          // HSI needle (signed, +-127) below this = CHG/regen
inline constexpr float BRKPOS_REGEN = 3.0f;         // brake pedal position above this = braking (regen)
// Tank calibration: liters from the fuelIn gauge %. Derived from the logs + the 39.42 L refuel
// cross-check (head 3.14 + measured 35.51 + 0%-reserve = the fill). 47 L assumed (safety margin).
inline constexpr float TANK_FULL   = 47.0f;
inline constexpr float FUEL_HEAD   = 6.8f;     // top plateau: gauge pinned 100% for this much fuel. Re-fit
inline constexpr float FUEL_MEAS   = 33.8f;    // 2026-06 from 2 full tanks (k(spd) fuel vs fuelIn%, common-
inline constexpr float FUEL_BOTTOM = TANK_FULL - FUEL_HEAD - FUEL_MEAS;  // slope MEAS fit) -> BOTTOM ~6.4 L reserve below 0%. TANK_FULL=47 validated by the 46.26 L fill.
inline constexpr uint32_t GAUGE_CAL_VER = 2;   // bump when HEAD/MEAS/BOTTOM change: a persisted fuel_anchor
                                               // computed with OLD constants must NOT be restored (it would
                                               // bias fuelL by ~1-2 L until the next refuel re-anchors)
// The anchor is learned only while the car is CALM and near LEVEL. The fuel surface follows the APPARENT
// vertical (gravity + the car's own acceleration), which is exactly what the raw accelerometers read, so
// one signal covers slopes, bends, braking and camber alike.
inline constexpr float FUEL_TILT_DEG  = 1.5f;    // max apparent tilt, averaged over FUEL_TILT_TAU
inline constexpr float FUEL_TILT_TAU  = 60.0f;   // s (the gauge itself is damped about this much)
inline constexpr float FUEL_SHAKE     = 1.5f;    // m/s2: a single harder push ends the calm stretch
inline constexpr float FUEL_REST_S    = 30.0f;   // calm for this long before the reading counts
inline constexpr float FUEL_CAL_S     = 600.0f;  // calm seconds averaged into the final anchor
inline constexpr float FUEL_CAL_MIN_S = 60.0f;   // ... and this many are enough for a provisional one
inline constexpr float FUEL_CAL_MAX   = 97.0f;   // above this the gauge is still on its 100% plateau
// Long bends make the gauge jump up towards 100% within seconds; it then creeps back over many minutes.
// The car is calm again long before the gauge is, so a jump blocks the learning for this long.
inline constexpr float FUEL_SNAP      = 3.0f;    // % above its own ~5 s average = such a jump
inline constexpr float FUEL_SNAP_S    = 1800.0f;
inline constexpr float FUEL_PARTIAL_L = 4.0f;    // gauge this far below "full minus burned" = partial fill
inline float fuel_tp = NAN, fuel_tr = NAN;       // averaged apparent pitch / roll (deg)
inline float fuel_rest_s = 0;                    // length of the current calm stretch
inline float fuel_fin_avg = NAN;                 // ~5 s average of fuelIn (jump detector)
inline float fuel_hold_s = 0;                    // PERSISTED: seconds left of the block after a jump
inline float fuel_cal_s = 0, fuel_cal_l = 0;     // PERSISTED: calm seconds so far, mean anchor over them
inline uint32_t fuel_cal_ms = 0;
inline bool  tank_known = false;        // final anchor of this tank learned?
inline float fuel_anchor = 47.0f;       // learned fill size: remaining = fuel_anchor - fuel_since_refuel
inline float fuel_since_refuel = 0;     // liters burned since the last refuel (drives the virtual gauge)
// distance-to-empty: distance-weighted EMA of consumption (l/100km). NaN until seeded; persisted
// in NVS ("cema") so it survives key-off. H = 25 km horizon (weight = step_km / RANGE_EMA_KM).
inline constexpr float RANGE_EMA_KM = 25.0f;
inline float cons_ema = NAN;

// ===== Host wall-clock time (pushed from the head unit over serial) =====
// The production firmware has no Wi-Fi/NTP, so the head unit is the only time
// source. The app periodically writes "T<unix_seconds>\n"; we read it (non-blocking
// stdin = USB Serial/JTAG) and keep an epoch base. ESPHome-free (POSIX read; the
// YAML passes in millis()). A unix epoch does NOT fit a float, so it is emitted as
// an integer by emit_json, never stored in the float V[].
inline uint32_t host_epoch = 0, host_epoch_ms = 0;
inline bool host_time_set = false;
inline uint32_t cur_epoch(uint32_t now_ms) {
  return host_time_set ? host_epoch + (now_ms - host_epoch_ms) / 1000u : 0u;
}
inline void parse_host_line(const char *line, uint32_t now_ms) {
  if (line[0] == 'O') {                        // serial OTA: "O<size>" -> stream the image
    unsigned sz = 0;
    if (sscanf(line + 1, " %u", &sz) == 1 && sz > 1000) { ota_size = sz; ota_request = true; }
    return;
  }
  if (line[0] == 'D') {                        // CAN dump: D0 off, D1[lo hi] range, D2 unknown-only
    if (line[1] == '0') { dump_cmd = 0; }
    else if (line[1] == '2') { dump_cmd = 1; dump_unknown = true; }
    else {
      dump_cmd = 1; dump_unknown = false; unsigned lo, hi;
      if (sscanf(line + 2, " %x %x", &lo, &hi) == 2) { dump_lo = (uint16_t)lo; dump_hi = (uint16_t)hi; }
      else { dump_lo = 0x500; dump_hi = 0x6FF; }
    }
    return;
  }
  if (line[0] == 'X') { probe_parse(line + 1); return; }  // read-only diagnostic probe: "X780 13"
  if (line[0] == 'B') { rblk_request = true; return; }   // emit per-block internal resistance
  if (line[0] == 'G') { uint8_t g = line[1] - '0'; if (g <= 2) city_state = g; return; }  // geofence 0/1/2
  if (line[0] == 'M') { merge_request = true; return; }  // merge last refuel-history entry into the tank
  if (line[0] == 'K') { force_refuel = true; return; }   // manual "I refueled" (auto-detect missed it)
  if (line[0] == 'Z') { tilt_zero_cmd = (line[1] == '0') ? 2 : 1; return; }  // level: Z = this is level, Z0 = clear
  if (line[0] == 'S') { persist_request = true; return; } // flush trip state to NVS NOW (host shutting down)
  if (line[0] == 'H') { if (line[1] == 'O') ohist_request = true; else hist_request = true; return; }  // H/HO history
  if (line[0] == 'F') {                                   // fuel correction: "F<factor>" (e.g. F1.05)
    float f; if (sscanf(line + 1, " %f", &f) == 1 && f > 0.5f && f < 2.0f) fuel_corr = f;  // YAML flushes it to NVS
    return;
  }
  if (line[0] == 'R') {                                   // reset a trip slot: "R<2..6>" (oil/A/B/C/home)
    int i = line[1] - '0';
    if (i >= 2 && i <= 6) reset_req = i;
    return;
  }
  if (line[0] == 'C') {                                   // copy a live trip INTO A/B/C: "C<dst><src>"
    int dst = line[1] - '0';                               // dst: 3=A 4=B 5=C
    if (dst >= 3 && dst <= 5 && (line[2] == 'B' || line[2] == 'H')) { copy_dst = dst; copy_src = line[2]; }
    return;                                                 // deferred -> YAML calls copy_slot (slot[] declared later)
  }
  if (line[0] != 'T') return;
  uint32_t e = 0;
  for (const char *p = line + 1; *p >= '0' && *p <= '9'; ++p) e = e * 10u + (uint32_t)(*p - '0');
  if (e > 1000000000u) {
    host_epoch = e; host_epoch_ms = now_ms; host_time_set = true;
    // a refuel detected before we had real time -> back-correct its epoch now
    if (refuel_pending) {
      last_refuel_epoch = host_epoch - (host_epoch_ms - last_refuel_ms) / 1000u;
      refuel_pending = false; refuel_dirty = true; persist_request = true;   // blob-save the corrected epoch
    }
  }
}
inline void read_host_serial(uint32_t now_ms) {
  static bool init = false; static char buf[40]; static int n = 0;
  if (!init) { int fl = fcntl(0, F_GETFL, 0); fcntl(0, F_SETFL, fl | O_NONBLOCK); init = true; }
  char c;
  while (read(0, &c, 1) == 1) {
    if (c == '\n' || c == '\r') { buf[n] = 0; if (n) parse_host_line(buf, now_ms); n = 0; }
    else if (n < (int)sizeof(buf) - 1) buf[n++] = c;
  }
}


static inline float u16(const uint8_t *d, int i) { return (float)((d[i] << 8) | d[i + 1]); }

// ISO-TP reassembly buffer in a FIXED array (no heap realloc on the hot RX path).
// 64 is plenty: the longest response, the 2181 block voltages, is ~30 bytes.
inline uint8_t tp_buf[64];
inline int  tp_len = 0;       // the expected total length (from the FF)
inline int  tp_got = 0;       // bytes collected so far
inline bool tp_active = false;
inline uint16_t tp_src = 0;
inline uint32_t tp_started_ms = 0;

// Event-driven polling: only ONE request can be on the bus at a time. The header
// signals when a new request may be sent; the actual send_data is in the YAML.
//   ready_for_next = true  -> the previous response was fully processed (single-
//                             frame parse, or the last consecutive frame ->
//                             tp_active false), the next request can go out.
//   last_req_ms            -> the time the last request was sent out (the YAML
//                             passes in millis()); the YAML computes a fallback
//                             from it for a lost response (restarts after ~60 ms).
// This drives the polling cadence instead of the old fixed timer + tp_active/awaiting
// 120 ms blocking (see next_request / on_can_frame). The ISO-TP reassembly
// (first/consecutive/flow control) is unchanged; only WHEN the next request starts
// has changed.
inline bool ready_for_next = true;   // whether a new request may be sent
inline uint32_t last_req_ms = 0;     // time of the last request (YAML millis())
inline uint16_t await_resp = 0;      // the CAN ID of the expected response (= request + 8)

// DEBUG counters for diagnosing the engine ECU (0x7E8):
//   eng_ff = how many first frames (FF) came from the engine ECU
//   eng_ok = how many 2101 responses completed successfully
// If eng_ff >> eng_ok -> the CF frames are being lost (RX drop/timing), not the session.
inline uint32_t eng_ff = 0, eng_ok = 0;

// divider = out of how many "logical" cycles this PID should run once. The cycle
// counter (poll_cycle) increments whenever the list wraps around. next_request skips
// those for which (poll_cycle % divider) != 0 -> the fast (driving) PIDs come
// frequently, the slowly changing ones rarely. Classification: see the divider field.
struct PollItem { uint16_t req; uint8_t mode; uint8_t pid; uint8_t divider; };
inline const PollItem POLL[] = {
  // --- divider=1: every cycle (fast-changing, driving dynamics) ---
  {0x7E0, 0x21, 0x01, 1},                            // engine: ct,rpm,spd,maf
  {0x7E2, 0x21, 0x01, 1},                            // hybrid 2101
  {0x7E2, 0x21, 0x98, 1},                            // HV current/dis/chg
  // --- divider=3: every 3rd cycle (temperatures, MG/inverter, A/C) ---
  {0x7E2, 0x01, 0x5B, 3},                            // std SoC (slow change)
  {0x7E2, 0x21, 0x92, 3}, {0x7E2, 0x21, 0x81, 3},
  {0x7E2, 0x21, 0x87, 3}, {0x7E2, 0x21, 0x95, 3},
  {0x7E2, 0x21, 0x61, 3}, {0x7E2, 0x21, 0x62, 3},
  {0x7E2, 0x21, 0x67, 3},                            // MG1Q (MG2Q@0x68 + INV1@0x70 moved to broadcast)
  {0x7E2, 0x21, 0x71, 3},                            // INV2
  {0x7E2, 0x21, 0x74, 3}, {0x7E2, 0x21, 0x75, 3}, {0x7E2, 0x21, 0x7D, 3},
  {0x7C4, 0x21, 0x21, 3}, {0x7C4, 0x21, 0x29, 3}, {0x7C4, 0x21, 0x49, 3},
  {0x7C4, 0x21, 0x4B, 3}, {0x7C4, 0x21, 0x24, 3},
  {0x7C4, 0x21, 0x3C, 3}, {0x7C4, 0x21, 0x53, 3},    // A/C
  {0x7B0, 0x21, 0x07, 3},                            // brake pedal pressure (2107)
  // --- divider=10: every 10th cycle (slow/infrequent diagnostics, body) ---
  {0x7E0, 0x21, 0x49, 10}, {0x7E0, 0x21, 0x3C, 3},   // engine torque; injector every 3rd (was 10th:
                                                     // injml lagged rpm by seconds at engine on/off)
  {0x7E2, 0x21, 0x8E, 10}, {0x7E2, 0x21, 0x9B, 10},  // cooling fan
  {0x7E2, 0x21, 0xE1, 10}, {0x7E2, 0x21, 0xC1, 10},  // DTC count, model code
};
inline const int POLL_N = sizeof(POLL) / sizeof(POLL[0]);
inline int poll_i = 0;
inline uint32_t poll_cycle = 0;      // how many full passes the list made (JSON: loops)

// The self-learning layer signals that a new 2181 block set has arrived (used below).
inline bool blocks_fresh = false;

// p/n: raw payload pointer+length (NO std::vector -> no per-frame alloc).
inline void parse_payload(uint16_t resp_id, const uint8_t *p, int n) {
  if (n < 2) return;
  uint8_t mode = p[0], pid = p[1];
  const uint8_t *d = p + 2;
  int dn = n - 2;

  if (resp_id == 0x7EA && mode == 0x41 && pid == 0x5B) {
    if (dn >= 1) V[SOC] = d[0] * 20.0f / 51.0f;
    return;
  }
  if (mode != 0x61) return;

  if (resp_id == 0x7E8 && pid == 0x01) {
    eng_ok++;                 // DEBUG: how many 2101 completed successfully
    V[ELEN] = (float)dn;      // DEBUG: the length of the last response
    if (dn < 14) return;
    V[LOAD] = d[0] * 20.0f / 51.0f;
    V[MAF] = u16(d, 3) / 100.0f;
    V[MAP] = (float)d[5];
    V[IAT] = (float)d[6] - 40.0f;
    V[CT] = (float)d[8] - 40.0f;
    V[RPM] = u16(d, 9) / 4.0f;
    V[SPD] = (float)d[11];
    V[RUN] = u16(d, 12);
    return;
  }
  if (resp_id == 0x7E8 && pid == 0x49) {   // actual engine torque
    if (dn >= 5) V[ENGNM] = u16(d,3) - 32768.0f;
    return;
  }
  if (resp_id == 0x7E8 && pid == 0x3C) {   // injector: ml (10x) + duration us
    if (dn >= 4) {
      V[INJML] = u16(d,0) * 2.047f / 65535.0f;
      V[INJUS] = u16(d,2);
    }
    return;
  }

  if (resp_id == 0x7EA) {
    switch (pid) {
      case 0x01:
        if (dn < 21) return;
        V[AMB] = (float)d[3] - 40.0f;
        V[THR] = d[11] * 20.0f / 51.0f;
        V[PEDAL] = d[12] * 20.0f / 51.0f;
        V[VBAT] = u16(d, 19) / 1000.0f;
        return;
      case 0x61: if (dn>=1) V[MG1T]=(float)d[0]-40; return;   // MG1R -> 0x499 broadcast
      case 0x62: if (dn>=1) V[MG2T]=(float)d[0]-40; return;   // MG2R -> 0x245 broadcast
      case 0x67: if (dn>=2) V[MG1Q] = u16(d,0)/8.0f-4096; return;
      // 0x68 (MG2Q) -> 0x499 broadcast, 0x70 (INV1) -> 0x49A broadcast: no longer polled
      case 0x71: if (dn>=1) V[INV2]=(float)d[0]-40; return;
      case 0x74:
        if (dn < 2) return;
        V[BTU]=(float)d[0]-40; V[BTL]=(float)d[1]-40;        // VL -> 0x49D, VH -> 0x499 broadcast
        return;
      case 0x75:
        if (dn < 4) return;
        V[WPRUN] = (d[0] & 0x10) ? 1 : 0;
        V[INVWP] = u16(d,1); V[INVCT]=(float)d[3]-40;
        return;
      case 0x7D: if (dn>=3) V[ACW] = d[2]*50.0f; return;
      case 0x81:
        if (dn < 28) return;
        for (int i = 0; i < 14; i++)
          V[B01 + i] = u16(d, 2*i) * 79.99f / 65535.0f;
        blocks_fresh = true;   // new block set -> the self-learning layer may update
        return;
      case 0x87:
        if (dn < 8) return;
        V[HVAIR] = u16(d,0)*255.9f/65535.0f-50;
        V[TB1] = u16(d,2)*255.9f/65535.0f-50;
        V[TB2] = u16(d,4)*255.9f/65535.0f-50;
        V[TB3] = u16(d,6)*255.9f/65535.0f-50;
        return;
      case 0x92:
        if (dn < 15) return;
        V[BMIN] = u16(d,0)*79.99f/65535.0f;
        V[BMAX] = u16(d,3)*79.99f/65535.0f;
        V[BLKD] = ((float)((d[3]-d[0])*256 + d[4]-d[1]))*79.99f/65535.0f;
        V[WEAKB] = (float)d[2];
        V[THOT] = u16(d,13);
        return;
      case 0x95: {
        if (dn < 14) return;
        uint8_t mx = 0;
        for (int i=0;i<14;i++) if (d[i]>mx) mx=d[i];
        V[MAXR] = (float)mx;
        return;
      }
      case 0x98:
        if (dn < 8) return;
        V[HVA] = u16(d,0)/100.0f-327.68f;
        V[HVDIS] = d[2]/2.0f-64;
        V[HVCHG] = d[3]/2.0f-64;
        return;
      case 0x8E:   // battery cooling fan %
        if (dn >= 1) V[BATTFAN] = d[0]/2.0f;
        return;
      case 0x9B:   // ECU control mode + cooling fan mode
        if (dn >= 2) { V[ECUMODE] = d[0]; V[FANMODE] = d[1]; }
        return;
      case 0xE1:   // number of DTCs
        if (dn >= 2) { V[DTCCUR] = d[0]; V[DTCHIST] = d[1]; }
        return;
    }
    return;
  }

  if (resp_id == 0x7CC) {
    switch (pid) {
      case 0x21: if (dn>=1) V[CABIN] = d[0]*63.75f/255.0f-6.5f; return;
      case 0x24: if (dn>=1) V[SOLAR] = (float)d[0]; return;
      case 0x29: if (dn>=1) V[SETT] = d[0]*15.0f/255.0f+17.5f; return;
      case 0x49: if (dn>=2) V[COMP] = u16(d,0); return;
      case 0x4B: if (dn>=1) V[EVAP] = d[0]*89.25f/255.0f-29.7f; return;
      case 0x22: if (dn>=1) V[ACAMB] = d[0]*89.25f/255.0f-23.3f; return;
      case 0x3C: if (dn>=1) V[BLOWER] = d[0]*31.0f/255.0f; return;
      case 0x53: if (dn>=1) V[ACPRESS] = d[0]*3.75105f/255.0f-0.45668f; return;
    }
    return;
  }

  if (resp_id == 0x7B8) {
    switch (pid) {
      case 0x47:
        if (dn < 5) return;
        // OLD G/steer source (saturated, replaced): lateral=0x4A1, longitudinal=0x320 b4,
        // steering=0x025 broadcast. Keep only the raw0..raw7 debug dump here.
        for (int i=0; i<8 && i<dn; i++)
          V[RAW0 + i] = (float)d[i];
        return;
      case 0x07: if (dn>=1) V[BRKP] = d[0]/51.0f; return;
    }
    return;
  }

}

// Decoding of passive broadcast frames (no request, high rate). Only writes to V
// when the frame arrives; if the given ID is not on our bus, the value stays NAN
// (JSON null) -> the addition is non-destructive. Source of the bit offsets:
// commaai/opendbc "toyota_prius_2010_pt.dbc" (Gen3/XW30). There is no send_data
// here, this is a pure decoder (ESPHome-free).
inline volatile bool can_paused = false;   // set on OTA start: stop all CAN processing
// ---- Level (road slope) from the G sensor --------------------------------------------------
// The accelerometers see gravity AND the car's own acceleration; removing the latter leaves the
// slope: pitch from a_fwd - dv/dt (rear wheel speed), roll from a_lat - v * yaw.
// Done HERE, not in the app, because every frame is available (0x024 and 0x0AA at ~80 Hz):
//  * per 250 ms window the accelerations and the wheel speed are AVERAGED over all frames;
//  * the difference of two consecutive window-mean speeds is the acceleration averaged over both
//    windows (triangular weight), so it is compared with the mean of the two window accelerations
//    -- same time span on both sides, no lag mismatch, wheel-speed noise averaged out;
//  * v * yaw is formed per frame from simultaneous values.
// While accelerating / braking / cornering the compensation is less exact -> the filter follows
// more slowly instead of freezing. pitch + = nose up, roll + = right side lower, degrees.
// "Z" (host) stores the current attitude as level (standstill only), "Z0" clears it; the two
// zero offsets are persisted (prius_persist.h, keys tzp/tzr).
inline float tilt_zero_p = 0.0f, tilt_zero_r = 0.0f;   // deg, subtracted from the output
// tilt_zero_cmd (declared above): 1 = set, 2 = clear, from the host line
inline float tl_v = NAN;                                // latest rear-wheel speed, m/s, signed
inline float tl_sf = 0, tl_sl = 0, tl_sc = 0, tl_sv = 0; inline uint16_t tl_n = 0, tl_nv = 0;
inline float tl_pf = NAN, tl_pv = NAN;                  // previous window: mean a_fwd, mean speed
inline uint32_t tl_pt = 0;                              // previous window end, ms
inline float tl_pitch = NAN, tl_roll = NAN;             // filtered, before the zero offsets
inline void tilt_wheel(float v_ms) {
  tl_v = (V[GEAR] == 1.0f) ? -v_ms : v_ms;              // wheel speeds are unsigned; 1 = R
  tl_sv += tl_v; tl_nv++;
}
inline void tilt_frame(float fwd, float lat, float yaw_dps) {
  if (std::isnan(tl_v)) return;
  tl_sf += fwd; tl_sl += lat; tl_sc += tl_v * yaw_dps * 0.0174533f; tl_n++;
}
inline void tilt_reset() { tl_pf = NAN; tl_pitch = NAN; tl_roll = NAN; V[PITCH] = NAN; V[ROLL] = NAN; }
inline void tilt_tick(uint32_t now_ms) {                // every 250 ms, before emit_json
  constexpr float G = 9.81f, TAU = 1.5f, SOFT_ACC = 0.7f, SOFT_LAT = 1.0f;
  if (tl_n < 4 || tl_nv < 4) {                          // no G / wheel frames (bus asleep): start over
    if (now_ms - tl_pt > 1000u) tilt_reset();
    tl_sf = tl_sl = tl_sc = tl_sv = 0; tl_n = tl_nv = 0; return;
  }
  float af = tl_sf / tl_n, al = tl_sl / tl_n, ac = tl_sc / tl_n, vm = tl_sv / tl_nv;
  tl_sf = tl_sl = tl_sc = tl_sv = 0; tl_n = tl_nv = 0;
  float dt = (float)(now_ms - tl_pt) * 0.001f;
  bool first = std::isnan(tl_pf) || dt <= 0.05f || dt > 1.0f;
  float pf = tl_pf, pv = tl_pv;
  tl_pf = af; tl_pv = vm; tl_pt = now_ms;
  if (first) return;
  float acc = (vm - pv) / dt;                           // dv/dt over the two windows
  float sp = (0.5f * (af + pf) - acc) / G, sr = -(al - ac) / G;
  float p = asinf(sp < -1 ? -1 : sp > 1 ? 1 : sp) * 57.29578f;
  float r = asinf(sr < -1 ? -1 : sr > 1 ? 1 : sr) * 57.29578f;
  if (std::isnan(tl_pitch)) { tl_pitch = p; tl_roll = r; }
  else {
    float qa = acc / SOFT_ACC, ql = ac / SOFT_LAT, k = dt / TAU;
    if (k > 1) k = 1;
    k /= 1.0f + qa * qa + ql * ql;
    tl_pitch += (p - tl_pitch) * k; tl_roll += (r - tl_roll) * k;
  }
  if (tilt_zero_cmd == 2) { tilt_zero_p = tilt_zero_r = 0; persist_request = true; }
  else if (tilt_zero_cmd == 1 && fabsf(vm) < 0.15f) { tilt_zero_p = tl_pitch; tilt_zero_r = tl_roll; persist_request = true; }
  tilt_zero_cmd = 0;
  V[PITCH] = tl_pitch - tilt_zero_p; V[ROLL] = tl_roll - tilt_zero_r;
}

inline void on_broadcast(uint16_t id, const std::vector<uint8_t> &x) {
  if (can_paused) return;                   // OTA in progress -> free the CPU for the flash
  switch (id) {
    case 0x1C4:  // POWERTRAIN: ENGINE_RPM (fast rpm, instead of/alongside the slow 7E0/2101)
      if (x.size() >= 2) V[RPM] = (float)((x[0] << 8) | x[1]);
      return;
    case 0x0B4:  // SPEED: vehicle speed (0.0062 mph -> km/h)
      if (x.size() >= 7) V[SPD] = (float)((x[5] << 8) | x[6]) * 0.0062f * 1.60934f;
      return;
    case 0x127:  // GEAR_PACKET: upper nibble. 0=P 1=R 2=N 3=D 4=B
      if (x.size() >= 6) V[GEAR] = (float)((x[5] >> 4) & 0x0F);
      return;
    case 0x614:  // STEERING_LEVERS: index. 1=left 2=right 3=none
      if (x.size() >= 4) V[TURN] = (float)((x[3] >> 4) & 0x03);
      return;
    case 0x1D3:  // PCM_CRUISE_2: SET_SPEED (kph)
      if (x.size() >= 3) V[SETSPD] = (float)x[2];
      return;
    case 0x024: {  // KINEMATICS (yaw-rate / G sensor, ~80 Hz). Three 10-bit fields (low 2 bits of the
      // first byte + the second byte):
      //   b0-1 yaw rate, Toyota-standard 0.244 deg/s per count, zero = 513, raw + = LEFT
      //        (dumps: 0.238..0.246 vs the rear-wheel speed difference, r 0.98..0.99)
      //   b2-3 / b4-5 the sensor's TWO accelerometers, mounted +-45 deg to the car's axis, 0.0359 m/s2
      //        per count each, zero = 512. Their sum is the lateral, their difference the longitudinal
      //        acceleration, each x cos45 = 0.0254 m/s2 per count. Dumps: the sum matches v x yaw
      //        with r 0.91..0.95, slope 0.82..0.94. (Earlier notes called b2-3 "steering torque" and
      //        b4-5 "lateral accel" after the generic Toyota DBC -- on this car neither is true.)
      //        Per frame the difference is noisy (r 0.57..0.73 vs dv/dt), but it is the only signal
      //        that carries the road slope -> gFwd since fw 3.56 (was the VSC's 0x320 copy, see there).
      //        Dumps, 1 s means: -(b2-3 - b4-5) x 0.0254 vs wheel dv/dt slope 0.97..0.98, and what is
      //        left after removing dv/dt wanders by several degrees with the hills.
      // Emitted: yaw deg/s + = turning RIGHT (same sense as steer); gLat m/s2 + = right turn; gFwd
      // m/s2 + = speeding up / nose up. Real accelerometers: they also see road camber and slope
      // (gravity). The raw G counts are noisy (~10 counts per frame) -> 1/16 EMA (~0.2 s at 80 Hz).
      if (x.size() >= 6) {
        int y  = ((x[0] & 0x03) << 8) | x[1];
        float g1 = (float)((((x[2] & 0x03) << 8) | x[3]) - 512);
        float g2 = (float)((((x[4] & 0x03) << 8) | x[5]) - 512);
        float lat = G45_SCALE * (g1 + g2);
        float fwd = G45_SCALE * (g2 - g1);
        V[YAW]  = -0.244f * (float)(y - 513);
        V[GLAT] = std::isnan(V[GLAT]) ? lat : V[GLAT] + (lat - V[GLAT]) * (1.0f / 16.0f);
        V[GFWD] = std::isnan(V[GFWD]) ? fwd : V[GFWD] + (fwd - V[GFWD]) * (1.0f / 16.0f);
        tilt_frame(fwd, lat, V[YAW]);
      }
      return;
    }
    // 0x320 b4 (s8, ~0.040 m/s2 per count, + = speeding up) is the VSC's longitudinal acceleration,
    // but it carries NO gravity: minus wheel dv/dt it stays within 0.2 deg on the dumps, and on a
    // logged motorway drive (2026-11-21) it ignored GPS slopes of -1.2..+0.7 deg. Useless for the
    // level, so not decoded any more (fw 3.54..3.55: gFwd; fw < 3.54: "154 - b4", wrong).
    // 0x4A1 b0-1 (s16, ~0.00064 m/s2 per count, + = left) is the VSC's filtered copy of the lateral
    // acceleration (r 0.92..0.98 vs the 0x024 pair). Not decoded any more (fw < 3.54: raw gLat).
    case 0x245:  // gas pedal byte[2] (0..200 -> %); ALSO MG2 rpm = byte0:byte1 (broadcast, was poll
      // 0x62; corr 1.000, slope 1.0). Signed so reverse works.
      if (x.size() >= 2) V[MG2R] = (float)(int16_t)((x[0] << 8) | x[1]);
      if (x.size() >= 3) V[GASB] = (float)x[2] * 0.5f;
      return;
    case 0x247: {  // Hybrid System Indicator dial, ZONE-BANDED. byte0 LOW nibble = band
      // (0x8=PWR, 0xC=ECO, 0xF=CHG; high nibble = status flags), byte1 = position within the band.
      // The bands form ONE continuous needle: ECO byte1 0..100, PWR byte1 101..150 (hsi = byte1
      // directly), CHG byte1 INVERTED -- byte1 255 = least regen (hsi 0, continuous with ECO),
      // byte1 156 = hardest regen (hsi -99): hsi = byte1-255. Validated on dump 225502 (the hardest
      // braking, dv=-5, was byte1=156; light/coast regen -> byte1 ~255). Engine joins ECO ~50,
      // EV/PWR boundary 100, full PWR ~150. (Earlier -(byte1-155) had the CHG scale BACKWARDS.)
      if (x.size() >= 2) {
        int band = x[0] & 0x0F;
        V[HSI] = (band == 0xF) ? ((float)x[1] - 255.0f) : (float)x[1];
      }
      return;
    }
    case 0x4A2:  // brake pedal POSITION (skid/brake ECU): byte[3] (0..~128) -> 0..100 %.
      if (x.size() >= 4) V[BRKPOS] = (float)x[3] * (100.0f / 128.0f);  // distinct from friction pressure brkP
      return;
    // ---- MG/inverter values moved from the 7E2 poll to broadcast (fw 3.36) ----
    // Validated on dump 225502 vs the 7EA poll (linear fit). They update FASTER than the poll
    // and free poll bandwidth. Residuals: MG2Q +-6.5Nm, MG1R +-498rpm, VH +-26V, VL +-2.6V, INV1 +-1.1C.
    case 0x499:  // MG2 frame: d1:d2 s = MG2 torque (r.957), d2:d3 = VH boost V (.978), d5:d6 s = MG1 rpm (.983)
      if (x.size() >= 7) {
        V[MG2Q] = (float)(int16_t)((x[1] << 8) | x[2]) * 0.01163f - 0.61f;
        V[VH]   = (float)((x[2] << 8) | x[3]) * 0.01506f + 14.53f;
        V[MG1R] = (float)(int16_t)((x[5] << 8) | x[6]) * 0.30088f - 37.32f;
      }
      return;
    case 0x49A:  // inverter-1 temperature = d3:d4 (was poll 0x70; r.980)
      if (x.size() >= 5) V[INV1] = (float)((x[3] << 8) | x[4]) * 0.03060f + 20.17f;
      return;
    case 0x49D:  // HV battery voltage VL = d0:d1 (was poll 0x74; r.968)
      if (x.size() >= 2) V[VL] = (float)((x[0] << 8) | x[1]) * 0.00861f - 2.80f;
      return;
    case 0x025: {  // steering-wheel angle: byte[0..1] low 12 bits, SIGNED (two's complement, 0 =
      // straight), Toyota-standard 1.5 deg/count, raw positive = LEFT. Logs: +-345 counts at full
      // lock = +-517 deg (2.9 turns lock to lock). Emitted as degrees, positive = RIGHT (clockwise).
      // (fw < 3.53 decoded it as "raw - 2048": straight read +-502 and wrapped -- unreadable.)
      if (x.size() >= 2) {
        int raw = ((x[0] & 0x0F) << 8) | x[1];
        if (raw >= 2048) raw -= 4096;
        V[STEER] = -1.5f * (float)raw;
      }
      return;
    }
    case 0x0AA:  // ABS wheel speeds (replaces the 7B0 2103 poll): 4x u16 BE, *0.01 - 67.67 km/h (FR,FL,RR,RL)
      if (x.size() >= 8) {
        V[WFR] = (float)(((uint16_t)x[0]<<8)|x[1]) * 0.01f - 67.67f;
        V[WFL] = (float)(((uint16_t)x[2]<<8)|x[3]) * 0.01f - 67.67f;
        V[WRR] = (float)(((uint16_t)x[4]<<8)|x[5]) * 0.01f - 67.67f;
        V[WRL] = (float)(((uint16_t)x[6]<<8)|x[7]) * 0.01f - 67.67f;
        tilt_wheel((V[WRR] + V[WRL]) * (0.5f / 3.6f));
        float fr = V[WFR], fl = V[WFL];
        if (fr + fl > 20.0f) V[WDIF] = 200.0f * fabsf(fr - fl) / (fr + fl);
      }
      return;
    case 0x611:  // Combination meter: odometer in km, bytes[5..7] (24-bit)
      if (x.size() >= 8) V[ODO] = (float)(((uint32_t)x[5] << 16) | ((uint32_t)x[6] << 8) | x[7]);
      return;
    case 0x612:  // Combination meter: fuel level = byte[5] as % (b5/255*100). Calibrated
      // from dumps: 5/10 gauge segments = b5 129 ~= 50% -> linear 0..255 = empty..full.
      // NB: 0xFF is a real "full tank" value, so we DON'T drop it here; the boot-transient
      // false refuel (b5 bouncing 0<->255 for ~1 min) is handled by a warm-up gate in
      // compute_derived instead, so a genuinely full tank still reads 100%.
      if (x.size() >= 6) V[FUELIN] = (float)x[5] * 100.0f / 255.0f;
      return;
    case 0x622:  // exterior lights, byte[3] bitmask: 0x10 position, 0x20 low beam,
      // 0x40 high beam, 0x08 front fog, 0x04 rear fog (decoded from the labelled light test)
      if (x.size() >= 4) V[LIGHTS] = (float)(x[3] & 0x7C);
      return;
    case 0x620:  // body ECU: RAW ambient light level, bytes[2:3] BE, inverted (~31 bright ..
      // ~600 dark). Confirmed with a 3-pulse lamp test. (doors are byte[5], handled in the YAML.)
      if (x.size() >= 4) V[AMBL] = (float)(((uint16_t)x[2] << 8) | x[3]);
      return;
    case 0x49B:  // drive mode, byte[4]: bit1(0x02)=EV, bit3(0x08)=ECO, bit2(0x04)=PWR
      // (confirmed with a 3x EV/ECO/PWR switch test). EV is independent of the ECO/PWR selector.
      if (x.size() >= 5) {
        V[DMODE]  = (float)((x[4] & 0x08) ? 1 : (x[4] & 0x04) ? 2 : 0);   // 0 normal / 1 eco / 2 pwr
        V[EVMODE] = (float)((x[4] & 0x02) ? 1 : 0);
      }
      return;
  }
}

// Return: if >0, the YAML should send flow control to the (returned - 8) ID.
inline uint16_t on_can_frame(uint16_t resp_id, const std::vector<uint8_t> &x, uint32_t now_ms) {
  if (can_paused || x.empty()) return 0;    // OTA in progress -> stop ISO-TP/diag processing
  uint8_t pci = x[0] >> 4;
  if (pci == 0x0) {
    uint8_t len = x[0] & 0x0F;
    if (len == 0 || (int)x.size() < 1+len) return 0;
    parse_payload(resp_id, x.data()+1, len);   // directly from the frame, no copy
    // single-frame response (even a negative 7F): the request is closed -> the next can come
    if (resp_id == await_resp) ready_for_next = true;
    return 0;
  } else if (pci == 0x1) {
    if (resp_id == 0x7E8) eng_ff++;   // DEBUG: engine-ECU first frame
    tp_len = ((x[0] & 0x0F) << 8) | x[1];
    if (tp_len > (int)sizeof(tp_buf)) tp_len = (int)sizeof(tp_buf);  // overflow protection
    tp_got = 0;
    for (size_t i = 2; i < x.size() && tp_got < (int)sizeof(tp_buf); i++)
      tp_buf[tp_got++] = x[i];
    tp_active = true; tp_src = resp_id;
    tp_started_ms = now_ms;
    return resp_id;
  } else if (pci == 0x2 && tp_active && tp_src == resp_id) {
    for (size_t i = 1; i < x.size() && tp_got < (int)sizeof(tp_buf); i++)
      tp_buf[tp_got++] = x[i];
    if (tp_got >= tp_len) {
      tp_active = false;
      parse_payload(resp_id, tp_buf, tp_len);
      // multi-frame response complete (after the last CF): the next can come
      if (resp_id == await_resp) ready_for_next = true;
    }
  }
  return 0;
}

// Selecting the next due PID and assembling the request. The scheduling
// (WHEN we call it) is decided in the YAML based on ready_for_next / last_req_ms; here
// we ONLY select WHAT we send: the next PID in line for which
// (poll_cycle % divider) == 0. Non-due PIDs are skipped (we don't waste
// a tick on them). The divider=1 items are always due, so the loop
// always finds something to send within at most POLL_N steps.
// Return: true if there is a new request (out filled in).
inline bool next_request(uint16_t &req_id, std::vector<uint8_t> &out, uint32_t now_ms) {
  // on the fallback path (lost response) an active ISO-TP state may have remained -> clear it
  tp_active = false;
  // diagnostic probe: goes out instead of the next poll; polling stays paused while we wait
  if (probe_state == 2) {
    if (now_ms - probe_t < PROBE_TIMEOUT_MS) return false;
    probe_state = 3;                                  // timed out (probe_rsp == 0 -> "to", else partial data)
  }
  if (probe_state == 1) {
    req_id = probe_req; out.assign(probe_tx, probe_tx + probe_txn);
    await_resp = 0xFFFF; ready_for_next = false; last_req_ms = now_ms;
    probe_t = now_ms; probe_state = 2;
    return true;
  }
  for (int tries = 0; tries < POLL_N; tries++) {
    const PollItem &it = POLL[poll_i];
    uint32_t cyc = poll_cycle;
    poll_i++;
    if (poll_i >= POLL_N) { poll_i = 0; poll_cycle++; }   // the list wrapped around
    if ((cyc % it.divider) != 0) continue;                // not due -> skip
    req_id = it.req;
    out = {0x02, it.mode, it.pid, 0, 0, 0, 0, 0};
    await_resp = req_id + 8;     // OBD: the response ID = request ID + 8
    ready_for_next = false;      // request goes out -> we don't send another until the response
    last_req_ms = now_ms;        // for the fallback calculation in the YAML
    return true;
  }
  return false;
}

inline float ct_hist[13]; inline int ct_n = 0;
inline float dload = 0, drest = 0;

// ===================== SELF-LEARNING WEAK-BLOCK LAYER =====================
// Goal 1 (early indication of a weak block / asymmetry) WITHOUT OFFLINE FITTING.
// Method (from the research): per-block Z-score, learned with a per-block EWMA
// -> an adaptive, data-relative baseline instead of a fixed threshold. Learns ONLY
// under load (|hvA|>LRN_LOAD_A), because at high discharge current the I*R highlights
// the weak block. We use mean/SD (not median/MAD): at n=14, if the blocks are nearly
// identical, the MAD degenerates to 0 (per the research MAD/SD > IQR; the SD here is
// the more stable one for the small sample). The EWMA highlights over time the
// PERSISTENTLY deviant block. The learned state (lz[14]+lz_n) persists via the YAML
// into an ESPHome global.
// IMPORTANT: this is a RELATIVE deviation (this block relative to its own/the pack
// baseline) -> it indicates asymmetry/change, NOT absolute SOH. The thresholds (LRN_K*)
// and alpha are to be tuned from a real car log; until then the value is complemented
// by the fixed cellW.
inline float lz[14] = {0};        // per-block EWMA (robust) z-score
inline uint32_t lz_n = 0;         // number of valid (under-load) learning samples
// (blocks_fresh declared above, since parse_payload already uses it)

inline constexpr float    LRN_ALPHA  = 0.02f; // EWMA rate (~50-sample time constant)
inline constexpr float    LRN_LOAD_A = 30.0f; // we learn above this |hvA| (under load)
inline constexpr uint32_t LRN_NMIN   = 300;   // after this many samples the baseline is "mature"
inline constexpr float    LRN_K1     = 1.6f;  // warning threshold (|z|)
inline constexpr float    LRN_K2     = 2.4f;  // fault threshold (|z|)

// Updates the learned baseline on a new block set (only under load).
inline void learn_update() {
  for (int i=0;i<14;i++) if (std::isnan(V[B01+i])) return;   // only a complete set
  float amps = V[HVA];
  if (std::isnan(amps) || fabsf(amps) <= LRN_LOAD_A) return; // only under load
  float sum = 0; for (int i=0;i<14;i++) sum += V[B01+i];
  float mu = sum/14.0f;
  float var = 0; for (int i=0;i<14;i++){ float dv=V[B01+i]-mu; var += dv*dv; }
  var /= 14.0f;
  float sd = sqrtf(var);
  if (sd < 1e-4f) return;                     // degenerate (all equal)
  for (int i=0;i<14;i++) {
    float z = (V[B01+i]-mu)/sd;               // z-score relative to the pack average
    lz[i] = (1.0f-LRN_ALPHA)*lz[i] + LRN_ALPHA*z;
  }
  if (lz_n < 0x7FFFFFFF) lz_n++;
}

// Evaluates the learned baseline: fills WBLK/WZ/CWL, returns the level.
inline int learn_verdict() {
  int worst = -1; float wzv = 0.0f;
  for (int i=0;i<14;i++) if (lz[i] < wzv) { wzv = lz[i]; worst = i; }
  V[WBLK] = (worst >= 0) ? (float)(worst+1) : NAN;
  V[WZ]   = (worst >= 0) ? wzv : NAN;
  if (lz_n < LRN_NMIN) { V[CWL] = NAN; return 0; }   // not yet mature -> no verdict
  int lvl = 0;
  if (-wzv >= LRN_K2) lvl = 2; else if (-wzv >= LRN_K1) lvl = 1;
  V[CWL] = (float)lvl;
  return lvl;
}

// Persistence toward the YAML (ESPHome global, restore_value). 15 floats: lz[14]+lz_n.
inline void learn_export(float *o) { for (int i=0;i<14;i++) o[i]=lz[i]; o[14]=(float)lz_n; }
inline void learn_import(const float *in) {
  for (int i=0;i<14;i++) lz[i]=in[i];
  lz_n = (uint32_t)in[14];
}

// Trip integrators (since boot/start). The YAML passes millis() so the header
// stays ESPHome-free; dt comes from the real timestamp (robust to interval jitter).
inline uint32_t derive_last_ms = 0;
inline bool derive_init = false;
inline float trap_sp = NAN;   // previous speed/fuel-rate for trapezoidal integration
inline float trap_fl = NAN;
inline float odo_frac = 0.0f;     // sub-km distance since the (whole-km) odometer last ticked
inline uint32_t odo_prev = 0;     // last odometer value seen (to detect a km tick)
// current stop duration (s), shared by all slots (the "stops <=180 s still count as moving"
// bridge for traffic lights). Starts HIGH so a just-started, still-standing car does NOT count
// moving time until it actually moves once (then a move resets it to 0 and the bridge applies).
inline float stop_s = 1000.0f;

// ===== Unified trip slots (firmware-owned). ONE record type for every counter. =====
struct TripSlot {
  uint32_t epoch;   // start time (unix s)
  uint32_t odo;     // odometer (km) at start  -> absolute reference
  float dist;       // km
  float ev;         // pure-EV km
  float fuel;       // l
  float move_s;     // active moving seconds (stops <=180 s count)
  float regen_e;    // J recovered into the pack while braking
  float brake_e;    // J of kinetic energy shed while braking (ratio = regen_e/brake_e)
  float city_dist;  // km driven inside a built-up area (belterület; app geofence -> "G1"/"G0")
  float city_ev;    // pure-EV km inside a built-up area
  float ev_wh;      // Wh drawn from the HV pack while driving in EV mode (gross discharge)
  float start_frac; // odo_frac at slot start: the sub-km already driven inside the anchor km. The
                    // odo-anchored recompute subtracts it, else a mid-km reset inherits up to +1 km.
};
inline TripSlot boot_slot = {};        // SINCE BOOT — memory only, NOT persisted
inline TripSlot slot[7] = {};          // PERSISTED: [0]=lifetime(never reset) [1]=tank
                                       // [2]=oil-service [3..5]=user [6]=home-departure(app auto-reset)
inline constexpr int NSLOT = 7;
inline constexpr int HISTN = 50;       // rotating history depth (refuel + oil-change)
inline TripSlot rhist[HISTN] = {}; inline uint8_t rhist_n = 0, rhist_head = 0;  // refuel history
inline TripSlot ohist[HISTN] = {}; inline uint8_t ohist_n = 0, ohist_head = 0;  // oil-change history

inline uint32_t cur_odo() { float o = V[ODO]; return std::isnan(o) ? 0u : (uint32_t)o; }
inline void slot_start(TripSlot &s, uint32_t epoch, uint32_t odo) {
  s = {}; s.epoch = epoch; s.odo = odo;
  s.start_frac = odo_frac;   // sub-km already inside the anchor km (subtracted by the recompute)
}
inline void slot_add(TripSlot &s, float dd, float de, float df, float dm, float dre, float dbe,
                     float dcd, float dce, float dew) {
  s.dist += dd; s.ev += de; s.fuel += df; s.move_s += dm; s.regen_e += dre; s.brake_e += dbe;
  s.city_dist += dcd; s.city_ev += dce; s.ev_wh += dew;
}
// reset a slot (2..5): oil-service (2) is pushed into the oil history first; 3..5 are user
// trips. Slot 0 (lifetime) and 1 (tank, reset only on refuel) are not user-resettable here.
inline void reset_slot(int i, uint32_t epoch) {
  if (i < 2 || i > 6) return;        // [2]=oil [3..5]=user [6]=home; [0]/[1] not resettable here
  if (i == 2) { ohist[ohist_head] = slot[2]; ohist_head = (ohist_head + 1) % HISTN; if (ohist_n < HISTN) ohist_n++; }
  slot_start(slot[i], epoch, cur_odo());
  persist_request = true;
}

// Snapshot a live trip INTO a user slot (A/B/C). The destination then keeps accumulating
// from the source's start point (since-boot or from-home), and is persisted.
inline void copy_slot(int dst, char src) {
  if (dst < 3 || dst > 5) return;
  if (src == 'B')      slot[dst] = boot_slot;   // since boot (memory-only source)
  else if (src == 'H') slot[dst] = slot[6];     // from home
  else return;
  persist_request = true;
}

inline float fuel_gauge_l(float fin) { return FUEL_BOTTOM + fin * 0.01f * FUEL_MEAS; }
inline void fuel_cal_reset() {          // new / merged tank: forget the anchor and the half-done learning
  tank_known = false; fuel_anchor = TANK_FULL;
  fuel_cal_s = fuel_cal_l = fuel_hold_s = 0; fuel_rest_s = 0; fuel_fin_avg = NAN;
}
// Learn the tank's anchor (what was in it after the fill) from calm, level gauge readings only.
// Runs on every derive step; fin = gated fuelIn, NAN while the gauge can't be trusted.
inline void fuel_calibrate(float fin, uint32_t now_ms) {
  float dt = (float)(now_ms - fuel_cal_ms) * 0.001f;
  bool cont = fuel_cal_ms != 0 && dt > 0.0f && dt < 3.0f;
  fuel_cal_ms = now_ms;
  float f = V[GFWD], l = V[GLAT];
  if (!cont || std::isnan(f) || std::isnan(l)) { fuel_tp = fuel_tr = NAN; fuel_rest_s = 0; return; }
  constexpr float DEG = 57.29578f / 9.81f;               // small angles: m/s2 -> apparent degrees
  float p = f * DEG - tilt_zero_p, r = -l * DEG - tilt_zero_r;
  if (std::isnan(fuel_tp)) { fuel_tp = p; fuel_tr = r; }
  else { float k = dt / FUEL_TILT_TAU; fuel_tp += (p - fuel_tp) * k; fuel_tr += (r - fuel_tr) * k; }
  if (fabsf(f) > FUEL_SHAKE || fabsf(l) > FUEL_SHAKE) fuel_rest_s = 0; else fuel_rest_s += dt;
  if (std::isnan(fin)) { fuel_fin_avg = NAN; return; }   // gauge flapping: start over, no jump across it
  if (fin < 2.0f) return;                                // ~0 % = the shutdown glitch, not a level
  if (std::isnan(fuel_fin_avg)) fuel_fin_avg = fin;
  if (fin - fuel_fin_avg >= FUEL_SNAP) {
    fuel_hold_s = FUEL_SNAP_S;
    if (V[SPD] >= 5.0f && fuel_ref >= 0) fuel_ref = fminf(100.0f, fuel_ref + fin - fuel_fin_avg);  // a jump on
    fuel_fin_avg = fin;                                  // the road is a bend, not fuel: take the baseline along
  }
  else { fuel_fin_avg += (fin - fuel_fin_avg) * dt / 5.0f; fuel_hold_s = fmaxf(0.0f, fuel_hold_s - dt); }
  if (tank_known || fuel_hold_s > 0) return;
  if (fin >= 99.8f) { fuel_cal_s = fuel_cal_l = 0; return; }   // back on the plateau: it was only a dip
  if (fin >= FUEL_CAL_MAX || fuel_rest_s < FUEL_REST_S
      || fabsf(fuel_tp) > FUEL_TILT_DEG || fabsf(fuel_tr) > FUEL_TILT_DEG) return;
  fuel_cal_s += dt;
  fuel_cal_l += (fuel_gauge_l(fin) + fuel_since_refuel - fuel_cal_l) * dt / fuel_cal_s;
  if (fuel_cal_s >= FUEL_CAL_S) { fuel_anchor = fuel_cal_l; tank_known = true; persist_request = true; }
}

// Merge the most recent refuel-history entry back INTO the current tank (slot[1]) and drop it.
// Use: undo a false refuel that split one tank in two. ts + odo take the EARLIER (min of the
// non-zero) value; everything else is summed. The tank then starts at the merged (earlier)
// refuel, and the virtual fuel gauge is re-anchored to the merged consumption.
inline void merge_last_refuel() {
  if (rhist_n == 0) return;
  uint8_t last = (uint8_t)((rhist_head + HISTN - 1) % HISTN);   // most recently pushed entry
  TripSlot &r = rhist[last];
  TripSlot &t = slot[1];
  if (r.epoch && (!t.epoch || r.epoch < t.epoch)) t.epoch = r.epoch;   // earliest start
  if (r.odo   && (!t.odo   || r.odo   < t.odo))   t.odo   = r.odo;
  t.dist += r.dist; t.ev += r.ev; t.fuel += r.fuel; t.move_s += r.move_s;
  t.regen_e += r.regen_e; t.brake_e += r.brake_e;
  t.city_dist += r.city_dist; t.city_ev += r.city_ev; t.ev_wh += r.ev_wh;
  r = {}; rhist_head = last; rhist_n--;                          // pop the merged entry
  last_refuel_epoch = t.epoch;                                   // tank now starts at the merged refuel
  fuel_since_refuel = t.fuel;                                    // consumption since the (earlier) refuel
  fuel_cal_reset();                                              // re-anchor from the gauge
  persist_request = true;
}

// Commit a refuel: archive the just-finished tank (slot[1]) into the rotating history, start a
// fresh tank at now/odo, re-anchor the virtual gauge to "full". new_ref = the post-fill gauge
// baseline (NaN = leave fuel_ref untouched). Shared by the auto-detector and the manual "K" command
// (used when the auto-detect missed a refuel, e.g. the gauge plateaued across an unlogged key-off).
inline void commit_refuel(uint32_t now_ms, float new_ref) {
  rhist[rhist_head] = slot[1];
  rhist_head = (rhist_head + 1) % HISTN;
  if (rhist_n < HISTN) rhist_n++;
  uint32_t ep = host_time_set ? cur_epoch(now_ms) : 0u;
  slot_start(slot[1], ep, cur_odo());                        // new tank starts now
  if (host_time_set) { last_refuel_epoch = ep; refuel_pending = false; }
  else { last_refuel_ms = now_ms; refuel_pending = true; }   // correct the epoch later (#4)
  refuel_dirty = true; persist_request = true;               // flush NVS on refuel
  if (!std::isnan(new_ref)) fuel_ref = new_ref;
  refuel_peak = 0; refuel_seen_ms = 0; fuel_lowcnt = 0;
  fuel_since_refuel = 0; fuel_cal_reset();                   // new tank: assume full, recalibrate
  fuel_hold_s = REFUEL_SETTLE_S;
}

// Self-learning pack capacity via coulomb counting between SoC points (persisted).
// capacity[Ah] = integral(I dt) / dSoC; learned by EWMA over many spans. kWh uses
// the measured pack voltage VL (no cell-count assumption). NOTE: relies on the BMS
// SoC and integrates current, so it is an ESTIMATE that improves over drives; NiMH
// charge inefficiency (~5-10%) biases it slightly.
inline float cap_ah = 0;        // learned capacity (Ah), EWMA
inline uint32_t cap_n = 0;      // number of accepted spans
inline float vl_avg = 0;        // EWMA of pack voltage VL (for kWh)
// peak/trough window: the Prius keeps SoC in a narrow oscillating band, so a fixed
// anchor rarely moves 10%. Track the running SoC min/max in a window and the charge
// integral at each -> the peak-to-trough swing gives a usable span. (transient)
inline float cap_smin = NAN, cap_smax = NAN;  // running SoC min/max in the window
inline float cap_q_lo = 0, cap_q_hi = 0;      // charge integral at smin / smax
inline float charge_ah = 0;                   // running charge integral (Ah)

inline constexpr float    CAP_ALPHA    = 0.03f;  // EWMA weight over spans (slower -> steadier SOH)
inline constexpr float    CAP_VNOM     = 201.6f; // Prius Gen3 nominal pack V (28 mod x 7.2 V): kWh uses
                                                 // this, NOT the load/SoC-varying vl_avg (steady SOH metric)
inline constexpr float    CAP_MIN_DSOC = 15.0f;  // % SoC swing required for a span (bigger = far less noise)
inline constexpr float    CAP_CHG_EFF  = 0.93f;  // NiMH coulombic efficiency: charge spans overstate Ah
inline constexpr float    CAP_MIN_AH   = 2.0f;   // plausibility window (reject glitches)
inline constexpr float    CAP_MAX_AH   = 15.0f;

inline void cap_export(float *o) { o[0]=cap_ah; o[1]=(float)cap_n; o[2]=vl_avg; }
inline void cap_import(const float *in) { cap_ah=in[0]; cap_n=(uint32_t)in[1]; vl_avg=in[2]; }

// Per-block internal resistance from current-step TRIGGER EVENTS. On each fresh block-voltage
// set, if |dI| since the previous set > R_DI, one R_i = -dV_i/dI sample is pushed into a per-block
// rolling window; the published value is the window MEDIAN (robust). Validated on real logs:
// N=60 / |dI|>40A gives ~+-0.4 mOhm within-day single-block scatter (the temp/SoC floor); the
// median is far below the mOhm-per-month aging signal. RAM-only (fresh each boot, fills in ~1-2 min
// of varied driving); the latest medians (r_med) ride along in the daily flash record and seed the
// display at boot. Slow-changing -> emitted ON DEMAND ("B") + auto every ~15 events; NOT in the line.
inline constexpr int   R_WIN = 60;       // rolling window of trigger events
inline constexpr float R_DI  = 40.0f;    // |dI| (A) trigger between consecutive block-V sets
inline int16_t  r_win[14][R_WIN];        // R samples x10 (0.1 mOhm); <=0 = invalid slot
inline uint8_t  r_head = 0, r_cnt = 0;
inline float    r_prev_i = NAN, r_prev_v[14]; inline bool r_prev_ok = false;
inline uint32_t r_events = 0;            // total accepted trigger events
inline float    r_med[14] = {0};         // latest medians (mOhm); persisted via the daily record

inline float rblk_med(int i) {           // window median, NAN until enough fresh events
  float t[R_WIN]; int m = 0;
  for (int k=0;k<r_cnt;k++) { int16_t v=r_win[i][k]; if (v>0) t[m++]=v/10.0f; }
  if (m < 8) return NAN;
  std::nth_element(t, t+m/2, t+m); float hi=t[m/2];
  if (m & 1) return hi;
  std::nth_element(t, t+m/2-1, t+m); return 0.5f*(t[m/2-1]+hi);
}
inline float rblk_mohm(int i) {          // live median; keeps r_med fresh; falls back to r_med
  float v = rblk_med(i);
  if (!std::isnan(v)) { r_med[i] = v; return v; }
  return (r_med[i] > 0.1f) ? r_med[i] : NAN;
}
inline void rblk_event() {               // call on each fresh COMPLETE block-voltage set
  for (int i=0;i<14;i++) if (std::isnan(V[B01+i])) return;
  float a = V[HVA]; if (std::isnan(a)) return;
  if (r_prev_ok) {
    float dI = a - r_prev_i;
    if (fabsf(dI) > R_DI) {
      for (int i=0;i<14;i++) {
        float R = -(V[B01+i]-r_prev_v[i])/dI*1000.0f;
        r_win[i][r_head] = (R>2.0f && R<60.0f) ? (int16_t)lroundf(R*10.0f) : -1;
      }
      r_head = (uint8_t)((r_head+1)%R_WIN); if (r_cnt<R_WIN) r_cnt++; r_events++;
      if (r_events % 15u == 0u) rblk_request = true;   // auto-publish ~every 15 events
    }
  }
  r_prev_i = a; for (int i=0;i<14;i++) r_prev_v[i]=V[B01+i]; r_prev_ok = true;
}
inline void rblk_seed(const float *r) { for (int i=0;i<14;i++) r_med[i]=r[i]; }   // boot, from daily rec
inline void emit_rblocks() {             // on-demand response: {"rblk":[...14...],"rn":N}
  static char buf[256]; char *p = buf; char *end = buf + sizeof(buf);
  p += snprintf(p, end-p, "{\"rblk\":[");
  for (int i=0;i<14;i++) {
    if (i) *p++ = ',';
    float r = rblk_mohm(i);
    if (std::isnan(r)) { std::memcpy(p,"null",4); p+=4; }
    else p += snprintf(p, end-p, "%.1f", r);
  }
  p += snprintf(p, end-p, "],\"rn\":%u}\n", (unsigned)r_events);
  int total=(int)(p-buf), off=0;
  for (int t=0; t<200000 && off<total; t++) { int w=write(1,buf+off,total-off); if (w>0) off+=w; }
}

// per-DRIVE battery throughput (reset each boot; folded into the daily flash record on shutdown)
inline float drive_batt_in = 0, drive_batt_out = 0;   // Ah charged-in / discharged-out this drive

// One daily flash record (8-year ring, key = ring slot). Accumulating fields SUM across the day's
// drives; ts start=min, end=max; health fields = latest. ~78 bytes. Kept OUT of TripSlot so the
// existing persisted trip data is never touched (no magic bump / data loss).
struct DailyRec {
  uint32_t day;          // epoch / 86400 (0 = empty)
  uint32_t start_ts;     // first drive start of the day (min)
  uint32_t end_ts;       // last shutdown of the day (max)
  uint32_t odo;          // latest odometer
  float    dist, ev, fuel, move_s;   // accumulated across the day
  float    batt_in, batt_out, cap;   // batt Ah accumulated; capacity = latest
  int16_t  r[14];        // per-block R x10 (0.1 mOhm), latest
  int16_t  tb[3];        // TB1/TB2/TB3 x10 degC, latest
};
inline int16_t tb_x10(int key) { float v=V[key]; return std::isnan(v)?0:(int16_t)lroundf(v*10.0f); }
// how much of boot_slot / drive_batt has ALREADY been folded into the daily ring this power session.
// boot_slot/drive_batt are only reset at ESP boot (memory-only), but a save can fire on every
// ignition-off while the ESP stays powered -> we must add only the DELTA since the last fold,
// otherwise the same since-boot totals would be counted multiple times into one day.
inline TripSlot boot_folded = {};
inline float    batt_in_folded = 0, batt_out_folded = 0;

// Fold the current drive's NEW portion (delta) + latest health into today's record (pure).
inline void daily_accumulate(DailyRec &d, uint32_t today, uint32_t end_epoch) {
  if (d.day != today) { std::memset(&d,0,sizeof(d)); d.day = today; }   // new day -> reset
  uint32_t s = boot_slot.epoch ? boot_slot.epoch : end_epoch;
  if (d.start_ts == 0 || s < d.start_ts) d.start_ts = s;
  if (end_epoch > d.end_ts) d.end_ts = end_epoch;
  d.dist   += boot_slot.dist   - boot_folded.dist;     // delta since the last fold
  d.ev     += boot_slot.ev     - boot_folded.ev;
  d.fuel   += boot_slot.fuel   - boot_folded.fuel;
  d.move_s += boot_slot.move_s - boot_folded.move_s;
  d.batt_in  += drive_batt_in  - batt_in_folded;
  d.batt_out += drive_batt_out - batt_out_folded;
  boot_folded = boot_slot; batt_in_folded = drive_batt_in; batt_out_folded = drive_batt_out;
  uint32_t o = cur_odo(); if (o) d.odo = o;
  d.cap = cap_ah;
  for (int i=0;i<14;i++) { float r=rblk_mohm(i); d.r[i] = std::isnan(r)?0:(int16_t)lroundf(r*10.0f); }
  d.tb[0]=tb_x10(TB1); d.tb[1]=tb_x10(TB2); d.tb[2]=tb_x10(TB3);
}

inline uint32_t derive_boot_ms = 0;   // first compute_derived call (for the boot warm-up)
inline void compute_derived(uint32_t now_ms) {
  if (derive_boot_ms == 0) derive_boot_ms = now_ms;
  // MG mechanical power (kW) = torque[Nm] * rpm * 2pi/60 / 1000. MG2 = the traction motor:
  // positive = driving the wheels, NEGATIVE = generating = REGEN. MG1 = the engine-coupled
  // generator (in-motion charging). Used for the power/charge meter + the regen trigger.
  {
    constexpr float K = 0.000104719755f;   // 2*pi/60/1000
    float q2 = V[MG2Q], r2 = V[MG2R]; if (!std::isnan(q2) && !std::isnan(r2)) V[MG2POW] = q2 * r2 * K;
    float q1 = V[MG1Q], r1 = V[MG1R]; if (!std::isnan(q1) && !std::isnan(r1)) V[MG1POW] = q1 * r1 * K;
  }
  // stamp the since-boot slot's start once host time + odometer are available
  // (epoch back-dated to boot so the "since start" chip shows the real start time/odo).
  if (boot_slot.epoch == 0 && host_time_set)
    boot_slot.epoch = cur_epoch(now_ms) - (uint32_t)((now_ms - derive_boot_ms) / 1000u);
  if (boot_slot.odo == 0) { uint32_t o = cur_odo(); if (o) { boot_slot.odo = o; boot_slot.start_frac = odo_frac; } }
  // Fuel rate (l/h). Primary: the INJECTOR (injml = injected volume per injection, ~ * rpm =
  // volume/time) -> tracks real fuel incl. power-enrichment AND decel fuel-cut. Calibrated K
  // against the car trip computer (tank trip 2026-06-20: 3.05 L / 63.9 km). Fallback to the
  // MAF stoichiometric estimate (AFR 14.7) only while the injector PID hasn't arrived yet.
  float maf = V[MAF], r = V[RPM], inj = V[INJML];
  // l/h per (injml * rpm). Calibrated to the PUMP-REAL consumption: the car trip computer reads
  // ~5.6% low (5.2 shown vs 5.5 real on a full 45-47 L tank), so 0.00923 (car-match) * 5.5/5.2.
  constexpr float INJ_K = 0.00976f;            // raw injector constant; k(spd) below applies the pump cal
  constexpr float MAF_OFF = 1.5f;              // g/s: below this the engine is not firing (see FUEL)
  // SPEED-DEPENDENT pump calibration k(spd) = clamp(A + B*spd, 0.90, 1.25). The injml*rpm model's
  // error is NOT constant: fit to two full tanks (fwsim vs pump, 46.26 L @54 km/h-avg & 43.8 L
  // @71 km/h-avg) it UNDER-reads at low speed and OVER-reads on the highway. Clamped against
  // extrapolation (idle / >130 km/h). fuel_corr stays the user's overall trim (default 1.0).
  // 2-tank fit -> refine as more tanks accumulate (the device now auto-detects refuels).
  float kspd = fuel_corr * fminf(1.25f, fmaxf(0.90f,
                 1.2422f - 0.002804f * (std::isnan(V[SPD]) ? 0.0f : V[SPD])));
  float ld = V[LOAD];
  // Engine NOT firing -> 0. Three tells, any one is enough: rpm < 100 (stopped); load < 1 %
  // (fuel-cut / motoring); MAF < MAF_OFF (a firing engine never breathes below ~2 g/s even at
  // idle -- 86k-sample log: p1 = 2.04, engine-off / MG1-spun = 0.2..0.9). rpm rides the fast 0x1C4
  // broadcast while load/MAF/injml are polled, so at an engine START rpm jumps first and the stale
  // injml x new rpm made a phantom 1-3 l/h for 1-2 s ("counts fuel while the engine is silent").
  if (r < 100 || (!std::isnan(ld) && ld < 1.0f) || (!std::isnan(maf) && maf < MAF_OFF)) V[FUEL] = 0.0f;
  else if (!std::isnan(inj)) V[FUEL] = INJ_K * inj * r * kspd;            // injector-based (incl. enrichment / fuel-cut)
  else if (!std::isnan(maf)) V[FUEL] = maf/14.7f*3600.0f/745.0f * kspd;   // MAF fallback

  float ct = V[CT], rate = NAN;
  if (!std::isnan(ct)) {
    ct_hist[ct_n % 13] = ct;
    if (ct_n >= 3) {
      int oldest = (ct_n >= 13) ? (ct_n-12) : 0;
      rate = (ct - ct_hist[oldest % 13]) * 60.0f / ((ct_n<13?ct_n:12)*5.0f);
      V[CTR] = rate;
    }
    ct_n++;
  }
  int wp = 0;
  if (!std::isnan(ct)) {
    if (ct>=105) wp=2; else if (ct>=100) wp=1;
    if (ct>88 && !std::isnan(rate)) { if (rate>=6) wp=2; else if (rate>=3 && wp<1) wp=1; }
    if (V[WPRUN]>0.5f && ct>95 && !std::isnan(rate) && rate>=4 && wp<2) wp=2;
  }
  V[WPW] = (float)wp;

  // peak-hold of the block delta (kept only for the pre-maturity fallback)
  float dlt = V[BLKD], amps = V[HVA];
  if (!std::isnan(dlt)) {
    bool load = !std::isnan(amps) && fabsf(amps)>15;
    if (load) dload = fmaxf(dload*0.95f, dlt); else drest = fmaxf(drest*0.95f, dlt);
  }

  // self-learning layer: learns only on a new block set (~1 Hz), not on every 0.5s tick
  if (blocks_fresh) { learn_update(); rblk_event(); blocks_fresh = false; }
  int learned = learn_verdict();   // fills CWL/WBLK/WZ; >0 only once the baseline is mature

  // Per-block R asymmetry: a block whose learned resistance is well above the pack median is
  // aging (a degradation warning, RELATIVE so it works without a long-term trend). Uses r_med
  // (kept fresh by emit_rblocks); NaN until the resistance window has matured.
  V[RASYM] = NAN; V[RWBLK] = NAN;
  {
    bool full = true; for (int i=0;i<14;i++) if (r_med[i] <= 0.1f) full = false;
    if (full) {
      float t[14]; for (int i=0;i<14;i++) t[i] = r_med[i];
      std::nth_element(t, t+7, t+14); float med = t[7];
      int worst = 0; for (int i=1;i<14;i++) if (r_med[i] > r_med[worst]) worst = i;
      if (med > 1.0f) {
        float ratio = r_med[worst] / med;
        V[RWBLK] = (float)(worst + 1);
        V[RASYM] = (float)(ratio >= 1.5f ? 2 : ratio >= 1.3f ? 1 : 0);   // 30% / 50% above median
      }
    }
  }

  // HV cell warning. The learned, condition-aware layer is the PRIMARY detector once
  // mature (validated against a real drive log: it correctly reports healthy while the
  // absolute block-delta path false-alarmed on normal acceleration spikes). Until the
  // baseline matures, fall back to the fixed block-delta thresholds.
  int cw;
  if (lz_n >= LRN_NMIN) {
    cw = learned;
  } else {
    // data-informed fallback: a healthy pack spikes blkD to ~0.97 V under load, so
    // the warn/error levels sit above that (avoids false alarms before maturity)
    cw = 0;
    if (dload>=1.20f || drest>=0.40f) cw = 1;
    if (dload>=1.60f || drest>=0.60f) cw = 2;
  }
  // coarse hard-safety overrides (slow, reliable signals) regardless of source:
  float mr = V[MAXR];
  if (!std::isnan(mr) && mr>=40 && cw<1) cw = 1;
  if (!std::isnan(mr) && mr>=60) cw = 2;
  float t1=V[TB1], t2=V[TB2], t3=V[TB3];
  if (!std::isnan(t1)&&!std::isnan(t2)&&!std::isnan(t3)) {
    float tmax=fmaxf(t1,fmaxf(t2,t3)), tmin=fminf(t1,fminf(t2,t3));
    if (tmax>=55) cw=2; else if (tmax-tmin>10 && cw<1) cw=1;
  }
  V[CELLW] = (float)cw;
  V[EFF] = (float)eng_ff;   // DEBUG: engine-ECU FF counter
  V[EOK] = (float)eng_ok;   // DEBUG: successful 2101 counter
  V[LOOPS] = (float)poll_cycle;  // how many full POLL cycles the scheduler went through

  // pack-voltage average for the kWh conversion (no dt needed -> also on the first call)
  float so = V[SOC], vl = V[VL];
  if (!std::isnan(vl) && vl > 0) vl_avg = (vl_avg <= 0) ? vl : (0.99f*vl_avg + 0.01f*vl);

  // trip + moving time + pack-capacity coulomb counting (need dt)
  if (derive_init) {
    float dt_h = (float)(now_ms - derive_last_ms) / 3600000.0f;   // ms -> hours
    float dt_s = dt_h * 3600.0f;
    float sp = V[SPD], fl = V[FUEL], amps = V[HVA];
    // Compute the per-tick deltas ONCE, then add them to every slot (boot + 0..5). Trapezoidal
    // (average prev+current rate) removes the left-Riemann lag on the ramping speed.
    float d_dist = 0, d_fuel = 0, d_ev = 0, d_move = 0, d_re = 0, d_be = 0;
    if (!std::isnan(sp)) {
      float a = ((std::isnan(trap_sp) ? sp : trap_sp) + sp) * 0.5f;
      if (a > 0) d_dist = a * dt_h;                                       // km
    }
    if (!std::isnan(fl)) {
      float a = ((std::isnan(trap_fl) ? fl : trap_fl) + fl) * 0.5f;
      if (a > 0) d_fuel = a * dt_h;                                       // l
    }
    // active moving time: stops up to 180 s still count as "moving" (shared stop timer)
    if (!std::isnan(sp)) {
      if (sp > 2.0f) { stop_s = 0; d_move = dt_s; }
      else { stop_s += dt_s; if (stop_s <= 180.0f) d_move = dt_s; }
    }
    // pure-EV distance: moving with the engine off (rpm < 100)
    float rp = V[RPM];
    if (!std::isnan(sp) && sp > 2.0f && !std::isnan(rp) && rp < 100.0f) d_ev = sp * dt_h;
    // regen ratio: while REGEN-BRAKING AND decelerating, accumulate the kinetic energy shed
    // (1/2 m dv^2, m~1450 kg) and the energy recovered into the pack (-hvA*VL while hvA<0).
    // Regen braking = the brake PEDAL pressed AND MG2 GENERATING (mg2Pow < 0) -- both necessary.
    // This excludes in-motion engine charging (no pedal / MG2 not generating). Falls back to the
    // friction pressure (brkP) only if MG2 power / pedal position are unavailable (old data).
    {
      float brk = V[BRKP], m2 = V[MG2POW], bpos = V[BRKPOS], vn = sp, vp = std::isnan(trap_sp) ? sp : trap_sp;
      if (!std::isnan(vn) && !std::isnan(vp) && vn < vp && vn >= 0) {
        bool braking = (!std::isnan(m2) && !std::isnan(bpos)) ? (bpos > BRKPOS_REGEN && m2 < 0.0f)
                                                              : (!std::isnan(brk) && brk > 0.55f);
        if (braking) {
          float vpm = vp / 3.6f, vnm = vn / 3.6f;
          d_be = 0.5f * 1450.0f * (vpm*vpm - vnm*vnm);                    // J shed
          if (!std::isnan(amps) && amps < 0 && !std::isnan(vl) && vl > 0) d_re = (-amps * vl) * dt_s;  // J recovered
        }
      }
    }
    // city km / city-EV km: only when the app reports we're inside a built-up area (belterület)
    // city km / city-EV km accrue ONLY when explicitly belterület (1); unknown(0)/országút(2) -> none
    float d_cd = (city_state == 1) ? d_dist : 0.0f, d_ce = (city_state == 1) ? d_ev : 0.0f;
    // EV energy: gross pack DISCHARGE (amps > 0) while driving electrically -- the "cost" of an
    // EV km. (Net would be ~5x smaller: regen refills the pack during the same samples.) Wh.
    float d_ew = (d_ev > 0 && !std::isnan(amps) && amps > 0 && !std::isnan(vl) && vl > 0)
                 ? amps * vl * dt_h : 0.0f;
    V[CITY] = (float)city_state;
    // accumulate into every slot (the only difference between slots is WHEN they reset)
    slot_add(boot_slot, d_dist, d_ev, d_fuel, d_move, d_re, d_be, d_cd, d_ce, d_ew);
    for (int i = 0; i < NSLOT; i++) slot_add(slot[i], d_dist, d_ev, d_fuel, d_move, d_re, d_be, d_cd, d_ce, d_ew);
    fuel_since_refuel += d_fuel;   // for the head-plateau liter count-down (calibrated tank)
    // distance-to-empty: distance-weighted EMA of consumption (l/100km). Updates ONLY while moving
    // (>5 m/step), so idling doesn't skew it. Seed (first ever boot, before NVS) from the tank avg.
    if (d_dist > 0.005f && !std::isnan(d_fuel) && d_fuel >= 0.0f) {
      if (std::isnan(cons_ema))
        cons_ema = (slot[1].dist > 1.0f) ? (slot[1].fuel / slot[1].dist * 100.0f) : 5.0f;
      cons_ema += (d_fuel / d_dist * 100.0f - cons_ema) * fminf(d_dist / RANGE_EMA_KM, 1.0f);
      cons_ema = fmaxf(2.0f, fminf(30.0f, cons_ema));
    }
    // distance = real odometer delta (drift-free) for any slot with a stamped start odo; the
    // spd-integral above only fills it until the odo is known / for slots without a start odo
    // (e.g. lifetime). Fixes the ~0.4% speed-integral drift seen vs the odometer.
    {
      uint32_t co = cur_odo();
      if (co) {
        // the odometer is whole-km -> add the sub-km fraction from the speed integral so odo-anchored
        // slots keep 0.1 km precision. Reset the fraction each time the odo ticks (drift-free integer).
        if (odo_prev != 0 && co != odo_prev) odo_frac = 0.0f;
        odo_prev = co;
        odo_frac = fminf(odo_frac + (d_dist > 0 ? d_dist : 0.0f), 1.0f);
        if (boot_slot.odo && co >= boot_slot.odo)
          boot_slot.dist = fmaxf(0.0f, (float)(co - boot_slot.odo) + odo_frac - boot_slot.start_frac);
        for (int i = 0; i < NSLOT; i++)
          if (slot[i].odo && co >= slot[i].odo)
            slot[i].dist = fmaxf(0.0f, (float)(co - slot[i].odo) + odo_frac - slot[i].start_frac);
      }
    }

    // running charge integral for the capacity estimate (needs dt)
    if (!std::isnan(amps)) {                              // signed Ah + per-drive in/out split
      charge_ah += amps * dt_h;
      if (amps < 0) drive_batt_in += -amps * dt_h; else drive_batt_out += amps * dt_h;
    }
  }
  derive_last_ms = now_ms;
  trap_sp = V[SPD]; trap_fl = V[FUEL];   // remember for the next trapezoid step
  derive_init = true;

  // pack capacity: SoC peak-to-trough swing vs the charge integral (runs each call so
  // the very first SoC extreme is captured before it moves)
  if (!std::isnan(so)) {
    if (std::isnan(cap_smin)) { cap_smin = cap_smax = so; cap_q_lo = cap_q_hi = charge_ah; }
    if (so > cap_smax) { cap_smax = so; cap_q_hi = charge_ah; }
    if (so < cap_smin) { cap_smin = so; cap_q_lo = charge_ah; }
    if (cap_smax - cap_smin >= CAP_MIN_DSOC) {
      // charge span (max reached via charging -> charge_ah lower at the peak): apply the NiMH
      // coulombic efficiency so the result is DISCHARGEABLE Ah, not the (larger) charge-in Ah.
      float eff = (cap_q_hi < cap_q_lo) ? CAP_CHG_EFF : 1.0f;
      float span = eff * fabsf(cap_q_hi - cap_q_lo) / ((cap_smax - cap_smin) / 100.0f);  // dischargeable Ah
      if (span >= CAP_MIN_AH && span <= CAP_MAX_AH) {
        cap_ah = (cap_n == 0) ? span : (1.0f-CAP_ALPHA)*cap_ah + CAP_ALPHA*span;
        cap_n++;
      }
      cap_smin = cap_smax = so; cap_q_lo = cap_q_hi = charge_ah;   // reset window
    }
  }
  // dashboard "trip computer" = SINCE BOOT (boot_slot, not persisted)
  V[TDIST] = boot_slot.dist;
  V[TFUEL] = boot_slot.fuel;
  V[TAVG]  = (boot_slot.dist > 0.1f) ? (boot_slot.fuel / boot_slot.dist * 100.0f) : NAN;  // l/100km
  V[CAPAH]  = (cap_n > 0) ? cap_ah : NAN;
  V[CAPKWH] = (cap_n > 0) ? (cap_ah * CAP_VNOM / 1000.0f) : NAN;   // nominal V -> steady (was vl_avg)
  V[TMOVE] = boot_slot.move_s;
  V[TSPD]  = (boot_slot.move_s > 5.0f) ? (boot_slot.dist / (boot_slot.move_s / 3600.0f)) : NAN;   // km/h since boot
  V[TEV]   = boot_slot.ev;

  // refuel detection: fuelIn (%) jumps up significantly while parked -> record the time
  float fin = V[FUELIN];
  // FLAP DETECTOR: the gauge (0x612 b5) flaps 0<->255 for up to ~1 min after power-on (and on
  // glitches). A big per-sample jump marks flapping; we trust fuelIn only FUEL_SETTLE_MS after the
  // LAST big jump -- so the gate self-extends for as long as the bounce actually lasts (a fixed
  // warm-up can be too short). A real refuel rises GRADUALLY (no big jump) so it is NOT gated.
  if (!std::isnan(fin) && !std::isnan(fuel_fin_prev) && fabsf(fin - fuel_fin_prev) > 30.0f) fuel_flap_ms = now_ms;
  if (!std::isnan(fin)) fuel_fin_prev = fin;
  // Gate (treat fuelIn invalid: no refuel/calibration/fuelL, fuel_ref untouched) until: the previous
  // baseline is READ from NVS, the boot warm-up passed, AND the gauge has settled (no recent flap).
  if (!persist_loaded || now_ms - derive_boot_ms < FUEL_WARMUP_MS
      || (fuel_flap_ms && now_ms - fuel_flap_ms < FUEL_SETTLE_MS)) fin = NAN;
  bool standing = std::isnan(V[SPD]) || V[SPD] < 1.0f;
  if (standing || fuel_stand_ms == 0) fuel_stand_ms = now_ms ? now_ms : 1;
  if (!std::isnan(fin)) {
    if (fuel_ref < 0) fuel_ref = fin;
    // A refuel = fuelIn rose >= DELTA above the baseline and the new level PLATEAUS. Two ways to see it:
    // (a) ignition off during the fill: the jump shows up at once when the car wakes up, possibly with
    // the car already on the move (the head unit powers the ESP and may connect late) -> no "parked"
    // condition; (b) ignition on: a slow ramp -> the baseline is held while standing (REFUEL_FREEZE_MS).
    // The plateau rejects glitches and slosh, which don't hold a new high.
    if (persist_loaded && fin - fuel_ref >= REFUEL_DELTA) {
      // A slow 40-90 s fill rises through MANY DELTA steps; an ESP-off fill is already plateaued at
      // boot. Either way: track the peak, record ONE event once the level stops rising for STABLE_MS.
      if (fin > refuel_peak + 0.3f) {                  // still rising
        refuel_peak = fin; refuel_seen_ms = now_ms;
      } else if (refuel_seen_ms && now_ms - refuel_seen_ms >= (standing ? REFUEL_STABLE_STAND_MS : REFUEL_STABLE_MS)) {
        commit_refuel(now_ms, refuel_peak);            // plateaued -> archive tank, start fresh
      }
    } else {
      refuel_peak = 0; refuel_seen_ms = 0;       // not a refuel rise (or spike dropped back)
      // Track the baseline toward the gauge. A transient dropout (fuelIn spikes to ~0 during engine
      // start / shutdown) is already NaN-gated by the flap detector above; here we additionally
      // require a much-lower reading to HOLD for ~3 s before snapping fuel_ref down -- AND ignore the
      // ~0 % shutdown glitch (fin < 2) so the baseline can't crater to 0 (which would make every
      // boot-time full tank look like a +100 refuel). NO absolute floor otherwise: a baseline left
      // too high (wrong full-tank seed / long key-off lag) would FREEZE and kill detection.
      if (fin + REFUEL_DELTA <= fuel_ref) {            // gauge sits a full DELTA below the baseline
        if (fin >= 2.0f && ++fuel_lowcnt >= 6) { fuel_ref = fin; fuel_lowcnt = 0; }  // sustained real low -> snap down
      } else {
        fuel_lowcnt = 0;
        bool frozen = now_ms - fuel_stand_ms < REFUEL_FREEZE_MS;
        if (fin >= 2.0f && (fin < fuel_ref || !frozen))
          fuel_ref += 0.05f * (fin - fuel_ref);        // gentle follow (ignore the ~0 glitch)
      }
    }
    // VIRTUAL fuel gauge: remaining = anchor - burned since the refuel. The anchor (the actual fill) is
    // learned ONCE per tank by fuel_calibrate(), from calm and level readings; it is persisted, so it
    // survives key-off and is never re-learned from a disturbed gauge. Until then: the mean of the calm
    // readings so far, else "full", unless the gauge is far below that (= a partial fill).
    fuel_calibrate(fin, now_ms);
    float full_l = TANK_FULL - fuel_since_refuel, left;
    if (tank_known) left = fuel_anchor - fuel_since_refuel;
    else if (fuel_cal_s >= FUEL_CAL_MIN_S) left = fuel_cal_l - fuel_since_refuel;
    else if (fin < 2.0f) left = V[FUELL];                          // shutdown glitch: keep the last value
    else left = (full_l - fuel_gauge_l(fin) > FUEL_PARTIAL_L) ? fuel_gauge_l(fin) : full_l;
    V[FUELL] = std::isnan(left) ? NAN : fmaxf(0.0f, left);
    // measured-gauge liters (for the calc-vs-measured drift indicator); only in the measured range
    V[FUELGM] = (tank_known && fin < 99.8f) ? fuel_gauge_l(fin) : NAN;
  } else fuel_calibrate(NAN, now_ms);
  // distance-to-empty (km) = remaining fuel / recent consumption. Uses V[FUELL] (kept across the
  // warm-up gate); range may rise if consumption drops (no rate-limit, per spec). Clamp for sanity.
  V[RANGE] = (!std::isnan(cons_ema) && cons_ema > 0.3f && !std::isnan(V[FUELL]))
             ? fminf(1500.0f, V[FUELL] / cons_ema * 100.0f) : NAN;
}

// JSON field table = the SINGLE source of the output contract. The order is
// BIT-FOR-BIT the old KEYS[] (CT..LOOPS). prefix = a READY quoted key with a colon;
// preflen = PRE-computed length (no runtime strlen); dec = number of decimals.
// dec=0: rpm/spd/load/run/weakB/dtc*/blower/ecuMode/fanMode/wpRun/wpW/cellW/
// injus; dec=3: injml; the rest 2 (matching the old %.2f).
struct Field { uint16_t idx; const char *prefix; uint8_t preflen; uint8_t dec; };
inline const Field FIELDS[] = {
  {CT,"\"ct\":",5,2}, {RPM,"\"rpm\":",6,0}, {SPD,"\"spd\":",6,0}, {SOC,"\"soc\":",6,2},
  {LOAD,"\"load\":",7,0}, {MAF,"\"maf\":",6,2}, {MAP,"\"map\":",6,2}, {IAT,"\"iat\":",6,2},
  {THR,"\"thr\":",6,2}, {PEDAL,"\"pedal\":",8,2}, {VBAT,"\"vbat\":",7,2}, {AMB,"\"amb\":",6,2},
  {RUN,"\"run\":",6,0}, {FUEL,"\"fuel\":",7,2},
  {MG1T,"\"mg1t\":",7,2}, {MG1R,"\"mg1r\":",7,2}, {MG1Q,"\"mg1q\":",7,2},
  {MG2T,"\"mg2t\":",7,2}, {MG2R,"\"mg2r\":",7,2}, {MG2Q,"\"mg2q\":",7,2},
  {INV1,"\"inv1\":",7,2}, {INV2,"\"inv2\":",7,2}, {BTU,"\"btu\":",6,2}, {BTL,"\"btl\":",6,2},
  {VL,"\"vl\":",5,2}, {VH,"\"vh\":",5,2}, {INVCT,"\"invct\":",8,2}, {INVWP,"\"invwp\":",8,2},
  {ACW,"\"acw\":",6,2},
  {HVA,"\"hvA\":",6,2}, {HVDIS,"\"hvdis\":",8,2}, {HVCHG,"\"hvchg\":",8,2},
  {BMIN,"\"bmin\":",7,2}, {BMAX,"\"bmax\":",7,2}, {BLKD,"\"blkD\":",7,2},
  {WEAKB,"\"weakB\":",8,0}, {MAXR,"\"maxR\":",7,2}, {THOT,"\"tHot\":",7,2},
  {HVAIR,"\"hvAir\":",8,2}, {TB1,"\"tb1\":",6,2}, {TB2,"\"tb2\":",6,2}, {TB3,"\"tb3\":",6,2},
  {B01,"\"b01\":",6,2}, {B02,"\"b02\":",6,2}, {B03,"\"b03\":",6,2}, {B04,"\"b04\":",6,2},
  {B05,"\"b05\":",6,2}, {B06,"\"b06\":",6,2}, {B07,"\"b07\":",6,2}, {B08,"\"b08\":",6,2},
  {B09,"\"b09\":",6,2}, {B10,"\"b10\":",6,2}, {B11,"\"b11\":",6,2}, {B12,"\"b12\":",6,2},
  {B13,"\"b13\":",6,2}, {B14,"\"b14\":",6,2},
  {CABIN,"\"cabin\":",8,2}, {SETT,"\"setT\":",7,2}, {COMP,"\"comp\":",7,2},
  {EVAP,"\"evap\":",7,2}, {SOLAR,"\"solar\":",8,2},
  {WFL,"\"wFL\":",6,2}, {WFR,"\"wFR\":",6,2}, {WRL,"\"wRL\":",6,2}, {WRR,"\"wRR\":",6,2},
  {WDIF,"\"wDif\":",7,2}, {GLAT,"\"gLat\":",7,2}, {GFWD,"\"gFwd\":",7,2},
  {STEER,"\"steer\":",8,2}, {BRKP,"\"brkP\":",7,2}, {BRKPOS,"\"brkPos\":",9,0},
  {MG2POW,"\"mg2Pow\":",9,1}, {MG1POW,"\"mg1Pow\":",9,1}, {HSI,"\"hsi\":",6,0},
  {ENGNM,"\"engNm\":",8,2}, {INJML,"\"injml\":",8,3}, {INJUS,"\"injus\":",8,0},
  {BATTFAN,"\"battFan\":",10,2}, {ECUMODE,"\"ecuMode\":",10,0}, {FANMODE,"\"fanMode\":",10,0},
  {DTCCUR,"\"dtcCur\":",9,0}, {DTCHIST,"\"dtcHist\":",10,0},
  {ACAMB,"\"acAmb\":",8,2}, {BLOWER,"\"blower\":",9,0}, {ACPRESS,"\"acPress\":",10,2},
  {FUELIN,"\"fuelIn\":",9,2}, {FUELL,"\"fuelL\":",8,1}, {FUELGM,"\"fuelGm\":",9,1}, {RANGE,"\"range\":",8,0},
  {CITY,"\"city\":",7,0}, {YAW,"\"yaw\":",6,1}, {PITCH,"\"pitch\":",8,1}, {ROLL,"\"roll\":",7,1},
  {CTR,"\"ctR\":",6,2}, {WPRUN,"\"wpRun\":",8,0}, {WPW,"\"wpW\":",6,0}, {CELLW,"\"cellW\":",8,0},
  {ELEN,"\"eLen\":",7,2}, {EFF,"\"eFF\":",6,2}, {EOK,"\"eOK\":",6,2}, {LOOPS,"\"loops\":",8,2},
  {GEAR,"\"gear\":",7,0}, {TURN,"\"turn\":",7,0}, {SETSPD,"\"setSpd\":",9,0},
  {CWL,"\"cwL\":",6,0}, {WBLK,"\"wblk\":",7,0}, {WZ,"\"wz\":",5,2},
  {RASYM,"\"rasym\":",8,0}, {RWBLK,"\"rwblk\":",8,0},
  // trip computer / slots are NOT flat fields anymore -> emitted as the "slots" array below
  {CAPAH,"\"capAh\":",8,2}, {CAPKWH,"\"capKwh\":",9,2},
  {ODO,"\"odo\":",6,0}, {GASB,"\"gasB\":",7,0}, {LIGHTS,"\"lights\":",9,0},
  {AMBL,"\"ambL\":",7,0}, {DMODE,"\"dmode\":",8,0}, {EVMODE,"\"ev\":",5,0},
};
inline const int FIELDS_N = sizeof(FIELDS) / sizeof(FIELDS[0]);

inline const int32_t POW10[4] = {1, 10, 100, 1000};

// Integer-based number->text (NO snprintf/%f -> no software double dtoa).
// NaN -> "null"; sign; integer part hand-converted; fractional part in dec digits
// with leading/trailing zeros. Advances the p pointer forward.
inline void put_num(char *&p, float v, uint8_t dec) {
  if (std::isnan(v)) { std::memcpy(p, "null", 4); p += 4; return; }
  if (v < 0) { *p++ = '-'; v = -v; }
  int32_t scaled = (int32_t)lrintf(v * (float)POW10[dec]);
  int32_t ip = scaled / POW10[dec];
  int32_t fp = scaled % POW10[dec];
  char tmp[12]; int n = 0;
  if (ip == 0) tmp[n++] = '0';
  else while (ip > 0) { tmp[n++] = (char)('0' + ip % 10); ip /= 10; }
  while (n > 0) *p++ = tmp[--n];
  if (dec > 0) {
    *p++ = '.';
    for (int j = dec - 1; j >= 0; j--) { p[j] = (char)('0' + fp % 10); fp /= 10; }
    p += dec;
  }
}

// Append an unsigned integer as decimal text (epoch values don't fit a float).
inline void put_uint(char *&p, uint32_t v) {
  char tmp[12]; int n = 0;
  if (v == 0) tmp[n++] = '0';
  else while (v > 0) { tmp[n++] = (char)('0' + v % 10); v /= 10; }
  while (n > 0) *p++ = tmp[--n];
}

// One TripSlot as compact JSON, using the integer formatters (NO dtoa -> hot-path safe):
// {"e":epoch,"o":odo,"d":dist,"v":ev,"f":fuel,"m":move_s,"r":regen%}
inline void put_slot(char *&p, const TripSlot &s) {
  std::memcpy(p, "{\"e\":", 5); p += 5; put_uint(p, s.epoch);
  std::memcpy(p, ",\"o\":", 5); p += 5; put_uint(p, s.odo);
  std::memcpy(p, ",\"d\":", 5); p += 5; put_num(p, s.dist, 1);
  std::memcpy(p, ",\"v\":", 5); p += 5; put_num(p, s.ev, 1);
  std::memcpy(p, ",\"f\":", 5); p += 5; put_num(p, s.fuel, 2);
  std::memcpy(p, ",\"m\":", 5); p += 5; put_num(p, s.move_s, 0);
  std::memcpy(p, ",\"r\":", 5); p += 5; put_num(p, s.regen_e / 3.6e6f, 2);   // recovered electrical energy, kWh
  std::memcpy(p, ",\"cd\":", 6); p += 6; put_num(p, s.city_dist, 1);   // city km
  std::memcpy(p, ",\"ce\":", 6); p += 6; put_num(p, s.city_ev, 1);     // city-EV km
  std::memcpy(p, ",\"ew\":", 6); p += 6; put_num(p, s.ev_wh / 1000.0f, 3);   // EV energy, kWh
  *p++ = '}';
}

inline void emit_json(const char *door_cruise_extra, uint32_t now_ms) {
  static char buf[4096];  // realistic line ~2.5 KB; arithmetic worst case ~3.8 KB. Static (not stack)
  char *p = buf;          // + hard guards below: a corrupt value can truncate the line but not overflow.
  char *guard = buf + sizeof(buf) - 256;   // put_num/put_slot never write more than ~200 B at once
  *p++ = '{';
  for (int i = 0; i < FIELDS_N; i++) {
    const Field &f = FIELDS[i];
    if (p > guard) break;
    std::memcpy(p, f.prefix, f.preflen); p += f.preflen;
    put_num(p, V[f.idx], f.dec);
    *p++ = ',';
  }
  // wall-clock epoch + last-refuel epoch as INTEGERS (a float can't hold them)
  std::memcpy(p, "\"epoch\":", 8); p += 8; put_uint(p, cur_epoch(now_ms)); *p++ = ',';
  std::memcpy(p, "\"fuelTs\":", 9); p += 9; put_uint(p, last_refuel_epoch); *p++ = ',';
  std::memcpy(p, "\"fw\":", 5); p += 5; put_uint(p, (uint32_t)FW_VERSION); *p++ = ',';
  std::memcpy(p, "\"offTs\":", 8); p += 8; put_uint(p, boot_off_epoch); *p++ = ',';
  std::memcpy(p, "\"offN\":", 7); p += 7; put_uint(p, boot_off_n); *p++ = ',';
  // ALL live slots in one array (the app derives everything). Order: [0]=since-boot,
  // [1]=lifetime, [2]=tank, [3]=oil, [4..6]=Trip A/B/C, [7]=home-departure. On-demand ("H");
  // here we only send their COUNTS (rhN/ohN) so the UI knows whether data exists.
  std::memcpy(p, "\"slots\":[", 9); p += 9;
  put_slot(p, boot_slot);
  for (int i = 0; i < NSLOT; i++) { if (p > guard) break; *p++ = ','; put_slot(p, slot[i]); }
  *p++ = ']'; *p++ = ',';
  std::memcpy(p, "\"rhN\":", 6); p += 6; put_uint(p, rhist_n); *p++ = ',';
  std::memcpy(p, "\"ohN\":", 6); p += 6; put_uint(p, ohist_n); *p++ = ',';
  std::memcpy(p, "\"fCorr\":", 8); p += 8; put_num(p, fuel_corr, 3); *p++ = ',';
  if (door_cruise_extra) {       // passed in by the YAML: "door":..,"cruise":..
    size_t n = std::strlen(door_cruise_extra);
    std::memcpy(p, door_cruise_extra, n); p += n;
  }
  *p++ = '}';
  *p++ = '\n';
  out_write(buf, (int)(p - buf));
}

// one TripSlot as JSON: e=epoch o=odo d=dist v=ev f=fuel m=move_s r=recovered kWh
inline void emit_slot_json(char *&p, char *end, const TripSlot &s) {
  float r = s.regen_e / 3.6e6f;   // recovered electrical energy, kWh (was regen ratio %)
  p += snprintf(p, end - p,
                "{\"e\":%u,\"o\":%u,\"d\":%.1f,\"v\":%.1f,\"f\":%.2f,\"m\":%.0f,\"r\":%.2f,\"cd\":%.1f,\"ce\":%.1f,\"ew\":%.3f}",
                (unsigned)s.epoch, (unsigned)s.odo, s.dist, s.ev, s.fuel, s.move_s, r, s.city_dist, s.city_ev, s.ev_wh / 1000.0f);
}
// On-demand history dump: ONE array (50 records max ~4.3 KB) so a single response never
// blows the buffer. The live slots (with their epochs) come from the regular line, so the
// history responses carry only the records. "H" -> refuel history, "HO" -> oil-change history.
inline void emit_hist_array(const char *key, const TripSlot *arr, uint8_t n, uint8_t head) {
  static char buf[6144]; char *p = buf; char *end = buf + sizeof(buf);
  p += snprintf(p, end - p, "{\"%s\":[", key);
  for (uint8_t k = 0; k < n && p < end - 120; k++) {
    if (k) *p++ = ',';
    emit_slot_json(p, end, arr[(uint8_t)((head + HISTN - n + k) % HISTN)]);   // oldest first
  }
  p += snprintf(p, end - p, "]}\n");
  int total = (int)(p - buf), off = 0;
  for (int tries = 0; off < total && tries < 200000; tries++) {
    int w = write(1, buf + off, total - off);
    if (w > 0) off += w;
  }
}
inline void emit_history() { emit_hist_array("rhist", rhist, rhist_n, rhist_head); }
inline void emit_ohist()   { emit_hist_array("ohist", ohist, ohist_n, ohist_head); }

} // namespace prius
