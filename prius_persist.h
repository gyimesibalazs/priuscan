#pragma once
// PriusCAN persistence over NVS (ESP-IDF). IDF-aware -> kept OUT of prius_parse.h.
// The ESP is the single source of truth: on a power-off signal (and on refuel / slot reset)
// it writes ALL firmware-owned state into ONE NVS blob, and restores it FIRST at boot. The
// Android app only displays. NVS is already initialised by ESPHome at boot.
#include "nvs.h"
#include <cstring>
#include "prius_parse.h"

namespace prius {

inline uint32_t save_count = 0;   // running NVS-save counter (seeded from the blob at boot)

// Binary layout persisted to NVS. Bump VER on any field change (old blob then ignored).
struct PBlob {
  uint32_t magic;            // 0x50430000 | VER
  uint32_t off_n, off_ts;    // save counter + last save epoch (persistence proof)
  float    fuel_ref;         // fuel-level baseline (refuel detection)
  uint32_t refuel_epoch;     // = last_refuel_epoch (current tank start)
  TripSlot slot[7];          // [0]=lifetime [1]=tank [2]=oil [3..5]=user [6]=home-departure
  uint8_t  rhist_n, rhist_head, ohist_n, ohist_head;
  TripSlot rhist[HISTN];     // refuel history
  TripSlot ohist[HISTN];     // oil-change history
  float    cap_ah; uint32_t cap_n; float vl_avg;   // learned capacity
  float    lz[14]; uint32_t lz_n;                   // learned weak-block layer
};
inline constexpr uint32_t PBLOB_MAGIC = 0x50430008;  // "PC" + ver 8 (TripSlot += ev_wh)

// ---- previous on-flash layouts -> read once + migrate forward ----
struct OldTripSlotV5 { uint32_t epoch, odo; float dist, ev, fuel, move_s, regen_e, brake_e; };
struct OldPBlobV5 {
  uint32_t magic, off_n, off_ts; float fuel_ref; uint32_t refuel_epoch;
  OldTripSlotV5 slot[7]; uint8_t rhist_n, rhist_head, ohist_n, ohist_head;
  OldTripSlotV5 rhist[HISTN], ohist[HISTN];
  float cap_ah; uint32_t cap_n; float vl_avg; float lz[14]; uint32_t lz_n;
};
inline constexpr uint32_t PBLOB_MAGIC_V5 = 0x50430005;
inline void migrate_slot_v5(TripSlot &n, const OldTripSlotV5 &o) {
  n = {};
  n.epoch = o.epoch; n.odo = o.odo; n.dist = o.dist; n.ev = o.ev; n.fuel = o.fuel;
  n.move_s = o.move_s; n.regen_e = o.regen_e; n.brake_e = o.brake_e;
}
// v6 (magic ...06): 10-field TripSlot (city_dist/city_ev, no start_frac)
struct OldTripSlotV6 { uint32_t epoch, odo; float dist, ev, fuel, move_s, regen_e, brake_e, city_dist, city_ev; };
struct OldPBlobV6 {
  uint32_t magic, off_n, off_ts; float fuel_ref; uint32_t refuel_epoch;
  OldTripSlotV6 slot[7]; uint8_t rhist_n, rhist_head, ohist_n, ohist_head;
  OldTripSlotV6 rhist[HISTN], ohist[HISTN];
  float cap_ah; uint32_t cap_n; float vl_avg; float lz[14]; uint32_t lz_n;
};
inline constexpr uint32_t PBLOB_MAGIC_V6 = 0x50430006;
inline void migrate_slot_v6(TripSlot &n, const OldTripSlotV6 &o) {
  n = {};
  n.epoch = o.epoch; n.odo = o.odo; n.dist = o.dist; n.ev = o.ev; n.fuel = o.fuel;
  n.move_s = o.move_s; n.regen_e = o.regen_e; n.brake_e = o.brake_e;
  n.city_dist = o.city_dist; n.city_ev = o.city_ev;
}
// v7 (magic ...07): 11-field TripSlot (start_frac last, no ev_wh)
struct OldTripSlotV7 { uint32_t epoch, odo; float dist, ev, fuel, move_s, regen_e, brake_e, city_dist, city_ev, start_frac; };
struct OldPBlobV7 {
  uint32_t magic, off_n, off_ts; float fuel_ref; uint32_t refuel_epoch;
  OldTripSlotV7 slot[7]; uint8_t rhist_n, rhist_head, ohist_n, ohist_head;
  OldTripSlotV7 rhist[HISTN], ohist[HISTN];
  float cap_ah; uint32_t cap_n; float vl_avg; float lz[14]; uint32_t lz_n;
};
inline constexpr uint32_t PBLOB_MAGIC_V7 = 0x50430007;
inline void migrate_slot_v7(TripSlot &n, const OldTripSlotV7 &o) {
  n = {};
  n.epoch = o.epoch; n.odo = o.odo; n.dist = o.dist; n.ev = o.ev; n.fuel = o.fuel;
  n.move_s = o.move_s; n.regen_e = o.regen_e; n.brake_e = o.brake_e;
  n.city_dist = o.city_dist; n.city_ev = o.city_ev; n.start_frac = o.start_frac;
}

} // namespace prius

// Save everything (power-off / refuel / slot reset). epoch = current wall clock.
inline void prius_persist_save(uint32_t epoch) {
  if (!prius::persist_loaded) return;          // never write before the boot read completed
  nvs_handle_t h;
  if (nvs_open("priuscan", NVS_READWRITE, &h) != ESP_OK) return;
  static prius::PBlob b;                        // static -> off the stack (~3.5 KB)
  std::memset(&b, 0, sizeof(b));
  b.magic = prius::PBLOB_MAGIC;
  b.off_n = ++prius::save_count;
  b.off_ts = epoch;
  b.fuel_ref = prius::fuel_ref;
  b.refuel_epoch = prius::last_refuel_epoch;
  std::memcpy(b.slot, prius::slot, sizeof(b.slot));
  b.rhist_n = prius::rhist_n; b.rhist_head = prius::rhist_head;
  b.ohist_n = prius::ohist_n; b.ohist_head = prius::ohist_head;
  std::memcpy(b.rhist, prius::rhist, sizeof(b.rhist));
  std::memcpy(b.ohist, prius::ohist, sizeof(b.ohist));
  b.cap_ah = prius::cap_ah; b.cap_n = prius::cap_n; b.vl_avg = prius::vl_avg;
  std::memcpy(b.lz, prius::lz, sizeof(b.lz)); b.lz_n = prius::lz_n;
  nvs_set_blob(h, "blob", &b, sizeof(b));
  if (!std::isnan(prius::cons_ema)) {                    // distance-to-empty consumption EMA (separate
    uint32_t cb; std::memcpy(&cb, &prius::cons_ema, 4);  // key -> no PBlob struct change / magic risk)
    nvs_set_u32(h, "cema", cb);
  }
  { uint32_t ab; std::memcpy(&ab, &prius::fuel_anchor, 4);   // virtual-gauge anchor + calibrated flag
    nvs_set_u32(h, "fanc", ab);                             // (consumption itself lives in the tank slot[1])
    nvs_set_u32(h, "tkn", prius::tank_known ? 1u : 0u);
    nvs_set_i32(h, "fcs", (int32_t)prius::fuel_cal_s);      // half-done anchor learning: calm seconds,
    nvs_set_i32(h, "fcl", (int32_t)lroundf(prius::fuel_cal_l * 1000.0f));   // mean anchor (ml) and the
    nvs_set_i32(h, "fhld", (int32_t)prius::fuel_hold_s);    // rest of the block after a gauge jump
    nvs_set_u32(h, "gver", prius::GAUGE_CAL_VER); }         // which HEAD/MEAS the anchor was computed with
  nvs_set_u32(h, "csta", prius::city_state);                // geofence state -> resume on next boot
  nvs_set_i32(h, "tzp", (int32_t)lroundf(prius::tilt_zero_p * 100.0f));   // level zero, centi-degrees
  nvs_set_i32(h, "tzr", (int32_t)lroundf(prius::tilt_zero_r * 100.0f));
  nvs_commit(h);
  nvs_close(h);
}

// Restore at boot (call FIRST, before other logic). If there is no valid blob yet (first boot
// after the v3.0 magic bump), seed the TANK slot from the reconstructed 2026-06-20 12:42 refuel
// instead of zero, so the current tank shows real data right away. Once v3.0 saves its own blob
// this seed is never used again (the real, accumulating data takes over).
inline void prius_persist_load() {
  bool loaded = false;
  nvs_handle_t h;
  if (nvs_open("priuscan", NVS_READONLY, &h) == ESP_OK) {
    static prius::PBlob b; size_t sz = sizeof(b);
    if (nvs_get_blob(h, "blob", &b, &sz) == ESP_OK && sz == sizeof(b) && b.magic == prius::PBLOB_MAGIC) {
      prius::save_count = b.off_n;
      prius::boot_off_n = b.off_n; prius::boot_off_epoch = b.off_ts;
      prius::fuel_ref = b.fuel_ref;
      prius::last_refuel_epoch = b.refuel_epoch;
      std::memcpy(prius::slot, b.slot, sizeof(prius::slot));
      prius::rhist_n = b.rhist_n; prius::rhist_head = b.rhist_head;
      prius::ohist_n = b.ohist_n; prius::ohist_head = b.ohist_head;
      std::memcpy(prius::rhist, b.rhist, sizeof(prius::rhist));
      std::memcpy(prius::ohist, b.ohist, sizeof(prius::ohist));
      prius::cap_ah = b.cap_ah; prius::cap_n = b.cap_n; prius::vl_avg = b.vl_avg;
      std::memcpy(prius::lz, b.lz, sizeof(prius::lz)); prius::lz_n = b.lz_n;
      loaded = true;
    } else {                                     // no v8 blob -> try v7, v6, v5, and migrate forward
      static prius::OldPBlobV7 o7; size_t o7z = sizeof(o7);
      static prius::OldPBlobV6 o6; size_t o6z = sizeof(o6);
      static prius::OldPBlobV5 ob; size_t osz = sizeof(ob);
      if (nvs_get_blob(h, "blob", &o7, &o7z) == ESP_OK && o7z == sizeof(o7)
          && o7.magic == prius::PBLOB_MAGIC_V7) {
        prius::save_count = o7.off_n; prius::boot_off_n = o7.off_n; prius::boot_off_epoch = o7.off_ts;
        prius::fuel_ref = o7.fuel_ref; prius::last_refuel_epoch = o7.refuel_epoch;
        for (int i = 0; i < 7; i++) prius::migrate_slot_v7(prius::slot[i], o7.slot[i]);
        prius::rhist_n = o7.rhist_n; prius::rhist_head = o7.rhist_head;
        prius::ohist_n = o7.ohist_n; prius::ohist_head = o7.ohist_head;
        for (int i = 0; i < prius::HISTN; i++) {
          prius::migrate_slot_v7(prius::rhist[i], o7.rhist[i]);
          prius::migrate_slot_v7(prius::ohist[i], o7.ohist[i]);
        }
        prius::cap_ah = o7.cap_ah; prius::cap_n = o7.cap_n; prius::vl_avg = o7.vl_avg;
        std::memcpy(prius::lz, o7.lz, sizeof(prius::lz)); prius::lz_n = o7.lz_n;
        loaded = true;
        prius::persist_request = true;           // re-save in the v8 format on the next flush
      } else if (nvs_get_blob(h, "blob", &o6, &o6z) == ESP_OK && o6z == sizeof(o6)
          && o6.magic == prius::PBLOB_MAGIC_V6) {
        prius::save_count = o6.off_n; prius::boot_off_n = o6.off_n; prius::boot_off_epoch = o6.off_ts;
        prius::fuel_ref = o6.fuel_ref; prius::last_refuel_epoch = o6.refuel_epoch;
        for (int i = 0; i < 7; i++) prius::migrate_slot_v6(prius::slot[i], o6.slot[i]);
        prius::rhist_n = o6.rhist_n; prius::rhist_head = o6.rhist_head;
        prius::ohist_n = o6.ohist_n; prius::ohist_head = o6.ohist_head;
        for (int i = 0; i < prius::HISTN; i++) {
          prius::migrate_slot_v6(prius::rhist[i], o6.rhist[i]);
          prius::migrate_slot_v6(prius::ohist[i], o6.ohist[i]);
        }
        prius::cap_ah = o6.cap_ah; prius::cap_n = o6.cap_n; prius::vl_avg = o6.vl_avg;
        std::memcpy(prius::lz, o6.lz, sizeof(prius::lz)); prius::lz_n = o6.lz_n;
        loaded = true;
        prius::persist_request = true;           // re-save in the v8 format on the next flush
      } else if (nvs_get_blob(h, "blob", &ob, &osz) == ESP_OK && osz == sizeof(ob)
                 && ob.magic == prius::PBLOB_MAGIC_V5) {
        prius::save_count = ob.off_n; prius::boot_off_n = ob.off_n; prius::boot_off_epoch = ob.off_ts;
        prius::fuel_ref = ob.fuel_ref; prius::last_refuel_epoch = ob.refuel_epoch;
        for (int i = 0; i < 7; i++) prius::migrate_slot_v5(prius::slot[i], ob.slot[i]);
        prius::rhist_n = ob.rhist_n; prius::rhist_head = ob.rhist_head;
        prius::ohist_n = ob.ohist_n; prius::ohist_head = ob.ohist_head;
        for (int i = 0; i < prius::HISTN; i++) {
          prius::migrate_slot_v5(prius::rhist[i], ob.rhist[i]);
          prius::migrate_slot_v5(prius::ohist[i], ob.ohist[i]);
        }
        prius::cap_ah = ob.cap_ah; prius::cap_n = ob.cap_n; prius::vl_avg = ob.vl_avg;
        std::memcpy(prius::lz, ob.lz, sizeof(prius::lz)); prius::lz_n = ob.lz_n;
        loaded = true;
        prius::persist_request = true;           // re-save in the v8 format on the next flush
      }
    }
    uint32_t cb; if (nvs_get_u32(h, "cema", &cb) == ESP_OK) std::memcpy(&prius::cons_ema, &cb, 4);
    // virtual-gauge anchor + calibrated flag -- ONLY if it was computed with the CURRENT gauge
    // constants ("gver" matches): an anchor from old HEAD/MEAS would bias fuelL by ~1-2 L until
    // the next refuel. On mismatch we keep the defaults -> re-anchor from the live gauge.
    uint32_t gv = 0; nvs_get_u32(h, "gver", &gv);
    if (gv == prius::GAUGE_CAL_VER) {
      uint32_t ab, tk;
      if (nvs_get_u32(h, "fanc", &ab) == ESP_OK) std::memcpy(&prius::fuel_anchor, &ab, 4);
      if (nvs_get_u32(h, "tkn",  &tk) == ESP_OK) prius::tank_known = (tk != 0);
      int32_t cs_, cl_, ho_;
      if (nvs_get_i32(h, "fcs", &cs_) == ESP_OK && nvs_get_i32(h, "fcl", &cl_) == ESP_OK
          && cs_ > 0 && cs_ <= (int32_t)prius::FUEL_CAL_S && cl_ > 0 && cl_ < 60000) {
        prius::fuel_cal_s = (float)cs_; prius::fuel_cal_l = cl_ * 0.001f;
      }
      if (nvs_get_i32(h, "fhld", &ho_) == ESP_OK && ho_ > 0 && ho_ <= (int32_t)prius::FUEL_SNAP_S)
        prius::fuel_hold_s = (float)ho_;
    }
    uint32_t cs; if (nvs_get_u32(h, "csta", &cs) == ESP_OK && cs <= 2) prius::city_state = (uint8_t)cs;
    int32_t tz;
    if (nvs_get_i32(h, "tzp", &tz) == ESP_OK && tz > -3000 && tz < 3000) prius::tilt_zero_p = tz * 0.01f;
    if (nvs_get_i32(h, "tzr", &tz) == ESP_OK && tz > -3000 && tz < 3000) prius::tilt_zero_r = tz * 0.01f;
    nvs_close(h);
  }
  if (!loaded) {
    // one-time seed (no blob yet): TANK = {epoch, odo, dist, ev, fuel, move_s, regen_e, brake_e}
    // from carlogs/priuscan-20260620.jsonl integrated 12:42 -> ~20:08.
    prius::slot[1] = { 1781952172u, 423903u, 63.9f, 20.6f, 2.85f, 5337.0f, 4070000.0f, 7022000.0f };
    prius::last_refuel_epoch = 1781952172u;
    prius::fuel_ref = 100.0f;   // tank is full -> don't let the first reading look like a refuel
  }
  // the virtual gauge's "consumed since refuel" IS the tank slot's fuel (persisted in the blob) --
  // sync it so fuelL = anchor - consumed continues across key-off (no re-anchor to the bouncy gauge).
  prius::fuel_since_refuel = prius::slot[1].fuel;
  prius::persist_loaded = true;                // boot read attempt done -> writes allowed
}

// ---- daily health/trip ring on flash (separate NVS namespace "priusday"; 8-year ring) ----
// One record per day, accumulated across the day's drives, overwritten in place; a new day moves
// to the next ring slot; at 8 years the oldest is overwritten. Independent of the trip-slot blob.
inline constexpr uint32_t DAILY_N = 2200;    // ~6 years of one-record-per-day. NVS budget: one 78-B blob
                                             // costs ~5 entries; the ~446 KB partition holds ~13.7k entries
                                             // total, and the main blob + ESPHome keys need headroom too —
                                             // 2920 records would EXCEED the partition and every later
                                             // nvs_set (incl. the trip blob) would start failing silently.

// Fold the current drive into today's record on shutdown (also refuel/parked). epoch = wall clock.
inline void prius_daily_save(uint32_t epoch) {
  if (!prius::persist_loaded || epoch < 1000000000u) return;
  nvs_handle_t h;
  if (nvs_open("priusday", NVS_READWRITE, &h) != ESP_OK) return;
  uint32_t head = 0; nvs_get_u32(h, "head", &head); head %= DAILY_N;
  uint32_t today = epoch / 86400u;
  static prius::DailyRec d; std::memset(&d, 0, sizeof(d));
  char key[8]; snprintf(key, sizeof(key), "d%04u", (unsigned)head);
  size_t sz = sizeof(d); nvs_get_blob(h, key, &d, &sz);        // load head record (day=0 if none)
  if (d.day != 0 && d.day != today) {                          // new day -> next ring slot
    head = (head + 1) % DAILY_N;
    snprintf(key, sizeof(key), "d%04u", (unsigned)head);
    std::memset(&d, 0, sizeof(d));
  }
  prius::daily_accumulate(d, today, epoch);                    // pure fold-in (boot_slot + health)
  nvs_set_blob(h, key, &d, sizeof(d));
  nvs_set_u32(h, "head", head);
  nvs_commit(h);
  nvs_close(h);
}

// Boot: seed the per-block resistance display from the most recent daily record.
inline void prius_daily_load() {
  nvs_handle_t h;
  if (nvs_open("priusday", NVS_READONLY, &h) != ESP_OK) return;
  uint32_t head = 0;
  if (nvs_get_u32(h, "head", &head) == ESP_OK) {
    static prius::DailyRec d; size_t sz = sizeof(d);
    char key[8]; snprintf(key, sizeof(key), "d%04u", (unsigned)(head % DAILY_N));
    if (nvs_get_blob(h, key, &d, &sz) == ESP_OK && d.day > 0) {
      float r[14]; for (int i = 0; i < 14; i++) r[i] = d.r[i] / 10.0f;
      prius::rblk_seed(r);
    }
  }
  nvs_close(h);
}
