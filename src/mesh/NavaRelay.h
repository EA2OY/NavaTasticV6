#pragma once

#include "MeshTypes.h"
#include <stddef.h>
#include <stdint.h>

/**
 * NAVARICO: ajustes finos de repeticion para nodos de infraestructura.
 *
 * Las ideas (CLIENTALWAYS, BASETEXTS, LATEBASE, IDR, BR_NODEINFO, CLIENTSCAN) son de Jentastic/Nexus, de Jennifer
 * Sanchez (https://github.com/derpyspike/jentastic). El codigo es propio: el suyo es AGPL-3.0 y no se ha copiado.
 *
 * TODO VIENE APAGADO DE SERIE: con los valores por defecto el nodo repite exactamente igual que el firmware oficial.
 * FLASH: /navarelay.bin solo se escribe cuando el operador cambia un ajuste, nunca de forma periodica.
 */
namespace navaRelay
{
enum class Mode : uint8_t {
    Normal = 0, // comportamiento oficial del rol
    Text = 1,   // los mensajes de texto se repiten siempre, aunque ya los haya repetido otro
    Always = 2, // todo se repite siempre, como un ROUTER, sin cambiar de rol
};

static constexpr uint8_t MAX_IGNORED_RELAYS = 8;
static constexpr uint8_t MAX_SCAN = 12;

struct Settings {
    uint8_t mode;             // Mode
    uint8_t dropNodeInfoReq;  // 1 = ni contestar ni repetir peticiones de NodeInfo por difusion
    uint8_t baseEarly;        // 1 = CLIENT_BASE no retrasa los paquetes de sus favoritos a la ventana tardia
    uint8_t ignoredCount;     // entradas validas en ignoredRelays
    uint8_t ignoredRelays[MAX_IGNORED_RELAYS]; // ultimo byte del ID de repetidores cuyos duplicados no cuentan
};

struct ScanEntry {
    uint8_t relay; // ultimo byte del repetidor
    uint8_t count;
    int16_t rssi;
    float snr;
};

void load();
/// Lectura de los ajustes actuales.
const Settings &get();
/// Aplica y guarda. Si no cambia nada, no toca la flash. false = no se pudo guardar (queda aplicado en RAM).
bool set(const Settings &s);
/// Vuelve a escribir los ajustes tras un formateo. Si son los de serie no hace falta fichero.
bool resave();
/// Borra los ajustes y su fichero (wipe / full_reset).
void reset();

// --- Ganchos del router (ruta caliente: sin memoria dinamica y sin flash) ---
/// Apunta un texto que vamos a repetir: su duplicado llega cifrado y ya no se sabria que es texto.
void noteRelayed(const meshtastic_MeshPacket *p);
/// true si este duplicado NO debe cancelar nuestra repeticion.
bool neverCancel(const meshtastic_MeshPacket *p);
/// true si es una peticion de NodeInfo por difusion y el filtro esta activo.
bool isFilteredNodeInfoRequest(const meshtastic_MeshPacket *p);
/// Mira si es un paquete nuestro devuelto por otro repetidor (solo mientras hay un escaneo en marcha).
void observe(const meshtastic_MeshPacket *p);

// --- Escaneo de repetidores (100% RAM) ---
void startScan(uint32_t ms);
bool scanRunning();
bool scanFinished(); // true UNA vez, al cumplirse el tiempo
uint8_t scanResults(const ScanEntry *&out);
} // namespace navaRelay
