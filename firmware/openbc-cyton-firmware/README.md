# nEEGlace firmware for the OpenBCI Cyton

Custom firmware for the OpenBCI Cyton board used in the nEEGlace. The board records to the SD card on its own as soon as it is powered on. The OpenBCI GUI can connect through the dongle at any time to look at the live signal, without affecting the recording.

It is based on the stock OpenBCI `DefaultBoard` firmware (OpenBCI_32bit_Library v3.1.x).

## What is different from the stock firmware

- **Recording starts at power-on.** No GUI and no dongle are needed. Recording stops when the board is powered off.
- **The GUI only controls the live view.** Starting or stopping a stream in the GUI switches the radio output on or off. It never stops the recording or closes the SD file. Losing the dongle connection has no effect on the recording.
- **Sequential file names.** Recordings are saved as `EXG00001.TXT`, `EXG00002.TXT`, and so on. The firmware never overwrites an existing file.
- **A log file.** `EXGLOG.TXT` lists every recording file that was created. The next file number is taken from the last entry in this log.
- **Fixed settings.** The sample rate is locked to 250 Hz, and the SD commands of the GUI (file length, close file) are ignored.

## Folder contents

| File | Purpose |
|---|---|
| `nEEGlace_Firmware/nEEGlace_Firmware.ino` | Main sketch: start-up, GUI command handling, LED |
| `nEEGlace_Firmware/SD_Card_Stuff.ino` | SD recording, file naming, log file |

Both files must stay together in a folder called `nEEGlace_Firmware`, otherwise the Arduino IDE will not open the sketch.

## Files on the SD card

The card must be formatted as FAT32 (or FAT16).

### Recording files: `EXGnnnnn.TXT`

- The number is one higher than the last file listed in `EXGLOG.TXT`. Numbering therefore continues when recordings are moved off the card, as long as the log stays on it. On a card without a log, numbering starts at `EXG00001.TXT`.
- See [Keeping the numbering in sync](#keeping-the-numbering-in-sync-with-the-bela) for how to set the number back.
- Each file is created at its full length when recording starts (about 200 MB for 4 hours with 8 channels). A shorter recording still shows the full file size; the unused rest is empty.
- When a file is full after 4 hours, the next file starts automatically. There is a short gap in the data (up to a few seconds) while the new file is prepared.
- The data format is the stock OpenBCI SD format (hexadecimal text), so the usual conversion tools work. Each line holds the sample counter, the channel values and, when available, the accelerometer values.
- Lines that start with `%` are event markers written by the firmware. The number after the label is the time since power-on in milliseconds, in hexadecimal.

| Marker | Meaning |
|---|---|
| `%REC_START` | File opened (at power-on or after the previous file was full) |
| `%GUI_ON` / `%GUI_OFF` | Live stream started / stopped in the GUI |
| `%CFG_x` / `%CFG_END` | Recording paused briefly to apply GUI command `x`, then resumed |

### Log file: `EXGLOG.TXT`

One line is added for every recording file, at the moment the file is created:

```
% nEEGlace Cyton recording log, one line per recording file
% file, part, ms_since_power_on, sample_rate_hz, channels
EXG00001.TXT, 1, 412, 250, 8
EXG00002.TXT, 1, 409, 250, 8
EXG00003.TXT, 2, 14400431, 250, 8
```

| Column | Meaning |
|---|---|
| `file` | Name of the recording file |
| `part` | `1` for the first file after power-on; `2`, `3`, ... for the files that follow when a file is full. Every `1` marks a new session. |
| `ms_since_power_on` | Time since the board was switched on, in milliseconds |
| `sample_rate_hz` | Sample rate |
| `channels` | 8, or 16 with a Daisy module |

**No date or time of day.** The Cyton has no real-time clock and no backup battery, so it does not know the date or time. The date and time of a recording have to come from another source, for example the Bela.

The log is never cleared by the firmware, and deleting recording files does not remove their log lines.

## Keeping the numbering in sync with the Bela

The Bela names its files with the same numbers (`AUD00001`, ...), so that `EXG` and `AUD` files with the same number belong together. If one device made a file that the other did not, the numbers no longer match. To bring them back in sync:

1. Delete the extra recording file from the card.
2. Open `EXGLOG.TXT` in a text editor, delete the line of that file (the last line) and save.

The next recording then gets the number after the last line that is left in the log.

How the firmware picks the number in special cases:

| Situation | Next file |
|---|---|
| Recording file deleted, log not changed | Number after the last log line. The deleted number is not used again. |
| Log line deleted, but the file with the next number is still on the card | Number after the highest `EXGnnnnn.TXT` on the card, so that nothing is overwritten |
| `EXGLOG.TXT` deleted or empty | Number after the highest `EXGnnnnn.TXT` on the card, or `EXG00001.TXT` if there are none. A new log is started. |

Note that one long session produces more than one file: when a file is full (after 4 hours by default), the next number is used. If the Bela writes a single file per session, set the file length longer than the longest session (see [Changing settings](#changing-settings)).

## Triggers

Triggers from the Bela (digital pin D0) are connected to the channel 8 input of the Cyton and are recorded as channel 8 in the recording file. The firmware does nothing special with this channel.

## LED

| Blue LED | Meaning |
|---|---|
| On | Recording to the SD card |
| Blinking fast | SD problem: no card, card full or card not readable. The live view in the GUI still works. |

## How to flash the firmware

### What you need

- OpenBCI Cyton board with battery
- OpenBCI USB dongle
- Arduino IDE 1.8.x (1.8.19 recommended). Arduino IDE 2.x is not supported by OpenBCI for this.

### 1. Install the libraries (first time only)

In the Arduino IDE, open **Sketch > Include Library > Manage Libraries**, search for `OpenBCI` and install:

- `OpenBCI_32bit_Library`
- `OpenBCI_32bit_SD`
- `OpenBCI_Wifi_Master`

### 2. Install the board package (first time only)

1. Open **File > Preferences** and add this address to **Additional Boards Manager URLs**:
   `https://github.com/chipKIT32/chipKIT-core/raw/master/package_chipkit_index.json`
2. Open **Tools > Board > Boards Manager**, search for `chipKIT` and install version **1.3.1**. OpenBCI reports that newer versions can produce a firmware that does not run correctly.

This firmware was checked to compile with chipKIT core 1.3.1, OpenBCI_32bit_Library 3.1.5, OpenBCI_32bit_SD 2.0.0 and OpenBCI_Wifi_Master 1.0.1.

### 3. Open the sketch

Open `nEEGlace_Firmware/nEEGlace_Firmware.ino`. `SD_Card_Stuff.ino` opens as a second tab.

### 4. Select board and port

1. Set the switch on the dongle to **GPIO6** (not RESET).
2. Plug the dongle into the computer.
3. Select **Tools > Board > OpenBCI 32**.
4. Select the dongle under **Tools > Port** (macOS: `/dev/cu.usbserial-DN...`, Windows: a COM port).

### 5. Put the Cyton into bootloader mode

1. Switch the Cyton **off**.
2. Press and hold both the **RST** and **PROG** buttons.
3. Switch the Cyton **on** (PC position).
4. Release **RST** while still holding **PROG**.
5. Release **PROG**.

The blue LED now blinks. If it does not, repeat the steps.

### 6. Upload

Press the **Upload** button in the Arduino IDE and keep the board close to the dongle until the IDE reports that the upload is done.

### 7. Check that it worked

1. Switch the Cyton off, insert a formatted SD card and switch it on again.
2. The blue LED should stay on after a few seconds (the first seconds are used to prepare the file).
3. Wait about a minute, switch the board off and read the card on a computer. It should contain `EXG00001.TXT` and `EXGLOG.TXT`.
4. Optional: connect with the OpenBCI GUI through the dongle and start a session to see the live signal.

To go back to the stock firmware, upload **File > Examples > OpenBCI_32bit_Library > DefaultBoard** in the same way.

## Changing settings

These are at the top of `nEEGlace_Firmware.ino`:

| Setting | Default | Meaning |
|---|---|---|
| `SD_FILE_SIZE_CMD` | `'J'` (4 h) | Length of one recording file: `'G'` 1 h, `'H'` 2 h, `'J'` 4 h, `'K'` 12 h, `'L'` 24 h. Longer files take longer to prepare at power-on. |
| `FILE_PREFIX` | `"EXG"` | First three characters of the file names. Must be exactly three upper-case characters. |
| `LOG_FILE_NAME` | `"EXGLOG.TXT"` | Name of the log file |
| `SD_EVENT_MARKERS` | `true` | Write the `%` event lines into the recording files |

## Troubleshooting

| Problem | What to do |
|---|---|
| Upload fails with `No Target Found` | Unplug the dongle and switch the Cyton off. Plug the dongle in, switch the Cyton on, put it into bootloader mode again and retry. |
| Upload fails with `Program Flash Failed` | Keep board and dongle close together, close other programs and retry. |
| Compile error about `Board_Defs.h` (Linux) | Copy all files from the chipKIT folder `variants/openbci/` into `cores/pic32/`. |
| LED blinks after power-on | No SD card, card full, or card not formatted as FAT32/FAT16. |
| No new file on the card | Check that the card has enough free, unfragmented space for a full-length file (about 200 MB for 4 h). Formatting the card fixes fragmentation. |
