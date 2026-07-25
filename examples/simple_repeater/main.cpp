#include <Arduino.h>   // needed for PlatformIO
#include <Mesh.h>

#include "MyMesh.h"

#ifdef DISPLAY_CLASS
  #include "UITask.h"
  static UITask ui_task(display);
#endif

StdRNG fast_rng;
SimpleMeshTables tables;

MyMesh the_mesh(board, radio_driver, *new ArduinoMillis(), fast_rng, rtc_clock, tables);

#ifndef PWRMGT_REBOOT_ON_RADIO_FAIL
void halt() {
  while (1) ;
}
#endif

static char command[160];

#ifndef USER_BTN_PRESSED
#define USER_BTN_PRESSED LOW
#endif

// For power saving
unsigned long POWERSAVING_FIRSTSLEEP_SECS = 120; // The first sleep (if enabled) from boot

#if defined(PIN_USER_BTN) && defined(_SEEED_SENSECAP_SOLAR_H_)
static unsigned long userBtnDownAt = 0;
#define USER_BTN_HOLD_OFF_MILLIS 1500
#endif

void setup() {
  Serial.begin(115200);
  delay(1000);

  board.begin();

#if defined(MESH_DEBUG) && defined(NRF52_PLATFORM)
  // give some extra time for serial to settle so
  // boot debug messages can be seen on terminal
  delay(5000);
#endif

#ifdef DISPLAY_CLASS
  bool display_ok = display.begin();
  if (display_ok) {
    display.startFrame();
    display.setCursor(0, 0);
    display.print("Please wait...");
    display.endFrame();
  }
#endif

#if defined(PWRMGT_CHARGE_GATE) && defined(PWRMGT_VOLTAGE_BOOTLOCK) && PWRMGT_VOLTAGE_BOOTLOCK > 0
  // Opt-in (see PWRMGT_CHARGE_GATE in the variant): on external power with a
  // weak battery, checkBootVoltage() lets the boot proceed. Hold off starting
  // the radio until the charger has lifted the cell -- a TX burst from the PA
  // can brown out a weak battery. Only meaningful where isExternalPowered()
  // can actually see the charger (nRF52 senses USB VBUS); boards fed from a
  // solar/charge controller that bypasses VBUS must leave this off, or they
  // would never enter the gate at all.
  if (board.isExternalPowered()) {
    const unsigned long charging_since = millis();
    unsigned long next_log = 0;
#ifdef DISPLAY_CLASS
    unsigned long next_render = 0;
  #ifdef PIN_USER_BTN
    // Charging can take hours, so keep the panel dark (saving ~10-20mA) until
    // the user asks for status with the button.
    bool status_visible = false;
    unsigned long status_off_at = 0;
    if (display_ok) display.turnOff();
  #else
    // No button to wake it with -- a blank screen would look like a dead node,
    // so leave the status up for the duration.
    bool status_visible = true;
  #endif
#endif
#ifdef BAT_NOT_CHARGING
    pinMode(BAT_NOT_CHARGING, INPUT_PULLUP);  // ~CHG is open-drain
#endif
    uint16_t mv = board.getBattMilliVolts();
    while (mv > 1000 && mv < PWRMGT_VOLTAGE_BOOTLOCK + 100) {
      if (millis() >= next_log) {
        Serial.print("Charging, waiting for safe voltage to start radio: ");
        Serial.print(mv); Serial.println(" mV");
        next_log = millis() + 5000;
      }
      if (!board.isExternalPowered()) {
        // charger gone mid-wait: reboot so boot protection can power us
        // off until the voltage recovers
        board.reboot();
      }
#ifdef DISPLAY_CLASS
      if (display_ok) {
  #ifdef PIN_USER_BTN
        if (digitalRead(PIN_USER_BTN) == USER_BTN_PRESSED) {
          if (!status_visible) {
            display.turnOn();
            status_visible = true;
            next_render = 0;
          }
          status_off_at = millis() + 20000;   // stay on 20s after last press
        } else if (status_visible && millis() >= status_off_at) {
          display.turnOff();
          status_visible = false;
        }
  #endif
        if (status_visible && millis() >= next_render) {
          char tmp[32];
          unsigned long secs = (millis() - charging_since) / 1000;
          const char* state =
#ifdef BAT_NOT_CHARGING
            (digitalRead(BAT_NOT_CHARGING) == LOW) ? "Charging" : "Not charging";
#else
            "Waiting for charge";
#endif
          display.startFrame();
          display.setCursor(0, 0);
          display.print(state);
          display.setCursor(0, 12);
          sprintf(tmp, "BATT: %d.%02dV", mv / 1000, (mv % 1000) / 10);
          display.print(tmp);
          display.setCursor(0, 24);
          sprintf(tmp, "Elapsed: %02lu:%02lu:%02lu", secs / 3600, (secs / 60) % 60, secs % 60);
          display.print(tmp);
          display.endFrame();
          next_render = millis() + 1000;
        }
      }
#endif
      delay(200);
      mv = board.getBattMilliVolts();
    }
#ifdef DISPLAY_CLASS
    if (display_ok) display.turnOff();   // UITask::begin() turns it back on
#endif
  }
#endif

  if (!radio_init()) {
    MESH_DEBUG_PRINTLN("Radio init failed!");
#ifdef PWRMGT_REBOOT_ON_RADIO_FAIL
  #ifdef DISPLAY_CLASS
    if (display_ok) {
      display.startFrame();
      display.setCursor(0, 0);
      display.print("Radio init failed");
      display.setCursor(0, 12);
      display.print("Rebooting...");
      display.endFrame();
    }
  #endif
    // Don't halt forever -- on marginal power (e.g. solar) the init can fail
    // transiently; reboot so the node recovers once the supply is stable.
    delay(5000);
    board.reboot();
#else
    halt();
#endif
  }

  fast_rng.begin(radio_driver.getRngSeed());

  FILESYSTEM* fs;
#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  InternalFS.begin();
  fs = &InternalFS;
  IdentityStore store(InternalFS, "");
#elif defined(ESP32)
  SPIFFS.begin(true);
  fs = &SPIFFS;
  IdentityStore store(SPIFFS, "/identity");
#elif defined(RP2040_PLATFORM)
  LittleFS.begin();
  fs = &LittleFS;
  IdentityStore store(LittleFS, "/identity");
  store.begin();
#else
  #error "need to define filesystem"
#endif
  if (!store.load("_main", the_mesh.self_id)) {
    MESH_DEBUG_PRINTLN("Generating new keypair");
    the_mesh.self_id = radio_new_identity();   // create new random identity
    int count = 0;
    while (count < 10 && (the_mesh.self_id.pub_key[0] == 0x00 || the_mesh.self_id.pub_key[0] == 0xFF)) {  // reserved id hashes
      the_mesh.self_id = radio_new_identity(); count++;
    }
    store.save("_main", the_mesh.self_id);
  }

  Serial.print("Repeater ID: ");
  mesh::Utils::printHex(Serial, the_mesh.self_id.pub_key, PUB_KEY_SIZE); Serial.println();

  command[0] = 0;

  sensors.begin();

  the_mesh.begin(fs);

#ifdef DISPLAY_CLASS
  ui_task.begin(the_mesh.getNodePrefs(), FIRMWARE_BUILD_DATE, FIRMWARE_VERSION);
#endif

  // send out initial zero hop Advertisement to the mesh
#if ENABLE_ADVERT_ON_BOOT == 1
  the_mesh.sendSelfAdvertisement(16000, false);
#endif

  board.onBootComplete();
}

void loop() {
  int len = strlen(command);
  while (Serial.available() && len < sizeof(command)-1) {
    char c = Serial.read();
    if (c != '\n') {
      command[len++] = c;
      command[len] = 0;
      Serial.print(c);
    }
    if (c == '\r') break;
  }
  if (len == sizeof(command)-1) {  // command buffer full
    command[sizeof(command)-1] = '\r';
  }

  if (len > 0 && command[len - 1] == '\r') {  // received complete line
    Serial.print('\n');
    command[len - 1] = 0;  // replace newline with C string null terminator
    char reply[160];
    the_mesh.handleCommand(0, command, reply);  // NOTE: there is no sender_timestamp via serial!
    if (reply[0]) {
      Serial.print("  -> "); Serial.println(reply);
    }

    command[0] = 0;  // reset command buffer
  }

#if defined(PIN_USER_BTN) && defined(_SEEED_SENSECAP_SOLAR_H_)
  // Hold the user button to power off the SenseCAP Solar repeater.
  int btnState = digitalRead(PIN_USER_BTN);
  if (btnState == LOW) {
    if (userBtnDownAt == 0) {
      userBtnDownAt = millis();
    } else if ((unsigned long)(millis() - userBtnDownAt) >= USER_BTN_HOLD_OFF_MILLIS) {
      Serial.println("Powering off...");
      board.powerOff();  // does not return
    }
  } else {
    userBtnDownAt = 0;
  }
#endif

  the_mesh.loop();
  sensors.loop();
#ifdef DISPLAY_CLASS
  ui_task.loop();
#endif
  rtc_clock.tick();

  if (the_mesh.getNodePrefs()->powersaving_enabled && !the_mesh.hasPendingWork()) {
#if defined(NRF52_PLATFORM)
    board.sleep(0); // nrf ignores seconds param, sleeps whenever possible
#else
    if (the_mesh.millisHasNowPassed(POWERSAVING_FIRSTSLEEP_SECS * 1000)) { // To check if it is time to sleep
      board.sleep(30); // Sleep. Wake up after a while or when receiving a LoRa packet
    }
#endif
  }
}
