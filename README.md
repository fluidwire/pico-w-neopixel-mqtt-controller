# PICO-W-NEOPIXEL-MQTT-CONTROLLER — drive a WS2812 LED strip from a Raspberry Pi Pico W with colour and effect commands over MQTT

IoT example by [Fluidwire](https://fluidwire.com/).

A Raspberry Pi Pico W listens on an MQTT topic and drives a WS2812 / NeoPixel strip or ring. Send a plain `#RRGGBB` colour, `ON`/`OFF`, or a small JSON object to change colour, brightness and effect from any MQTT client — a phone app, Node-RED, Home Assistant or a `mosquitto_pub` one-liner. Effects run without `delay()`, so the Pico stays responsive to new commands, and the current state is published **retained** so the strip comes back in the same colour after a power cut or reboot. Handy for status lights, room/booth lighting, thesis-defence demo boards and visual alarm indicators.

## What it does

- Accepts `#RRGGBB` (solid colour), `ON` / `OFF`, or JSON like `{"state":"ON","color":"#00FF40","brightness":80,"effect":"breathe"}` on `MQTT_CMD_TOPIC` — any subset of the JSON keys works
- Three effects: `solid`, `breathe` (smooth fade between 10% and 100%) and `chase` (a 3-pixel comet running along the strip)
- Non-blocking effects: frames are timed with `millis()`, so `mqtt.loop()` runs every pass and commands apply instantly
- Caps brightness at `MAX_BRIGHTNESS` (default 80/255) so a strip powered from USB doesn't brown out the Pico
- Publishes the full state as retained JSON on `MQTT_STATE_TOPIC`; at boot it reads that retained message back and restores colour, brightness, effect and power
- Non-blocking WiFi and MQTT reconnects — the effect keeps running while the network is down
- Uses only the Arduino-Pico core plus two Library Manager libraries — no JSON library needed for the flat command format

## Required hardware

- 1x Raspberry Pi Pico W
- 1x WS2812 / WS2812B / NeoPixel strip or ring (8–60 LEDs)
- 1x 330 Ω resistor (in series with the data line)
- 1x 1000 µF capacitor across the strip's 5V/GND (recommended for strips)
- A separate 5V supply for more than ~15 LEDs (each LED can draw up to 60 mA at full white)
- Jumper wires, breadboard
- A 2.4 GHz WiFi network

## Required libraries

Install via **Arduino Library Manager**:

- `Adafruit NeoPixel` by Adafruit
- `PubSubClient` by Nick O'Leary

`WiFi` ships with the **Arduino-Pico core** — install the core via **Boards Manager**: add `https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json` to **Additional Boards Manager URLs**, then search for **Raspberry Pi Pico/RP2040** by Earle F. Philhower, III.

## Wiring

| Strip pin | Pico W pin                                   |
|-----------|----------------------------------------------|
| DIN       | GP16 (pin 21) through a 330 Ω resistor       |
| GND       | GND (pin 23) — shared with the strip supply  |
| 5V / VCC  | VBUS (pin 40) for small strips, else external 5V |

The Pico's 3.3V data signal drives most WS2812B strips fine over short wires. If the first LED flickers or shows random colours, shorten the data wire or add a 74AHCT125 level shifter. With an external 5V supply, always connect its GND to the Pico's GND, and don't power the strip from the Pico's 3V3 pin.

## Setup

1. Copy `config.h.example` to `config.h` in the same folder.
2. Edit `config.h`: WiFi SSID/password, MQTT broker, a unique `MQTT_CLIENT_ID`, the command/state topics, and `LED_COUNT` for your strip.
3. Keep `MAX_BRIGHTNESS` at 80 or lower while powering the strip from USB; raise it only with a proper 5V supply.
4. In the Arduino IDE select **Tools → Board → Raspberry Pi Pico W**.
5. Hold **BOOTSEL** while plugging in the Pico W the first time (it shows up as an `RPI-RP2` drive), then click **Upload**.

Control it from your PC (with the Mosquitto clients installed):

```
mosquitto_pub -h broker.hivemq.com -t fluidwire/demo/neopixel/set -m "#FF0040"
mosquitto_pub -h broker.hivemq.com -t fluidwire/demo/neopixel/set -m '{"effect":"breathe","brightness":60}'
mosquitto_pub -h broker.hivemq.com -t fluidwire/demo/neopixel/set -m OFF
mosquitto_sub -h broker.hivemq.com -t fluidwire/demo/neopixel/state -v
```

## Expected output

On the serial monitor (**Tools → Serial Monitor**, baud **115200**):

```
Fluidwire Pico W NeoPixel MQTT controller
WiFi: connecting to my-wifi ...
WiFi: connected, IP 192.168.1.57
MQTT: connecting to broker.hivemq.com:1883 ... OK
No retained state on broker, using defaults
MQTT pub fluidwire/demo/neopixel/state -> {"state":"ON","color":"#FF7800","brightness":60,"effect":"solid"}
MQTT cmd fluidwire/demo/neopixel/set <- #FF0040
MQTT pub fluidwire/demo/neopixel/state -> {"state":"ON","color":"#FF0040","brightness":60,"effect":"solid"}
MQTT cmd fluidwire/demo/neopixel/set <- {"effect":"breathe","brightness":60}
MQTT pub fluidwire/demo/neopixel/state -> {"state":"ON","color":"#FF0040","brightness":60,"effect":"breathe"}
```

After a reboot:

```
MQTT: connecting to broker.hivemq.com:1883 ... OK
Restoring retained state <- {"state":"ON","color":"#FF0040","brightness":60,"effect":"breathe"}
```

## Troubleshooting

- **Strip stays dark** — check the data wire goes to the strip's **DIN** end (the arrows point away from it), that GND is shared, and that `LED_COUNT` isn't 0. Send `ON` in case the restored state was `OFF`.
- **First LED is the wrong colour or flickers** — the 3.3V data level is marginal for your strip. Add the 330 Ω resistor, shorten the wire, or use a 74AHCT125 level shifter.
- **Pico resets when the strip goes bright** — the USB port can't supply the current. Lower `MAX_BRIGHTNESS` or move the strip to a separate 5V supply (shared GND).
- **Colours are swapped (red shows green)** — some strips are RGB order. Change `NEO_GRB` to `NEO_RGB` in the sketch.
- **`brightness` above 80 is ignored** — that's the `MAX_BRIGHTNESS` cap in `config.h`. Raise it only with a power supply that can handle it.
- **`MQTT: ... FAIL rc=-2`** — the broker is unreachable. Public brokers occasionally go down; try `test.mosquitto.org` or your own broker. The current effect keeps running offline.
- **Strip doesn't restore after reboot** — the broker must keep retained messages (public brokers may drop them after a while). Check with `mosquitto_sub -t <state topic> -v`, which should print the last state immediately.
- **Stuck on `WiFi: connecting ...`** — the Pico W only supports 2.4 GHz networks. Check the SSID/password in `config.h`.

## Security note

`config.h` holds your WiFi password and broker credentials — it's listed in `.gitignore`, so never commit it. Public brokers like `broker.hivemq.com` are readable *and writable* by anyone who knows the topic name: anybody could change your lights. For anything beyond a bench demo, use a private broker with a username/password (and ideally TLS) and pick non-guessable topic names.

## License

MIT — see [LICENSE](LICENSE).

## Got stuck?

Drop by [fluidwire.com](https://fluidwire.com/) — we ship IoT building blocks and are happy to help.
