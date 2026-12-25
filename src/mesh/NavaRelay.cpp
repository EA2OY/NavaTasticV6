#include "NavaRelay.h"
#include "FSCommon.h"
#include "NodeDB.h"
#include "SPILock.h"
#include "concurrency/LockGuard.h"
#include "configuration.h"
#include "power/NavaBatSleep.h"
#include "power/PowerHAL.h"
#include <ErriezCRC32.h>
#include <string.h>

namespace navaRelay
{
static constexpr const char *FILE_NAME = "/navarelay.bin";
static constexpr const char *TMP_NAME = "/navarelay.tmp";
static constexpr uint32_t FILE_MAGIC = 0x314C524E; // "NRL1"

struct __attribute__((packed)) FileImage {
    uint32_t magic;
    Settings settings;
    uint32_t crc;
};

static Settings current = {};
static bool unsaved = false; // el ultimo intento de guardar fallo: el siguiente set() debe reintentarlo

struct TextSeen {
    uint32_t from;
    uint32_t id;
};
static constexpr uint8_t TEXT_RING = 16;
static TextSeen textRing[TEXT_RING] = {};
static uint8_t textNext = 0;

static ScanEntry scan[MAX_SCAN] = {};
static uint8_t scanCount = 0;
static bool scanActive = false;
static uint32_t scanStartMs = 0;
static uint32_t scanLengthMs = 0;

static bool valid(const Settings &s)
{
    return s.mode <= (uint8_t)Mode::Always && s.dropNodeInfoReq <= 1 && s.baseEarly <= 1 && s.ignoredCount <= MAX_IGNORED_RELAYS;
}

static uint32_t imageCrc(const FileImage &img)
{
    return crc32Buffer(&img, offsetof(FileImage, crc));
}

void load()
{
#ifdef FSCom
    FileImage img = {};
    concurrency::LockGuard g(spiLock);
    File f = FSCom.open(FILE_NAME, FILE_O_READ);
    if (!f)
        return;
    const bool ok = f.size() == sizeof(img) && f.read((uint8_t *)&img, sizeof(img)) == sizeof(img);
    f.close();
    // Un fichero danado se ignora: se queda el comportamiento oficial, que es el seguro.
    if (ok && img.magic == FILE_MAGIC && img.crc == imageCrc(img) && valid(img.settings))
        current = img.settings;
    else
        LOG_WARN("NavaRelay: %s no valido, se ignora", FILE_NAME);
#endif
}

const Settings &get()
{
    return current;
}

bool set(const Settings &s)
{
    if (!valid(s))
        return false;
    if (!unsaved && memcmp(&s, &current, sizeof(s)) == 0)
        return true; // sin cambios: ni una escritura
    current = s;
    unsaved = true;
#ifdef FSCom
    if (!powerHAL_isPowerLevelSafe())
        return false;
    FileImage img = {};
    img.magic = FILE_MAGIC;
    img.settings = s;
    img.crc = imageCrc(img);

    concurrency::LockGuard g(spiLock);
    // En nRF52 FILE_O_WRITE escribe al final: hay que borrar antes un temporal huerfano.
    if (FSCom.exists(TMP_NAME))
        FSCom.remove(TMP_NAME);
    File f = FSCom.open(TMP_NAME, FILE_O_WRITE);
    if (!f)
        return false;
    const size_t written = f.write((const uint8_t *)&img, sizeof(img));
    f.close();
    if (written != sizeof(img)) {
        FSCom.remove(TMP_NAME);
        return false;
    }
    if (!FSCom.rename(TMP_NAME, FILE_NAME)) {
        FSCom.remove(FILE_NAME);
        if (!FSCom.rename(TMP_NAME, FILE_NAME))
            return false;
    }
#endif
    unsaved = false;
    return true;
}

bool resave()
{
    static const Settings defaults = {};
    if (memcmp(&current, &defaults, sizeof(current)) == 0)
        return true;
    unsaved = true; // obliga a set() a escribir aunque no cambie nada
    const Settings copy = current;
    return set(copy);
}

void reset()
{
#ifdef NAVA_EXPERIMENTAL
    navaBat::setEnabled(false); // un reset total deja la placa como de fabrica
#endif
    current = {};
    unsaved = false;
#ifdef FSCom
    concurrency::LockGuard g(spiLock);
    if (FSCom.exists(FILE_NAME))
        FSCom.remove(FILE_NAME);
#endif
}

static bool isDecodedText(const meshtastic_MeshPacket *p)
{
    return p->which_payload_variant == meshtastic_MeshPacket_decoded_tag &&
           p->decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP;
}

void noteRelayed(const meshtastic_MeshPacket *p)
{
    if (current.mode != (uint8_t)Mode::Text || !isDecodedText(p))
        return;
    textRing[textNext] = {getFrom(p), p->id};
    textNext = (textNext + 1) % TEXT_RING;
}

bool neverCancel(const meshtastic_MeshPacket *p)
{
    if (current.mode == (uint8_t)Mode::Always)
        return true;
    if (p->relay_node != 0)
        for (uint8_t i = 0; i < current.ignoredCount; i++)
            if (current.ignoredRelays[i] == p->relay_node)
                return true;
    if (current.mode == (uint8_t)Mode::Text) {
        if (isDecodedText(p))
            return true;
        for (const TextSeen &t : textRing)
            if (t.id != 0 && t.id == p->id && t.from == getFrom(p))
                return true;
    }
    return false;
}

bool isFilteredNodeInfoRequest(const meshtastic_MeshPacket *p)
{
    return current.dropNodeInfoReq && p && p->which_payload_variant == meshtastic_MeshPacket_decoded_tag &&
           p->decoded.portnum == meshtastic_PortNum_NODEINFO_APP && p->decoded.want_response && isBroadcast(p->to) &&
           !isFromUs(p);
}

void observe(const meshtastic_MeshPacket *p)
{
    if (!scanActive || !isFromUs(p) || p->transport_mechanism != meshtastic_MeshPacket_TransportMechanism_TRANSPORT_LORA)
        return;
    for (uint8_t i = 0; i < scanCount; i++) {
        if (scan[i].relay != p->relay_node)
            continue;
        if (scan[i].count < UINT8_MAX)
            scan[i].count++;
        if (p->rx_snr > scan[i].snr) {
            scan[i].snr = p->rx_snr;
            scan[i].rssi = (int16_t)p->rx_rssi;
        }
        return;
    }
    if (scanCount < MAX_SCAN)
        scan[scanCount++] = {p->relay_node, 1, (int16_t)p->rx_rssi, p->rx_snr};
}

void startScan(uint32_t ms)
{
    scanCount = 0;
    scanLengthMs = ms;
    scanStartMs = millis();
    scanActive = true;
}

bool scanRunning()
{
    return scanActive;
}

bool scanFinished()
{
    if (!scanActive || (uint32_t)(millis() - scanStartMs) < scanLengthMs)
        return false;
    scanActive = false;
    return true;
}

uint8_t scanResults(const ScanEntry *&out)
{
    out = scan;
    return scanCount;
}
} // namespace navaRelay
