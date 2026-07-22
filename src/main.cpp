#define LOG_LOCAL_LEVEL ESP_LOG_DEBUG

#include <Arduino.h>
#include <Wire.h>
#include <VL53L1X.h>
#include "BluetoothA2DPSource.h"

// ── Pin definitions ──────────────────────────────────────────────────────────
#define PIN_LED  22
#define PIN_KEY  23
#define PIN_SDA  21
#define PIN_SCL  18
#define PIN_INT  17   // VL53L1X GPIO1 (active-low interrupt)
#define PIN_SHUT 25   // VL53L1X XSHUT  (active-low shutdown)

// ── Distance / beep configuration ────────────────────────────────────────────
// The sensor reports in mm; we work in mm throughout.
// Long distance mode (set below) supports up to ~4 m, so we use the full range.
const uint16_t DIST_MIN_MM  =  100;   //  10 cm — closest expected
const uint16_t DIST_MAX_MM  = 4000;   // 400 cm — furthest expected

// Inter-beep delay: short distance → short delay (rapid beeps)
const uint32_t BEEP_DELAY_MIN_MS =  80;   // ms at closest distance
const uint32_t BEEP_DELAY_MAX_MS = 800;   // ms at furthest distance

// How long each beep toneState lasts (fixed)
const uint32_t BEEP_ON_MS = 60;

// ── Debug printing toggle ─────────────────────────────────────────────────────
// Serial.printf() at 115200 baud is not free — each call costs roughly 1-2 ms.
// That's negligible on its own, but turn this off once you're done tuning so it
// can't add jitter to the loop timing.
#define DEBUG_SENSOR 1

// ── Volume control configuration ─────────────────────────────────────────────
// Read from Serial: '+' increases volume, '-' decreases volume.
// BluetoothA2DPSource::set_volume() takes a uint8_t in the range 0-127.
const uint8_t VOLUME_MIN  = 0;
const uint8_t VOLUME_MAX  = 127;
const uint8_t VOLUME_STEP = 5;

// ── Global objects ────────────────────────────────────────────────────────────
BluetoothA2DPSource a2dp_source;
VL53L1X            sensor;

// ── Global toneState state (written from loop, read from audio ISR-like callback) ──
struct ToneState {
  volatile bool  active;
  volatile float amplitude;
  volatile float frequency;
};

static ToneState toneState = {
  .active    = false,
  .amplitude = 8000.0,
  .frequency = 880.0
};

// ── Beep sequencer state ──────────────────────────────────────────────────────
// phaseStartMs marks when the current ON or OFF phase began. Unlike a fixed
// "next event" timestamp, we recompute the phase's *duration* from the latest
// beepIntervalMs on every single call — so if the measured distance suddenly
// changes mid-phase, the very next loop() iteration (≈10 ms later) reacts to
// it instead of waiting for the old, stale phase to finish.
static uint32_t phaseStartMs     = 0;
static bool     beepCurrentlyOn  = false;
static uint32_t beepIntervalMs   = BEEP_DELAY_MAX_MS;

// ── Distance-reading cache ────────────────────────────────────────────────────
// readDistanceMm() only gets a *new* sample roughly every timing-budget period
// but loop() runs far more often. We need to tell the difference between
// "no new sample yet" (keep using last good value) and "sensor reported an
// invalid/out-of-range reading" (actually go silent).
static uint16_t lastValidDistMm  = 0;
static bool     haveValidReading = false;

// ── Volume state ──────────────────────────────────────────────────────────────
static uint8_t currentVolume = 40;   // matches the initial a2dp_source.set_volume(40) below

// ── float map helper (Arduino map() is integer-only) ─────────────────────────
float mapf(float x, float in_min, float in_max, float out_min, float out_max) {
  return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}

// ─────────────────────────────────────────────────────────────────────────────
// Audio callback — runs on the Bluetooth task; reads volatile toneState state only.
// ─────────────────────────────────────────────────────────────────────────────
int32_t get_sound_data(Frame *data, int32_t frame_count) {
  static float phase = 0.0f;
  const float  sampleRate = 44100.0f;

  for (int i = 0; i < frame_count; i++) {
    if (!toneState.active) {
      data[i].channel1 = 0;
      data[i].channel2 = 0;
    } else {
      float   a      = toneState.amplitude;
      float   f      = toneState.frequency;
      int16_t sample = (int16_t)(
          a * 0.5161f * sinf(phase)       +
          a * 0.2581f * sinf(2.0f * phase) +
          a * 0.1290f * sinf(4.0f * phase) +
          a * 0.0645f * sinf(6.0f * phase) +
          a * 0.0323f * sinf(8.0f * phase)
      );
      data[i].channel1 = sample;
      data[i].channel2 = sample;
      phase += 2.0f * PI * f / sampleRate;
      if (phase > 2.0f * PI) phase -= 2.0f * PI;
    }
  }
  return frame_count;
}

// ─────────────────────────────────────────────────────────────────────────────
// LED / key
// ─────────────────────────────────────────────────────────────────────────────
void updateKeyLed() {
  digitalWrite(PIN_LED, digitalRead(PIN_KEY) == LOW ? HIGH : LOW);
}

// ─────────────────────────────────────────────────────────────────────────────
// Volume control — call every loop iteration.
// Reads '+'/'-' characters from Serial and adjusts a2dp_source volume,
// clamped to [VOLUME_MIN, VOLUME_MAX]. Prints the new volume on change.
// ─────────────────────────────────────────────────────────────────────────────
void updateVolumeControl() {
  while (Serial.available() > 0) {
    char c = Serial.read();
    bool changed = false;

    if (c == '+') {
      uint8_t newVolume = (currentVolume > VOLUME_MAX - VOLUME_STEP)
                           ? VOLUME_MAX
                           : currentVolume + VOLUME_STEP;
      changed = (newVolume != currentVolume);
      currentVolume = newVolume;
    } else if (c == '-') {
      uint8_t newVolume = (currentVolume < VOLUME_MIN + VOLUME_STEP)
                           ? VOLUME_MIN
                           : currentVolume - VOLUME_STEP;
      changed = (newVolume != currentVolume);
      currentVolume = newVolume;
    } else {
      // Ignore any other character (newlines, other input, etc.)
      continue;
    }

    if (changed) {
      a2dp_source.set_volume(currentVolume);
      // Serial.printf("Volume: %u\n", currentVolume);
    }
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// VL53L1X — read latest ranging result (mm).
//
// Returns:
//   - the last known-good distance if no new sample is ready yet
//     (PIN_INT still HIGH) — this is NOT the same as "out of range"
//   - 0 if the sensor explicitly reports an invalid/out-of-range status
//   - the freshly read distance otherwise
// ─────────────────────────────────────────────────────────────────────────────
uint16_t readDistanceMm() {
  // Interrupt pin goes LOW when data is ready (active-low, open-drain)
  if (digitalRead(PIN_INT) == HIGH) {
    // No new sample yet — reuse the last valid reading so the beep
    // sequencer keeps running smoothly between sensor updates.
    return haveValidReading ? lastValidDistMm : 0;
  }

  sensor.read(false);   // non-blocking read; clears the interrupt

#if DEBUG_SENSOR
  Serial.printf("Range: %u mm | Status: %u | Signal: %.2f | Ambient: %.2f | Volume: %u\n",
    sensor.ranging_data.range_mm,
    sensor.ranging_data.range_status,
    sensor.ranging_data.peak_signal_count_rate_MCPS,
    sensor.ranging_data.ambient_count_rate_MCPS,
    currentVolume
  );
#endif

  // RangeStatus == 0  → valid; 4 → wrapped / out of range
  if (sensor.ranging_data.range_status != VL53L1X::RangeValid) {
    haveValidReading = false;
    return 0;
  }

  haveValidReading = true;
  lastValidDistMm  = sensor.ranging_data.range_mm;
  return lastValidDistMm;
}

// ─────────────────────────────────────────────────────────────────────────────
// Beep sequencer — call every loop iteration.
// Updates toneState.active based on a non-blocking ON/OFF schedule derived from
// the measured distance: shorter distance → shorter inter-beep interval.
//
// Key difference from the old version: the OFF-phase gap is recomputed from
// the *current* beepIntervalMs on every call (relative to when the phase
// started), instead of being locked in once when the phase began. That means
// a sudden distance change takes effect within one loop() iteration (~10 ms)
// instead of waiting for the previously-scheduled, now-stale gap to finish.
// ─────────────────────────────────────────────────────────────────────────────
void updateBeepSequencer(uint16_t distMm) {
  uint32_t now = millis();

  // ── Update the interval from the latest distance reading ──────────────────
  if (distMm >= DIST_MIN_MM && distMm <= DIST_MAX_MM) {
    beepIntervalMs = (uint32_t)mapf(
        (float)distMm,
        (float)DIST_MIN_MM, (float)DIST_MAX_MM,
        (float)BEEP_DELAY_MIN_MS, (float)BEEP_DELAY_MAX_MS
    );
  } else {
    // Genuinely out of range (or no valid reading has ever been seen): silence.
    // distMm == 0 only reaches here when readDistanceMm() explicitly reported
    // an invalid status, not merely because a new sample wasn't ready yet.
    if (toneState.active || beepCurrentlyOn) {
      toneState.active = false;
      beepCurrentlyOn   = false;
      phaseStartMs      = now;
    }
    return;
  }

  // ── Non-blocking sequencer, re-evaluated live against beepIntervalMs ──────
  uint32_t elapsed = now - phaseStartMs;

  if (!beepCurrentlyOn) {
    // Waiting out the silent gap. Gap length is derived fresh each call, so
    // it shrinks/grows immediately as the distance (and thus interval) changes.
    uint32_t gapMs = (beepIntervalMs > BEEP_ON_MS)
                      ? (beepIntervalMs - BEEP_ON_MS)
                      : 0;
    if (elapsed >= gapMs) {
      toneState.active = true;
      beepCurrentlyOn   = true;
      phaseStartMs      = now;
    }
  } else {
    // Beep is sounding — fixed short ON duration, no need to react here.
    if (elapsed >= BEEP_ON_MS) {
      toneState.active = false;
      beepCurrentlyOn   = false;
      phaseStartMs      = now;
    }
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// setup
// ─────────────────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);

  // ── GPIO ──────────────────────────────────────────────────────────────────
  pinMode(PIN_LED,  OUTPUT);
  digitalWrite(PIN_LED, LOW);
  pinMode(PIN_KEY,  INPUT_PULLUP);
  pinMode(PIN_INT,  INPUT);       // open-drain output on sensor side; no pull needed
                                  // (board pull-up on the sensor module handles it)
  pinMode(PIN_SHUT, OUTPUT);

  // ── VL53L1X startup sequence ──────────────────────────────────────────────
  // 1. Hold sensor in reset, init I²C on custom pins, then release reset.
  digitalWrite(PIN_SHUT, LOW);    // assert XSHUT → sensor off / reset
  Wire.begin(PIN_SDA, PIN_SCL);
  delay(100);
  digitalWrite(PIN_SHUT, HIGH);   // release XSHUT → sensor boots
  delay(100);                      // t_boot: ≥ 1.2 ms

  // 2. Initialise library & verify device
  sensor.setBus(&Wire);
  sensor.setTimeout(500);
  if (!sensor.init()) {
    Serial.println("VL53L1X init failed — check wiring!");
    while (true) { delay(100); }
  }

  // 3. Configure ranging
  // Long mode is kept so we still cover the full 4 m range, but the timing
  // budget is cut from 250 ms → 100 ms. This is the single biggest lever on
  // reaction time: every sample now takes ~120 ms instead of ~270 ms.
  // Tradeoff: at the far end of the range (~3-4 m) readings get noisier with
  // a shorter budget. If you see the distance jittering a lot near max range,
  // raise this back up (150 ms is a good middle ground) or switch to
  // VL53L1X::Medium if you don't actually need readings past ~3 m — Medium
  // mode tolerates even shorter budgets cleanly.
  uint32_t timingBudget = 100;
  sensor.setDistanceMode(VL53L1X::Long);   // up to ~4 m; use Short for < 1.3 m
  sensor.setMeasurementTimingBudget(timingBudget*1000L);
  sensor.startContinuous(timingBudget + 20);   // period slightly > budget (see note below)

#if DEBUG_SENSOR
  delay(1000);
  VL53L1X::DistanceMode dm = sensor.getDistanceMode();
  Serial.printf("Distance mode: %d  (1=Short, 2=Medium, 3=Long)\n", (int)dm);

  uint32_t tb = sensor.getMeasurementTimingBudget();
  Serial.printf("Timing budget: %lu us\n", tb);
#endif

  // 4. Enable data-ready interrupt on GPIO1 (active-low)
  sensor.setROISize(16, 16);               // full ROI
  // The Pololu library configures GPIO1 as interrupt-on-new-sample by default
  // after startContinuous(); no extra register write needed.

  Serial.println("VL53L1X ready.");

  // ── Bluetooth A2DP ────────────────────────────────────────────────────────
  a2dp_source.set_auto_reconnect(true);
  a2dp_source.start("B66", get_sound_data);

  a2dp_source.set_volume(currentVolume);
  Serial.printf("Volume: %u\n", currentVolume);

  phaseStartMs = millis();
}

// ─────────────────────────────────────────────────────────────────────────────
// loop
// ─────────────────────────────────────────────────────────────────────────────
void loop() {
  // ── Key → LED ─────────────────────────────────────────────────────────────
  updateKeyLed();

  // ── Volume control via Serial ('+' / '-') ───────────────────────────────────
  updateVolumeControl();

  // ── Read VL53L1X ──────────────────────────────────────────────────────────
  uint16_t distMm = readDistanceMm();

  // if (distMm > 0) {
  //   Serial.printf("Distance: %u mm\n", distMm);
  // }

  // ── Drive beep sequencer from measured distance ────────────────────────────
  updateBeepSequencer(distMm);

  // Short sleep — keeps the loop responsive without busy-spinning.
  // The beep sequencer is non-blocking so this does not affect timing accuracy.
  delay(10);
}