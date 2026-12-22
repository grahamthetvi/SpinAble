// SpinAble Platform: smart-build firmware for the Seeed Studio XIAO RP2040.
// Untested on hardware. See README "Smart build behavior" and "Firmware".
//
// Board package: "Raspberry Pi Pico/RP2040" by Earle Philhower
// (Arduino IDE board: Seeed XIAO RP2040). The Seeed/mbed core also
// compiles this, but uses its default PWM frequency, which can whine.
//
// Behavior
//   Mode toggle OFF  -> momentary: the motor runs while the switch is held.
//   Mode toggle ON   -> timed: one press starts a run of RUN_TIME_MS.
//                       A press during a run stops it early.
//   Soft start       -> the motor ramps up over SOFT_START_MS.
//   Speed knob       -> sets PWM duty from MIN_DUTY_PCT to 100%.
//   Run-time limit   -> in momentary mode the motor stops after
//                       MAX_HOLD_MS of continuous running (a stuck switch,
//                       or a student resting on it). Release the switch to
//                       reset. This is a time limit only. There is no
//                       current sensing, so the firmware cannot tell when
//                       the motor is stalled.

#include <Arduino.h>

// ----------------------------- Pins (README "Smart build") ------------
const uint8_t PIN_SWITCH = D1;  // student switch tip, sleeve to GND
const uint8_t PIN_MODE   = D2;  // mode toggle to GND, ON (LOW) = timed
const uint8_t PIN_SPEED  = A0;  // speed pot wiper
const uint8_t PIN_AIN1   = D3;  // DRV8833 AIN1 (PWM)
const uint8_t PIN_AIN2   = D4;  // DRV8833 AIN2
const uint8_t PIN_BIN1   = D5;  // optional coin motor, held off here
const uint8_t PIN_BIN2   = D6;

// ----------------------------- Settings -------------------------------
const uint32_t RUN_TIME_MS    = 5000;   // timed-mode run length
const uint32_t SOFT_START_MS  = 300;    // ramp from stop to set speed
const uint32_t MAX_HOLD_MS    = 60000;  // momentary-mode run-time limit
const uint32_t DEBOUNCE_MS    = 25;
const uint8_t  MIN_DUTY_PCT   = 30;     // knob fully down
const uint32_t PWM_FREQ_HZ    = 20000;  // above hearing
#if defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)
const uint16_t PWM_RANGE      = 1000;   // duty steps (set in setup)
#else
const uint16_t PWM_RANGE      = 255;    // analogWrite default on other cores
#endif

// ----------------------------- Debounced input ------------------------
struct Input {
  uint8_t pin;
  bool stable = false;      // true = active (pin LOW)
  bool lastRaw = false;
  uint32_t changedAt = 0;
  bool pressedEdge = false; // went active this loop
  bool releasedEdge = false;

  void begin(uint8_t p) {
    pin = p;
    pinMode(pin, INPUT_PULLUP);
    stable = lastRaw = (digitalRead(pin) == LOW);
  }
  void update(uint32_t now) {
    pressedEdge = releasedEdge = false;
    bool raw = (digitalRead(pin) == LOW);
    if (raw != lastRaw) {
      lastRaw = raw;
      changedAt = now;
    } else if (raw != stable && now - changedAt >= DEBOUNCE_MS) {
      stable = raw;
      if (stable) pressedEdge = true;
      else releasedEdge = true;
    }
  }
};

Input sw;
Input modeSw;

// ----------------------------- Motor ----------------------------------
enum class Run { STOPPED, MOMENTARY, TIMED, LOCKED_OUT };
Run run = Run::STOPPED;
uint32_t runStart = 0;
uint16_t currentDuty = 0;

void motorWrite(uint16_t duty) {
  currentDuty = duty;
  if (duty == 0) {
    analogWrite(PIN_AIN1, 0);
    digitalWrite(PIN_AIN2, LOW);  // both low = coast
    return;
  }
  // Forward, fast decay: AIN1 = PWM, AIN2 = LOW. The launcher top only
  // works in this direction; set Launcher direction in the .scad to match.
  digitalWrite(PIN_AIN2, LOW);
  analogWrite(PIN_AIN1, duty);
}

uint16_t knobDuty() {
  // Average a few readings so the knob doesn't jitter the speed.
  uint32_t sum = 0;
  for (uint8_t i = 0; i < 4; i++) sum += analogRead(PIN_SPEED);
  uint32_t raw = sum / 4;  // 0..1023 (10-bit default)
  uint32_t minDuty = (uint32_t)PWM_RANGE * MIN_DUTY_PCT / 100;
  return (uint16_t)(minDuty + (PWM_RANGE - minDuty) * raw / 1023);
}

void startRun(Run kind, uint32_t now) {
  run = kind;
  runStart = now;
  Serial.println(kind == Run::TIMED ? "[run] timed start" : "[run] start");
}

void stopRun(const char *why) {
  run = Run::STOPPED;
  motorWrite(0);
  Serial.print("[run] stop: ");
  Serial.println(why);
}

// ----------------------------- Setup / loop ---------------------------
void setup() {
  pinMode(PIN_AIN1, OUTPUT);
  pinMode(PIN_AIN2, OUTPUT);
  pinMode(PIN_BIN1, OUTPUT);
  pinMode(PIN_BIN2, OUTPUT);
  digitalWrite(PIN_BIN1, LOW);
  digitalWrite(PIN_BIN2, LOW);

#if defined(ARDUINO_ARCH_RP2040) && !defined(ARDUINO_ARCH_MBED)
  analogWriteFreq(PWM_FREQ_HZ);
  analogWriteRange(PWM_RANGE);
#endif
  motorWrite(0);

  Serial.begin(115200);
  sw.begin(PIN_SWITCH);
  modeSw.begin(PIN_MODE);

  // A switch held at power-up (or a stuck switch) must not start the motor.
  if (sw.stable) run = Run::LOCKED_OUT;
  Serial.println("SpinAble smart build (untested starter firmware)");
}

void loop() {
  uint32_t now = millis();
  sw.update(now);
  modeSw.update(now);
  bool timedMode = modeSw.stable;

  // Flipping the mode toggle always stops the motor.
  if ((modeSw.pressedEdge || modeSw.releasedEdge) && run != Run::STOPPED) {
    stopRun("mode changed");
    if (sw.stable) run = Run::LOCKED_OUT;
  }

  switch (run) {
    case Run::STOPPED:
      if (sw.pressedEdge) startRun(timedMode ? Run::TIMED : Run::MOMENTARY, now);
      break;

    case Run::MOMENTARY:
      if (!sw.stable) {
        stopRun("released");
      } else if (now - runStart >= MAX_HOLD_MS) {
        stopRun("run-time limit, release the switch to reset");
        run = Run::LOCKED_OUT;
      }
      break;

    case Run::TIMED:
      if (sw.pressedEdge) stopRun("pressed again");
      else if (now - runStart >= RUN_TIME_MS) stopRun("time up");
      break;

    case Run::LOCKED_OUT:
      // Wait for a clean release before the switch works again.
      if (!sw.stable) run = Run::STOPPED;
      break;
  }

  if (run == Run::MOMENTARY || run == Run::TIMED) {
    uint16_t target = knobDuty();
    uint32_t elapsed = now - runStart;
    uint16_t duty = elapsed >= SOFT_START_MS
                        ? target
                        : (uint16_t)((uint32_t)target * elapsed / SOFT_START_MS);
    if (duty != currentDuty) motorWrite(duty);
  } else if (currentDuty != 0) {
    motorWrite(0);
  }
}
