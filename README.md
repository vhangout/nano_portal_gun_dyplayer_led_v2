# Portal Gun Firmware (Arduino + DY-SV17F + WS2812)

Firmware for an electronic module of a toy **Portal Gun** (from the *Portal* game series). It drives an addressable RGB LED strip and a **DY-SV17F** (DYPlayer) sound module, and reads four buttons: blue shot, orange shot, random speech and music.

> Fan project, not affiliated with or endorsed by Valve.

## Features

- **Blue and orange portal shots**: sound plays on button release, with a matching LED flash. The LED ring stays in the colour of the last shot while idle.
- **Two songs with light show**: English and Russian versions alternate on every press. The song plays while the button is held, the LEDs run a rainbow animation.
- **Random speech**: plays the remaining tracks from the player in shuffled order. Every track is played once before the list is reshuffled.
- **Power-up sound** and a red boot indication.
- **Idle animation**: the centre LEDs slowly "breathe" in green (gamma-corrected).
- **Non-blocking design**: LED animation, button debounce and player polling run in one loop without long delays.
- **Works without the player**: if the DY-SV17F is missing or silent, the firmware times out and keeps running (without speech) instead of hanging.
- **Number of speech tracks is detected automatically**: just put more files on the player.

## Hardware

| Part | Notes |
|---|---|
| Arduino Nano (ATmega328P) or Arduino Micro (ATmega32U4) | Both are supported |
| DY-SV17F sound module + speaker | Controlled over UART at 9600 baud |
| WS2812 / NeoPixel LED strip, **14 LEDs** | GRB colour order |
| 4 momentary push buttons | Wired to GND, internal pull-ups are used |
| 1 kΩ resistor | In series with Arduino TX → DY RX |

### LED layout

```
LED 0, 1, 2     centre (muzzle)
LED 3 ... 13    ring (11 LEDs, LED 8 is the middle of the ring)
```

The number of LEDs is set by `LED_NUM`. The animation code assumes the layout above.

### Wiring

| Function | Arduino pin |
|---|---|
| LED strip data | `3` |
| Blue shot button | `6` |
| Orange shot button | `7` |
| Speech button | `8` |
| Song button | `9` |
| DY-SV17F RX (Arduino TX) | `4` (through 1 kΩ) |
| DY-SV17F TX (Arduino RX) | `10` |

Buttons connect the pin to **GND** (`INPUT_PULLUP`), no external resistors needed.

![Wiring diagram](docs/wiring.svg)

Notes:

- The firmware uses `SoftwareSerial` for the player. On **Arduino Micro** the RX pin must support pin change interrupts: `8, 9, 10, 11, 14, 15, 16`. That is why RX is on pin `10`. On Nano any pin works.
- Connect the grounds of the Arduino, the LED strip and the DY-SV17F together.
- 14 WS2812 LEDs can draw up to about 0.8 A at full white. The animations mostly use single colours, but use a power source that can handle the peaks.
- The DY-SV17F must be set to UART control mode, see the wiring diagram above.

## Sound files

Copy the audio files to the player's storage (USB/flash) so that the tracks have the following numbers:

| Track | Purpose |
|---|---|
| 1 | Power-up sound |
| 2 | Blue portal shot |
| 3 | Orange portal shot |
| 4 | Song (English) |
| 5 | Song (Russian) |
| 6 … N | Speech lines (any number, up to 200) |

The firmware asks the player for the total number of tracks at startup and treats everything from track 6 to the last one as speech.

> Track numbers come from the order in which files are stored on the module, not from their names. On many DY modules this is the order the files were copied. If the tracks play in the wrong order, format the storage and copy the files one by one in the right order.

## Controls and behaviour

| Button | Action | Sound | LEDs |
|---|---|---|---|
| **Blue** | Fire on **release** | Track 2 | Centre flashes blue for about 1 s, then the ring lights up blue |
| **Orange** | Fire on **release** | Track 3 | Same, in orange |
| **Speech** | Play on **release** | Next random speech track | Rainbow pairs of LEDs move from the ring centre outwards |
| **Song** | Plays **while held** | Track 4 or 5, alternating on each press | Rainbow runs over the whole strip |

Details:

- At power-up the strip is solid red and the power-up sound plays, then the device enters idle.
- In idle the centre LEDs pulse green. The ring keeps the colour of the last shot (blue or orange). After a song or speech the ring is off.
- While a sound is playing, the other buttons are ignored.
- When a sound finishes the device returns to idle. A button that is still held must be released and pressed again before it can trigger anything.
- Releasing the song button stops the music immediately. If the song ends while the button is still held, the device goes back to idle.
- If several buttons are pressed at the same moment, the priority is Song, Blue, Orange, Speech.
- If the player reports no speech tracks, the Speech button does nothing.

### State machine

```
OFF ──(power-up sound ends)──▶ IDLE
IDLE ──Blue────▶ BLUE_FIRING ───┐
IDLE ──Orange──▶ ORANGE_FIRING ─┤
IDLE ──Speech──▶ SPEECH_PLAYING ├──(sound ends)──▶ IDLE
IDLE ──Song────▶ SONG_PLAYING ──┘   (or button released)
```

## Build and upload

1. Install the [Arduino IDE](https://www.arduino.cc/en/software) (or `arduino-cli`).
2. Install the **FastLED** library (Library Manager). `SoftwareSerial` is bundled with the Arduino core.
3. Open the `.ino` file (the sketch folder name must match the file name).
4. Select the board (**Arduino Nano** or **Arduino Micro**) and the port.
5. Upload.

## Configuration

Main settings are `#define`s at the top of the sketch.

| Define | Default | Meaning |
|---|---|---|
| `DY_TX`, `DY_RX` | `4`, `10` | SoftwareSerial pins for the player |
| `LED_PIN` | `3` | LED strip data pin |
| `BLUEBTN`, `ORANGEBTN`, `SPEECHBTN`, `SONGBTN` | `6`, `7`, `8`, `9` | Button pins |
| `LED_NUM` | `14` | Number of LEDs |
| `DY_VOLUME` | `30` | Player volume, 0–30 |
| `LED_IDLE_MIN`, `LED_IDLE_MAX` | `10`, `150` | Idle "breathing" brightness range |
| `LED_SHOT_SWITCH` | `66` | Frames the centre stays lit during a shot (about 1 s) |
| `DY_STATE_POLL_INTERVAL` | `100` ms | How often the player state is polled |
| `DY_START_TIMEOUT` | `2000` ms | If the player has not started playing, the sound is treated as finished |
| `DY_MAX_POLL_FAILS` | `10` | Consecutive polls without a reply before the player is considered gone |
| `DY_SPEECH_MAX` | `200` | Maximum number of speech tracks (RAM limit) |
| `SND_*` | see above | Track numbers |

LED animation runs at a frame period of 15 ms (`ledFrameDelay`). Button debounce time is 50 ms (`debounceDelay`).

## Debugging

Uncomment `#define DEBUG` at the top of the sketch and open the Serial Monitor at **9600 baud**. The firmware prints state changes, played tracks, the detected track count, shuffle results and player errors.

On Arduino Micro `Serial` is the USB port. In debug mode the sketch waits up to 3 seconds for the monitor to connect, so you can see the startup messages.

## How the player is controlled

The DY-SV17F is controlled with its UART protocol: `AA <cmd> <len> <data…> <crc>`. The firmware uses these commands:

| Command | Code |
|---|---|
| Query playback state | `0x01` |
| Stop | `0x04` |
| Play track by number | `0x07` |
| Query total track count | `0x0C` |
| Set volume | `0x13` |

Replies are parsed by a small non-blocking parser that checks the length and checksum and drops garbage. `FastLED.show()` disables interrupts and can corrupt `SoftwareSerial` reception, so the LED frame is skipped while a reply from the player is pending (a few milliseconds).

## Troubleshooting

| Symptom | Possible cause |
|---|---|
| No sound at all, the device starts after about 2 s | Player not answering: check TX/RX wiring (not swapped), common ground, UART mode on the module, and that RX is on a pin that supports pin change interrupts (Micro) |
| The player works but the Speech button does nothing | No files with track numbers above 5 on the player |
| Tracks play in the wrong order | The player orders tracks by storage order, re-copy the files in order |
| One button does not react | Check the wire and the button. Test the pin with a simple `digitalRead` sketch, or swap two `#define`s to see whether the pin or the button is at fault |
| Sound crackles or the LEDs flicker while animating | Check that all grounds are connected, and add a capacitor (about 1000 µF) near the LED strip power input |
| No debug output on Micro | Open the Serial Monitor within 3 seconds after reset, or use a board with a separate USB-UART chip |

## Project structure

The whole firmware is a single Arduino sketch:

- **Audio block**: DY-SV17F protocol, non-blocking playback tracking, speech shuffling.
- **LED block**: effects (idle, shots, song, speech) with a common frame timer.
- **Button block**: debounce, hold blocking, state transitions.
- `setup()` / `loop()`: initialisation and the main finite state machine.

---

## Описание (RU)

Прошивка для электронного модуля игрушечного ружья Portal Gun из серии игр *Portal*. Плата Arduino Nano или Micro управляет адресной RGB-лентой WS2812 (14 светодиодов) и звуковым модулем DY-SV17F (DYPlayer) и опрашивает четыре кнопки.

**Что умеет:**

- синий и оранжевый выстрелы: звук и вспышка запускаются при отпускании кнопки, а кольцо светодиодов остаётся цвета последнего выстрела;
- две песни (английская и русская) с цветомузыкой: при каждом нажатии чередуются, играют, пока кнопка удержана;
- случайные фразы: все треки плеера, начиная с шестого, воспроизводятся в случайном порядке без повторов, пока не пройдёт весь список;
- стартовый звук и красная подсветка при включении, «дыхание» зелёным цветом в режиме ожидания;
- количество фраз определяется автоматически: достаточно записать больше файлов на плеер;
- прошивка не зависает, если плеер не подключён или не отвечает: по таймауту она продолжает работу без звука.

**Как использовать:** соберите схему по диаграмме выше, запишите на плеер файлы в нужном порядке (1 — включение, 2 — синий выстрел, 3 — оранжевый, 4 и 5 — песни, 6 и далее — фразы), установите библиотеку FastLED и загрузите скетч в плату. Для отладки раскомментируйте `#define DEBUG` и откройте монитор порта на скорости 9600.

Доработка прошивки и документация подготовлены с помощью Claude (Anthropic), модель Claude Sonnet 5.5.
