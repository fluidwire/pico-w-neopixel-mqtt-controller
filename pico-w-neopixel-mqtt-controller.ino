/*
 * Pico W NeoPixel MQTT Controller
 * -------------------------------
 * Drives a WS2812 / NeoPixel strip from a Raspberry Pi Pico W. Colour,
 * brightness and effect are set over MQTT, either as a plain "#RRGGBB"
 * string, "ON"/"OFF", or a small JSON object. Effects (solid, breathe,
 * chase) are non-blocking so mqtt.loop() keeps running, brightness is
 * capped for USB power, and the current state is published retained so
 * the strip restores itself after a reboot.
 *
 * Required libraries (install via Library Manager):
 *   - "Adafruit NeoPixel" by Adafruit
 *   - "PubSubClient" by Nick O'Leary
 *   (WiFi ships with the Arduino-Pico core by earlephilhower)
 *
 * Board: Raspberry Pi Pico W (Arduino-Pico core)
 *
 * Wiring:
 *   Strip DIN -> GP16 (through a 330 ohm resistor)
 *   Strip GND -> GND (common ground with the strip's power supply)
 *   Strip 5V  -> VBUS (USB 5V) for <= ~15 LEDs at low brightness,
 *                otherwise a separate 5V supply
 *
 * Setup:
 *   1. Copy config.h.example to config.h
 *   2. Edit config.h with your WiFi creds, MQTT broker and topics
 *   3. Flash. Open Serial Monitor at 115200.
 *
 * MQTT_CMD_TOPIC accepts:
 *   #FF8800                        -> solid colour
 *   ON / OFF                       -> power
 *   {"state":"ON","color":"#00FF40","brightness":80,"effect":"breathe"}
 *     (any subset of the keys; effect = solid | breathe | chase)
 * MQTT_STATE_TOPIC (retained):
 *   {"state":"ON","color":"#00FF40","brightness":80,"effect":"breathe"}
 *
 * (c) 2026 Fluidwire. Released under the MIT License.
 * https://github.com/fluidwire
 */

#include <WiFi.h>
#include <PubSubClient.h>
#include <Adafruit_NeoPixel.h>
#include "config.h"

#define LED_PIN            16     // GP16
#define RESTORE_WINDOW_MS  3000   // wait this long for the retained state after connecting

enum Effect { EFFECT_SOLID, EFFECT_BREATHE, EFFECT_CHASE };

Adafruit_NeoPixel strip(LED_COUNT, LED_PIN, NEO_GRB + NEO_KHZ800);
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

// Current light state
bool     powerOn    = true;
uint8_t  colR = 255, colG = 120, colB = 0;   // warm orange default
uint8_t  brightness = 60;                     // 0-255, clamped to MAX_BRIGHTNESS
Effect   effect     = EFFECT_SOLID;

bool     stateRestored    = false;   // retained state applied (or window expired)
uint32_t mqttConnectedAt  = 0;
bool     needRender       = true;
bool     needPublish      = false;

// ---------------------------------------------------------------- helpers

const char *effectName(Effect e) {
  switch (e) {
    case EFFECT_BREATHE: return "breathe";
    case EFFECT_CHASE:   return "chase";
    default:             return "solid";
  }
}

uint8_t clampBrightness(int b) {
  if (b < 0) b = 0;
  if (b > MAX_BRIGHTNESS) b = MAX_BRIGHTNESS;
  return (uint8_t)b;
}

int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// Parses "#RRGGBB" (or "RRGGBB"). Returns true on success.
bool parseHexColor(const char *s, uint8_t &r, uint8_t &g, uint8_t &b) {
  if (*s == '#') s++;
  uint8_t v[3];
  for (int i = 0; i < 3; i++) {
    int hi = hexNibble(s[i * 2]);
    int lo = hexNibble(s[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    v[i] = (uint8_t)((hi << 4) | lo);
  }
  r = v[0]; g = v[1]; b = v[2];
  return true;
}

// Minimal JSON helper: copies the value of "key" into out (string or number).
// Good enough for the flat objects this sketch accepts; not a full parser.
bool jsonGet(const char *json, const char *key, char *out, size_t outLen) {
  char pattern[24];
  snprintf(pattern, sizeof(pattern), "\"%s\"", key);
  const char *p = strstr(json, pattern);
  if (!p) return false;
  p += strlen(pattern);
  while (*p == ' ' || *p == '\t') p++;
  if (*p != ':') return false;
  p++;
  while (*p == ' ' || *p == '\t') p++;
  bool quoted = (*p == '"');
  if (quoted) p++;
  size_t n = 0;
  while (*p && n < outLen - 1) {
    if (quoted && *p == '"') break;
    if (!quoted && (*p == ',' || *p == '}' || *p == ' ')) break;
    out[n++] = *p++;
  }
  out[n] = '\0';
  return n > 0;
}

// ---------------------------------------------------------------- commands

void applyCommand(const char *msg) {
  uint8_t r, g, b;
  char val[16];

  if (msg[0] == '{') {
    if (jsonGet(msg, "state", val, sizeof(val))) {
      if (strcasecmp(val, "ON") == 0)  powerOn = true;
      if (strcasecmp(val, "OFF") == 0) powerOn = false;
    }
    if (jsonGet(msg, "color", val, sizeof(val)) && parseHexColor(val, r, g, b)) {
      colR = r; colG = g; colB = b;
    }
    if (jsonGet(msg, "brightness", val, sizeof(val))) {
      brightness = clampBrightness(atoi(val));
    }
    if (jsonGet(msg, "effect", val, sizeof(val))) {
      if (strcasecmp(val, "breathe") == 0)    effect = EFFECT_BREATHE;
      else if (strcasecmp(val, "chase") == 0) effect = EFFECT_CHASE;
      else                                    effect = EFFECT_SOLID;
    }
  } else if (strcasecmp(msg, "ON") == 0) {
    powerOn = true;
  } else if (strcasecmp(msg, "OFF") == 0) {
    powerOn = false;
  } else if (parseHexColor(msg, r, g, b)) {
    colR = r; colG = g; colB = b;
    effect = EFFECT_SOLID;
    powerOn = true;
  } else {
    Serial.println(F("  ignored: unrecognised payload"));
    return;
  }
  needRender = true;
}

void publishState() {
  char buf[128];
  snprintf(buf, sizeof(buf),
           "{\"state\":\"%s\",\"color\":\"#%02X%02X%02X\",\"brightness\":%u,\"effect\":\"%s\"}",
           powerOn ? "ON" : "OFF", colR, colG, colB, brightness, effectName(effect));
  if (mqtt.publish(MQTT_STATE_TOPIC, buf, true)) {   // retained
    Serial.print(F("MQTT pub "));
    Serial.print(MQTT_STATE_TOPIC);
    Serial.print(F(" -> "));
    Serial.println(buf);
  }
}

void onMqttMessage(char *topic, byte *payload, unsigned int length) {
  char msg[160];
  unsigned int n = length < sizeof(msg) - 1 ? length : sizeof(msg) - 1;
  memcpy(msg, payload, n);
  msg[n] = '\0';

  if (strcmp(topic, MQTT_STATE_TOPIC) == 0) {
    // Our own retained state, delivered once right after subscribing.
    if (!stateRestored) {
      Serial.print(F("Restoring retained state <- "));
      Serial.println(msg);
      applyCommand(msg);
      stateRestored = true;
      mqtt.unsubscribe(MQTT_STATE_TOPIC);
    }
    return;
  }

  Serial.print(F("MQTT cmd "));
  Serial.print(topic);
  Serial.print(F(" <- "));
  Serial.println(msg);
  applyCommand(msg);
  needPublish = true;
}

// ---------------------------------------------------------------- effects

void renderSolid(uint8_t level) {
  uint16_t r = (uint16_t)colR * level / 255;
  uint16_t g = (uint16_t)colG * level / 255;
  uint16_t b = (uint16_t)colB * level / 255;
  strip.fill(strip.Color(r, g, b));
  strip.show();
}

// Called every loop(); updates the strip at most every 20 ms, never blocks.
void updateEffect() {
  static uint32_t lastFrame = 0;
  static uint16_t chasePos = 0;
  uint32_t now = millis();

  if (!powerOn) {
    if (needRender) {
      strip.clear();
      strip.show();
      needRender = false;
    }
    return;
  }

  switch (effect) {
    case EFFECT_SOLID:
      if (needRender) {
        renderSolid(brightness);
        needRender = false;
      }
      break;

    case EFFECT_BREATHE:
      if (now - lastFrame >= 20) {
        lastFrame = now;
        // triangle wave over BREATHE_PERIOD_MS, 10%..100% of brightness
        uint32_t t = now % BREATHE_PERIOD_MS;
        uint32_t half = BREATHE_PERIOD_MS / 2;
        uint32_t ramp = t < half ? t : BREATHE_PERIOD_MS - t;
        uint8_t level = (uint8_t)(brightness / 10 + (uint32_t)brightness * 9 / 10 * ramp / half);
        renderSolid(level);
        needRender = false;
      }
      break;

    case EFFECT_CHASE:
      if (now - lastFrame >= CHASE_STEP_MS) {
        lastFrame = now;
        strip.clear();
        for (uint8_t k = 0; k < 3; k++) {        // 3-pixel tail, fading
          uint16_t idx = (chasePos + LED_COUNT - k) % LED_COUNT;
          uint8_t level = brightness >> k;
          strip.setPixelColor(idx, strip.Color((uint16_t)colR * level / 255,
                                               (uint16_t)colG * level / 255,
                                               (uint16_t)colB * level / 255));
        }
        strip.show();
        chasePos = (chasePos + 1) % LED_COUNT;
        needRender = false;
      }
      break;
  }
}

// ---------------------------------------------------------------- network

void ensureWiFi() {
  static uint32_t lastAttempt = 0;
  if (WiFi.status() == WL_CONNECTED) return;
  if (lastAttempt != 0 && millis() - lastAttempt < 10000) return;
  lastAttempt = millis();
  Serial.print(F("WiFi: connecting to "));
  Serial.print(WIFI_SSID);
  Serial.println(F(" ..."));
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);   // returns once connected or timed out
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print(F("WiFi: connected, IP "));
    Serial.println(WiFi.localIP());
  }
}

void ensureMqtt() {
  static uint32_t lastAttempt = 0;
  if (WiFi.status() != WL_CONNECTED || mqtt.connected()) return;
  if (lastAttempt != 0 && millis() - lastAttempt < 5000) return;
  lastAttempt = millis();

  Serial.print(F("MQTT: connecting to "));
  Serial.print(MQTT_HOST);
  Serial.print(':');
  Serial.print(MQTT_PORT);
  Serial.print(F(" ... "));
  bool ok = strlen(MQTT_USER) > 0
              ? mqtt.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASSWORD)
              : mqtt.connect(MQTT_CLIENT_ID);
  if (!ok) {
    Serial.print(F("FAIL rc="));
    Serial.println(mqtt.state());
    return;
  }
  Serial.println(F("OK"));
  mqtt.subscribe(MQTT_CMD_TOPIC);
  if (!stateRestored) {
    mqtt.subscribe(MQTT_STATE_TOPIC);   // fetch our retained state once
    mqttConnectedAt = millis();
  } else {
    publishState();                     // re-announce after a reconnect
  }
}

// ---------------------------------------------------------------- main

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println(F("Fluidwire Pico W NeoPixel MQTT controller"));

  brightness = clampBrightness(brightness);
  strip.begin();
  strip.clear();
  strip.show();

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqttMessage);
}

void loop() {
  ensureWiFi();
  ensureMqtt();
  mqtt.loop();

  // No retained state arrived in time (first boot / empty broker): use defaults.
  if (!stateRestored && mqttConnectedAt != 0 && millis() - mqttConnectedAt > RESTORE_WINDOW_MS) {
    Serial.println(F("No retained state on broker, using defaults"));
    stateRestored = true;
    mqtt.unsubscribe(MQTT_STATE_TOPIC);
    needPublish = true;
  }

  if (needPublish && stateRestored && mqtt.connected()) {
    publishState();
    needPublish = false;
  }

  updateEffect();
}
