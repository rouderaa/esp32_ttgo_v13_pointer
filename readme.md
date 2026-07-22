# Pointer — Distance-Sensing Bluetooth Beeper

An ESP32 project that measures distance with a VL53L1X time-of-flight sensor
and streams a proximity beep tone over Bluetooth A2DP to
headphones. The closer an object is, the faster the beeps —
similar to a parking-sensor or "hot/cold" locator tone. A physical key input
toggles an onboard LED, and playback volume can be adjusted live over the
serial console.
The sensor does not allow reliable operation in the outside world.

<img src="assets/pointer.JPG" alt="pointer project overview" style="width: 400px; max-width: 100%;">

## Features

- **Distance-based beep rate** — inter-beep delay scales from 80 ms (very
  close, 10 cm) to 800 ms (far, 4 m) using the VL53L1X's long-distance mode.
- **Non-blocking beep sequencer** — the ON/OFF timing is recomputed every
  loop iteration, so a sudden change in distance is reflected within
  ~10 ms instead of waiting for a stale beep cycle to finish.
- **Bluetooth A2DP audio source** — the ESP32 advertises itself as the
  Bluetooth device `B66` and streams a synthesized tone (fundamental +
  harmonics) to any paired A2DP sink.
- **Serial volume control** — send `+` or `-` over the serial console to
  step the A2DP output volume up or down; the current volume is printed on
  every change.
- **Key/LED indicator** — a digital input pin drives an onboard LED,
  useful as a simple status or mute indicator.
- **Debug sensor output** — optional verbose serial logging of each
  ranging sample (range, status, signal/ambient rates) for tuning.

## Hardware

| Component            | Notes                                             |
|-----------------------|----------------------------------------------------|
| ESP32 dev board       | Any board with Bluetooth Classic (A2DP) support   |
| VL53L1X ToF sensor     | Connected over I²C, plus interrupt and shutdown pins |
| Push button / key      | Any momentary switch or digital signal            |
| LED                    | Onboard or external, driven from `PIN_LED`         |

### Pin mapping

| Signal              | ESP32 Pin |
|---------------------|-----------|
| LED                 | GPIO 22   |
| Key / button input  | GPIO 23   |
| I²C SDA             | GPIO 21   |
| I²C SCL             | GPIO 18   |
| VL53L1X `GPIO1` (interrupt, active-low) | GPIO 17 |
| VL53L1X `XSHUT` (shutdown, active-low)  | GPIO 25 |

Adjust the `#define`s at the top of `main.cpp` if your wiring differs.

## Dependencies

- [Arduino core for ESP32](https://github.com/espressif/arduino-esp32)
- [`VL53L1X` library](https://github.com/pololu/vl53l1x-arduino) (Pololu)
- [`ESP32-A2DP`](https://github.com/pschatzmann/ESP32-A2DP) for
  `BluetoothA2DPSource`

Install these via the Arduino Library Manager or PlatformIO, matching the
include names used in `main.cpp` (`VL53L1X.h`, `BluetoothA2DPSource.h`).

## Building & Flashing

### Arduino IDE

1. Install the ESP32 board package and the two libraries above.
2. Open `main.cpp` as a sketch (rename to a `.ino` folder if needed, or
   place it inside a project folder Arduino IDE recognizes).
3. Select your ESP32 board and port, then upload.

### PlatformIO

1. Create a PlatformIO project with an `esp32` board environment.
2. Drop `main.cpp` into `src/`.
3. Add to `platformio.ini`:
   ```ini
   lib_deps =
       pololu/VL53L1X
       pschatzmann/ESP32-A2DP
   ```
4. Build and upload with `pio run -t upload`.

## Usage

1. Power on the board. It initializes the VL53L1X sensor, prints its
   configuration (distance mode, timing budget) if `DEBUG_SENSOR` is
   enabled, then starts advertising as a Bluetooth A2DP source named `B66`.
2. Pair a Bluetooth speaker, headphones, or phone with `B66`.
3. Move an object in front of the sensor — beep rate increases as it gets
   closer, and stops entirely once the object is out of the sensor's
   valid range (or no object is detected).
4. Open the serial monitor at **115200 baud** to:
   - View live ranging debug output (if enabled).
   - Send `+` to increase volume, `-` to decrease it, in steps of 5
     (range 0–127). The new volume is printed after each change.
5. Press the key connected to `PIN_KEY` to light the LED on `PIN_LED`.

## Configuration

Key tunables live near the top of `main.cpp`:

| Constant              | Purpose                                          | Default |
|------------------------|---------------------------------------------------|---------|
| `DIST_MIN_MM` / `DIST_MAX_MM` | Distance range mapped to beep rate          | 100 / 4000 mm |
| `BEEP_DELAY_MIN_MS` / `BEEP_DELAY_MAX_MS` | Fastest/slowest inter-beep delay | 80 / 800 ms |
| `BEEP_ON_MS`            | Fixed duration of each beep                       | 60 ms |
| `VOLUME_MIN` / `VOLUME_MAX` | Volume clamp range                          | 0 / 127 |
| `VOLUME_STEP`           | Volume change per `+`/`-` press                   | 5 |
| `DEBUG_SENSOR`          | Toggle verbose per-sample serial logging (set to `0` once tuned to avoid extra loop jitter) | `1` |

The sensor's distance mode (`Long`) and timing budget (100 ms) are set in
`setup()`; see the inline comments there if you need more range at the
cost of reaction time, or vice versa.

