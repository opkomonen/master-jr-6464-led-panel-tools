/*
 * Master JR 6464 LED backpack — ESP32 / NimBLE control
 *
 * Port of ledpanel_control.py. Protocol per PROTOCOL.md:
 *   AA 55 FF FF | len(2) | seq(2) | C1 | major | minor | payload | cksum(2)
 *
 * Target: NimBLE-Arduino 2.x (pinned in platformio.ini). For 1.4.x see
 * PORTING NOTES at the bottom.
 *
 * Design: connects once and HOLDS the link. Cues are
 * single frames on an already-open connection, so a cue costs milliseconds
 * instead of a connection setup that can take a second and occasionally
 * fails. Reconnect is handled in the background by loop().
 */

#include <Arduino.h>
#include <esp_system.h>
#include <NimBLEDevice.h>
#include <TFT_eSPI.h>
#include <OneButton.h>
#include "name_renderer.h"
#include "ystp01_encoder.h"

// ---------------------------------------------------------------- config

// Advertised BLE name of your panel. Rebrands typically follow the pattern
// YS62xxxxxxxxL, where the digits are per-unit. Scan with nRF Connect or
// another BLE scanner, then replace this placeholder with your panel name.
static const char* TARGET_NAME = "YS62XXXXXXXXL";

static const uint8_t PIN_BTN_PREV = 0;   // same physical button used for bootloader entry
static const uint8_t PIN_BTN_NEXT = 47;
static const uint8_t LAST_NAME_BANK = 2;
static const uint8_t FULL_NAME_BANK = 3;

static uint8_t g_currentProgram = LAST_NAME_BANK;
static bool g_displayOn = true;   // local-only tracking, same caveat as g_currentProgram — see gallery ui section

enum class ConnState { Connecting, Connected, Disconnected };
static ConnState g_connState = ConnState::Connecting;

static void updateDisplay();

static const NimBLEUUID SVC_UUID     ("0000fff0-0000-1000-8000-00805f9b34fb");
static const NimBLEUUID CHR_WRITE    ("0000fff2-0000-1000-8000-00805f9b34fb"); // write-no-rsp
static const NimBLEUUID CHR_INDICATE ("0000fff1-0000-1000-8000-00805f9b34fb"); // indicate

// Largest frame is select-program at 76 bytes. MTU must exceed that + 3 for
// the ATT header. This is the single most important line in the file.
static const uint16_t REQUESTED_MTU = 128;

static const uint32_t SCAN_MS  = 5000;
static const uint32_t RETRY_MS = 3000;
static const uint32_t ACK_RETRY_MS = 500;   // resend interval while a command is unacked
static const uint32_t PANEL_ALTERNATE_MS = 2500;
static const uint16_t IMAGE_SCRATCH_BANK = LAST_NAME_BANK;

static const PersonName ROSTER[] = {
    {"Ada", "Lovelace"},
    {"Annie", "Easley"},
    {"Grace", "Hopper"},
    {"Hedy", "Lamarr"},
    {"Katherine", "Johnson"},
    {"Margaret", "Hamilton"},
    {"Mary", "Jackson"},
    {"Radia", "Perlman"},
};
static const uint8_t ROSTER_COUNT = sizeof(ROSTER) / sizeof(ROSTER[0]);

static uint8_t g_rosterIndex = 0;
static bool g_uploadRequested = false;
static bool g_uploading = false;
static bool g_namePairReady = false;
static bool g_showingFullName = false;
static bool g_buttonsEnabled = true;
static bool g_alternationEnabled = true;
static bool g_ackRetryEnabled = true;
static bool g_displayUpdateRequested = false;
static uint32_t g_nextAlternateAt = 0;
static String g_statusText = "booting";
RTC_DATA_ATTR static uint32_t g_bootCount = 0;
static bool g_bleEnabled = true;
static const char* g_lastResetReasonText = "unknown";

// ----------------------------------------------------------- frame build

static uint16_t g_seq = 1;

static const char* resetReasonText(esp_reset_reason_t reason) {
    switch (reason) {
        case ESP_RST_POWERON: return "power-on";
        case ESP_RST_EXT: return "external";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "int-wdt";
        case ESP_RST_TASK_WDT: return "task-wdt";
        case ESP_RST_WDT: return "other-wdt";
        case ESP_RST_DEEPSLEEP: return "deepsleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_SDIO: return "sdio";
        default: return "unknown";
    }
}

// Frame is 13 bytes of envelope + payload. Returns bytes written.
// The device does not appear to strictly validate sequence numbers, but this
// implementation increments them per command for cleaner diagnostics.
static size_t buildFrame(uint8_t* out, uint8_t major, uint8_t minor,
                         const uint8_t* payload, size_t payloadLen) {
    size_t i = 0;
    out[i++] = 0xAA; out[i++] = 0x55; out[i++] = 0xFF; out[i++] = 0xFF;

    // len counts seq..checksum inclusive — the checksum IS included.
    const uint16_t len = 2 + 1 + 1 + 1 + payloadLen + 2;
    out[i++] = (uint8_t)(len & 0xFF);
    out[i++] = (uint8_t)(len >> 8);

    out[i++] = (uint8_t)(g_seq & 0xFF);
    out[i++] = (uint8_t)(g_seq >> 8);
    g_seq++;

    out[i++] = 0xC1;
    out[i++] = major;
    out[i++] = minor;

    memcpy(out + i, payload, payloadLen);
    i += payloadLen;

    // Additive 16-bit sum over every preceding byte, magic and len included.
    uint16_t sum = 0;
    for (size_t k = 0; k < i; k++) sum += out[k];
    out[i++] = (uint8_t)(sum & 0xFF);
    out[i++] = (uint8_t)(sum >> 8);

    return i;
}

// major=0x02 minor=0x04, payload 02 00 <state>
static size_t frameDisplayPower(uint8_t* out, bool on) {
    const uint8_t payload[3] = { 0x02, 0x00, (uint8_t)(on ? 0x01 : 0x00) };
    return buildFrame(out, 0x02, 0x04, payload, sizeof(payload));
}

// major=0x02 minor=0x36, payload 3E 01 <index0> 00 <59-byte table>
// programId is 1-based to match the app UI; index0 on the wire is 0-based.
//
// The 0x3E is a sub-length: 62 bytes follow it. The 59-byte table is an
// identity ramp 0x01..0x3B in every captured frame; suspected play-order
// table (see PROTOCOL.md). Replicated verbatim because that's what works.
static size_t frameSelectProgram(uint8_t* out, uint8_t programId) {
    uint8_t payload[63];
    payload[0] = 0x3E;
    payload[1] = 0x01;
    payload[2] = (uint8_t)(programId - 1);
    payload[3] = 0x00;
    for (uint8_t i = 0; i < 59; i++) payload[4 + i] = i + 1;
    return buildFrame(out, 0x02, 0x36, payload, sizeof(payload));
}

// ------------------------------------------------------------ ble client

static NimBLEClient*               g_client = nullptr;
static NimBLERemoteCharacteristic* g_write  = nullptr;
static bool                        g_ready  = false;
static uint32_t                    g_nextAttempt = 0;

// A "write without response" returning true only means the local BLE stack
// accepted the packet for transmission — NOT that the panel received or
// acted on it (confirmed the hard way: a write sent right as the link was
// dying reported success, updated the display, but never reached the
// panel). The ack indication echoing our own seq back is the only genuine
// confirmation, so display-affecting state changes are applied there, not
// at the point of sending.
static bool     g_pendingActive     = false;
static uint16_t g_pendingSeq        = 0;   // 0 = nothing pending
static uint8_t  g_pendingProgram    = 0;   // 0 = no pending program change
static int8_t   g_pendingDisplayOn  = -1;  // -1 = no pending power change
static uint8_t  g_pendingFrame[96];        // exact bytes to resend — 96 covers the largest (select-program) frame
static size_t   g_pendingFrameLen   = 0;
static uint32_t g_pendingSentAt     = 0;
static uint8_t  g_rawFrame[1024];
static size_t   g_rawFrameExpected  = 0;
static size_t   g_rawFrameLen       = 0;
static uint8_t  g_ackStream[96];
static size_t   g_ackStreamLen      = 0;

static void clearPending() {
    g_pendingActive = false;
    g_pendingSeq = 0;
    g_pendingProgram = 0;
    g_pendingDisplayOn = -1;
    g_pendingFrameLen = 0;
}

static void requestDisplayUpdate() {
    g_displayUpdateRequested = true;
}

static uint32_t fnv1a32(const uint8_t* data, size_t len) {
    uint32_t hash = 2166136261UL;
    for (size_t i = 0; i < len; i++) {
        hash ^= data[i];
        hash *= 16777619UL;
    }
    return hash;
}

static void printState(const char* tag) {
    Serial.printf(
        "[state] tag=%s boot=%lu reset=%s conn=%d ready=%u mtu=%d current=%u "
        "ble=%u pending=%u pendingSeq=%u pendingProgram=%u uploadRequested=%u uploading=%u "
        "pairReady=%u showingFull=%u buttons=%u alt=%u ackRetry=%u roster=%u/%u first=%s last=%s status=%s\n",
        tag,
        (unsigned long)g_bootCount,
        g_lastResetReasonText,
        (int)g_connState,
        g_ready ? 1 : 0,
        g_client ? g_client->getMTU() : 0,
        g_currentProgram,
        g_bleEnabled ? 1 : 0,
        g_pendingActive ? 1 : 0,
        g_pendingSeq,
        g_pendingProgram,
        g_uploadRequested ? 1 : 0,
        g_uploading ? 1 : 0,
        g_namePairReady ? 1 : 0,
        g_showingFullName ? 1 : 0,
        g_buttonsEnabled ? 1 : 0,
        g_alternationEnabled ? 1 : 0,
        g_ackRetryEnabled ? 1 : 0,
        g_rosterIndex + 1,
        ROSTER_COUNT,
        ROSTER[g_rosterIndex].first,
        ROSTER[g_rosterIndex].last,
        g_statusText.c_str()
    );
}

static void processAckFrame(const uint8_t* frame, size_t len) {
    if (len < 8 || frame[0] != 0xAA || frame[1] != 0x55 || frame[2] != 0xFF || frame[3] != 0xFF) return;
    uint16_t ackSeq = frame[6] | (frame[7] << 8);
    if (g_pendingSeq == 0 || ackSeq != g_pendingSeq) return;

    if (g_pendingProgram != 0)   g_currentProgram = g_pendingProgram;
    if (g_pendingDisplayOn >= 0) g_displayOn = (g_pendingDisplayOn == 1);
    clearPending();
    requestDisplayUpdate();
}

static size_t ackMagicPrefixLen(const uint8_t* data, size_t len) {
    static const uint8_t magic[4] = {0xAA, 0x55, 0xFF, 0xFF};
    size_t maxPrefix = min(len, (size_t)3);
    for (size_t prefixLen = maxPrefix; prefixLen > 0; prefixLen--) {
        bool matches = true;
        for (size_t idx = 0; idx < prefixLen; idx++) {
            if (data[len - prefixLen + idx] != magic[idx]) {
                matches = false;
                break;
            }
        }
        if (matches) return prefixLen;
    }
    return 0;
}

static void discardAckBytes(size_t count) {
    if (count >= g_ackStreamLen) {
        g_ackStreamLen = 0;
        return;
    }
    memmove(g_ackStream, g_ackStream + count, g_ackStreamLen - count);
    g_ackStreamLen -= count;
}

static void processAckBytes(const uint8_t* data, size_t len) {
    if (len > sizeof(g_ackStream)) {
        data += len - sizeof(g_ackStream);
        len = sizeof(g_ackStream);
    }
    if (g_ackStreamLen + len > sizeof(g_ackStream)) {
        discardAckBytes(g_ackStreamLen + len - sizeof(g_ackStream));
    }
    memcpy(g_ackStream + g_ackStreamLen, data, len);
    g_ackStreamLen += len;

    while (g_ackStreamLen > 0) {
        size_t start = 0;
        while (start + 3 < g_ackStreamLen &&
               !(g_ackStream[start] == 0xAA && g_ackStream[start + 1] == 0x55 &&
                 g_ackStream[start + 2] == 0xFF && g_ackStream[start + 3] == 0xFF)) {
            start++;
        }
        if (start + 3 >= g_ackStreamLen) {
            size_t keep = ackMagicPrefixLen(g_ackStream, g_ackStreamLen);
            if (keep > 0) memmove(g_ackStream, g_ackStream + g_ackStreamLen - keep, keep);
            g_ackStreamLen = keep;
            return;
        }
        if (start > 0) discardAckBytes(start);
        if (g_ackStreamLen < 6) return;

        uint16_t declaredLen = g_ackStream[4] | (g_ackStream[5] << 8);
        if (declaredLen < 7 || declaredLen > 64) {
            discardAckBytes(1);
            continue;
        }

        size_t totalLen = 6 + declaredLen;
        if (g_ackStreamLen < totalLen) return;
        processAckFrame(g_ackStream, totalLen);
        discardAckBytes(totalLen);
    }
}

static void onIndication(NimBLERemoteCharacteristic* chr, uint8_t* data,
                         size_t len, bool isNotify) {
    // Acks look like: aa55ffff 0700 <seq> 81 82 00 08 04
    Serial.print("[ind] ");
    for (size_t i = 0; i < len; i++) Serial.printf("%02x", data[i]);
    Serial.println();
    processAckBytes(data, len);
}

class ClientCB : public NimBLEClientCallbacks {
    void onConnect(NimBLEClient* c) override {
        Serial.println("[ble] connected");
    }
    void onDisconnect(NimBLEClient* c, int reason) override {
        Serial.printf("[ble] disconnected, reason %d\n", reason);
        g_ready = false;
        g_write = nullptr;
        g_nextAttempt = millis() + RETRY_MS;
        g_connState = ConnState::Disconnected;
        clearPending();   // whatever was in flight is lost, not just delayed
        requestDisplayUpdate();
    }
};
static ClientCB g_clientCB;

static bool connectPanel() {
    g_connState = ConnState::Connecting;
    updateDisplay();

    NimBLEScan* scan = NimBLEDevice::getScan();
    scan->setActiveScan(true);

    Serial.println("[ble] scanning...");
    NimBLEScanResults results = scan->getResults(SCAN_MS, false);

    const NimBLEAdvertisedDevice* target = nullptr;
    for (int i = 0; i < results.getCount(); i++) {
        const NimBLEAdvertisedDevice* dev = results.getDevice(i);
        if (dev->getName() == TARGET_NAME) { target = dev; break; }
    }
    scan->clearResults();

    if (!target) {
        Serial.println("[ble] panel not found");
        return false;
    }

    if (!g_client) {
        g_client = NimBLEDevice::createClient();
        g_client->setClientCallbacks(&g_clientCB, false);
        g_client->setConnectTimeout(10 * 1000);
    }

    if (!g_client->connect(target)) {
        Serial.println("[ble] connect failed");
        return false;
    }

    NimBLERemoteService* svc = g_client->getService(SVC_UUID);
    if (!svc) {
        Serial.println("[ble] service fff0 missing");
        g_client->disconnect();
        return false;
    }

    g_write = svc->getCharacteristic(CHR_WRITE);
    if (!g_write) {
        Serial.println("[ble] characteristic fff2 missing");
        g_client->disconnect();
        return false;
    }

    // The panel accepts commands without indications, but acks are useful
    // for diagnostics and retry decisions.
    NimBLERemoteCharacteristic* ind = svc->getCharacteristic(CHR_INDICATE);
    if (ind && ind->canIndicate()) ind->subscribe(false, onIndication);

    Serial.printf("[ble] ready, MTU %d\n", g_client->getMTU());
    g_ready = true;
    g_connState = ConnState::Connected;
    updateDisplay();
    return true;
}

// -------------------------------------------------------------- cue API

static bool sendFrame(const uint8_t* frame, size_t len) {
    if (!g_ready || !g_write) {
        Serial.println("[cue] dropped, link not ready");
        return false;
    }
    return g_write->writeValue(frame, len, false);  // false = no response
}

static bool sendFrameChunked(const uint8_t* frame, size_t len) {
    if (!g_ready || !g_write) {
        Serial.println("[upload] dropped, link not ready");
        return false;
    }
    size_t chunkSize = g_client ? (size_t)max((int)g_client->getMTU() - 3, 20) : 20;
    for (size_t offset = 0; offset < len; offset += chunkSize) {
        size_t partLen = min(chunkSize, len - offset);
        if (!g_write->writeValue(frame + offset, partLen, false)) return false;
        delay(20);
    }
    return true;
}

// Sends `frame` and, if the local stack accepted it, records it as the
// in-flight command: exact bytes kept for resending, seq kept for matching
// the eventual ack in onIndication(). Caller still fills in which specific
// field (program/display-power) the ack should apply once it lands.
static bool startPending(const uint8_t* frame, size_t len, uint16_t seq) {
    if (!sendFrame(frame, len)) return false;
    memcpy(g_pendingFrame, frame, len);
    g_pendingFrameLen = len;
    g_pendingSeq = seq;
    g_pendingActive = true;
    g_pendingSentAt = millis();
    updateDisplay();   // swap center to the hourglass
    return true;
}

bool displayPower(bool on) {
    uint16_t seq = g_seq;   // buildFrame() below embeds and then increments this
    uint8_t frame[32];
    size_t len = frameDisplayPower(frame, on);
    bool ok = startPending(frame, len, seq);
    if (ok) g_pendingDisplayOn = on ? 1 : 0;
    return ok;
}

bool selectProgram(uint8_t programId) {
    if (programId < 1) return false;
    uint16_t seq = g_seq;
    uint8_t frame[96];
    size_t len = frameSelectProgram(frame, programId);
    bool ok = startPending(frame, len, seq);
    if (ok) g_pendingProgram = programId;
    return ok;
}

bool uploadSolidRedToScratchBank() {
    static ystp01::Rgb pixels[64 * 64];
    for (size_t idx = 0; idx < 64 * 64; idx++) pixels[idx] = {255, 0, 0};

    Serial.printf("[upload] native solid red -> bank %u\n", IMAGE_SCRATCH_BANK);
    uint16_t seqStart = g_seq;
    auto frames = ystp01::buildUploadFrames(pixels, 64, 64, IMAGE_SCRATCH_BANK, seqStart);
    for (size_t idx = 0; idx < frames.size(); idx++) {
        Serial.printf("[upload] frame %u/%u len=%u\n",
                      (unsigned)(idx + 1), (unsigned)frames.size(), (unsigned)frames[idx].size());
        if (!sendFrameChunked(frames[idx].data(), frames[idx].size())) {
            Serial.println("[upload] frame send failed");
            return false;
        }
        delay(650);
    }
    g_seq = seqStart + frames.size();
    delay(1200);
    return selectProgram(IMAGE_SCRATCH_BANK);
}

static bool uploadRenderedBank(uint8_t bank, const ystp01::Rgb* pixels) {
    uint16_t seqStart = g_seq;
    auto frames = ystp01::buildUploadFrames(pixels, 64, 64, bank, seqStart);
    for (size_t idx = 0; idx < frames.size(); idx++) {
        Serial.printf("[upload] bank %u frame %u/%u len=%u\n",
                      bank, (unsigned)(idx + 1), (unsigned)frames.size(), (unsigned)frames[idx].size());
        if (!sendFrameChunked(frames[idx].data(), frames[idx].size())) return false;
        delay(650);
    }
    g_seq = seqStart + frames.size();
    delay(900);
    return true;
}

static bool uploadCurrentPersonPair() {
    static ystp01::Rgb pixels[64 * 64];
    const PersonName& person = ROSTER[g_rosterIndex];

    g_uploading = true;
    g_namePairReady = false;
    g_statusText = "uploading";
    updateDisplay();

    Serial.printf("[roster] upload %u/%u %s %s\n",
                  g_rosterIndex + 1, ROSTER_COUNT, person.first, person.last);

    renderLastNameImage(person, pixels);
    if (!uploadRenderedBank(LAST_NAME_BANK, pixels)) {
        g_statusText = "upload failed";
        g_uploading = false;
        updateDisplay();
        return false;
    }

    renderFullNameImage(person, pixels);
    if (!uploadRenderedBank(FULL_NAME_BANK, pixels)) {
        g_statusText = "upload failed";
        g_uploading = false;
        updateDisplay();
        return false;
    }

    g_namePairReady = true;
    g_showingFullName = false;
    g_nextAlternateAt = millis() + PANEL_ALTERNATE_MS;
    g_statusText = "ready";
    g_uploading = false;
    updateDisplay();
    return selectProgram(LAST_NAME_BANK);
}

static int hexNibble(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return 10 + ch - 'a';
    if (ch >= 'A' && ch <= 'F') return 10 + ch - 'A';
    return -1;
}

static bool sendRawHexFrame(const String& hex) {
    static uint8_t frame[1024];
    if ((hex.length() % 2) != 0) {
        Serial.println("[rawhex] error odd hex length");
        return false;
    }
    size_t len = hex.length() / 2;
    if (len > sizeof(frame)) {
        Serial.printf("[rawhex] error too long len=%u max=%u\n", (unsigned)len, (unsigned)sizeof(frame));
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        int hi = hexNibble(hex[(unsigned)(i * 2)]);
        int lo = hexNibble(hex[(unsigned)(i * 2 + 1)]);
        if (hi < 0 || lo < 0) {
            Serial.printf("[rawhex] error bad hex at byte=%u\n", (unsigned)i);
            return false;
        }
        frame[i] = (uint8_t)((hi << 4) | lo);
    }
    Serial.printf("[rawhex] sending len=%u fnv=%08lx\n",
                  (unsigned)len, (unsigned long)fnv1a32(frame, len));
    bool ok = sendFrameChunked(frame, len);
    Serial.printf("[rawhex] sent ok=%u\n", ok ? 1 : 0);
    return ok;
}

static bool appendRawHexChunk(const String& hex) {
    if ((hex.length() % 2) != 0) {
        Serial.println("[rawchunk] error odd hex length");
        return false;
    }
    size_t chunkLen = hex.length() / 2;
    if (g_rawFrameLen + chunkLen > sizeof(g_rawFrame) || g_rawFrameLen + chunkLen > g_rawFrameExpected) {
        Serial.printf("[rawchunk] error overflow have=%u chunk=%u expected=%u\n",
                      (unsigned)g_rawFrameLen, (unsigned)chunkLen, (unsigned)g_rawFrameExpected);
        return false;
    }
    for (size_t i = 0; i < chunkLen; i++) {
        int hi = hexNibble(hex[(unsigned)(i * 2)]);
        int lo = hexNibble(hex[(unsigned)(i * 2 + 1)]);
        if (hi < 0 || lo < 0) {
            Serial.printf("[rawchunk] error bad hex at byte=%u\n", (unsigned)i);
            return false;
        }
        g_rawFrame[g_rawFrameLen + i] = (uint8_t)((hi << 4) | lo);
    }
    g_rawFrameLen += chunkLen;
    Serial.printf("[rawchunk] have=%u expected=%u\n", (unsigned)g_rawFrameLen, (unsigned)g_rawFrameExpected);
    return true;
}

static void beginRawFrame(size_t expectedLen) {
    g_rawFrameExpected = min(expectedLen, sizeof(g_rawFrame));
    g_rawFrameLen = 0;
    if (expectedLen > sizeof(g_rawFrame)) {
        Serial.printf("[rawbegin] error too long len=%u max=%u\n", (unsigned)expectedLen, (unsigned)sizeof(g_rawFrame));
        g_rawFrameExpected = 0;
        return;
    }
    Serial.printf("[rawbegin] expected=%u\n", (unsigned)g_rawFrameExpected);
}

static bool sendBufferedRawFrame() {
    if (g_rawFrameExpected == 0 || g_rawFrameLen != g_rawFrameExpected) {
        Serial.printf("[rawsend] error have=%u expected=%u\n", (unsigned)g_rawFrameLen, (unsigned)g_rawFrameExpected);
        return false;
    }
    Serial.printf("[rawsend] sending len=%u fnv=%08lx\n",
                  (unsigned)g_rawFrameLen, (unsigned long)fnv1a32(g_rawFrame, g_rawFrameLen));
    bool ok = sendFrameChunked(g_rawFrame, g_rawFrameLen);
    Serial.printf("[rawsend] sent ok=%u\n", ok ? 1 : 0);
    g_rawFrameExpected = 0;
    g_rawFrameLen = 0;
    return ok;
}

static void printHexChunk(const uint8_t* data, size_t len) {
    static const char HEX_DIGITS[] = "0123456789abcdef";
    char line[161];
    for (size_t offset = 0; offset < len; offset += 80) {
        size_t part = min((size_t)80, len - offset);
        for (size_t i = 0; i < part; i++) {
            uint8_t value = data[offset + i];
            line[i * 2] = HEX_DIGITS[value >> 4];
            line[i * 2 + 1] = HEX_DIGITS[value & 0x0F];
        }
        line[part * 2] = '\0';
        Serial.print("[nativechunk] ");
        Serial.println(line);
    }
}

static void dumpNativeFrames(const String& label, uint8_t bank) {
    static ystp01::Rgb pixels[64 * 64];
    const PersonName& person = ROSTER[g_rosterIndex];
    if (label == "last") {
        renderLastNameImage(person, pixels);
    } else if (label == "full") {
        renderFullNameImage(person, pixels);
    } else {
        Serial.println("[native] error label must be last or full");
        return;
    }
    uint16_t seqStart = g_seq;
    auto frames = ystp01::buildUploadFrames(pixels, 64, 64, bank, seqStart);
    Serial.printf("[native] begin label=%s bank=%u seq=%u count=%u first=%s last=%s\n",
                  label.c_str(), bank, seqStart, (unsigned)frames.size(), person.first, person.last);
    for (size_t idx = 0; idx < frames.size(); idx++) {
        Serial.printf("[nativeframe] index=%u len=%u fnv=%08lx\n",
                      (unsigned)(idx + 1), (unsigned)frames[idx].size(),
                      (unsigned long)fnv1a32(frames[idx].data(), frames[idx].size()));
        printHexChunk(frames[idx].data(), frames[idx].size());
    }
    Serial.println("[native] end");
}

static void dumpCurrentNameFrames() {
    ystp01::Rgb pixels[64 * 64];

    const PersonName& person = ROSTER[g_rosterIndex];
    Serial.printf("[frames] roster=%u/%u first=%s last=%s\n",
                  g_rosterIndex + 1, ROSTER_COUNT, person.first, person.last);

    renderLastNameImage(person, pixels);
    auto lastFrames = ystp01::buildUploadFrames(pixels, 64, 64, LAST_NAME_BANK, g_seq);
    Serial.printf("[frames] bank=%u label=last count=%u\n", LAST_NAME_BANK, (unsigned)lastFrames.size());
    for (size_t i = 0; i < lastFrames.size(); i++) {
        Serial.printf("[frames] bank=%u label=last frame=%u len=%u fnv=%08lx\n",
                      LAST_NAME_BANK, (unsigned)(i + 1), (unsigned)lastFrames[i].size(),
                      (unsigned long)fnv1a32(lastFrames[i].data(), lastFrames[i].size()));
    }

    renderFullNameImage(person, pixels);
    auto fullFrames = ystp01::buildUploadFrames(pixels, 64, 64, FULL_NAME_BANK, g_seq);
    Serial.printf("[frames] bank=%u label=full count=%u\n", FULL_NAME_BANK, (unsigned)fullFrames.size());
    for (size_t i = 0; i < fullFrames.size(); i++) {
        Serial.printf("[frames] bank=%u label=full frame=%u len=%u fnv=%08lx\n",
                      FULL_NAME_BANK, (unsigned)(i + 1), (unsigned)fullFrames[i].size(),
                      (unsigned long)fnv1a32(fullFrames[i].data(), fullFrames[i].size()));
    }
}

static void setBleEnabled(bool enabled) {
    g_bleEnabled = enabled;
    if (!enabled) {
        clearPending();
        g_ready = false;
        g_write = nullptr;
        g_connState = ConnState::Disconnected;
        g_statusText = "ble off";
        if (g_client && g_client->isConnected()) {
            g_client->disconnect();
        }
    } else {
        g_nextAttempt = 0;
        g_connState = ConnState::Connecting;
        g_statusText = "ble on";
    }
    updateDisplay();
    printState(enabled ? "ble-on" : "ble-off");
}

static void printHelp() {
    Serial.println("commands:");
    Serial.println("  status");
    Serial.println("  help");
    Serial.println("  on | off");
    Serial.println("  next | prev | reload | uploadred");
    Serial.println("  selectpair");
    Serial.println("  alt on | alt off");
    Serial.println("  ack on | ack off");
    Serial.println("  ble on | ble off");
    Serial.println("  buttons on | buttons off");
    Serial.println("  dumpframes");
    Serial.println("  probe");
    Serial.println("  rawhex <hex-frame>");
    Serial.println("  rawbegin <bytes> | rawchunk <hex> | rawsend");
    Serial.println("  dumpnative <last|full> <bank>");
    Serial.println("  1..60");
}

static void runDebugProbe() {
    Serial.println("[probe] begin");
    printState("probe-begin");

    g_alternationEnabled = false;
    Serial.println("[probe] alt disabled");

    Serial.println("[probe] select last-name bank");
    selectProgram(LAST_NAME_BANK);
    delay(1200);
    printState("after-select-last");

    Serial.println("[probe] select full-name bank");
    selectProgram(FULL_NAME_BANK);
    delay(1200);
    printState("after-select-full");

    Serial.println("[probe] upload native solid red to scratch bank");
    uploadSolidRedToScratchBank();
    delay(1800);
    printState("after-uploadred");

    Serial.println("[probe] upload current roster pair");
    uploadCurrentPersonPair();
    delay(1800);
    printState("after-upload-pair");

    Serial.println("[probe] end");
}

static void queueRosterUpload() {
    g_uploadRequested = true;
    g_namePairReady = false;
    g_statusText = "queued";
    updateDisplay();
}

static void selectRosterOffset(int delta) {
    int next = (int)g_rosterIndex + delta;
    while (next < 0) next += ROSTER_COUNT;
    while (next >= ROSTER_COUNT) next -= ROSTER_COUNT;
    g_rosterIndex = (uint8_t)next;
    queueRosterUpload();
}

static void alternatePanelNameIfDue() {
    if (!g_alternationEnabled) return;
    if (!g_ready || !g_namePairReady || g_uploading || g_pendingActive) return;
    if (millis() < g_nextAlternateAt) return;
    g_showingFullName = !g_showingFullName;
    selectProgram(g_showingFullName ? FULL_NAME_BANK : LAST_NAME_BANK);
    g_nextAlternateAt = millis() + PANEL_ALTERNATE_MS;
}

// ------------------------------------------------------------- gallery ui

// g_currentProgram is local-only tracking — the panel has no "what's
// currently selected" query in this protocol, so this reflects what we've
// *sent*, not necessarily what's on screen if something else (the phone
// app) changed it since.

TFT_eSPI tft = TFT_eSPI();
static OneButton btnPrev(PIN_BTN_PREV, true);
static OneButton btnNext(PIN_BTN_NEXT, true);

// Two triangles meeting at the center point — classic hourglass silhouette.
static void drawHourglass(int cx, int cy, int halfSize, uint16_t color) {
    tft.fillTriangle(cx - halfSize, cy - halfSize, cx + halfSize, cy - halfSize, cx, cy, color);
    tft.fillTriangle(cx - halfSize, cy + halfSize, cx + halfSize, cy + halfSize, cx, cy, color);
}

static void updateDisplay() {
    tft.fillScreen(TFT_BLACK);

    tft.setTextDatum(TC_DATUM);
    tft.setTextSize(1);
    const char* connText;
    uint16_t connColor;
    switch (g_connState) {
        case ConnState::Connected:    connText = "connected";    connColor = TFT_GREEN;  break;
        case ConnState::Disconnected: connText = "disconnected"; connColor = TFT_RED;    break;
        default:                      connText = "connecting...";connColor = TFT_YELLOW; break;
    }
    tft.setTextColor(connColor, TFT_BLACK);
    tft.drawString(connText, tft.width() / 2, 6, 2);

    const PersonName& person = ROSTER[g_rosterIndex];
    tft.setTextColor(TFT_CYAN, TFT_BLACK);
    tft.drawString(String(g_rosterIndex + 1) + "/" + String(ROSTER_COUNT), tft.width() / 2, 28, 2);

    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.drawString(person.first, tft.width() / 2, 50, 2);
    tft.drawString(person.last, tft.width() / 2, 70, 2);

    if (g_uploading || g_pendingActive) drawHourglass(tft.width() / 2, 104, 11, TFT_YELLOW);

    tft.setTextDatum(BC_DATUM);
    tft.setTextSize(1);
    tft.setTextColor(g_displayOn ? TFT_GREEN : TFT_RED, TFT_BLACK);
    tft.drawString(g_statusText, tft.width() / 2, tft.height() - 6, 2);
}

static void onPrevClick() {
    selectRosterOffset(-1);
}

static void onNextClick() {
    selectRosterOffset(1);
}

// ---------------------------------------------------------------- setup

void setup() {
    Serial.begin(115200);
    delay(200);
    g_bootCount++;
    esp_reset_reason_t resetReason = esp_reset_reason();
    g_lastResetReasonText = resetReasonText(resetReason);
    g_statusText = String("idle ") + g_lastResetReasonText;

    NimBLEDevice::init("");
    NimBLEDevice::setMTU(REQUESTED_MTU);   // required — see note at top
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);

    tft.init();
    tft.setRotation(2);
    updateDisplay();   // shows the assumed starting program (see note above) — not yet sent to the panel

    btnPrev.attachClick(onPrevClick);
    btnNext.attachClick(onNextClick);

    Serial.printf("boot %lu reset=%s\n", (unsigned long)g_bootCount, g_lastResetReasonText);
    printHelp();
    Serial.println("buttons: IO0=previous roster name, IO47=next roster name");
    Serial.println("standalone mode: BLE/buttons/alternation enabled, initial roster upload queued");
    queueRosterUpload();
}

void loop() {
    if (g_displayUpdateRequested) {
        g_displayUpdateRequested = false;
        updateDisplay();
    }

    if (g_bleEnabled && !g_ready && millis() >= g_nextAttempt) {
        if (!connectPanel()) g_nextAttempt = millis() + RETRY_MS;
    }

    if (g_ackRetryEnabled && g_pendingActive && g_ready && millis() - g_pendingSentAt >= ACK_RETRY_MS) {
        Serial.println("[cue] no ack yet, resending");
        sendFrame(g_pendingFrame, g_pendingFrameLen);
        g_pendingSentAt = millis();
    }

    if (g_buttonsEnabled) {
        btnPrev.tick();
        btnNext.tick();
    }

    if (g_ready && g_uploadRequested && !g_uploading) {
        g_uploadRequested = false;
        uploadCurrentPersonPair();
    }

    alternatePanelNameIfDue();

    // Serial test harness. Replace with your own trigger source.
    if (Serial.available()) {
        String cmd = Serial.readStringUntil('\n');
        cmd.trim();
        if (cmd == "on")       displayPower(true);
        else if (cmd == "off") displayPower(false);
        else if (cmd == "next") selectRosterOffset(1);
        else if (cmd == "prev") selectRosterOffset(-1);
        else if (cmd == "reload") queueRosterUpload();
        else if (cmd == "uploadred") uploadSolidRedToScratchBank();
        else if (cmd == "status") printState("serial");
        else if (cmd == "help") printHelp();
        else if (cmd == "selectpair") selectProgram(LAST_NAME_BANK);
        else if (cmd == "dumpframes") dumpCurrentNameFrames();
        else if (cmd == "probe") runDebugProbe();
        else if (cmd.startsWith("rawhex ")) sendRawHexFrame(cmd.substring(7));
        else if (cmd.startsWith("rawbegin ")) beginRawFrame((size_t)cmd.substring(9).toInt());
        else if (cmd.startsWith("rawchunk ")) appendRawHexChunk(cmd.substring(9));
        else if (cmd == "rawsend") sendBufferedRawFrame();
        else if (cmd.startsWith("dumpnative ")) {
            int space = cmd.indexOf(' ', 11);
            if (space < 0) {
                Serial.println("[native] error usage: dumpnative <last|full> <bank>");
            } else {
                dumpNativeFrames(cmd.substring(11, space), (uint8_t)cmd.substring(space + 1).toInt());
            }
        }
        else if (cmd == "alt on") {
            g_alternationEnabled = true;
            g_nextAlternateAt = millis() + PANEL_ALTERNATE_MS;
            g_statusText = "alt on";
            updateDisplay();
            printState("alt-on");
        }
        else if (cmd == "alt off") {
            g_alternationEnabled = false;
            g_statusText = "alt off";
            updateDisplay();
            printState("alt-off");
        }
        else if (cmd == "ack on") {
            g_ackRetryEnabled = true;
            printState("ack-on");
        }
        else if (cmd == "ack off") {
            g_ackRetryEnabled = false;
            printState("ack-off");
        }
        else if (cmd == "ble on") setBleEnabled(true);
        else if (cmd == "ble off") setBleEnabled(false);
        else if (cmd == "buttons on") {
            g_buttonsEnabled = true;
            printState("buttons-on");
        }
        else if (cmd == "buttons off") {
            g_buttonsEnabled = false;
            printState("buttons-off");
        }
        else if (cmd.length()) selectProgram((uint8_t)cmd.toInt());
    }

    delay(10);
}

/* ---------------------------------------------------------------------
 * PORTING NOTES — NimBLE-Arduino 1.4.x
 *
 *   scan->getResults(ms, false)   ->  scan->start(seconds, false)
 *   results.getDevice(i) returns an object, not a pointer:
 *     NimBLEAdvertisedDevice dev = results.getDevice(i);
 *     ... dev.getName() ... g_client->connect(&dev)
 *   onDisconnect(NimBLEClient*, int reason)  ->  onDisconnect(NimBLEClient*)
 *
 * OPEN QUESTIONS from PROTOCOL.md
 *   - Likely only one central connection at a time. Disconnect the phone
 *     app before running this or the connect will hang.
 *   - The 59-byte table's role is unconfirmed. If the play-order
 *     hypothesis holds, frameSelectProgram() can sequence programs.
 * ------------------------------------------------------------------- */
