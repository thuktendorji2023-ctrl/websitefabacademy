/*
  DeskCharo - desk posture + water tracker (Wokwi simulation)
  Thukten Dorji, FabAcademy registration

  Posture:  HC-SR04 distance sensor (stands in for the VL53L0X)
            closer than 35 cm for 3 s = slouching
  Water:    5 kg load cell + HX711 under the bottle coaster
            1 g of water = 1 mL
  Output:   0.96" OLED, 12 LED NeoPixel ring, buzzer,
            red LED (stands in for the vibration motor)
  Input:    one button (stands in for the copper touch pad)
            short tap = snooze the reminder
            hold 1 s  = tare (save the empty bottle as 0 mL)
*/

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_NeoPixel.h>
#include "HX711.h"

// ---------- pins ----------
#define TRIG_PIN   5
#define ECHO_PIN   18
#define HX_DT      16
#define HX_SCK     4
#define RING_PIN   15
#define BUZZER_PIN 25
#define VIBE_PIN   26
#define PAD_PIN    27

// ---------- settings ----------
#define RING_LEDS        12
#define SLOUCH_CM        35      // closer than this = leaning in
#define SLOUCH_HOLD_MS   3000    // has to stay close this long
#define DAILY_GOAL_ML    2000
#define REMIND_MS        45000UL // 45 s for the demo (would be 30 min on the real one)
#define SNOOZE_MS        20000UL // 20 s for the demo (would be 10 min)
#define STEADY_MS        1500    // weight must not move for this long
#define STEADY_BAND_G    3       // "not moving" = within 3 g
#define LIFTED_G         20      // under this, the bottle is off the coaster
#define MIN_SIP_ML       5       // ignore tiny changes
#define HOLD_MS          1000    // hold the pad this long to tare

// Wokwi 5 kg load cell gives 0-2100 raw for 0-5000 g, so 0.42 raw per gram
#define SCALE_PER_GRAM   0.42f

Adafruit_SSD1306 oled(128, 64, &Wire, -1);
Adafruit_NeoPixel ring(RING_LEDS, RING_PIN, NEO_GRB + NEO_KHZ800);
HX711 scale;

// ---------- state ----------
float bottleTare = 0;      // empty bottle weight in g
bool  tared = false;
float steadyWater = -1;    // last steady water amount in mL
float drankToday = 0;      // total drunk in mL
long  candidate = -1;      // weight that is waiting to become steady
unsigned long candidateSince = 0;
bool  lifted = false;

unsigned long closeSince = 0;
bool  slouching = false;
float distanceCm = 400;

unsigned long lastDrink = 0;
unsigned long snoozeUntil = 0;
bool  reminding = false;
unsigned long lastBeep = 0;

unsigned long padDownAt = 0;
bool  padWasDown = false;
bool  holdDone = false;
String note = "";
unsigned long noteUntil = 0;

void showNote(const String &s) { note = s; noteUntil = millis() + 2500; }

// ---------- sensors ----------
float readDistance() {
  digitalWrite(TRIG_PIN, LOW);  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH); delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  unsigned long us = pulseIn(ECHO_PIN, HIGH, 30000);
  if (us == 0) return 400;          // nothing in front
  return us * 0.0343f / 2.0f;
}

float readGrams() {
  if (!scale.is_ready()) return -1;
  return scale.get_units(1);        // offset 0, scale 0.42 -> grams
}

// ---------- posture ----------
void updatePosture(unsigned long now) {
  distanceCm = readDistance();
  if (distanceCm < SLOUCH_CM) {
    if (closeSince == 0) closeSince = now;
    if (!slouching && now - closeSince >= SLOUCH_HOLD_MS) {
      slouching = true;
      Serial.println("Slouch detected");
    }
  } else {
    closeSince = 0;
    if (slouching) Serial.println("Sitting up again");
    slouching = false;
  }
}

// ---------- water ----------
void updateWater(unsigned long now, float grams) {
  if (grams < 0) return;
  if (grams < LIFTED_G) { lifted = true; candidate = -1; return; }
  lifted = false;
  if (!tared) return;

  long g = lround(grams);
  if (candidate < 0 || labs(g - candidate) > STEADY_BAND_G) {
    candidate = g;               // still moving, start timing again
    candidateSince = now;
    return;
  }
  if (now - candidateSince < STEADY_MS) return;

  float water = candidate - bottleTare;
  if (water < 0) water = 0;
  if (steadyWater < 0) { steadyWater = water; return; }

  float change = steadyWater - water;
  if (change >= MIN_SIP_ML) {
    drankToday += change;
    lastDrink = now;
    snoozeUntil = 0;
    Serial.printf("Sip: %.0f mL (total %.0f mL)\n", change, drankToday);
    showNote("Sip +" + String((int)change) + " mL");
  } else if (-change >= MIN_SIP_ML) {
    Serial.printf("Refilled: +%.0f mL\n", -change);
    showNote("Refilled");
  }
  steadyWater = water;
}

// ---------- touch pad ----------
void updatePad(unsigned long now, float grams) {
  bool down = digitalRead(PAD_PIN) == LOW;
  if (down && !padWasDown) { padDownAt = now; holdDone = false; }
  if (down && !holdDone && now - padDownAt >= HOLD_MS) {
    holdDone = true;
    if (grams >= LIFTED_G) {
      bottleTare = grams; tared = true;
      steadyWater = 0; candidate = -1;
      lastDrink = now; snoozeUntil = 0;
      Serial.printf("Tared: bottle = %.0f g\n", grams);
      showNote("Bottle saved = 0 mL");
    } else {
      showNote("Put the bottle on");
    }
  }
  if (!down && padWasDown && !holdDone) {      // short tap
    if (reminding) {
      snoozeUntil = now + SNOOZE_MS;
      Serial.println("Reminder snoozed");
      showNote("Snoozed");
    }
  }
  padWasDown = down;
}

// ---------- reminder ----------
void updateReminder(unsigned long now) {
  bool due = tared && now - lastDrink >= REMIND_MS && now >= snoozeUntil;
  if (due && !reminding) Serial.println("Time to drink some water");
  reminding = due;
  if (reminding && now - lastBeep > 5000) {   // short beep every 5 s
    tone(BUZZER_PIN, 2000, 120);
    lastBeep = now;
  }
}

// ---------- outputs ----------
void updateRing(unsigned long now) {
  uint32_t c;
  if (slouching)      c = ring.Color(255, 60, 0);    // red-orange
  else if (reminding) c = ring.Color(255, 150, 0);   // amber
  else                c = 0;
  if (c) {
    bool on = (now / 400) % 2 == 0;                  // slow blink
    for (int i = 0; i < RING_LEDS; i++) ring.setPixelColor(i, on ? c : ring.Color(40, 10, 0));
  } else {
    // calm: progress towards the daily goal, green for done, blue for left
    int done = constrain((int)(drankToday * RING_LEDS / DAILY_GOAL_ML), 0, RING_LEDS);
    for (int i = 0; i < RING_LEDS; i++)
      ring.setPixelColor(i, i < done ? ring.Color(0, 200, 70) : ring.Color(0, 70, 200));
  }
  ring.show();
  digitalWrite(VIBE_PIN, slouching && (now / 250) % 2 == 0 ? HIGH : LOW);
}

void updateScreen(unsigned long now, float grams) {
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 0);  oled.print("DeskCharo");
  oled.setCursor(84, 0); oled.printf("%3dcm", (int)distanceCm);
  oled.drawFastHLine(0, 10, 128, SSD1306_WHITE);

  oled.setCursor(0, 14);
  oled.print("Posture: "); oled.print(slouching ? "SIT UP!" : "good");

  oled.setCursor(0, 26);
  if (!tared)      oled.print("Hold pad to tare");
  else if (lifted) oled.print("Bottle: lifted");
  else             oled.printf("Bottle: %d mL", (int)max(0.0f, grams - bottleTare));

  oled.setCursor(0, 38);
  oled.printf("Drank: %d/%d mL", (int)drankToday, DAILY_GOAL_ML);

  oled.setCursor(0, 52);
  if (now < noteUntil)  oled.print(note);
  else if (reminding)   oled.print(">> Drink water <<");
  else if (tared) {
    unsigned long next = max(lastDrink + REMIND_MS, snoozeUntil);
    unsigned long left = next > now ? (next - now) / 1000 : 0;
    oled.printf("Next drink %lu:%02lu", left / 60, left % 60);
  }
  oled.display();
}

void setup() {
  Serial.begin(115200);
  pinMode(TRIG_PIN, OUTPUT);
  pinMode(ECHO_PIN, INPUT);
  pinMode(VIBE_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(PAD_PIN, INPUT_PULLUP);

  if (!oled.begin(SSD1306_SWITCHCAPVCC, 0x3C)) Serial.println("OLED not found");
  ring.begin(); ring.setBrightness(150); ring.show();
  scale.begin(HX_DT, HX_SCK);
  scale.set_scale(SCALE_PER_GRAM);
  scale.set_offset(0);

  oled.clearDisplay(); oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(2); oled.setCursor(10, 20); oled.print("DeskCharo");
  oled.display();
  Serial.println("DeskCharo started. Put the empty bottle on and hold the pad for 1 s.");
  delay(1200);
}

void loop() {
  unsigned long now = millis();
  float grams = readGrams();
  updatePad(now, grams);
  updatePosture(now);
  updateWater(now, grams);
  updateReminder(now);
  updateRing(now);
  updateScreen(now, grams);
  delay(100);
}
