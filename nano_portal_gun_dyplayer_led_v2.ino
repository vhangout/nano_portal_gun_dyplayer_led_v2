#include <avr/pgmspace.h>
#include <FastLED.h>

//#define DEBUG // debug mode: enables Serial output

#include <SoftwareSerial.h>

// --- DY-SV17F pins ---
#define DY_TX 4   // Arduino TX → DY-SV17F RX via 1 kΩ
#define DY_RX 5  // Arduino RX ← DY-SV17F TX

// --- LED pin ---
#define LED_PIN 3

// --- Button pins ---
#define BLUEBTN   6
#define ORANGEBTN 7
#define SPEECHBTN 8
#define SONGBTN   9

// ******************************************
//        audio variables and constants
// ******************************************
#define DY_VOLUME 30                // DY-SV17F volume <0-30>
#define DY_STATE_POLL_INTERVAL 100  // how often to poll the player state, ms
#define DY_STATE_QUERY_TIMEOUT 50   // how long to wait for a state reply, ms
#define DY_TOTAL_QUERY_TIMEOUT 300  // how long to wait for the track count reply, ms
#define DY_MAX_RETRIES 5            // attempts to get the track count at startup
#define DY_START_TIMEOUT 2000       // if the player has not started playing within this time, treat the sound as finished, ms
#define DY_MAX_POLL_FAILS 10        // consecutive polls without a reply after which the player is considered gone
#define DY_SPEECH_MAX 200           // max number of speech tracks (RAM limit)

// DY-SV17F protocol: AA <cmd> <len> <data...> <crc>
#define DY_MAX_DATA    4
#define DY_CMD_STATE   0x01
#define DY_CMD_STOP    0x04
#define DY_CMD_PLAY    0x07
#define DY_CMD_TOTAL   0x0C
#define DY_CMD_VOLUME  0x13

#define SND_POWER_UP    1
#define SND_BLUE_FIRE   2
#define SND_ORANGE_FIRE 3
#define SND_SONG_EN     4
#define SND_SONG_RUS    5
#define SND_SPEECH_START 6   // from this track number to the last one - speech

uint16_t* snd_speech_sounds = nullptr;  // shuffled list of speech track numbers
uint16_t snd_speech_current = 0;        // index of the current track in the list
uint16_t snd_speech_count = 0;          // number of speech tracks in the list
int16_t  snd_speech_total = 0;          // total number of tracks on the player

SoftwareSerial dySerial(DY_RX, DY_TX); // RX, TX

uint8_t dyRxBuf[4 + DY_MAX_DATA];
uint8_t dyRxPos = 0;
bool dyQueryPending = false;           // waiting for a reply to the state query
unsigned long dyQuerySentAt = 0;
uint8_t dyFailedPolls = 0;


// ******************************************
//         LED variables and constants
// ******************************************
#define LED_NUM 14    // number of LEDs (0-2 center, 3-13 ring)
#define LED_RING_MIN 3

#define LED_IDLE_MIN 10
#define LED_IDLE_MAX 150
#define LED_SHOT_SWITCH 66

#define COLOR_BLACK 0x000000
#define COLOR_BLUE 0x0000FF
#define COLOR_ORANGE 0xFF8000
#define COLOR_RED 0x7F0000

CRGB leds[LED_NUM];

const unsigned long ledFrameDelay = 15; // LED frame duration, ms
unsigned long lastLedFrameTime = 0;

// --- Function pointer type ---
typedef void (*LedEffect)(bool start);
// --- Current effect ---
LedEffect currentEffect = nullptr;

// *******************************************
//  button and state variables and constants
// *******************************************
const uint8_t btn_pins[] =  {SONGBTN, BLUEBTN, ORANGEBTN, SPEECHBTN};

// FSM states
enum State {
  STATE_OFF,
  STATE_IDLE,
  STATE_BLUE_FIRING,
  STATE_ORANGE_FIRING,
  STATE_SPEECH_PLAYING,
  STATE_SONG_PLAYING
};
State currentState = STATE_OFF;

unsigned long lastPlayerStatePoll = 0;
unsigned long soundStartedAt = 0;
bool soundPlaying = false;      // true while playback is in progress
bool playerHasStarted = false;  // the player confirmed it started playing
bool powerUpStarted = false;
bool idleNeedsInit = false;     // on entering IDLE, once start the effect and stop the player

// Next song to play: English, then Russian, and so on in a loop.
uint8_t nextSongTrack = SND_SONG_EN;
uint8_t selectedSongTrack = SND_SONG_EN;

bool bluePressed = false;
bool orangePressed = false;
bool songPressed = false;
bool speechPressed = false;

// --- Debounce ---
const unsigned long debounceDelay = 50;

struct DebouncedButton {
  uint8_t pin;
  bool lastRawState;
  bool stableState;
  unsigned long lastChangeTime;
  bool blockedUntilRelease;
};

DebouncedButton blueButton   = {BLUEBTN,   HIGH, HIGH, 0, false};
DebouncedButton orangeButton = {ORANGEBTN, HIGH, HIGH, 0, false};
DebouncedButton songButton   = {SONGBTN,   HIGH, HIGH, 0, false};
DebouncedButton speechButton = {SPEECHBTN, HIGH, HIGH, 0, false};

// ******************************************
//       Helper functions
// ******************************************

void setState(State newState) {
  #ifdef DEBUG
    Serial.print("State: ");
    Serial.println(newState);
  #endif
  currentState = newState;
  if (newState == STATE_IDLE) {
    idleNeedsInit = true;
  }
}

bool isButtonPressed(DebouncedButton &button, unsigned long now) {
  bool rawState = digitalRead(button.pin);

  if (rawState != button.lastRawState) {
    button.lastRawState = rawState;
    button.lastChangeTime = now;
  }

  if ((now - button.lastChangeTime) > debounceDelay) {
    button.stableState = rawState;
  }

  bool pressed = button.stableState == LOW;
  if (!pressed) {
    button.blockedUntilRelease = false;
  }

  return pressed && !button.blockedUntilRelease;
}

void discardHeldButtons() {
  // Buttons held during the previous mode must be released
  // and pressed again before they can start the next mode.
  // We check both the raw and the debounced state: this covers
  // presses that began during the last 50 ms of the previous mode.
  blueButton.blockedUntilRelease =
      digitalRead(blueButton.pin) == LOW || blueButton.stableState == LOW;
  orangeButton.blockedUntilRelease =
      digitalRead(orangeButton.pin) == LOW || orangeButton.stableState == LOW;
  songButton.blockedUntilRelease =
      digitalRead(songButton.pin) == LOW || songButton.stableState == LOW;
  speechButton.blockedUntilRelease =
      digitalRead(speechButton.pin) == LOW || speechButton.stableState == LOW;

  bluePressed = false;
  orangePressed = false;
  songPressed = false;
  speechPressed = false;
}

// ******************************************
//               Sound block
// ******************************************

void dyFlushInput() {
  while (dySerial.available()) dySerial.read();
  dyRxPos = 0;
}

// Send a packet: AA <cmd> <len> <data...> <crc>
void dySend(uint8_t cmd, const uint8_t *data, uint8_t len) {
  uint8_t frame[4 + DY_MAX_DATA];
  uint8_t crc = 0;

  frame[0] = 0xAA;
  frame[1] = cmd;
  frame[2] = len;
  for (uint8_t i = 0; i < len; i++) {
    frame[3 + i] = data[i];
  }
  for (uint8_t i = 0; i < 3 + len; i++) {
    crc += frame[i];
  }
  frame[3 + len] = crc;

  dySerial.write(frame, 4 + len);
}

// Non-blocking packet read. Returns true when a whole packet
// with a valid checksum has been received. Garbage and corrupt packets are dropped.
bool dyReadFrame(uint8_t &cmd, uint8_t &len, uint8_t *data) {
  while (dySerial.available()) {
    uint8_t value = dySerial.read();

    if (dyRxPos == 0 && value != 0xAA) continue;
    dyRxBuf[dyRxPos++] = value;

    if (dyRxPos >= 3 && dyRxBuf[2] > DY_MAX_DATA) {
      dyRxPos = 0; // wrong length - wait for the next header
      continue;
    }

    if (dyRxPos >= 3 && dyRxPos == (uint8_t)(4 + dyRxBuf[2])) {
      uint8_t total = dyRxPos;
      uint8_t crc = 0;
      for (uint8_t i = 0; i < total - 1; i++) {
        crc += dyRxBuf[i];
      }
      dyRxPos = 0;

      if (crc == dyRxBuf[total - 1]) {
        cmd = dyRxBuf[1];
        len = dyRxBuf[2];
        for (uint8_t i = 0; i < len; i++) {
          data[i] = dyRxBuf[3 + i];
        }
        return true;
      }
    }
  }
  return false;
}

void setVolume(uint8_t volume) {
  if (volume > 30) volume = 30;
  dySend(DY_CMD_VOLUME, &volume, 1);
}

void playSound(uint16_t track) {
  if (track == 0) {
    // nothing to play - don't hang waiting for the sound to end
    soundPlaying = false;
    return;
  }

  uint8_t data[2] = {highByte(track), lowByte(track)};
  dyFlushInput();
  dySend(DY_CMD_PLAY, data, 2);
  #ifdef DEBUG
    Serial.print("Playing sound: ");
    Serial.println(track);
  #endif

  lastPlayerStatePoll = 0;
  soundStartedAt = millis();
  dyQueryPending = false;
  dyFailedPolls = 0;
  playerHasStarted = false;
  soundPlaying = true;
}

void stopSound() {
  dySend(DY_CMD_STOP, nullptr, 0);
  #ifdef DEBUG
    Serial.println("Stopping sound");
  #endif
  dyQueryPending = false;
  playerHasStarted = false;
  soundPlaying = false;
}

// Returns the number of tracks on the player, or -1 on error.
// Blocking function, called only from setup().
int16_t getTotalTracks() {
  dyFlushInput();
  dySend(DY_CMD_TOTAL, nullptr, 0);

  unsigned long startedAt = millis();
  while (millis() - startedAt < DY_TOTAL_QUERY_TIMEOUT) {
    uint8_t cmd, len, data[DY_MAX_DATA];
    if (dyReadFrame(cmd, len, data) && cmd == DY_CMD_TOTAL && len == 2) {
      uint16_t count = ((uint16_t)data[0] << 8) | data[1];
      if (count > 32000) count = 32000;
      return (int16_t)count;
    }
  }
  return -1;
}

void speech_shuffle() {
  if (snd_speech_count > 1) {
    // Fisher-Yates shuffle
    for (uint16_t i = snd_speech_count - 1; i > 0; i--) {
      uint16_t j = random(i + 1);  // random index from 0 to i inclusive

      uint16_t temp = snd_speech_sounds[i];
      snd_speech_sounds[i] = snd_speech_sounds[j];
      snd_speech_sounds[j] = temp;
    }
  }

  #ifdef DEBUG
    Serial.println("Shuffling");
    for (uint16_t i = 0; i < snd_speech_count; i++) {
      Serial.print(snd_speech_sounds[i]);
      Serial.print(", ");
    }
    Serial.println();
  #endif

  snd_speech_current = 0;
}

void initSpeechTracks() {
  snd_speech_total = -1;

  for (uint8_t attempt = 1; attempt <= DY_MAX_RETRIES; attempt++) {
    snd_speech_total = getTotalTracks();

    if (snd_speech_total >= 0) {
      #ifdef DEBUG
        Serial.print("Tracks received: ");
        Serial.println(snd_speech_total);
      #endif
      break;
    }

    #ifdef DEBUG
      Serial.print("Attempt ");
      Serial.print(attempt);
      Serial.println(" failed. Waiting...");
    #endif

    delay(200); // short pause before retrying the query
  }

  if (snd_speech_total < 0) {
    // The player never answered: run without speech.
    #ifdef DEBUG
      Serial.println("ERROR: DY-SV17F player is not responding!");
    #endif
    snd_speech_total = 0;
  }

  // Speech tracks: numbers from SND_SPEECH_START to snd_speech_total inclusive.
  int16_t speechCount = snd_speech_total - SND_SPEECH_START + 1;
  if (speechCount < 0) speechCount = 0;
  if (speechCount > DY_SPEECH_MAX) speechCount = DY_SPEECH_MAX;
  snd_speech_count = speechCount;

  if (snd_speech_count > 0) {
    snd_speech_sounds = new uint16_t[snd_speech_count];
    if (snd_speech_sounds == nullptr) {
      snd_speech_count = 0; // out of memory
    }
  }

  for (uint16_t i = 0; i < snd_speech_count; i++) {
    snd_speech_sounds[i] = SND_SPEECH_START + i;
  }
}

// Non-blocking player polling: tracks whether the sound has finished.
void updateSoundPlaying() {
  if (!soundPlaying) return;

  unsigned long now = millis();

  if (dyQueryPending) {
    uint8_t cmd, len, data[DY_MAX_DATA];
    while (dyReadFrame(cmd, len, data)) {
      // Reply to AA 01 00 AB: AA 01 01 <state> <crc>.
      // state: 0 - stop, 1 - play, 2 - pause.
      if (cmd == DY_CMD_STATE && len == 1) {
        dyQueryPending = false;
        dyFailedPolls = 0;
        if (data[0] == 1) {
          playerHasStarted = true;
        } else if (data[0] == 0 && playerHasStarted) {
          // The track has really finished.
          soundPlaying = false;
          return;
        }
        break;
      }
    }

    if (dyQueryPending && (now - dyQuerySentAt) > DY_STATE_QUERY_TIMEOUT) {
      dyQueryPending = false;
      if (dyFailedPolls < 255) dyFailedPolls++;
    }
  } else if (now - lastPlayerStatePoll >= DY_STATE_POLL_INTERVAL) {
    lastPlayerStatePoll = now;
    dyFlushInput(); // a stale or partial packet must not be taken as the reply to the new query
    dySend(DY_CMD_STATE, nullptr, 0);
    dyQuerySentAt = now;
    dyQueryPending = true;
  }

  // Hang protection in case the player doesn't answer or never started playing.
  if (!playerHasStarted && (now - soundStartedAt) > DY_START_TIMEOUT) {
    #ifdef DEBUG
      Serial.println("Player did not start playback (timeout)");
    #endif
    soundPlaying = false;
  } else if (dyFailedPolls >= DY_MAX_POLL_FAILS) {
    #ifdef DEBUG
      Serial.println("Player stopped responding");
    #endif
    soundPlaying = false;
  }
}


// ******************************************
//                  LED block
// ******************************************

void setCenterPixel(uint32_t color) {
  leds[0] = color;
  leds[1] = color;
  leds[2] = color;
}

void setRingPixels(uint32_t color) {
  for (uint8_t i = LED_RING_MIN; i < LED_NUM; i++) leds[i] = color;
}


// sRGB gamma correction table
const uint8_t gamma_table[] PROGMEM = {
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01,
  0x01, 0x01, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x02, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03,
  0x04, 0x04, 0x04, 0x04, 0x04, 0x05, 0x05, 0x05, 0x05, 0x06, 0x06, 0x06, 0x06, 0x07, 0x07, 0x07,
  0x08, 0x08, 0x08, 0x08, 0x09, 0x09, 0x09, 0x0A, 0x0A, 0x0A, 0x0B, 0x0B, 0x0C, 0x0C, 0x0C, 0x0D,
  0x0D, 0x0D, 0x0E, 0x0E, 0x0F, 0x0F, 0x10, 0x10, 0x11, 0x11, 0x11, 0x12, 0x12, 0x13, 0x13, 0x14,
  0x14, 0x15, 0x16, 0x16, 0x17, 0x17, 0x18, 0x18, 0x19, 0x19, 0x1A, 0x1B, 0x1B, 0x1C, 0x1D, 0x1D,
  0x1E, 0x1E, 0x1F, 0x20, 0x20, 0x21, 0x22, 0x23, 0x23, 0x24, 0x25, 0x25, 0x26, 0x27, 0x28, 0x29,
  0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2D, 0x2E, 0x2F, 0x30, 0x31, 0x32, 0x33, 0x33, 0x34, 0x35, 0x36,
  0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46,
  0x47, 0x48, 0x49, 0x4A, 0x4C, 0x4D, 0x4E, 0x4F, 0x50, 0x51, 0x52, 0x54, 0x55, 0x56, 0x57, 0x58,
  0x5A, 0x5B, 0x5C, 0x5D, 0x5F, 0x60, 0x61, 0x63, 0x64, 0x65, 0x67, 0x68, 0x69, 0x6B, 0x6C, 0x6D,
  0x6F, 0x70, 0x72, 0x73, 0x74, 0x76, 0x77, 0x79, 0x7A, 0x7C, 0x7D, 0x7F, 0x80, 0x82, 0x83, 0x85,
  0x86, 0x88, 0x8A, 0x8B, 0x8D, 0x8E, 0x90, 0x92, 0x93, 0x95, 0x97, 0x98, 0x9A, 0x9C, 0x9D, 0x9F,
  0xA1, 0xA3, 0xA4, 0xA6, 0xA8, 0xAA, 0xAB, 0xAD, 0xAF, 0xB1, 0xB3, 0xB5, 0xB7, 0xB8, 0xBA, 0xBC,
  0xBE, 0xC0, 0xC2, 0xC4, 0xC6, 0xC8, 0xCA, 0xCC, 0xCE, 0xD0, 0xD2, 0xD4, 0xD6, 0xD8, 0xDA, 0xDC,
  0xDE, 0xE0, 0xE2, 0xE5, 0xE7, 0xE9, 0xEB, 0xED, 0xEF, 0xF2, 0xF4, 0xF6, 0xF8, 0xFA, 0xFD, 0xFF
};

uint32_t idleRingColor = COLOR_BLACK;
uint8_t idleBright = 0;
int8_t idleIncBright = 1;
void idleLight(bool start = false) {
  if (start) {
    idleBright = 15;
    idleIncBright = 1;
    setRingPixels(idleRingColor);
  }

  // smooth direction reversal
  if (idleBright >= LED_IDLE_MAX || idleBright <= LED_IDLE_MIN) {
    idleIncBright = -idleIncBright;
  }

  leds[0].setRGB(0, pgm_read_byte(&gamma_table[idleBright]), 0);
  leds[1].setRGB(0, pgm_read_byte(&gamma_table[idleBright]), 0);
  leds[2].setRGB(0, pgm_read_byte(&gamma_table[idleBright]), 0);

  FastLED.show();
  idleBright += idleIncBright;
}

uint8_t songLEDColorIndex = 0;
const uint8_t songLEDSpeed = 3;
void songLight(bool start = false) {
  if (start) {
    songLEDColorIndex = 0;
  }

  fill_palette(leds, LED_NUM, songLEDColorIndex, 255 / LED_NUM,
               RainbowColors_p, 255, LINEARBLEND);

  FastLED.show();
  songLEDColorIndex += songLEDSpeed;
}

uint8_t pairIndex = 0;
int pairIndexSpeed = 0;
const int pairIndexDelay = 10; // pair movement speed
uint8_t colorOffset = 0;
// The ring has 11 pixels: one central and five symmetric pairs.
const uint8_t pairsLED[][2] = {{8, 8}, {7, 9}, {6, 10}, {5, 11}, {4, 12}, {3, 13}};
const uint8_t totalPairs = 6;
const uint8_t pairDelay = 3;   // color step (like a speed)
void pairedLight(bool start = false) {
  if (start) {
    pairIndex = 0;
    pairIndexSpeed = 0;
    setCenterPixel(COLOR_BLACK);
  }
  pairIndexSpeed++;
  if (pairIndexSpeed >= pairIndexDelay) {
    FastLED.clear();

    CRGB color = ColorFromPalette(RainbowColors_p, colorOffset, 255, LINEARBLEND);
    leds[pairsLED[pairIndex][0]] = color;
    leds[pairsLED[pairIndex][1]] = color;
    FastLED.show();

    colorOffset += pairDelay;
    pairIndex++;
    if (pairIndex >= totalPairs) {
      pairIndex = 0;  // start again from the first pair
    }
    pairIndexSpeed = 0;
  }
}

uint8_t shotLEDFrame = 0;
void shotLight(uint32_t color, bool start = false) {
  if (start) {
    shotLEDFrame = 0;
  }

  if (shotLEDFrame <= LED_SHOT_SWITCH) {
    setCenterPixel(color);
    setRingPixels(COLOR_BLACK);
  } else {
    setCenterPixel(COLOR_BLACK);
    setRingPixels(color);
  }

  FastLED.show();
  // The counter must not overflow: otherwise for a long sound (> ~3.8 s)
  // the flash would start over.
  if (shotLEDFrame < 255) {
    shotLEDFrame++;
  }
}

void blueLight(bool start = false) {
  shotLight(COLOR_BLUE, start);
}

void orangeLight(bool start = false) {
  shotLight(COLOR_ORANGE, start);
}

void updateLED(bool start = false) {
  // While waiting for the player's reply (a few ms) we skip the LED frame:
  // FastLED.show() disables interrupts and corrupts SoftwareSerial reception.
  if (dyQueryPending && !start) return;

  unsigned long now = millis();
  if (((now - lastLedFrameTime) > ledFrameDelay) || start) {
    lastLedFrameTime = now;
    if (currentEffect) {
      currentEffect(start);
    }
  }
}

void updateLEDEffect() {
  switch (currentState) {
    case STATE_IDLE:
      currentEffect = idleLight;
      break;
    case STATE_SONG_PLAYING:
      currentEffect = songLight;
      idleRingColor = COLOR_BLACK;
      break;
    case STATE_BLUE_FIRING:
      currentEffect = blueLight;
      idleRingColor = COLOR_BLUE;
      break;
    case STATE_ORANGE_FIRING:
      currentEffect = orangeLight;
      idleRingColor = COLOR_ORANGE;
      break;
    case STATE_SPEECH_PLAYING:
      currentEffect = pairedLight;
      idleRingColor = COLOR_BLACK;
      break;
    default:
      currentEffect = nullptr;
      idleRingColor = COLOR_BLACK;
      break; // does nothing
  }
  updateLED(true); // start the new effect with initial setup
}


// ******************************************
//            Button handling block
// ******************************************

bool downButton(bool btn, bool &trigger, State newState) {
  if (btn && !trigger) {
    trigger = true;
    setState(newState);
    return true;
  }
  return false;
}

// "Play sound on button release" mode (shots, speech).
void waitUpButton(bool btn, bool &trigger, uint16_t sound, State newState) {
  if (!btn && trigger) {
    trigger = false;
    updateLEDEffect();
    playSound(sound);
  }
  else if (!trigger && !soundPlaying) {
    if (currentState == STATE_SPEECH_PLAYING) {
      snd_speech_current++;
      if (snd_speech_current >= snd_speech_count) {
        speech_shuffle();
      }
    }
    setState(newState);
    if (newState == STATE_IDLE) {
      discardHeldButtons();
    }
  }
}

// "Play sound while button is held" mode (song).
void waitPressedButton(bool btn, bool &trigger, uint16_t sound, State newState) {
  if (btn && trigger) {
    trigger = false;
    updateLEDEffect();
    playSound(sound);
  }
  else if (!btn || !soundPlaying) {
    // For Song, releasing the button must stop the track immediately,
    // not wait for the next STATE_IDLE pass.
    if (!btn && soundPlaying) {
      stopSound();
    }
    #ifdef DEBUG
      Serial.print("New state: ");
      Serial.println(newState);
    #endif
    setState(newState);
    if (newState == STATE_IDLE) {
      discardHeldButtons();
    }
  }
}


// ******************************************
//             Main program
// ******************************************

void setup() {
  #ifdef DEBUG
    Serial.begin(9600);
    while (!Serial && millis() < 3000); // on Micro/Leonardo Serial is USB
    Serial.println("Device started in debug mode");
  #endif

  dySerial.begin(9600); // initialize DY-SV17F

  for (uint8_t i = 0; i < sizeof(btn_pins); i++) {
    pinMode(btn_pins[i], INPUT_PULLUP);
  }

  FastLED.addLeds<WS2812, LED_PIN, GRB>(leds, LED_NUM);
  FastLED.showColor(COLOR_RED);

  delay(500); // give the player time to start
  setVolume(DY_VOLUME);
  delay(100);

  initSpeechTracks();

  randomSeed(analogRead(A0) + millis()); // initialize the random number generator
  speech_shuffle();

  setState(STATE_OFF);
}

void loop() {
  updateLED();
  updateSoundPlaying();

  unsigned long now = millis();
  bool blueOn   = isButtonPressed(blueButton, now);
  bool orangeOn = isButtonPressed(orangeButton, now);
  bool songOn   = isButtonPressed(songButton, now);
  bool speechOn = isButtonPressed(speechButton, now);

  switch (currentState) {
    case STATE_OFF:
      if (!powerUpStarted) {
        playSound(SND_POWER_UP);
        powerUpStarted = true;
      } else if (!soundPlaying) {
        idleRingColor = COLOR_BLACK;
        setState(STATE_IDLE);
      }
      break;

    case STATE_IDLE:
      if (idleNeedsInit) {
        idleNeedsInit = false;
        updateLEDEffect();
        stopSound();
      }
      if (downButton(songOn, songPressed, STATE_SONG_PLAYING)) {
        selectedSongTrack = nextSongTrack;
        nextSongTrack = (nextSongTrack == SND_SONG_EN) ? SND_SONG_RUS : SND_SONG_EN;
        break;
      }
      if (downButton(blueOn, bluePressed, STATE_BLUE_FIRING)) break;
      if (downButton(orangeOn, orangePressed, STATE_ORANGE_FIRING)) break;
      // Without speech tracks the Speech button does nothing.
      if (snd_speech_count > 0 &&
          downButton(speechOn, speechPressed, STATE_SPEECH_PLAYING)) break;
      break;

    case STATE_BLUE_FIRING:
      waitUpButton(blueOn, bluePressed, SND_BLUE_FIRE, STATE_IDLE);
      break;

    case STATE_ORANGE_FIRING:
      waitUpButton(orangeOn, orangePressed, SND_ORANGE_FIRE, STATE_IDLE);
      break;

    case STATE_SPEECH_PLAYING:
      waitUpButton(speechOn, speechPressed, snd_speech_sounds[snd_speech_current], STATE_IDLE);
      break;

    case STATE_SONG_PLAYING:
      waitPressedButton(songOn, songPressed, selectedSongTrack, STATE_IDLE);
      break;
  }
}
