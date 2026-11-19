/*
 * nEEGlace Cyton firmware - standalone SD recording with optional live view
 * ---------------------------------------------------------------------------
 * Based on OpenBCI_32bit_Library v3.1.x (DefaultBoard example).
 *
 * Behaviour
 *  - On power-on the board starts acquiring at 250 Hz and records to the SD
 *    card immediately. Recording stops only when the board is powered off
 *    (or the card is full; then a new file is started automatically).
 *  - The dongle + OpenBCI GUI / BrainFlow can connect, start and stop a
 *    live stream at any time. This only switches the radio output on/off.
 *    It never stops acquisition or closes the SD file.
 *  - Losing the dongle link has no effect on the board: the PIC32 cannot
 *    see the radio link, it keeps sampling and writing to SD. Packets that
 *    the radio cannot deliver are lost on the PC side only.
 *
 * How GUI commands are handled
 *  'b'  start live stream      -> radio output ON  (ADS keeps running)
 *  's'  stop live stream       -> radio output OFF (ADS keeps running)
 *  'v'  soft reset (on connect)-> reply with the normal banner + $$$,
 *                                 but do NOT reset the ADS or SD file
 *  'j'  close SD file          -> ignored (file is owned by the firmware)
 *  A S F G H J K L a  SD size  -> ignored, replies with current file name
 *  '~'  sample rate            -> query answered, changes refused (locked 250 Hz)
 *  'c' / 'C' channel count     -> locked while recording (file format)
 *  everything else (channel settings, test signals, lead-off, defaults ...)
 *       -> passed to the library. If the GUI is not streaming, acquisition
 *          is paused for the duration of the command so the library replies
 *          normally, then resumed. Each pause is marked in the SD file.
 *
 * SD event lines (one line each, start with '%', ignored by most parsers):
 *   %REC_START <ms>     file opened at boot / rollover
 *   %GUI_ON <ms>        live stream started
 *   %GUI_OFF <ms>       live stream stopped
 *   %CFG_<c> <ms>       acquisition paused to apply GUI command <c>
 *   %CFG_END <ms>       acquisition resumed (sample counter restarts at 0)
 *  <ms> = millis() since power-on, in hex.
 *
 * Files on the SD card
 *   EXG00001.TXT, EXG00002.TXT, ...  recordings, numbered in sequence
 *                                    (last file in EXGLOG.TXT + 1)
 *   EXGLOG.TXT                       one line per recording file:
 *                                    file, part, ms since power-on,
 *                                    sample rate, channels
 *  The Cyton has no real-time clock, so no date or time of day is stored.
 */

#include <DSPI.h>
#include <OBCI32_SD.h>
#include <EEPROM.h>
#include <OpenBCI_Wifi_Master_Definitions.h>
#include <OpenBCI_Wifi_Master.h>
#include <OpenBCI_32bit_Library.h>
#include <OpenBCI_32bit_Library_Definitions.h>

// ------------------------------- Settings ----------------------------------
// Pre-allocated file length. When it is full, the next file starts.
// 'G' = 1 h, 'H' = 2 h, 'J' = 4 h, 'K' = 12 h, 'L' = 24 h
// Larger files take longer to pre-erase at power-on (a few seconds).
#define SD_FILE_SIZE_CMD   'J'

// Recording files are named FILE_PREFIX + 5 digits + ".TXT" (EXG00001.TXT).
// FILE_PREFIX must be exactly 3 characters, upper case.
#define FILE_PREFIX        "EXG"

// Log file: one line is appended for every recording file.
#define LOG_FILE_NAME      "EXGLOG.TXT"

// Write %GUI_ON / %CFG_... event lines into the SD file.
#define SD_EVENT_MARKERS   true
// ---------------------------------------------------------------------------

// Booleans required by SD_Card_Stuff.ino
boolean addAccelToSD = false;
boolean addAuxToSD   = false;
boolean SDfileOpen   = false;
char currentFileName[13] = "EXG00001.TXT"; // set by chooseFileName()

// State
boolean guiStreaming          = false; // radio output on/off
boolean configPaused          = false; // ADS stopped while a GUI command is applied
boolean awaitingSampleRateArg = false; // got '~', waiting for its argument
unsigned long sampleRateArgDeadline = 0;
boolean sdError               = false;
unsigned long lastBlink       = 0;

void setup() {
  board.begin();                 // ADS, accel, serial to radio
  pinMode(OPENBCI_PIN_LED, OUTPUT);

  startSdRecording();            // open first file (see SD_Card_Stuff.ino)

  // Start acquisition through the normal command path, so the library
  // forces 250 Hz and enables the accelerometer exactly as for a GUI 'b'.
  board.processChar(OPENBCI_STREAM_START);
  guiStreaming = false;          // ...but nothing goes out over the radio yet
}

void loop() {
  if (board.streaming && board.channelDataAvailable) {
    board.updateChannelData();

    if (board.curAccelMode == board.ACCEL_MODE_ON) {
      if (board.accelHasNewData()) {
        board.accelUpdateAxisData();
        addAccelToSD = true;
      }
    } else {
      addAuxToSD = true;
    }

    if (SDfileOpen) {
      writeDataToSDcard(board.sampleCounter);
    }

    // sendChannelData() also advances sampleCounter and clears aux/accel
    // data, so it must run for every sample. Radio output is gated by
    // iSerial0.tx, which the library checks before writing the packet.
    boolean txWas = board.iSerial0.tx;
    board.iSerial0.tx = guiStreaming;
    board.sendChannelData();
    board.iSerial0.tx = txWas;
  }

  // Commands from the radio (dongle) and the debug port
  if (board.hasDataSerial0()) handleCommand(board.getCharSerial0());
  if (board.hasDataSerial1()) handleCommand(board.getCharSerial1());

  board.loop();                  // multi-char command timeouts

  // Resume acquisition once a paused multi-char command has finished/timed out
  if (configPaused && !board.checkMultiCharCmdTimer()) {
    endConfigPause();
  }

  // '~' argument timeout (mirrors the library's multi-char timeout)
  if (awaitingSampleRateArg && millis() > sampleRateArgDeadline) {
    awaitingSampleRateArg = false;
  }

  // File full -> start the next one without stopping acquisition
  if (!SDfileOpen && !sdError) {
    startSdRecording();
  }

  updateLed();
}

// ---------------------------------------------------------------------------
// Command handling
// ---------------------------------------------------------------------------
void handleCommand(char c) {

  // 1) Argument of a '~' sample-rate command
  if (awaitingSampleRateArg) {
    awaitingSampleRateArg = false;
    if (c == OPENBCI_SAMPLE_RATE_SET || c == ('0' + board.SAMPLE_RATE_250)) {
      board.printAll("Success: Sample rate is 250Hz");
    } else {
      board.printAll("Failure: sample rate is locked to 250Hz during SD recording");
    }
    board.sendEOT();
    return;
  }

  // 2) Library is in the middle of a multi-char command (x...X, z...Z, /n, `m)
  //    -> feed it unchanged, never interpret these bytes ourselves.
  if (board.checkMultiCharCmdTimer()) {
    board.processChar(c);
    if (configPaused && !board.checkMultiCharCmdTimer()) endConfigPause();
    return;
  }

  switch (c) {

    case OPENBCI_STREAM_START:            // 'b'
      if (!guiStreaming) {
        guiStreaming = true;
        sdEvent("GUI_ON");
      }
      return;

    case OPENBCI_STREAM_STOP:             // 's'
      if (guiStreaming) {
        guiStreaming = false;
        sdEvent("GUI_OFF");
      }
      return;

    case OPENBCI_MISC_SOFT_RESET:         // 'v' - sent by GUI/BrainFlow on connect
      if (guiStreaming) {
        guiStreaming = false;
        sdEvent("GUI_OFF");
      }
      printBanner();
      return;

    case 'j':                             // close SD file -> ignored
      if (!guiStreaming) {
        board.printAll("SD recording is controlled by the board, file stays open");
        board.sendEOT();
      }
      return;

    case 'A': case 'S': case 'F': case 'G':
    case 'H': case 'J': case 'K': case 'L':
    case 'a':                             // SD file size -> ignored
      if (!guiStreaming) {
        if (SDfileOpen) {
          board.printAll("Corresponding SD file ");
          board.printAll(currentFileName);
        } else {
          board.printAll("No SD file open (card missing?)");
        }
        board.sendEOT();
      }
      return;

    case OPENBCI_SAMPLE_RATE_SET:         // '~' - handled here, locked to 250 Hz
      awaitingSampleRateArg = true;
      sampleRateArgDeadline = millis() + 1000;
      return;

    case OPENBCI_CHANNEL_MAX_NUMBER_16:   // 'C' - report only, never attach mid-file
      board.printAll(board.daisyPresent ? "16" : "8");
      board.sendEOT();
      return;

    case OPENBCI_CHANNEL_MAX_NUMBER_8:    // 'c' - only harmless if no daisy
      if (board.daisyPresent) {
        board.printAll("Failure: channel count is locked during SD recording");
        board.sendEOT();
        return;
      }
      break;                              // no daisy: let the library answer

    case OPENBCI_INSERT_MARKER:           // '`' - no ADS access, no pause needed
    case OPENBCI_GET_VERSION:             // 'V'
      board.processChar(c);
      return;

    default:
      break;
  }

  // 3) Everything else goes to the library.
  if (guiStreaming) {
    // Same as stock while streaming: the library stops/restarts the ADS
    // itself where needed (streamSafe...), and the PC sees the same data.
    board.processChar(c);
  } else {
    // GUI is idle but the ADS is running. Stock firmware would stay silent
    // (it suppresses replies while streaming) and the GUI would time out.
    // Pause acquisition so the command behaves exactly as on an idle board.
    beginConfigPause(c);
    board.processChar(c);
    if (!board.checkMultiCharCmdTimer()) endConfigPause();
  }
}

void beginConfigPause(char c) {
  if (configPaused || !board.streaming) return;
  char label[] = "CFG_?";
  label[4] = (c >= 33 && c <= 126) ? c : '?';
  sdEvent(label);
  board.streamStop();
  configPaused = true;
}

void endConfigPause() {
  if (!configPaused) return;
  configPaused = false;
  board.streamStart();           // note: library resets sampleCounter to 0
  sdEvent("CFG_END");
}

// Same text the stock boardReset() prints, without touching the hardware.
// GUI/BrainFlow only need the reply ending in $$$ to accept the board.
void printBanner() {
  board.printlnAll("OpenBCI V3 8-16 channel");
  board.printlnAll("On Board ADS1299 Device ID: 0x3E");
  if (board.daisyPresent) {
    board.printlnAll("On Daisy ADS1299 Device ID: 0x3E");
  }
  board.printlnAll("LIS3DH Device ID: 0x33");
  board.printlnAll("Firmware: v3.1.2");
  board.sendEOT();
}

// LED: solid = recording to SD, blinking = SD problem (live view still works)
void updateLed() {
  if (sdError) {
    if (millis() - lastBlink > 250) {
      lastBlink = millis();
      digitalWrite(OPENBCI_PIN_LED, !digitalRead(OPENBCI_PIN_LED));
    }
  } else {
    digitalWrite(OPENBCI_PIN_LED, HIGH);
  }
}
