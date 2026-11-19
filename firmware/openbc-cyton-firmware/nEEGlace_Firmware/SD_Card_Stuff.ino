/*
 * SD card recording for nEEGlace
 * Adapted from OpenBCI DefaultBoard/SD_Card_Stuff.ino (v3.1.x).
 *
 * Changes from stock:
 *  - No sdProcessChar(): the GUI cannot open/close files. The firmware opens
 *    a file at power-on (startSdRecording) and a new one when a file is full.
 *  - File names: EXG00001.TXT, EXG00002.TXT, ... The number is one higher
 *    than the last file listed in EXGLOG.TXT, so the sequence continues
 *    after recordings were moved off the card, and it can be set back by
 *    removing the last line(s) of the log. Without a usable log entry, or
 *    if that name already exists, the number after the highest EXGnnnnn.TXT
 *    on the card is used. Files are never overwritten (stock firmware
 *    deletes an existing file with the same name).
 *  - EXGLOG.TXT: one line is appended for every recording file, at the
 *    moment the file is created (see writeLogEntry). The Cyton has no
 *    real-time clock, so the log holds the time since power-on, not the
 *    date and time of day.
 *  - No serial output and no blocking LED blinks (the radio link may be
 *    shared with a GUI session; LED is handled in the main sketch).
 *  - sdEvent() writes one-line '%' markers into the data file.
 *  - Data line format is unchanged, so existing SD conversion tools work.
 */

#define BLOCK_5MIN    16890
#define BLOCK_15MIN  (BLOCK_5MIN*3)
#define BLOCK_30MIN  (BLOCK_15MIN*2)
#define BLOCK_1HR    (BLOCK_30MIN*2)
#define BLOCK_2HR    (BLOCK_1HR*2)
#define BLOCK_4HR    (BLOCK_1HR*4)
#define BLOCK_12HR   (BLOCK_1HR*12)
#define BLOCK_24HR   (BLOCK_1HR*24)

#define OVER_DIM      20 // make room for up to 20 write-time overruns

uint32_t blockCounter = 0;

uint32_t BLOCK_COUNT;
SdFile openfile;
Sd2Card card(&board.spi, SD_SS);
SdVolume volume;
SdFile root;
uint8_t* pCache;                 // block buffer that is written to the card
uint32_t MICROS_PER_BLOCK = 2000; // block writes longer than this are flagged
uint32_t bgnBlock, endBlock;     // file extent
int byteCounter = 0;             // position in the 512-byte cache
boolean cardInit = false;
boolean fileIsOpen = false;
uint8_t BLOCK_DIV = 1;
uint16_t filePart = 0;           // recording files created since power-on

struct {
  uint32_t block;
  uint32_t micro;
} over[OVER_DIM];

uint32_t overruns;
uint32_t maxWriteTime;
uint32_t minWriteTime;
uint32_t t;                      // file start time, then total file time

prog_char samplingFreq[] PROGMEM = {"\n%SamplingFreq:\n"};  // 16
prog_char elapsedTime[] PROGMEM = {"%Total time mS:\n"};    // 17
prog_char minTime[] PROGMEM = {"%min Write time uS:\n"};    // 20
prog_char maxTime[] PROGMEM = {"%max Write time uS:\n"};    // 20
prog_char overNum[] PROGMEM = {"%Over:\n"};                 //  7
prog_char blockTime[] PROGMEM = {"%block, uS\n"};           // 11


// ---------------------------------------------------------------------------
// Called at power-on and whenever the current file is full.
// ---------------------------------------------------------------------------
void startSdRecording() {
  // File length is given in blocks for 16 channels; halve it for 8 channels.
  BLOCK_DIV = board.daisyPresent ? 1 : 2;

  SDfileOpen = setupSDcard(SD_FILE_SIZE_CMD);
  sdError = !SDfileOpen;
  if (SDfileOpen) {
    sdEvent("REC_START");
  }
}


boolean setupSDcard(char limit) {

  if (!cardInit) {
    if (!card.init(SPI_FULL_SPEED, SD_SS)) {
      board.csHigh(SD_SS);
      return false;              // no card / wiring problem
    }
    if (!volume.init(card)) {
      board.csHigh(SD_SS);
      return false;              // not FAT16/FAT32
    }
    cardInit = true;
  }

  switch (limit) {
    case 'a': BLOCK_COUNT = 512 / BLOCK_DIV; break;
    case 'A': BLOCK_COUNT = BLOCK_5MIN / BLOCK_DIV; break;
    case 'S': BLOCK_COUNT = BLOCK_15MIN / BLOCK_DIV; break;
    case 'F': BLOCK_COUNT = BLOCK_30MIN / BLOCK_DIV; break;
    case 'G': BLOCK_COUNT = BLOCK_1HR / BLOCK_DIV; break;
    case 'H': BLOCK_COUNT = BLOCK_2HR / BLOCK_DIV; break;
    case 'J': BLOCK_COUNT = BLOCK_4HR / BLOCK_DIV; break;
    case 'K': BLOCK_COUNT = BLOCK_12HR / BLOCK_DIV; break;
    case 'L': BLOCK_COUNT = BLOCK_24HR / BLOCK_DIV; break;
    default:  BLOCK_COUNT = BLOCK_4HR / BLOCK_DIV; break;
  }

  if (!root.isOpen()) {
    if (!root.openRoot(volume)) {
      cardInit = false;
      board.csHigh(SD_SS);
      return false;
    }
  }

  if (!chooseFileName()) {        // card already holds EXG99999.TXT
    board.csHigh(SD_SS);
    return false;
  }

  if (!openfile.createContiguous(root, currentFileName, BLOCK_COUNT * 512UL)) {
    cardInit = false;             // card full or fragmented
    board.csHigh(SD_SS);
    return false;
  }
  if (!openfile.contiguousRange(&bgnBlock, &endBlock)) {
    cardInit = false;
    board.csHigh(SD_SS);
    return false;
  }

  // The log line has to be written here: after card.writeStart() the card
  // only accepts the data blocks of the recording file until it is closed.
  filePart++;
  writeLogEntry();

  pCache = (uint8_t*)volume.cacheClear();

  if (!card.erase(bgnBlock, endBlock)) {
    cardInit = false;
    board.csHigh(SD_SS);
    return false;
  }
  if (!card.writeStart(bgnBlock, BLOCK_COUNT)) {
    cardInit = false;
    board.csHigh(SD_SS);
    return false;
  }
  board.csHigh(SD_SS);            // release the SPI bus for the ADS

  fileIsOpen   = true;
  overruns     = 0;
  maxWriteTime = 0;
  minWriteTime = 65000;
  byteCounter  = 0;
  blockCounter = 0;
  t = millis();
  return fileIsOpen;
}


// Reads the file number from a name that starts with FILE_PREFIX followed by
// 5 digits (EXG00012...). Returns false if the name does not have this form.
boolean parseFileNumber(const uint8_t* name, uint32_t* number) {
  if (memcmp(name, FILE_PREFIX, 3) != 0) return false;
  uint32_t num = 0;
  for (uint8_t i = 3; i < 8; i++) {
    if (name[i] < '0' || name[i] > '9') return false;   // e.g. EXGLOG.TXT
    num = num * 10 + (name[i] - '0');
  }
  *number = num;
  return true;
}


// Returns the number of the last recording file listed in EXGLOG.TXT,
// 0 if there is no log or no entry in it. Only the end of the log is read.
#define LOG_TAIL_BYTES 256
uint32_t lastFileNumberInLog() {
  SdFile logFile;
  if (!logFile.open(&root, LOG_FILE_NAME, O_READ)) return 0;

  uint32_t size  = logFile.fileSize();
  uint32_t start = size > LOG_TAIL_BYTES ? size - LOG_TAIL_BYTES : 0;
  uint8_t buf[LOG_TAIL_BYTES];
  int16_t n = 0;
  if (logFile.seekSet(start)) n = logFile.read(buf, LOG_TAIL_BYTES);
  logFile.close();

  uint32_t last = 0;
  for (int16_t i = 0; i + 8 <= n; i++) {
    // entries start at the beginning of a line
    boolean lineStart = (i == 0) ? (start == 0)
                                 : (buf[i - 1] == '\n' || buf[i - 1] == '\r');
    uint32_t num;
    if (lineStart && parseFileNumber(buf + i, &num)) last = num;
  }
  return last;
}


// Returns the highest number NNNNN of the EXGNNNNN.TXT files in the card's
// root folder, 0 if there are none.
uint32_t highestFileNumberOnCard() {
  uint32_t highest = 0;
  dir_t d;
  root.rewind();
  while (root.readDir(&d) > 0) {
    // d.name is the 8.3 name without the dot: 8 chars name + 3 chars extension
    if (!DIR_IS_FILE(&d)) continue;
    if (memcmp(d.name + 8, "TXT", 3) != 0) continue;
    uint32_t num;
    if (parseFileNumber(d.name, &num) && num > highest) highest = num;
  }
  return highest;
}


// Writes EXGNNNNN.TXT for the given number into currentFileName.
void buildFileName(uint32_t num) {
  uint8_t p = 0;
  for (uint8_t i = 0; i < 3; i++) currentFileName[p++] = FILE_PREFIX[i];
  uint32_t div = 10000;
  for (uint8_t i = 0; i < 5; i++) {
    currentFileName[p++] = '0' + (num / div) % 10;
    div /= 10;
  }
  currentFileName[p++] = '.';
  currentFileName[p++] = 'T';
  currentFileName[p++] = 'X';
  currentFileName[p++] = 'T';
  currentFileName[p]   = '\0';
}


// Chooses the name of the next recording file.
//  1) last file listed in EXGLOG.TXT + 1
//  2) if there is no log entry, or that file already exists on the card:
//     highest EXGNNNNN.TXT on the card + 1 (EXG00001.TXT on an empty card)
boolean chooseFileName() {
  uint32_t num = lastFileNumberInLog();
  if (num > 0 && num < 99999UL) {
    buildFileName(num + 1);
    SdFile probe;
    if (!probe.open(&root, currentFileName, O_READ)) {
      return true;                // name is free
    }
    probe.close();
  }

  num = highestFileNumberOnCard() + 1;
  if (num > 99999UL) return false;
  buildFileName(num);
  return true;
}


// Writes a decimal number into buf, returns the position after the last digit.
char* putDec(char* buf, uint32_t value) {
  char tmp[10];
  uint8_t n = 0;
  do {
    tmp[n++] = '0' + value % 10;
    value /= 10;
  } while (value > 0);
  while (n > 0) *buf++ = tmp[--n];
  return buf;
}


// Appends one line to EXGLOG.TXT for the recording file that was just created:
//   file, part, ms_since_power_on, sample_rate_hz, channels
//   EXG00001.TXT, 1, 412, 250, 8
// part = 1 for the first file after power-on, 2, 3, ... for the files that
// follow when a file is full. A failure here never stops the recording.
void writeLogEntry() {
  SdFile logFile;
  if (!logFile.open(&root, LOG_FILE_NAME, O_CREAT | O_RDWR | O_APPEND)) return;

  uint32_t size = logFile.fileSize();
  if (size == 0) {
    logFile.write("% nEEGlace Cyton recording log, one line per recording file\r\n");
    logFile.write("% file, part, ms_since_power_on, sample_rate_hz, channels\r\n");
  } else {
    // If the log was edited on a computer it may not end with a line break.
    uint8_t lastChar = '\n';
    if (logFile.seekSet(size - 1)) logFile.read(&lastChar, 1);
    if (lastChar != '\n') logFile.write("\r\n");
  }

  char line[48];
  char* p = line;
  for (uint8_t i = 0; currentFileName[i] != '\0'; i++) *p++ = currentFileName[i];
  *p++ = ','; *p++ = ' ';
  p = putDec(p, filePart);
  *p++ = ','; *p++ = ' ';
  p = putDec(p, millis());
  *p++ = ','; *p++ = ' ';
  p = putDec(p, String(board.getSampleRate()).toInt());
  *p++ = ','; *p++ = ' ';
  p = putDec(p, board.daisyPresent ? 16 : 8);
  *p++ = '\r'; *p++ = '\n';
  *p = '\0';
  logFile.write(line);

  logFile.close();
}


boolean closeSDfile() {
  if (fileIsOpen) {
    board.csLow(SD_SS);
    card.writeStop();
    openfile.close();
    board.csHigh(SD_SS);
    fileIsOpen = false;
  }
  return fileIsOpen;
}


// Writes one line marker: %LABEL <millis in hex>
void sdEvent(const char* label) {
  if (!SD_EVENT_MARKERS || !SDfileOpen) return;
  sdPutByte('%');
  for (uint8_t i = 0; label[i] != '\0'; i++) sdPutByte(label[i]);
  sdPutByte(' ');
  convertToHex(millis(), 7, false);   // ends the line with '\n'
}

// All data bytes go through here. Once the file has been closed (it can
// close in the middle of a sample when the last block is written), further
// bytes are dropped: pCache is the SD volume's shared cache, and writing into
// it after close could corrupt the directory when the next file is created.
void sdPutByte(uint8_t b) {
  if (!fileIsOpen) return;
  pCache[byteCounter] = b;
  byteCounter++;
  if (byteCounter == 512) {
    writeCache();
  }
}


void writeDataToSDcard(byte sampleNumber) {
  boolean addComma = true;
  // 8 bit sample counter
  convertToHex(sampleNumber, 1, addComma);
  // 24 bit channel data
  for (int currentChannel = 0; currentChannel < 8; currentChannel++) {
    convertToHex(board.boardChannelDataInt[currentChannel], 5, addComma);
    if (board.daisyPresent == false) {
      if (currentChannel == 6) {
        addComma = false;
        if (addAuxToSD || addAccelToSD) { addComma = true; }
      }
    }
  }

  if (board.daisyPresent) {
    for (int currentChannel = 0; currentChannel < 8; currentChannel++) {
      convertToHex(board.daisyChannelDataInt[currentChannel], 5, addComma);
      if (currentChannel == 6) {
        addComma = false;
        if (addAuxToSD || addAccelToSD) { addComma = true; }
      }
    }
  }

  if (addAuxToSD == true) {
    for (int currentChannel = 0; currentChannel < 3; currentChannel++) {
      convertToHex(board.auxData[currentChannel], 3, addComma);
      if (currentChannel == 1) addComma = false;
    }
    addAuxToSD = false;
  } else if (addAccelToSD == true) {
    for (int currentChannel = 0; currentChannel < 3; currentChannel++) {
      convertToHex(board.axisData[currentChannel], 3, addComma);
      if (currentChannel == 1) addComma = false;
    }
    addAccelToSD = false;
  }
}


void writeCache() {
  if (!fileIsOpen) {
    byteCounter = 0;
    return;
  }
  if (blockCounter > BLOCK_COUNT) {
    blockCounter = 0;
    return;
  }

  uint32_t tw = micros();
  board.csLow(SD_SS);
  card.writeData(pCache);
  board.csHigh(SD_SS);
  tw = micros() - tw;
  if (tw > maxWriteTime) maxWriteTime = tw;
  if (tw < minWriteTime) minWriteTime = tw;
  if (tw > MICROS_PER_BLOCK) {
    if (overruns < OVER_DIM) {
      over[overruns].block = blockCounter;
      over[overruns].micro = tw;
    }
    overruns++;
  }

  byteCounter = 0;
  blockCounter++;

  if (blockCounter == BLOCK_COUNT - 1) {
    t = millis() - t;
    writeFooter();
  }

  if (blockCounter == BLOCK_COUNT) {
    // File full. loop() sees SDfileOpen == false and opens the next file.
    SDfileOpen = closeSDfile();
  }
}


void writeFooter() {
  for (int i = 0; i < 16; i++) {
    pCache[byteCounter] = pgm_read_byte_near(samplingFreq + i);
    byteCounter++;
  }
  String daqFreq = board.getSampleRate();
  convertToHex(daqFreq.toInt(), 4, false);

  for (int i = 0; i < 17; i++) {
    pCache[byteCounter] = pgm_read_byte_near(elapsedTime + i);
    byteCounter++;
  }
  convertToHex(t, 7, false);

  for (int i = 0; i < 20; i++) {
    pCache[byteCounter] = pgm_read_byte_near(minTime + i);
    byteCounter++;
  }
  convertToHex(minWriteTime, 7, false);

  for (int i = 0; i < 20; i++) {
    pCache[byteCounter] = pgm_read_byte_near(maxTime + i);
    byteCounter++;
  }
  convertToHex(maxWriteTime, 7, false);

  for (int i = 0; i < 7; i++) {
    pCache[byteCounter] = pgm_read_byte_near(overNum + i);
    byteCounter++;
  }
  convertToHex(overruns, 7, false);

  for (int i = 0; i < 11; i++) {
    pCache[byteCounter] = pgm_read_byte_near(blockTime + i);
    byteCounter++;
  }

  if (overruns) {
    uint8_t n = overruns > OVER_DIM ? OVER_DIM : overruns;
    for (uint8_t i = 0; i < n; i++) {
      convertToHex(over[i].block, 7, true);
      convertToHex(over[i].micro, 7, false);
    }
  }

  for (int i = byteCounter; i < 512; i++) {
    pCache[i] = 0;
  }

  writeCache();
}


// Converts a value to ASCII hex in the SD cache, followed by ',' or '\n'.
void convertToHex(long rawData, int numNibbles, boolean useComma) {
  for (int currentNibble = numNibbles; currentNibble >= 0; currentNibble--) {
    byte nibble = (rawData >> currentNibble * 4) & 0x0F;
    if (nibble > 9) {
      nibble += 55;
    } else {
      nibble += 48;
    }
    sdPutByte(nibble);
  }
  sdPutByte(useComma ? ',' : '\n');
}
