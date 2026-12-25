#include "NavaCLIModule.h"
#include "mesh/NavaRelay.h"
#include "MeshService.h"
#include "NodeDB.h"
#include "PowerFSM.h"
#include "Router.h"
#include "main.h"
#include "memGet.h"
#include "FSCommon.h"
#include "SPILock.h"
#include <ErriezCRC32.h>
#include "power.h"
#include "sleep.h"
#include "modules/TraceRouteModule.h"
#include "modules/PositionModule.h"
#include "mesh/PositionPrecision.h"
#include "modules/NodeInfoModule.h"
#include "mesh/RadioLibInterface.h"
#include "buzz/buzz.h"
#include "Channels.h"
#include "DisplayFormatters.h"
#include "Throttle.h"
// V5.3 (portado 24/09/2026): powerHAL_isPowerLevelSafe(). Lo usa navaSetWasInSleep() para NO escribir
// /resilience.bin cuando la alimentacion esta en un nivel inseguro (un brownout a mitad deja el
// fichero truncado -> Clean Slate -> reset de fabrica). NodeDB ya la usaba igual.
#include <power/PowerHAL.h>
#include "RTC.h"
#include "../mesh/generated/meshtastic/apponly.pb.h"
#if !MESHTASTIC_EXCLUDE_ENVIRONMENTAL_SENSOR
#include "modules/Telemetry/EnvironmentTelemetry.h"
#endif

// APIs del SoftDevice de Nordic para temperatura interna de la CPU
#ifdef NRF52840_XXAA
#include "nrf_soc.h"
#endif

// Protobuf de telemetría para decodificación en caliente
#include "../mesh/generated/meshtastic/telemetry.pb.h"

// Variables y clases externas declaradas en otros ficheros
extern float lastRxFrequencyError;

// NAVARICO-V6 (24/09/2026): precision de posicion que usa /nava pos cuando NINGUN canal tiene la
// comparticion de posicion activada. Es el valor que los propios perfiles traen escrito y comentado
// (USERPREFS_CHANNEL_0_PRECISION "14", ~1 km). El comando es una accion PEDIDA por el operador, asi que
// emite de verdad; la emision PERIODICA sigue dependiendo de la compuerta opt-in de 2.8.
#define NAVA_POS_PRECISION_FORZADA 14
#ifdef ARCH_NRF52
#include <hal/nrf_lpcomp.h> // TEMPORAL-DIAG: solo para el enum del diagnostico de abajo
extern uint32_t rawResetReason;
extern void timedSystemSleepSeconds(uint32_t seconds);
extern void setBleForceDisabled(bool on);
extern uint16_t navaGetLpcompWakeMv(); // V2: tension teorica de despertar por LPCOMP (mV) segun placa/nivel
extern uint16_t navaLpcompWakeMvFor(uint8_t level);
extern nrf_lpcomp_ref_t getActiveLpcompThreshold(); // TEMPORAL-DIAG: solo para el diagnostico de abajo
#else
// Port ESP32 (29/08): stubs de plataforma nRF52. El storm queda deshabilitado en la rama
// del comando; el LPCOMP no existe (el aviso [Sueño] muestra el umbral como 0) y el BLE
// forzado se gestiona por la config estandar.
uint32_t rawResetReason = 0;
void timedSystemSleepSeconds(uint32_t seconds) { (void)seconds; }
void setBleForceDisabled(bool on) { (void)on; }
uint16_t navaGetLpcompWakeMv() { return 0; }
uint16_t navaLpcompWakeMvFor(uint8_t level) { (void)level; return 0; }
#endif

NavaCLIModule *navaCLIModule = nullptr;

// Numero de un argumento; -1 si no empieza por cifra (atoi devolvia 0, y "ch_set foo ..." pisaba el canal 0).
static long navaNumArg(const std::string &s)
{
    return (!s.empty() && s[0] >= '0' && s[0] <= '9') ? strtol(s.c_str(), nullptr, 10) : -1;
}

// ID de nodo en hexadecimal COMPLETO, con o sin '!'. Rechaza texto suelto, el 0 y la difusion.
static bool navaNodeIdArg(std::string s, uint32_t &id)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '!')) s.erase(0, 1);
    while (!s.empty() && s.back() == ' ') s.pop_back();
    if (s.empty() || s.length() > 8 || s.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return false;
    id = strtoul(s.c_str(), nullptr, 16);
    return id != 0 && id != NODENUM_BROADCAST;
}

// Minusculas en la orden y, si sus argumentos son palabras clave, tambien en ellos ("ble On" del movil).
static void navaLowerCommand(std::string &cmd)
{
    size_t end = cmd.find(' ');
    const std::string word = cmd.substr(0, end);
    bool literal = false;
    for (const char *w : {"ch_set", "set_url", "set_name", "msg", "set_tz"})
        if (strcasecmp(word.c_str(), w) == 0) literal = true;
    if (!literal || end == std::string::npos) end = cmd.length();
    for (size_t i = 0; i < end; i++) cmd[i] = tolower((unsigned char)cmd[i]);
}

bool navaAutoFavoriteEnabled = true; // Auto-favoriteo de routers directos 0-hop (default ON)

// V2: flag estatico intermedio: lo pone el pre-check de main.cpp ANTES de que el modulo exista
static bool navaVivoPendingGlobal = false;
static bool navaReservaPendingGlobal = false;

// NAVARICO V5.1: origen del nombre persistido (campo prefs.reserved, byte repurposed sin
// cambio de layout). 0=legacy/sin dato, 1=/nava set_name, 2=respaldo automatico desde la app.
#define NAV_NAME_SRC_LEGACY 0
#define NAV_NAME_SRC_HARDCODE 1
#define NAV_NAME_SRC_APP 2

// V5.3 (bloque 2): TOPE DE MANDO de la potencia TX, el que valida, anuncia y usa "auto". Lo define la
// PLACA en su variant.h (NAVA_MAX_TX_POWER_DBM: E22P 12 / SX1262 22, igual que NavaTastic V5.1). Antes
// habia un #ifdef NAVARICO_RADIO_E22P con 0-12 / 0-22 escrito a mano en tres sitios distintos (comando,
// ayuda y estado), que es justo lo que hacia que el tope no se pudiera cambiar sin tocar codigo.
// NOTA: NO es el limite fisico de la radio. Ese lo sigue aplicando la radio con SX126X_MAX_POWER en
// limitPower() al inicializar; el de aqui es el rango que el operador puede pedir y el valor de "auto".
// El respaldo por macro cubre una placa que no lo defina (2.8 no tiene HARDWARE_TX_POWER_LIMIT).
#ifdef NAVA_MAX_TX_POWER_DBM
static const int NAVA_MAX_TX = NAVA_MAX_TX_POWER_DBM;
#elif defined(NAVARICO_RADIO_E22P)
static const int NAVA_MAX_TX = 12;
#else
static const int NAVA_MAX_TX = 22;
#endif

// NAVARICO V5.1: helpers del nombre de fabrica y del contador de resets de fabrica (/fr.bin).
// El nombre de fabrica es el que el propio nodo se genera solo ("Meshtastic %04x", NodeDB.cpp).
static bool navaNameIsFactoryDefault(const char *longName)
{
    if (!longName || !longName[0]) return false;
    char expected[40];
    snprintf(expected, sizeof(expected), "Meshtastic %04x", nodeDB->getNodeNum() & 0x0ffff);
    return strcmp(longName, expected) == 0;
}

static uint32_t navaFrCountCached = 0;

static void navaLoadFrCount()
{
    navaFrCountCached = 0;
    concurrency::LockGuard g(spiLock);
    if (FSCom.exists("/fr.bin")) {
        File f = FSCom.open("/fr.bin", FILE_O_READ);
        if (f) {
            if (f.size() == 4) f.read((uint8_t *)&navaFrCountCached, 4);
            f.close();
        }
    }
}

// Anade " | FR:n" compacto (n > 0) al final de un buffer de texto (respuestas /nava)
static void navaAppendFr(char *buf, size_t bufSize)
{
    if (navaFrCountCached == 0) return;
    uint32_t v = navaFrCountCached;
    char fr[12];
    if (v >= 1000000UL)
        snprintf(fr, sizeof(fr), "%luM", (unsigned long)(v / 1000000UL));
    else if (v >= 1000UL)
        snprintf(fr, sizeof(fr), "%luK", (unsigned long)(v / 1000UL));
    else
        snprintf(fr, sizeof(fr), "%lu", (unsigned long)v);
    size_t used = strnlen(buf, bufSize);
    if (used + 9 < bufSize) snprintf(buf + used, bufSize - used, " | FR:%s", fr);
}

NavaCLIModule::NavaCLIModule()
    : SinglePortModule("nava_cli", meshtastic_PortNum_TEXT_MESSAGE_APP),
      concurrency::OSThread("NavaCLI")
{
    isPromiscuous = true;
    
    // Forzamos que la mensajería privada siempre esté activa para los administradores
    owner.is_unmessagable = false;
    owner.has_is_unmessagable = true;
    
    // Cargar los parámetros de resiliencia persistentes
    loadResiliencePrefs();

    // V2: flags de sueño (los puso el pre-check de main.cpp antes de construir el modulo)
    wokeFromSleep = (prefs.wasInSleep != 0);
    vivoPending = navaVivoPendingGlobal;
    reservaPending = navaReservaPendingGlobal;
}

void NavaCLIModule::loadResiliencePrefs() {
    memset(&prefs, 0, sizeof(prefs));
    bool validExisting = false;

    {
        concurrency::LockGuard g(spiLock);
        if (FSCom.exists("/resilience.bin")) {
            File f = FSCom.open("/resilience.bin", FILE_O_READ);
            if (f) {
                size_t fileSize = f.size();
                size_t bytesRead = 0;
                if (fileSize <= sizeof(ResiliencePrefs) && fileSize >= offsetof(ResiliencePrefs, deploy_done)) {
                    bytesRead = f.read((uint8_t*)&prefs, fileSize);
                }
                if (bytesRead == sizeof(ResiliencePrefs) && prefs.magic == 0x52455349 && prefs.version == NAVS_RESILIENCE_VERSION) {
                    uint32_t calcCrc = crc32Buffer(&prefs, offsetof(ResiliencePrefs, crc32));
                    if (calcCrc == prefs.crc32) {
                        bool fieldsSane = (prefs.chemistry <= 3 &&
                            prefs.vbat_cutoff >= 2400 && prefs.vbat_cutoff <= 3600 &&
                            prefs.vwake_level >= 1 && prefs.vwake_level <= 5 &&
                            prefs.tx_disabled <= 1 && prefs.ble_disabled <= 1 && prefs.auto_fav <= 1 &&
                            prefs.autoFavCount <= 32 && prefs.sleepMsgs <= 1 && prefs.wasInSleep <= 1 &&
                            prefs.cliChannelSlot >= 1 && prefs.cliChannelSlot <= 7 && prefs.navadminMuted <= 1 &&
                            prefs.ignoredCount <= 8 &&
                            (prefs.rebroadcast_mode == 0xFF || prefs.rebroadcast_mode <= 5) &&
                            prefs.pos_configured <= 1 && prefs.nodeinfo_configured <= 1 &&
                            prefs.telem_configured <= 1 && prefs.deploy_done <= 1);

                        if (fieldsSane) {
                            validExisting = true;
                        }
                    }
                } else if (bytesRead == offsetof(ResiliencePrefs, deploy_done) + 4 &&
                           prefs.magic == 0x52455349 && prefs.version == 0x4E415638) {
                    // NAVARICO NAV9: migracion PRESERVADORA NAV8->NAV9 (decidida 28/08). El
                    // struct NAV8 es identico hasta extraAutoFavIds; su crc32 (no validado
                    // aqui: cae sobre los campos nuevos) se sobreescribe a continuacion.
                    // El usuario conserva sus valores, incluido el OFF (0) de pos/nodeinfo/telem.
                    bool fieldsSaneNav8 = (prefs.chemistry <= 3 &&
                        prefs.vbat_cutoff >= 2400 && prefs.vbat_cutoff <= 3600 &&
                        prefs.vwake_level >= 1 && prefs.vwake_level <= 5 &&
                        prefs.tx_disabled <= 1 && prefs.ble_disabled <= 1 && prefs.auto_fav <= 1 &&
                        prefs.autoFavCount <= 32 && prefs.sleepMsgs <= 1 && prefs.wasInSleep <= 1 &&
                        prefs.cliChannelSlot >= 1 && prefs.cliChannelSlot <= 7 && prefs.navadminMuted <= 1 &&
                        prefs.ignoredCount <= 8);
                    if (fieldsSaneNav8) {
                        prefs.rebroadcast_mode = 0xFF;   // sin dato: manda /prefs (respeto al usuario NAV8)
                        prefs.pos_configured = 1;        // NAV8 ya persistia estos valores (incluido 0=OFF)
                        prefs.nodeinfo_configured = 1;
                        prefs.telem_configured = 1;
                        prefs.deploy_done = 1;           // el nodo ya estaba desplegado
                        prefs.version = NAVS_RESILIENCE_VERSION;
                        validExisting = true;
                        LOG_WARN("NavaCLI: /resilience.bin NAV8 migrado a NAV9 (preservador, sin Clean Slate)");
                    }
                }
                f.close();
            }
        }
    }

    if (!validExisting) {
        {
            concurrency::LockGuard g(spiLock);
            if (FSCom.exists("/resilience.bin")) {
                LOG_WARN("NavaCLI: /resilience.bin no conforme o corrupto detectado. Purgando a limpio (Clean Slate)...");
                FSCom.remove("/resilience.bin");
            }
            if (FSCom.exists("/resilience.tmp")) {
                FSCom.remove("/resilience.tmp");
            }
        }
        installSurvivalBaseline();
        return;
    }

    // NAVARICO V5.1 (hallazgo 09/09): reparacion de rol fuera de rango. Un rol avanzado
    // persistido desde la App (CLIENT_BASE/ROUTER_LATE/... >2, antes del fix del sync) ya no
    // purga el fichero: se deja "sin fijar" (0xFF -> manda /prefs) conservando el resto.
    if (validExisting && prefs.role != 0xFF && prefs.role > meshtastic_Config_DeviceConfig_Role_ROUTER) {
        LOG_WARN("NavaCLI: rol %u fuera de rango en /resilience.bin; reparado a 'sin fijar' (sin purga)", prefs.role);
        prefs.role = 0xFF;
    }

    // SANITIZACIÓN UNIVERSAL DE CLAVES ADMIN (purga de 0x01+31 ceros y claves corruptas)
    if (!navaKeyIsValid(prefs.keySlot0Own)) memset(prefs.keySlot0Own, 0, sizeof(prefs.keySlot0Own));
    if (!navaKeyIsValid(prefs.keySlot1)) memset(prefs.keySlot1, 0, sizeof(prefs.keySlot1));
    if (!navaKeyIsValid(prefs.keySlot2)) memset(prefs.keySlot2, 0, sizeof(prefs.keySlot2));

    // SANITIZACIÓN UNIVERSAL DE ESTADOS DE PÁNICO / ACCIONES DIFERIDAS AL BOOT
    // Fix P4 (29/08): si el nodo se reinicio durante el AVISO, el aviso sobrevive y se
    // rearma la cuenta atras con los minutos persistidos (vuelve a unirse a la evacuacion;
    // si llega un pulso PANC de la misma sesion, se re-ancla al reloj de la flota).
    if (prefs.panic_active == 1 && prefs.panic_countdown_mins > 0) {
        prefs.panic_target_time_ms = millis() + ((uint32_t)prefs.panic_countdown_mins * 60000);
        prefs.panic_last_pulse_ms = 0;
        panicNeedReanchor = true;
        currentPanicSessionId = prefs.panic_session_id;
        LOG_WARN("NavaCLI: Aviso de panico rearmado tras reboot (%u min). Esperando pulsos de la flota...",
                 (unsigned int)prefs.panic_countdown_mins);
    } else {
        prefs.panic_active = 0;
        prefs.panic_target_time_ms = 0;
        prefs.panic_last_pulse_ms = 0;
        if (prefs.panic_trial_active != 1) {
            prefs.panic_trial_active = 0;
            prefs.panic_trial_deadline_ms = 0;
        }
    }

    saveResiliencePrefs();

    navaAutoFavoriteEnabled = (prefs.auto_fav != 0);
    // Aplicar parámetros cargados a RAM
    power->setChemistryProfile(prefs.chemistry);
    power->updateOcvCurve(prefs.vbat_cutoff);
    config.lora.tx_enabled = (prefs.tx_disabled == 0);
    currentWakeLevel = prefs.vwake_level;
    if (prefs.ble_disabled == 1) {
        config.bluetooth.enabled = false;
        setBleForceDisabled(true);
    } else {
        config.bluetooth.enabled = true;
        setBleForceDisabled(false);
    }
    // V2.1 Rama 1 y Rama 2: rol semi-permanente. NAVARICO NAV9 (28/08): ya NO se llama a
    // installRoleDefaults aqui (R4) — los defaults del rol (72h/LOCAL_ONLY/neighbor) son
    // ajustes de RESCATE que solo se reinyectan en la instalacion de fabrica; en el boot
    // el usuario manda (sus valores se aplican justo debajo).
    if (prefs.role <= meshtastic_Config_DeviceConfig_Role_ROUTER) {
        config.device.role = (meshtastic_Config_DeviceConfig_Role)prefs.role;
        owner.role = config.device.role;
        owner.is_unmessagable = false;
        owner.has_is_unmessagable = true;
        nodeDB->updateUser(nodeDB->getNodeNum(), owner);
    }
    // NAVARICO NAV9: modo de retransmision del usuario (0xFF = sin fijar -> manda /prefs)
    if (prefs.rebroadcast_mode != 0xFF && prefs.rebroadcast_mode <= 5) {
        config.device.rebroadcast_mode = (meshtastic_Config_DeviceConfig_RebroadcastMode)prefs.rebroadcast_mode;
    }
    if (prefs.fixed_pin > 0) {
        config.bluetooth.fixed_pin = prefs.fixed_pin;
    }
    if (prefs.ok_to_mqtt == 1) {
        config.lora.config_ok_to_mqtt = true;
    } else if (prefs.ok_to_mqtt == 2) {
        config.lora.config_ok_to_mqtt = false;
    }
    if (prefs.fixed_pos_enabled == 1) {
        config.position.fixed_position = true;
        meshtastic_Position pos = meshtastic_Position_init_zero;
        pos.latitude_i = prefs.fixed_pos_lat;
        pos.longitude_i = prefs.fixed_pos_lon;
        pos.altitude = prefs.fixed_pos_alt;
        pos.time = getValidTime(RTCQualityFromNet);
        nodeDB->setLocalPosition(pos);
    }
    // NAVARICO-V6 (D-10 del traspaso de NavaTastic, 16/09/2026): AQUI ESTABA LA LECTURA DE
    // prefs.beacon_interval_secs, ELIMINADA. Aplicaba ese valor a node_info_broadcast_secs Y a
    // position_broadcast_secs, y el comando set_beacon era su UNICO escritor. El comando se ha
    // eliminado porque escribia el MISMO ajuste que set_nodeinfo_tx y set_pos_tx por un camino
    // aparte (tres comandos pisandose el mismo par de campos, y ganaba el ultimo en ejecutarse).
    // Se elimina la lectura para que el campo quede INERTE de verdad.
    // OJO: el campo sigue en la estructura prefs (ResiliencePrefs) SIN TOCAR EL LAYOUT, para no
    // forzar migracion ni purgar los nodos ya desplegados. Los nodos que SI usaron set_beacon antes
    // de esta fecha tienen un valor distinto de cero guardado ahi; a partir de ahora se ignora.
    // NAVARICO NAV9 (28/08): el OFF (0) tambien se restaura si el usuario lo fijo
    // (flag configured) — sobrevive a soft resets y a catastrofes con fichero sano.
    if (prefs.pos_configured) {
        config.position.position_broadcast_secs = prefs.pos_tx_secs;
    }
    if (prefs.nodeinfo_configured) {
        config.device.node_info_broadcast_secs = prefs.nodeinfo_tx_secs;
    }
    // NAV8/NAV9: intervalos de telemetría independientes por tipo; con telem_configured
    // se aplican TAL CUAL (incluido el 0=OFF fijado por el usuario)
    if (prefs.telem_configured) {
        moduleConfig.telemetry.device_update_interval = prefs.telem_device_secs;
        moduleConfig.telemetry.environment_update_interval = prefs.telem_env_secs;
        moduleConfig.telemetry.power_update_interval = prefs.telem_power_secs;
        moduleConfig.telemetry.air_quality_interval = prefs.telem_air_secs;
        moduleConfig.telemetry.health_update_interval = prefs.telem_health_secs;
    }
    // V5: Restaurar nombre personalizado persistido si existe y es válido
    if (prefs.custom_long_name[0] != '\0') {
        bool isValidCustomName = true;
        size_t len = strnlen(prefs.custom_long_name, sizeof(prefs.custom_long_name));
        if (len == 0 || len >= sizeof(prefs.custom_long_name)) {
            isValidCustomName = false;
        } else {
            for (size_t i = 0; i < len; i++) {
                unsigned char c = (unsigned char)prefs.custom_long_name[i];
                if (c < 0x20 || c == 0x7F) {
                    isValidCustomName = false;
                    break;
                }
            }
        }
        if (!isValidCustomName) {
            memset(prefs.custom_long_name, 0, sizeof(prefs.custom_long_name));
            memset(prefs.custom_short_name, 0, sizeof(prefs.custom_short_name));
            saveResiliencePrefs();
        } else {
            strncpy(owner.long_name, prefs.custom_long_name, sizeof(owner.long_name) - 1);
            owner.long_name[sizeof(owner.long_name) - 1] = '\0';
            sanitizeUtf8(owner.long_name, sizeof(owner.long_name));
            // NAVARICO-V6 (D7 del operador): la 2.8 solo guarda 24 bytes de nombre en el nodo
            // (MAX_LONG_NAME_BYTES) y el almacenamiento nuevo del motor sigue siendo de 40. Sin este
            // recorte, un nombre persistido largo viajaria con 25+ bytes y el empaquetado de NodeInfo
            // fallaria. clampLongName recorta a 24 bytes Y arregla la secuencia UTF-8 partida, que es
            // exactamente el "recorte limpio" que pide D7. Se aplica en LOS DOS sitios donde el motor
            // escribe el nombre (aqui y en set_name), para que no quede ningun camino sin cubrir.
            clampLongName(owner.long_name, sizeof(owner.long_name));
            if (prefs.custom_short_name[0] != '\0') {
                strncpy(owner.short_name, prefs.custom_short_name, sizeof(owner.short_name) - 1);
                owner.short_name[sizeof(owner.short_name) - 1] = '\0';
                sanitizeUtf8(owner.short_name, sizeof(owner.short_name));
            }
            nodeDB->updateUser(nodeDB->getNodeNum(), owner);
        }
    }
}

void NavaCLIModule::installSurvivalBaseline()
{
    LOG_INFO("NavaCLI: Instalando Linea de Base de Supervivencia NavaTastic...");
    memset(&prefs, 0, sizeof(prefs));
    prefs.magic = 0x52455349;
    prefs.version = NAVS_RESILIENCE_VERSION;
#if defined(USERPREFS_BATTERY_CHEMISTRY_SODIUM)
    prefs.chemistry = 2; // SODIUM
    // NAVARICO-V6 (traspaso NavaTastic 15/09, cambio B): 2600/1 dejaba el nodo SIN PODER DESPERTAR.
    // El LPCOMP de nRF52 despierta por flanco de SUBIDA: con corte 2600 mV y umbral de despertar en
    // el nivel 1 (~2060 mV), al armarse el comparador la bateria YA ESTA POR ENCIMA del umbral, asi
    // que no hay flanco que la despierte nunca. Y 2600 mV esta ademas al borde del vaciado de una
    // celda de sodio (su curva OCV baja hasta 2500). Nuevos valores: corte 3000 / nivel 5 (3300 mV).
    // OJO: hay CUATRO sitios que instalan estos valores (comando, esta linea base, la rama !exists
    // de navaSetWasInSleep y navaFullResetKeepKeys). Arreglar uno solo deja la combinacion mala
    // entrando por los otros tres ("blindaje a medias = trampa").
    prefs.vbat_cutoff = 3000;
    prefs.vwake_level = 5;
#else
    prefs.chemistry = 0; // LIPO
    prefs.vbat_cutoff = 3500;
    prefs.vwake_level = 3;
#endif
    prefs.tx_disabled = 0;
    prefs.ble_disabled = 0;
    prefs.auto_fav = 1;
    prefs.role = 0xFF; // sin rol fijado (default: el del perfil del env)
    prefs.autoFavCount = 0;
    memset(prefs.autoFavIds, 0, sizeof(prefs.autoFavIds));
    memset(prefs.extraAutoFavIds, 0, sizeof(prefs.extraAutoFavIds));
    prefs.sleepMsgs = 1;
    prefs.wasInSleep = 0;
    prefs.reserved = 0;
    memset(prefs.keySlot1, 0, sizeof(prefs.keySlot1));
    memset(prefs.keySlot2, 0, sizeof(prefs.keySlot2));
    memset(prefs.keySlot0Own, 0, sizeof(prefs.keySlot0Own));

    prefs.cliChannelSlot = 1;
    prefs.navadminMuted = 0;
    memset(prefs.customChannels, 0, sizeof(prefs.customChannels));
    prefs.ok_to_mqtt = 0;
    prefs.fixed_pin = 0;
    prefs.fixed_pos_lat = 0;
    prefs.fixed_pos_lon = 0;
    prefs.fixed_pos_alt = 0;
    prefs.fixed_pos_enabled = 0;
    prefs.beacon_interval_secs = 0;
    prefs.pos_tx_secs = 259200;
    prefs.nodeinfo_tx_secs = 259200;
    prefs.telem_device_secs = 43200; // Default V5: 12 horas (43200s) en los 5 tipos (NAV8)
    prefs.telem_env_secs = 43200;
    prefs.telem_power_secs = 43200;
    prefs.telem_air_secs = 43200;
    prefs.telem_health_secs = 43200;
    prefs.ignoredCount = 0;
    memset(prefs.ignoredNodes, 0, sizeof(prefs.ignoredNodes));
    prefs.lora_use_preset = 0;
    prefs.lora_modem_preset = 0;
    prefs.lora_bandwidth = 0;
    prefs.lora_spread_factor = 0;
    prefs.lora_coding_rate = 0;
    prefs.lora_channel_num = 0;
    prefs.lora_override_frequency = 0.0f;
    prefs.lora_tx_power = 0;
    prefs.lora_configured = 0;
    memset(prefs.ch0_name, 0, sizeof(prefs.ch0_name));
    memset(prefs.ch0_psk, 0, sizeof(prefs.ch0_psk));
    prefs.ch0_psk_len = 0;
    prefs.ch0_configured = 0;
    prefs.panic_active = 0;
    prefs.panic_target_preset = 0;
    prefs.panic_target_sf = 0;
    prefs.panic_target_cr = 0;
    prefs.panic_target_bw = 0;
    prefs.panic_target_slot = 0;
    prefs.panic_target_freq = 0.0f;
    prefs.panic_rollback_mins = 0;
    prefs.panic_target_time_ms = 0;
    prefs.panic_last_pulse_ms = 0;
    prefs.panic_trial_active = 0;
    prefs.panic_trial_deadline_ms = 0;
    memset(prefs.custom_long_name, 0, sizeof(prefs.custom_long_name));
    memset(prefs.custom_short_name, 0, sizeof(prefs.custom_short_name));
    // NAVARICO NAV9: Buenas Practicas de primera instalacion. Los applies del boot usan
    // los flags configured (incluido el OFF); deploy_done=0 dispara el despliegue completo
    // de config (factory reset conservando PKI y claves del dueno) en el primer tick.
    prefs.rebroadcast_mode = 2;      // LOCAL_ONLY real (enum: 2=LOCAL_ONLY; fix I17 29/08: antes escribia 1=ALL_SKIP_DECODING)
    prefs.pos_configured = 1;        // BP: 72h pos / 72h nodeinfo / 12h telem
    prefs.nodeinfo_configured = 1;
    prefs.telem_configured = 1;
    prefs.deploy_done = 0;
    navaAutoFavoriteEnabled = true;
    setBleForceDisabled(false);

    saveResiliencePrefs();
}

void NavaCLIModule::ensureNavadminChannel()
{
    meshtastic_Channel &ch1 = channels.getByIndex(1);
    
    // Si el Slot 1 ya es Navadmin, no hay nada que hacer
    if (ch1.has_settings && ch1.role == meshtastic_Channel_Role_SECONDARY && strcmp(ch1.settings.name, "Navadmin") == 0) {
        // V5.3 (arreglo 7): el NOMBRE y el PAPEL no bastan. Si alguien le ha cambiado la CLAVE desde la
        // app manteniendo el nombre, el canal deja de ser de rescate EN SILENCIO: el nodo no lo detecta, y
        // el respaldo tampoco lo arregla porque el slot 1 NO forma parte de /resilience.bin. Hay un
        // agravante: como la HUELLA del canal depende del nombre Y de la clave, con otra clave el nodo
        // DEJA DE DESCIFRAR ese canal, asi que ni siquiera oiria a quien intentara rescatarlo.
        if (!(ch1.settings.psk.size == 1 && ch1.settings.psk.bytes[0] == 0x01)) {
            // En modo radioaficionado (licencia) los canales van EN TEXTO CLARO a proposito, asi que NO se
            // repone la clave publica: si se repusiera, el rescate volveria a quedar cifrado en cada
            // arranque de un modo que debe ir sin cifrar. Se mira QUIEN es el nodo antes de tocar la clave.
            if (owner.is_licensed) return;
            LOG_WARN("NavaCLI: el canal Navadmin (slot 1) tenia una clave distinta de la publica: restaurandola");
            logEvent("NAVADMIN CLAVE RESTAURADA");
            // Se limpia el resto del bufer: la clave vieja no debe quedarse en RAM detras de la nueva.
            memset(ch1.settings.psk.bytes, 0, sizeof(ch1.settings.psk.bytes));
            ch1.settings.psk.size = 1;
            ch1.settings.psk.bytes[0] = 0x01;
            channels.setChannel(ch1);
            channels.onConfigChanged();
            nodeDB->saveToDisk(SEGMENT_CHANNELS);
        }
        return;
    }

    // Si el Slot 1 tiene un canal previo configurado del usuario (que NO es Navadmin)
    if (ch1.has_settings && ch1.role != meshtastic_Channel_Role_DISABLED && ch1.settings.name[0] != '\0') {
        int freeSlot = -1;
        for (int i = 2; i < MAX_NUM_CHANNELS; i++) {
            const meshtastic_Channel &cand = channels.getByIndex(i);
            if (!cand.has_settings || cand.role == meshtastic_Channel_Role_DISABLED) {
                freeSlot = i;
                break;
            }
        }
        if (freeSlot >= 2) {
            LOG_INFO("NavaCLI: Reubicando canal previo de slot 1 hacia slot %d para dar paso a Navadmin", freeSlot);
            meshtastic_Channel movedCh = ch1;
            movedCh.index = freeSlot;
            channels.setChannel(movedCh);
            syncCustomChannelFromConfig(freeSlot);
        } else {
            LOG_WARN("NavaCLI: Todos los slots ocupados (0..7). Sustituyendo slot 1 por Navadmin prioritario.");
        }
    }

    // Aprovisionar Navadmin en Slot 1
    meshtastic_Channel navadminCh = meshtastic_Channel_init_zero;
    navadminCh.index = 1;
    navadminCh.role = meshtastic_Channel_Role_SECONDARY;
    navadminCh.has_settings = true;
    strcpy(navadminCh.settings.name, "Navadmin");
    navadminCh.settings.psk.size = 1;
    navadminCh.settings.psk.bytes[0] = 0x01;
    navadminCh.settings.module_settings.position_precision = 0;
    navadminCh.settings.uplink_enabled = false;
    navadminCh.settings.downlink_enabled = false;
    navadminCh.settings.has_module_settings = true;
    channels.setChannel(navadminCh);

    channels.onConfigChanged();
    nodeDB->saveToDisk(SEGMENT_CHANNELS);
    LOG_INFO("NavaCLI: Canal 1 Navadmin auto-aprovisionado en Flash con exito.");
}

void NavaCLIModule::adoptExistingOperationalConfig()
{
    bool changed = false;

    // 1. Claves de administración del dueño (respetando soberanía: no inyectar MasterNode si el dueño ya tiene clave)
    const meshtastic_Config_SecurityConfig &sec = config.security;
    bool hasOwnerKey = false;
    for (pb_size_t i = 0; i < sec.admin_key_count && i < 3; i++) {
        const uint8_t *k = sec.admin_key[i].bytes;
        size_t sz = sec.admin_key[i].size;
        if (sz == 32 && navaKeyIsValid(k) && !navaKeyIsProjectKey(k)) {
            hasOwnerKey = true;
            if (i == 0 && navaKeyIsEmpty(prefs.keySlot0Own)) {
                memcpy(prefs.keySlot0Own, k, 32);
                changed = true;
                LOG_INFO("NavaCLI: Respaldo pasivo - Clave admin de dueno slot 0 absorbida hacia /resilience.bin");
            } else if (i == 1 && navaKeyIsEmpty(prefs.keySlot1)) {
                memcpy(prefs.keySlot1, k, 32);
                changed = true;
                LOG_INFO("NavaCLI: Respaldo pasivo - Clave admin slot 1 absorbida hacia /resilience.bin");
            } else if (i == 2 && navaKeyIsEmpty(prefs.keySlot2)) {
                memcpy(prefs.keySlot2, k, 32);
                changed = true;
                LOG_INFO("NavaCLI: Respaldo pasivo - Clave admin slot 2 absorbida hacia /resilience.bin");
            }
        }
    }

    // Si el nodo NO tenía ninguna clave admin configurada (nodo virgen o sin administrador configurado):
    // Se asegura de que la clave oficial de MasterNode de fábrica esté inyectada en admin_key[0]
    if (!hasOwnerKey && sec.admin_key_count == 0) {
#ifdef USERPREFS_USE_ADMIN_KEY_0
        static const uint8_t projK[] = USERPREFS_USE_ADMIN_KEY_0;
        if (sizeof(projK) == 32) {
            memcpy(config.security.admin_key[0].bytes, projK, 32);
            config.security.admin_key[0].size = 32;
            config.security.admin_key_count = 1;
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            LOG_INFO("NavaCLI: Nodo virgen sin administrador previo - Clave MasterNode de fabrica inyectada");
        }
#endif
    }

    // 2. Canales secundarios (Slots 2..7): absorber canales preexistentes si no estaban guardados en resilience.bin
    for (uint8_t i = 2; i < MAX_NUM_CHANNELS; i++) {
        uint8_t idx = i - 2;
        const meshtastic_Channel &ch = channels.getByIndex(i);
        ResilientChannel &rc = prefs.customChannels[idx];
        if (rc.is_active == 0 && ch.has_settings && ch.role != meshtastic_Channel_Role_DISABLED && ch.settings.name[0] != '\0') {
            rc.is_active = 1;
            strncpy(rc.name, ch.settings.name, sizeof(rc.name) - 1);
            rc.name[sizeof(rc.name) - 1] = '\0';
            if (ch.settings.psk.size > 0 && ch.settings.psk.size <= 32) {
                memcpy(rc.psk, ch.settings.psk.bytes, ch.settings.psk.size);
                rc.psk_len = ch.settings.psk.size;
            } else {
                rc.psk[0] = 0x01;
                rc.psk_len = 1;
            }
            rc.uplink_enabled = ch.settings.uplink_enabled ? 1 : 0;
            rc.downlink_enabled = ch.settings.downlink_enabled ? 1 : 0;
            changed = true;
            LOG_INFO("NavaCLI: Respaldo pasivo - Canal secundario slot %d ('%s') absorbido hacia /resilience.bin", i, rc.name);
        }
    }

    // 3. Canal 0 Primario
    if (prefs.ch0_configured == 0) {
        const meshtastic_Channel &ch0 = channels.getByIndex(0);
        if (ch0.has_settings && ch0.settings.name[0] != '\0') {
            strncpy(prefs.ch0_name, ch0.settings.name, sizeof(prefs.ch0_name) - 1);
            prefs.ch0_name[sizeof(prefs.ch0_name) - 1] = '\0';
            if (ch0.settings.psk.size > 0 && ch0.settings.psk.size <= 32) {
                memcpy(prefs.ch0_psk, ch0.settings.psk.bytes, ch0.settings.psk.size);
                prefs.ch0_psk_len = ch0.settings.psk.size;
            } else {
                prefs.ch0_psk[0] = 0x01;
                prefs.ch0_psk_len = 1;
            }
            prefs.ch0_configured = 1;
            changed = true;
            LOG_INFO("NavaCLI: Respaldo pasivo - Canal 0 ('%s') absorbido hacia /resilience.bin", prefs.ch0_name);
        }
    }

    // 4. Capa Física LoRa
    if (prefs.lora_configured == 0) {
        const meshtastic_Config_LoRaConfig &lora = config.lora;
        prefs.lora_use_preset = lora.use_preset ? 1 : 0;
        prefs.lora_modem_preset = (uint8_t)lora.modem_preset;
        prefs.lora_bandwidth = lora.bandwidth;
        prefs.lora_spread_factor = lora.spread_factor;
        prefs.lora_coding_rate = lora.coding_rate;
        prefs.lora_channel_num = lora.channel_num;
        prefs.lora_override_frequency = lora.override_frequency;
        prefs.lora_tx_power = lora.tx_power;
        prefs.lora_configured = 1;
        changed = true;
        LOG_INFO("NavaCLI: Respaldo pasivo - Capa Fisica LoRa absorbida hacia /resilience.bin");
    }

    // 5. (V5.1) La absorcion del nombre del primer arranque se ELIMINO: congelaba nombres
    //    sin permiso (incluido el de fabrica). El nombre lo gestiona la app (hook
    //    handleSetOwner -> syncOwnerNameToResilience) o /nava set_name; nada mas.

    // 6. Rol del dispositivo
    if (prefs.role == 0xFF && config.device.role <= meshtastic_Config_DeviceConfig_Role_ROUTER) {
        prefs.role = (uint8_t)config.device.role;
        changed = true;
        LOG_INFO("NavaCLI: Respaldo pasivo - Rol (%d) absorbido hacia /resilience.bin", prefs.role);
    }

    // 7. Guardado si hubo cambios
    if (changed) {
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Respaldo pasivo completado y guardado en /resilience.bin con exito.");
    }
}

// --- V2: acceso estatico a los flags de sueño (leidos desde main.cpp pre-check) ---
static bool navaResiliencePeek(uint8_t &sleepMsgsOut, uint8_t &wasInSleepOut)
{
    sleepMsgsOut = 1;
    wasInSleepOut = 0;
    // Auditoria 26/08: blindado con spiLock (colision SPI con la radio LoRa, mismo patron NAV7)
    concurrency::LockGuard g(spiLock);
    if (FSCom.exists("/resilience.bin")) {
        File f = FSCom.open("/resilience.bin", FILE_O_READ);
        if (f) {
            ResiliencePrefs tmp;
            memset(&tmp, 0, sizeof(tmp));
            size_t fileSize = f.size();
            if (fileSize > 0 && fileSize <= sizeof(tmp)) {
                f.read((uint8_t *)&tmp, fileSize);
            }
            f.close();
            if (tmp.magic == 0x52455349) {
                if (fileSize != sizeof(tmp) || tmp.version != NAVS_RESILIENCE_VERSION) {
                    sleepMsgsOut = 1;
                    wasInSleepOut = 0;
                    return true;
                }
                sleepMsgsOut = tmp.sleepMsgs;
                wasInSleepOut = tmp.wasInSleep;
                return true;
            }
        }
    }
    return false;
}

bool NavaCLIModule::peekSleepMsgsEnabled()
{
    uint8_t sm, ws;
    navaResiliencePeek(sm, ws);
    return sm != 0;
}

// Lee solo la cabecera: magic y vbat_cutoff estan en los mismos offsets en todas las versiones. 0 = sin dato.
uint16_t NavaCLIModule::peekVbatCutoff()
{
    static_assert(offsetof(ResiliencePrefs, magic) == 0 && offsetof(ResiliencePrefs, vbat_cutoff) == 4, "peekVbatCutoff");
    uint32_t magic = 0;
    uint16_t cutoff = 0;
    concurrency::LockGuard g(spiLock);
    File f = FSCom.open("/resilience.bin", FILE_O_READ);
    if (!f)
        return 0;
    const bool ok = f.read((uint8_t *)&magic, sizeof(magic)) == sizeof(magic) &&
                    f.read((uint8_t *)&cutoff, sizeof(cutoff)) == sizeof(cutoff);
    f.close();
    return ok && magic == 0x52455349 && cutoff >= 2400 && cutoff <= 3600 ? cutoff : 0;
}

bool NavaCLIModule::peekWasInSleep()
{
    uint8_t sm, ws;
    navaResiliencePeek(sm, ws);
    return ws != 0;
}

void NavaCLIModule::navaSetWasInSleep(bool on)
{
    ResiliencePrefs tmp;
    memset(&tmp, 0, sizeof(tmp));
    bool exists = false;
    // Auditoria 15/09/2026 (F1): marca de "este fichero necesitaba saneado/migracion". NO se puede usar
    // `tmp.version != NAVS_RESILIENCE_VERSION` para detectarlo, porque el bloque de saneado SOBRESCRIBE
    // la version a la actual en sus dos ramas: la condicion seria siempre falsa y la guarda de abajo
    // tiraria el saneado (dejando el fichero viejo intacto -> Clean Slate -> reset de fabrica).
    bool sanitized = false;
    // Auditoria 26/08: blindado con spiLock (colision SPI con la radio LoRa, mismo patron NAV7)
    concurrency::LockGuard g(spiLock);
    if (FSCom.exists("/resilience.bin")) {
        File f = FSCom.open("/resilience.bin", FILE_O_READ);
        if (f) {
            size_t fileSize = f.size();
            if (fileSize > 0 && fileSize <= sizeof(tmp)) {
                f.read((uint8_t *)&tmp, fileSize);
                if (tmp.magic == 0x52455349) {
                    exists = true;
                    if (fileSize != sizeof(tmp) || tmp.version != NAVS_RESILIENCE_VERSION) {
                        sanitized = true;
                        tmp.autoFavCount = 0;
                        memset(tmp.autoFavIds, 0, sizeof(tmp.autoFavIds));
                        tmp.sleepMsgs = 1;
                        tmp.reserved = 0;
                        tmp.role = 0xFF;
                        tmp.cliChannelSlot = 1;
                        tmp.navadminMuted = 0;
                        memset(tmp.customChannels, 0, sizeof(tmp.customChannels));
                        tmp.ok_to_mqtt = 0;
                        tmp.fixed_pin = 0;
                        tmp.fixed_pos_lat = 0;
                        tmp.fixed_pos_lon = 0;
                        tmp.fixed_pos_alt = 0;
                        tmp.fixed_pos_enabled = 0;
                        tmp.beacon_interval_secs = 0;
                        tmp.pos_tx_secs = 259200;
                        tmp.nodeinfo_tx_secs = 259200;
                        tmp.telem_device_secs = 43200;
                        tmp.telem_env_secs = 43200;
                        tmp.telem_power_secs = 43200;
                        tmp.telem_air_secs = 43200;
                        tmp.telem_health_secs = 43200;
                        tmp.ignoredCount = 0;
                        memset(tmp.ignoredNodes, 0, sizeof(tmp.ignoredNodes));
                        if (tmp.version == 0x4E415638) {
                            // NAV9: fichero NAV8 -> migracion preservadora (ya desplegado)
                            tmp.deploy_done = 1;
                            tmp.pos_configured = 1;
                            tmp.nodeinfo_configured = 1;
                            tmp.telem_configured = 1;
                            tmp.rebroadcast_mode = 0xFF;
                        } else {
                            // NAV9: fichero corrupto/ajeno -> BP + despliegue pendiente
                            tmp.deploy_done = 0;
                            tmp.rebroadcast_mode = 2; // LOCAL_ONLY (H17d 15/09/2026: ponia 1=ALL_SKIP_DECODING, que retransmite MAS de lo que dicen los 16 perfiles)
                            tmp.pos_configured = 1;
                            tmp.nodeinfo_configured = 1;
                            tmp.telem_configured = 1;
                        }
                        tmp.version = NAVS_RESILIENCE_VERSION;
                        if (tmp.chemistry > 3) tmp.chemistry = 0;
                        if (tmp.vbat_cutoff < 2400 || tmp.vbat_cutoff > 3600) tmp.vbat_cutoff = 3500;
                        if (tmp.vwake_level < 1 || tmp.vwake_level > 5) tmp.vwake_level = 3;
                        if (tmp.tx_disabled > 1) tmp.tx_disabled = 0;
                        if (tmp.ble_disabled > 1) tmp.ble_disabled = 0;
                    }
                }
            }
            f.close();
        }
    }
    if (!exists) {
        tmp.magic = 0x52455349;
        tmp.sleepMsgs = 1;
        tmp.auto_fav = 1;
        tmp.role = 0xFF;
        #if defined(USERPREFS_BATTERY_CHEMISTRY_SODIUM)
            tmp.chemistry = 2; // SODIUM
            // NAVARICO-V6 (cambio B): 3000/5, no 2600/1. Ver el comentario largo en
            // installSurvivalBaseline(): con 2600/1 el nodo no puede despertar (sin flanco de subida).
            tmp.vbat_cutoff = 3000;
            tmp.vwake_level = 5;
        #else
            tmp.chemistry = 0; // LIPO
            tmp.vbat_cutoff = 3500;
            tmp.vwake_level = 3;
        #endif
        tmp.tx_disabled = 0;
        tmp.ble_disabled = 0;
        tmp.autoFavCount = 0;
        memset(tmp.autoFavIds, 0, sizeof(tmp.autoFavIds));
        tmp.wasInSleep = 0;
        tmp.reserved = 0;
        tmp.cliChannelSlot = 1;
        tmp.navadminMuted = 0;
        memset(tmp.customChannels, 0, sizeof(tmp.customChannels));
        tmp.ok_to_mqtt = 0;
        tmp.fixed_pin = 0;
        tmp.fixed_pos_lat = 0;
        tmp.fixed_pos_lon = 0;
        tmp.fixed_pos_alt = 0;
        tmp.fixed_pos_enabled = 0;
        tmp.beacon_interval_secs = 0;
        tmp.pos_tx_secs = 259200;
        tmp.nodeinfo_tx_secs = 259200;
        tmp.telem_device_secs = 43200;
        tmp.telem_env_secs = 43200;
        tmp.telem_power_secs = 43200;
        tmp.telem_air_secs = 43200;
        tmp.telem_health_secs = 43200;
        tmp.ignoredCount = 0;
        memset(tmp.ignoredNodes, 0, sizeof(tmp.ignoredNodes));
        // NAV9: BP de primera instalacion (despliegue completo pendiente en el primer tick)
        tmp.rebroadcast_mode = 2; // LOCAL_ONLY (H17d 15/09/2026: ponia 1=ALL_SKIP_DECODING, que retransmite MAS de lo que dicen los 16 perfiles)
        tmp.pos_configured = 1;
        tmp.nodeinfo_configured = 1;
        tmp.telem_configured = 1;
        tmp.deploy_done = 0;
        tmp.version = NAVS_RESILIENCE_VERSION;
    }
    // GUARDA 1 (V5.3 F1, portada 24/09/2026): si el valor YA es el correcto, no reescribir. Sin esto el
    // pre-check reescribia /resilience.bin ENTERO en cada arranque con bateria baja (varias veces al dia
    // en invierno). Solo vale si el fichero NO necesita nada mas: si falta, o si traia migracion/saneado
    // pendiente, HAY que escribir aunque wasInSleep no cambie (si no se tirarian el saneado y la
    // migracion NAV8, que es el unico rescate que les queda).
    bool coherenceNeeded = (!exists || sanitized);
    if (!coherenceNeeded && tmp.wasInSleep == (on ? 1 : 0)) {
        return;
    }
    // GUARDA DE POTENCIA (V5.3, portada 24/09/2026): no escribir con la alimentacion en un nivel
    // inseguro. Esta funcion se ejecuta JUSTO cuando la bateria esta por debajo del corte, o sea en el
    // peor momento posible para una escritura: un brownout a mitad deja el fichero truncado ->
    // Clean Slate -> reset de fabrica. NodeDB usa esta misma comprobacion en TODOS sus guardados.
    if (!powerHAL_isPowerLevelSafe()) {
        LOG_WARN("navaSetWasInSleep: nivel de potencia inseguro, no se escribe /resilience.bin");
        return;
    }
    // ORDEN CORRECTO (V5.3): primero se cambia el dato y DESPUES se recalcula el CRC. Nuestra version
    // calculaba el CRC ANTES de poner wasInSleep, asi que el CRC cubria el valor VIEJO: al arrancar,
    // loadResiliencePrefs() rechazaba el fichero por CRC invalido -> Clean Slate -> redespliegue ->
    // reinicio, con la bateria aun baja. Este fallo lo introdujo el arreglo del CRC de la auditoria.
    tmp.wasInSleep = on ? 1 : 0;
    tmp.crc32 = crc32Buffer(&tmp, offsetof(ResiliencePrefs, crc32));
    // V5.3 (F5): borrar el temporal ANTES de abrirlo. En nRF52 FILE_O_WRITE NO trunca (abre con
    // LFS_O_RDWR|LFS_O_CREAT y hace seek al FINAL), asi que un .tmp huerfano -de un corte entre close y
    // rename, o de un rename fallido que se conserva a proposito- haria que el contenido nuevo se
    // AÑADIESE al viejo: written == sizeof(tmp) seguiria siendo TRUE, el rename sobrescribiria y
    // /resilience.bin quedaria al DOBLE de tamaño -> loadResiliencePrefs lo rechaza (exige
    // fileSize <= sizeof) -> Clean Slate -> reset a linea base.
    if (FSCom.exists("/resilience.tmp")) {
        FSCom.remove("/resilience.tmp");
    }
    File f = FSCom.open("/resilience.tmp", FILE_O_WRITE);
    if (f) {
        size_t written = f.write((const uint8_t *)&tmp, sizeof(tmp));
        f.close();
        if (written == sizeof(tmp)) {
            // V5.3 (F4): NO borrar el bueno antes de saber si el renombrado funciona. lfs_rename
            // SOBRESCRIBE el destino y es atomico, asi que no hace falta borrar nada: basta con
            // comprobar el retorno. Nuestra version borraba /resilience.bin y reintentaba: si el
            // reintento fallaba, el bueno ya no existia y la unica copia quedaba en el temporal, que el
            // arranque siguiente borra -> Clean Slate -> reset de fabrica.
            if (!FSCom.rename("/resilience.tmp", "/resilience.bin")) {
                LOG_ERROR("navaSetWasInSleep: no se pudo sustituir /resilience.bin; "
                          "los datos nuevos quedan en /resilience.tmp");
            }
        } else {
            LOG_WARN("navaSetWasInSleep: escritura incompleta, se conserva el fichero anterior");
            FSCom.remove("/resilience.tmp");
        }
    }
}

void NavaCLIModule::navaSetVivoPending()
{
    navaVivoPendingGlobal = true;
}

bool NavaCLIModule::navaGetVivoPending()
{
    return navaVivoPendingGlobal;
}

void NavaCLIModule::navaSetReservaPending()
{
    navaReservaPendingGlobal = true;
}

bool NavaCLIModule::navaGetReservaPending()
{
    return navaReservaPendingGlobal;
}

bool NavaCLIModule::navaIsMuteActive()
{
    if (navaCLIModule && navaCLIModule->muteUntilMs > 0) {
        if ((int32_t)(millis() - navaCLIModule->muteUntilMs) < 0) {
            return true;
        } else {
            navaCLIModule->muteUntilMs = 0;
            return false;
        }
    }
    return false;
}

// V5.3 (portado 24/09/2026): el silencio del canal publico (navadmin_mute) SOLO es efectivo si la
// consola vive en otro canal, porque el canal de la consola nunca se silencia. Lo usan el filtro de
// comandos y el de respuestas del enrutador, para que los dos digan lo mismo: antes esa condicion
// estaba escrita A MANO en dos sitios y podia divergir.
bool NavaCLIModule::navaNavadminMutedEffective()
{
    if (!navaCLIModule || !navaCLIModule->prefs.navadminMuted) return false;
    uint8_t cliSlot = navaCLIModule->prefs.cliChannelSlot;
    if (cliSlot < 1 || cliSlot > 7) cliSlot = 1;
    return cliSlot != 1;
}

// V5.3 (portado 24/09/2026): con el silencio del canal publico efectivo no se contesta ni se confirma
// presencia por el canal 1: el ACUSE DE RECIBO tambien revela que el nodo esta ahi. Antes seguiamos
// mandando los ACK del canal 1 con el silencio activo, o sea que el nodo se delataba igual.
// OJO: a este ayudante se le llama TAMBIEN desde los enrutadores, donde el paquete puede venir todavia
// SIN descifrar: ahi el canal es la HUELLA y no el numero, asi que hay que comparar con la huella (el
// mismo defecto de familia que ya se corrigio en el tunel del panico).
bool NavaCLIModule::navaSilenciarRespuestasCh1(const meshtastic_MeshPacket *p)
{
    if (!p) return false;
    if (!navaNavadminMutedEffective()) return false;
    if (p->which_payload_variant == meshtastic_MeshPacket_decoded_tag) {
        return p->channel == 1;
    }
    int16_t huella = channels.getHash(1);
    return (huella >= 0 && p->channel == (uint8_t)huella);
}

// V5.3: con el mute activo el nodo NO se queda sordo: pasan los privados dirigidos a el (por ahi llega
// "mute off" y entran los comandos de administracion, que es la via de vuelta por radio). El mute promete
// no REENVIAR trafico ajeno y un paquete dirigido a nosotros nunca se reenvia (perhapsRebroadcast exige
// !isToUs), asi que esto no incumple la promesa. Antes del descifrado esto es lo unico fiable: el `to`
// viaja en claro. Las ALERTAS de difusion NO se pueden distinguir aqui (la prioridad no viaja en los
// paquetes recibidos), asi que se descartan igual que el resto.
bool NavaCLIModule::navaMuteAllowsPacket(const meshtastic_MeshPacket *p)
{
    if (p == nullptr) return false;
    if (p->to != NODENUM_BROADCAST && p->to == nodeDB->getNodeNum()) return true;
    return false;
}

void NavaCLIModule::recordRoutedPacket()
{
    if (navaCLIModule) {
        navaCLIModule->statsRoutedPackets++;
    }
}

void NavaCLIModule::logRamEvent(const char *msg)
{
    if (navaCLIModule) {
        navaCLIModule->logEvent("%s", msg);
    }
}

void NavaCLIModule::logEvent(const char *fmt, ...)
{
    char buf[48];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    ramLogs[ramLogHead].uptime = millis() / 1000;
    strncpy(ramLogs[ramLogHead].msg, buf, sizeof(ramLogs[0].msg) - 1);
    ramLogs[ramLogHead].msg[sizeof(ramLogs[0].msg) - 1] = '\0';
    ramLogHead = (ramLogHead + 1) % 16;
    if (ramLogCount < 16) ramLogCount++;
}

bool NavaCLIModule::handleLowBatteryEvent()
{
#ifdef ARCH_ESP32
    // DISENO DELIBERADO - NO ES UN FALLO. NO REPORTAR COMO BUG.
    //
    // NAVARICO-V6 (traspaso NavaTastic 15/09, cambio A): en ESP32 esta funcion NO debe tomar el
    // control. El contrato del gancho es "true = el motor se encarga; false = que siga el flujo
    // OFICIAL de Meshtastic". Devolviendo true, el motor se hacia cargo y dormia con
    // doDeepSleep(portMAX_DELAY), y en ESP32 el temporizador de despertar SOLO se arma si el valor
    // NO es portMAX_DELAY (ver platform/esp32/main-esp32.cpp, cpuDeepSleep): el nodo quedaba
    // dormido sin temporizador, es decir, solo volvia con el boton fisico.
    //
    // El diagnostico correcto NO es "le falta despertador" (eso seria proponer dormir con
    // temporizador en ESP32, que es LO CONTRARIO de lo decidido): es que **los ESP32 no soportan
    // el sistema Navarrico de dormir-despertar** y aqui manda el codigo OFICIAL. Ver decisiones
    // D-1 y D-2 del traspaso.
    //
    // NO confundir con Power::shutdown() (apagado A PETICION, boton/App): ese si usa
    // doDeepSleep(DELAY_FOREVER) en ESP32 y es CORRECTO. El log se parece; el caso no.
    return false;
#else
    if (sleepPending) {
        return true;
    }
    sleepPending = true;
    sleepTime = millis() + 5000; // fallback por si no hay aviso o falla encolar
    prefs.wasInSleep = 1;
    saveResiliencePrefs();

    logEvent("LOWBAT sleep diferido");

    if (prefs.sleepMsgs) {
        char buf[220];
        snprintf(buf, sizeof(buf), "[Sueno] %s id%08x | %s | sueno profundo, despertara >= %u mV",
                 owner.long_name, (unsigned int)nodeDB->getNodeNum(), buildEnergyLine().c_str(),
                 (unsigned int)navaGetLpcompWakeMv());
        uint8_t targetChan = prefs.cliChannelSlot;
        if (targetChan < 1 || targetChan > 7) targetChan = 1;
        enqueueResponse(NODENUM_BROADCAST, targetChan, buf, true, true);
    }
    return true;
#endif // ARCH_ESP32
}

bool NavaCLIModule::saveResiliencePrefs() {
    prefs.magic = 0x52455349;
    prefs.version = NAVS_RESILIENCE_VERSION;
    prefs.crc32 = crc32Buffer(&prefs, offsetof(ResiliencePrefs, crc32));

    concurrency::LockGuard g(spiLock);
    // V5.3 (F5 del 15/09, portado 24/09/2026): borrar el temporal ANTES de abrirlo. En nRF52
    // FILE_O_WRITE NO trunca (escribe al final), asi que un /resilience.tmp huerfano se
    // concatenaria al contenido nuevo: written == sizeof seguiria siendo cierto, /resilience.bin
    // quedaria al DOBLE de tamano y el arranque siguiente lo rechazaria -> CLEAN SLATE, o sea
    // perder toda la configuracion persistida del motor. Faltaba en ESTA funcion (el mismo
    // arreglo ya estaba en navaSetWasInSleep y en otros tres sitios).
    if (FSCom.exists("/resilience.tmp")) {
        FSCom.remove("/resilience.tmp");
    }
    bool ok = false;
    File f = FSCom.open("/resilience.tmp", FILE_O_WRITE);
    if (f) {
        size_t written = f.write((const uint8_t*)&prefs, sizeof(prefs));
        f.close();
        if (written == sizeof(prefs)) {
            // NAVARICO-V6 (traspaso NavaTastic 15/09, cambio F): intentar el renombrado SIN borrar
            // primero el bueno; solo si falla (littlefs 1.6 da LFS_ERR_EXIST si el destino existe)
            // se borra y se reintenta. Y se comprueba el retorno en los dos casos: antes se
            // ignoraba, y un renombrado fallido tras el borrado dejaba al nodo SIN fichero.
            ok = FSCom.rename("/resilience.tmp", "/resilience.bin");
            if (!ok) {
                FSCom.remove("/resilience.bin");
                ok = FSCom.rename("/resilience.tmp", "/resilience.bin");
                if (!ok) {
                    LOG_ERROR("NavaCLI: no se pudo sustituir /resilience.bin; se conserva el temporal");
                }
            }
        } else {
            FSCom.remove("/resilience.tmp");
        }
    }
    return ok;
}

// La reparacion de la 2.8.4 formatea la memoria en marcha y solo repone los ficheros oficiales. NodeDB llama aqui justo
// despues de formatear. /pending.bin no se repone a proposito: la orden sigue armada en RAM, y volver a crear el fichero
// pondria a cero su contador de reintentos.
bool NavaCLIModule::settingsInRam()
{
    return navaCLIModule && navaCLIModule->firstRunDone;
}

static bool navaWiped = false; // hay un wipe en marcha: el nodo se reinicia sin nuestros ajustes

bool NavaCLIModule::resaveAfterFormat()
{
    if (!navaCLIModule || navaWiped)
        return true;
    bool ok = navaCLIModule->saveResiliencePrefs();
    ok = navaRelay::resave() && ok;
    if (navaFrCountCached > 0) { // contador de resets heredado de la V5
        concurrency::LockGuard g(spiLock);
        File f = FSCom.open("/fr.bin", FILE_O_WRITE);
        if (f) {
            ok = f.write((const uint8_t *)&navaFrCountCached, sizeof(navaFrCountCached)) == sizeof(navaFrCountCached) && ok;
            f.close();
        } else {
            ok = false;
        }
    }
    if (ok)
        LOG_INFO("NavaCLI: ajustes de /nava repuestos tras formatear");
    else
        LOG_ERROR("NavaCLI: no se pudieron reponer todos los ajustes de /nava tras formatear");
    return ok;
}

// Helper: motivo de reset de Nordic nRF52 decodificado a texto corto
// NAVARICO-V6 (27/09/2026): LAS MASCARAS ESTABAN MAL. Estaban desplazadas 12 bits y sin el bit del
// comparador: decian 0x10=OFF, 0x20=LPCOMP, 0x40=DIF, 0x80=NFC, 0x10000=VBUS. En el nRF52840 los
// bits reales (CMSIS, POWER_RESETREAS_*_Pos) son: 0=RESETPIN, 1=DOG, 2=SREQ, 3=LOCKUP, 16=OFF,
// 17=LPCOMP, 18=DIF, 19=NFC, 20=VBUS. Consecuencia del error: un despertar POR BATERIA (LPCOMP,
// 0x20000) salia como "UNKNOWN" y uno por apagado (0x10000) como "VBUS", asi que el aviso [Boot]
// NUNCA podia atribuir un despertar al comparador -- justo la evidencia que hace falta para
// verificar esto. Se comprueba mejor por el HEXADECIMAL que por el nombre.
static const char *navaricoResetReasonName(uint32_t reas)
{
    if (reas == 0) return "POWER_ON";
#if defined(ARCH_NRF52)
    if (reas & POWER_RESETREAS_RESETPIN_Msk) return "RESETPIN";
    if (reas & POWER_RESETREAS_DOG_Msk) return "DOG";
    if (reas & POWER_RESETREAS_SREQ_Msk) return "SREQ";
    if (reas & POWER_RESETREAS_LOCKUP_Msk) return "LOCKUP";
    if (reas & POWER_RESETREAS_OFF_Msk) return "OFF_RESET";
    if (reas & POWER_RESETREAS_LPCOMP_Msk) return "LPCOMP";
    if (reas & POWER_RESETREAS_DIF_Msk) return "DIF";
    if (reas & POWER_RESETREAS_NFC_Msk) return "NFC";
    if (reas & POWER_RESETREAS_VBUS_Msk) return "VBUS";
#else
    // NAVARICO-V6 (30/09/2026): POWER_RESETREAS es un periferico de Nordic y estas mascaras NO
    // existen fuera de nRF52, asi que este fichero NO COMPILABA para las 4 recetas Heltec de ESP32
    // (roto desde el 27/09/2026: nadie las compilaba). En ESP32 rawResetReason se queda a 0 -lo fija
    // el bloque de stubs de arriba-, asi que la funcion sale por "POWER_ON" y nunca llega aqui:
    // la guarda esta para que COMPILE en las 16 recetas, no porque haya mascaras equivalentes.
#endif
    return "UNKNOWN";
}

// ============================================================================================
// D-7 (15/09/2026): PERSISTENCIA DE LA ORDEN DIFERIDA (/pending.bin)
// --------------------------------------------------------------------------------------------
// La orden diferida vivia SOLO en RAM. Si en la ventana de gracia llegaba otro comando, o el nodo
// se reiniciaba, o se iba la luz, la orden se perdia EN SILENCIO. Lo grave: en los comandos de radio
// (entonces set_lora/set_freq, hoy set_preset y set_url) el reinicio ES lo que aplica el cambio, asi
// que el nodo quedaba en la frecuencia vieja con la config nueva en disco y cambiaba de canal solo,
// semanas despues, sin que nadie lo tocara.
// Y al reves: un wipe o un keys_clear perdidos hacian creer al operador algo que no ocurrio.
//
// Se guarda en FICHERO PROPIO, no en ResiliencePrefs: asi NO se toca el layout del struct, no hay
// que subir NAVS_RESILIENCE_VERSION ni forzar migracion en los nodos desplegados.
// Escritura con el mismo patron seguro que /resilience.bin: temporal + renombrado atomico.
// ============================================================================================
#define NAV_PENDING_MAGIC 0x50454E44u // "PEND"
// v2 (15/09/2026): la v1 se escribia pero NO se borraba en los casos que reinician, lo que producia
// un bucle de reinicio infinito. Con la version subida, cualquier /pending.bin v1 que haya quedado
// escrito en un nodo se considera no valido al arrancar (loadPendingAction lo descarta y lo borra
// sin ejecutar nada), asi que el arreglo SE PUEDE APLICAR POR RE-FLASHEO: no hace falta ir a borrar
// el fichero a mano ni hacer un erase completo en los nodos afectados.
// v3 (15/09/2026): se aprovecha el byte reservado del struct como CONTADOR DE REINTENTOS, para que
// una orden que no consigue ejecutarse no deje el nodo en ciclo permanente. Con la version subida,
// cualquier /pending.bin v1 o v2 que hubiera quedado escrito se descarta al arrancar sin ejecutar
// nada, asi que los arreglos se pueden aplicar por re-flasheo.
#define NAV_PENDING_VERSION 3
// Arranques que se re-arma una orden sin conseguir ejecutarla antes de descartarla. 4 da margen a un
// corte de luz puntual sin dejar el nodo atrapado en un ciclo.
#define NAV_PENDING_MAX_RETRIES 4

struct NavaPendingAction {
    uint32_t magic;
    uint16_t version;
    uint8_t action;  // NavaDeferredAction
    uint8_t retries; // nº de arranques que han re-armado esta orden SIN llegar a ejecutarla
    uint32_t param;  // parametro de la orden (p.ej. segundos de tormenta)
    uint32_t crc32;  // cubre todo lo anterior
};

void NavaCLIModule::savePendingAction(NavaDeferredAction act)
{
    // Solo se llama con acciones reales (persistir NONE no tiene sentido y no tiene llamantes).
    NavaPendingAction pa;
    memset(&pa, 0, sizeof(pa));
    pa.magic = NAV_PENDING_MAGIC;
    pa.version = NAV_PENDING_VERSION;
    pa.action = (uint8_t)act;
    pa.param = 0;   // sin parametro: STORM, la unica que lo llevaba, es temporal y no se persiste
    pa.retries = 0; // se incrementa en cada arranque que re-arma la orden (ver loadPendingAction)
    pa.crc32 = crc32Buffer(&pa, offsetof(NavaPendingAction, crc32));

    concurrency::LockGuard g(spiLock);
    // En nRF52 FILE_O_WRITE no trunca: hay que borrar antes o el contenido se acumula.
    if (FSCom.exists("/pending.tmp")) FSCom.remove("/pending.tmp");
    File f = FSCom.open("/pending.tmp", FILE_O_WRITE);
    if (f) {
        size_t written = f.write((const uint8_t *)&pa, sizeof(pa));
        f.close();
        if (written == sizeof(pa)) {
            if (!FSCom.rename("/pending.tmp", "/pending.bin")) {
                LOG_ERROR("NavaCLI: no se pudo guardar la orden diferida en /pending.bin");
            } else {
                LOG_INFO("NavaCLI: orden diferida %d persistida (sobrevive a reinicio/corte)", (int)act);
            }
        } else {
            FSCom.remove("/pending.tmp");
            LOG_ERROR("NavaCLI: escritura incompleta de la orden diferida");
        }
    }
}

/// Borra el fichero de la orden persistida. DEVUELVE si el fichero ha quedado realmente borrado.
/// Auditoria 15/09/2026 (3ª ronda): antes era `void` y se ignoraba el resultado de remove(). Si el
/// borrado no llega a commitear en flash antes del reinicio (que es a +25 ms), el fichero SOBREVIVE,
/// loadPendingAction() lo re-arma al arrancar y el nodo vuelve a reiniciar: BUCLE de nuevo. Por eso
/// la comprobacion se hace con exists() despues del remove, no con el valor que devuelve remove().
bool NavaCLIModule::clearPendingAction()
{
    {
        concurrency::LockGuard g(spiLock);
        if (FSCom.exists("/pending.bin")) FSCom.remove("/pending.bin");
        if (FSCom.exists("/pending.tmp")) FSCom.remove("/pending.tmp");
        // Esperar a que el borrado sea visible: sin esto no se puede afirmar que se ha consumido.
        if (FSCom.exists("/pending.bin")) {
            LOG_ERROR("NavaCLI: no se pudo borrar /pending.bin (¿fallo de escritura en flash?)");
            return false;
        }
    }
    return true;
}

void NavaCLIModule::loadPendingAction()
{
    NavaPendingAction pa;
    memset(&pa, 0, sizeof(pa));
    bool valid = false;

    {
        concurrency::LockGuard g(spiLock);
        if (FSCom.exists("/pending.bin")) {
            File f = FSCom.open("/pending.bin", FILE_O_READ);
            if (f) {
                if (f.size() == sizeof(pa)) {
                    f.read((uint8_t *)&pa, sizeof(pa));
                    valid = true;
                }
                f.close();
            }
        }
    }

    // Solo se persisten (y por tanto solo se aceptan de disco) las acciones DURADERAS. STORM y MUTE
    // son estados TEMPORALES: una tormenta ya pasada no debe reproducirse al arrancar. Se excluyen
    // en los dos extremos (al guardar y al leer), por si un fichero viejo las trae.
    // Auditoria 15/09/2026: PANIC_JUMP tambien se quito de la lista. Se aceptaba de disco y tenia su
    // case en el ejecutor, pero NINGUN sitio del codigo asigna nunca deferredAction = PANIC_JUMP (el
    // panico usa su camino directo), asi que era una puerta inutil: aceptar de disco algo que el
    // firmware no puede escribir solo amplia la superficie sin aportar nada.
    // El cast es necesario: pa.action es uint8_t y compararlo con el enum no compila en C++.
    uint8_t act = pa.action;
    bool accionDurable = act == (uint8_t)NAVA_DEFERRED_LORA_CHANGE || act == (uint8_t)NAVA_DEFERRED_TXOFF ||
                         act == (uint8_t)NAVA_DEFERRED_REBOOT || act == (uint8_t)NAVA_DEFERRED_FACTORY_RESET ||
                         act == (uint8_t)NAVA_DEFERRED_FULL_RESET || act == (uint8_t)NAVA_DEFERRED_WIPE ||
                         act == (uint8_t)NAVA_DEFERRED_KEYS_CLEAR;
    bool usable = valid && pa.magic == NAV_PENDING_MAGIC && pa.version == NAV_PENDING_VERSION && accionDurable &&
                  pa.crc32 == crc32Buffer(&pa, offsetof(NavaPendingAction, crc32));

    if (!usable) {
        // Fichero ausente, ilegible o de otra version: se descarta sin ruido. Un fichero corrupto
        // NO debe provocar nada: esto es una comodidad, no una obligacion.
        if (valid) {
            LOG_WARN("NavaCLI: /pending.bin no valido, descartado");
            clearPendingAction();
        }
        return;
    }

    // Re-armar: la orden se ejecutara cuando la cola este vacia, igual que si acabara de llegar.
    // (No hay que restaurar parametro ninguno: STORM, la unica que lo llevaba, es temporal y no se
    // persiste; por eso accionDurable ya la ha descartado antes de llegar aqui.)
    // Auditoria 15/09/2026 (3ª ronda, fallo C): CONTADOR DE REINTENTOS. La orden sobrevive a cada
    // reinicio hasta que se ejecuta, y no habia limite. Si la ejecucion provoca un cuelgue o un
    // watchdog (por ejemplo en nRF52 al preparar la radio o al formatear), el nodo entraba en ciclo
    // PERMANENTE que ademas sobrevive al re-flasheo (/pending.bin vive en el sistema de ficheros).
    // En montana eso es una expedicion. Tras NAV_PENDING_MAX_RETRIES arranques sin conseguir
    // ejecutarla, se descarta y se avisa: mejor perder la orden que perder el nodo.
    if (pa.retries >= NAV_PENDING_MAX_RETRIES) {
        LOG_ERROR("NavaCLI: orden diferida descartada tras %u intentos fallidos (accion %u). "
                  "Se borra para no dejar el nodo en ciclo.",
                  (unsigned)pa.retries, (unsigned)pa.action);
        clearPendingAction();
        return;
    }
    pa.retries++;
    pa.crc32 = crc32Buffer(&pa, offsetof(NavaPendingAction, crc32));
    // Reescribir el fichero con el contador incrementado. Si falla, se sigue adelante: el peor caso
    // es que no se cuente este intento, no que se pierda la orden.
    {
        concurrency::LockGuard g(spiLock);
        if (FSCom.exists("/pending.tmp")) FSCom.remove("/pending.tmp");
        File f = FSCom.open("/pending.tmp", FILE_O_WRITE);
        if (f) {
            size_t w = f.write((const uint8_t *)&pa, sizeof(pa));
            f.close();
            if (w == sizeof(pa) && !FSCom.rename("/pending.tmp", "/pending.bin")) {
                LOG_WARN("NavaCLI: no se pudo actualizar el contador de reintentos de /pending.bin");
            }
        }
    }
    deferredAction = (NavaDeferredAction)pa.action;
    preRebootArmed = false;
    LOG_WARN("NavaCLI: ORDEN DIFERIDA RECUPERADA del disco (%d, intento %u): se ejecutara ahora. "
             "Sobrevivio a un reinicio o a un corte de alimentacion.",
             (int)deferredAction, (unsigned)pa.retries);
    // Auditoria 15/09/2026 (FALLO 3): ademas del log, hay que AVISAR POR RADIO. Sin esto, tras un
    // corte de luz el nodo re-armaba la orden y reiniciaba poco despues SIN UN SOLO mensaje que lo
    // explicara, asi que el operador no podia distinguir "se aplico tu orden vieja" de "algo va mal".
    // Se responde por el mismo canal por el que se gestiona la CLI.
    // (Correccion de la 3ª auditoria: una version anterior de este comentario decia que "si la cola
    //  aun no esta lista, el enqueue se descarta". FALSO: enqueueResponse nunca descarta por ese
    //  motivo, solo trunca si la cola llega a su tope. El aviso sale.)
    // Se incluye el NOMBRE de la accion: es el dato que el operador necesita para decidir.
    {
        uint8_t targetChan = prefs.cliChannelSlot;
        if (targetChan < 1 || targetChan > 7) targetChan = 1;
        const char *nombreAccion = "desconocida";
        switch ((NavaDeferredAction)pa.action) {
        case NAVA_DEFERRED_REBOOT:
            nombreAccion = "REINICIO";
            break;
        case NAVA_DEFERRED_FACTORY_RESET:
            nombreAccion = "FACTORY_RESET";
            break;
        case NAVA_DEFERRED_FULL_RESET:
            nombreAccion = "FULL_RESET";
            break;
        case NAVA_DEFERRED_WIPE:
            nombreAccion = "WIPE (borrado total)";
            break;
        case NAVA_DEFERRED_TXOFF:
            nombreAccion = "TXOFF";
            break;
        case NAVA_DEFERRED_KEYS_CLEAR:
            nombreAccion = "KEYS_CLEAR";
            break;
        case NAVA_DEFERRED_LORA_CHANGE:
            nombreAccion = "CAMBIO LoRa";
            break;
        default:
            break;
        }
        char buf[140];
        snprintf(buf, sizeof(buf), "ORDEN DIFERIDA RECUPERADA: %s (intento %u). Se ejecuta ahora.", nombreAccion,
                 (unsigned)pa.retries);
        enqueueResponse(NODENUM_BROADCAST, targetChan, buf, true, false, 0);
    }
}

/// Consume la orden persistida y arma el reinicio, EN ESE ORDEN y siempre juntos.
/// Auditoria 15/09/2026 (FALLO 2): el borrado incondicional al EMPEZAR a ejecutar hacia que un
/// corte de luz en la ventana PERDIERA la orden sin haberla ejecutado (fichero borrado + estado
/// solo en RAM). Con el par "consumir + reiniciar" aqui:
///   - Si se corta la luz ANTES de consumir -> el fichero sobrevive y la orden se reintenta al
///     arrancar, que es lo que se quiere.
///   - Si se consume y no llega a reiniciar -> la accion ya se aplico; el reinicio se reintenta en
///     el siguiente arranque espontaneo.
/// Tenerlo en UN SOLO sitio evita el fallo original: que uno de los casos que reinician se dejara
/// el borrado sin hacer (y entonces el fichero sobrevivia al reinicio -> BUCLE infinito).
void NavaCLIModule::consumePendingAndReboot()
{
    // Auditoria 15/09/2026 (3ª ronda): si el borrado NO se confirma, NO se arma el reinicio. Es la
    // unica forma de cerrar el bucle de verdad: reiniciar con el fichero aun presente lo re-armaria
    // al arrancar. Se deja la accion sin ejecutar y se avisa; el operador puede reintentar el mando.
    if (!clearPendingAction()) {
        LOG_ERROR("NavaCLI: orden diferida NO consumida; no se reinicia para no entrar en bucle. "
                  "La accion queda pendiente y se reintentara en el siguiente arranque.");
        return;
    }
    rebootAtMsec = millis() + 25;
}

// V2: construye la linea de energia: ADC mV + INA si presente
std::string NavaCLIModule::buildEnergyLine()
{
    char buf[128];
    uint16_t adcV = powerStatus->getBatteryVoltageMv();
#if HAS_TELEMETRY && !MESHTASTIC_EXCLUDE_ENVIRONMENTAL_SENSOR && __has_include(<Adafruit_INA219.h>)
    uint16_t inaMv = (ina219Sensor.hasSensor()) ? ina219Sensor.getBusVoltageMv() : 0;
    if (inaMv > 0) {
        int16_t inamA = ina219Sensor.getCurrentMa();
        float inaV = inaMv / 1000.0f;
        const char *estado = (inamA > 1) ? "CARGANDO" : (inamA < -1) ? "DESCARGANDO" : "STANDBY";
        snprintf(buf, sizeof(buf), "ADC %u mV | INA %.2f V %+d mA %s",
                 (unsigned int)adcV, inaV, (int)inamA, estado);
        return std::string(buf);
    }
#endif
    snprintf(buf, sizeof(buf), "ADC %u mV", (unsigned int)adcV);
    return std::string(buf);
}

// NAVARICO F20: helpers de deteccion de clave vacia y de clave del proyecto
bool NavaCLIModule::navaKeyIsEmpty(const uint8_t *key)
{
    if (!key) return true;
    for (size_t i = 0; i < 32; i++) {
        if (key[i] != 0) return false;
    }
    return true;
}

bool NavaCLIModule::navaKeyIsProjectKey(const uint8_t *key)
{
    if (navaKeyIsEmpty(key)) return false;
#ifdef USERPREFS_USE_ADMIN_KEY_0
    static const uint8_t pk0[] = USERPREFS_USE_ADMIN_KEY_0;
    if (sizeof(pk0) == 32 && memcmp(key, pk0, 32) == 0) return true;
#endif
#ifdef USERPREFS_USE_ADMIN_KEY_1
    static const uint8_t pk1[] = USERPREFS_USE_ADMIN_KEY_1;
    if (sizeof(pk1) == 32 && memcmp(key, pk1, 32) == 0) return true;
#endif
#ifdef USERPREFS_USE_ADMIN_KEY_2
    static const uint8_t pk2[] = USERPREFS_USE_ADMIN_KEY_2;
    if (sizeof(pk2) == 32 && memcmp(key, pk2, 32) == 0) return true;
#endif
    return false;
}

// V5.3 (D-11, portado 24/09/2026): ¿esta ESTA clave publica entre las claves admin de la config?
// Es la pieza que permite REVALIDAR el permiso en cada comando. Sin ella, la marca de admin
// (IS_CRYPTOGRAPHICALLY_VERIFIED_ADMIN) era un PESTILLO: se ponia la primera vez que el nodo
// acreditaba al emisor y NO se borraba en ningun sitio, asi que quitar una clave en la App (la
// unica via que revoca de verdad) no retiraba la autoridad: el tecnico revocado seguia pudiendo
// mandar wipe, factory_reset, keys_clear, admin_ls o ch_url all de por vida.
// OJO: /nava keys_clear NO revoca. Borra las copias de /resilience.bin pero no toca
// config.security.admin_key[], asi que en el arranque siguiente la clave se reabsorbe.
bool NavaCLIModule::navaKeyIsAdminInConfig(const uint8_t *pubKey)
{
    if (!pubKey) return false;
    const meshtastic_Config_SecurityConfig &sec = config.security;
    for (pb_size_t i = 0; i < sec.admin_key_count && i < 3; i++) {
        if (sec.admin_key[i].size == 32 && memcmp(sec.admin_key[i].bytes, pubKey, 32) == 0) {
            return true;
        }
    }
    return false;
}

// V5.3 (D-11, 30/09/2026): LA PUERTA UNICA. Antes habia sitios que decidian la autoridad mirando
// solo la MARCA del nodo. Eso es exactamente el "pestillo" que D-11 manda no usar: la
// marca se pone una vez y se persiste, asi que un administrador cuya clave se retiro de la App
// seguiria autorizado de por vida. Aqui se exigen las DOS cosas y en un solo sitio, para que no
// vuelva a haber una puerta a medias ("blindaje a medias = trampa").
bool NavaCLIModule::navaIsAdminAuthorized(const uint8_t *pubKey, bool nodeMarkedAdmin)
{
    return nodeMarkedAdmin && navaKeyIsAdminInConfig(pubKey);
}

bool NavaCLIModule::navaKeyIsValid(const uint8_t *key)
{    if (!key || navaKeyIsEmpty(key)) return false;
    // Rechazar claves corruptas o residuales de shift con más de 10 ceros
    size_t zeroCount = 0;
    for (size_t i = 0; i < 32; i++) {
        if (key[i] == 0) zeroCount++;
    }
    if (zeroCount > 10) return false;

    // Si bytes 1..31 son todos cero, o si todos los bytes son iguales, es un valor corrupto/inválido.
    bool allZerosAfterFirst = true;
    for (size_t i = 1; i < 32; i++) {
        if (key[i] != 0) {
            allZerosAfterFirst = false;
            break;
        }
    }
    if (allZerosAfterFirst) return false;

    bool allIdentical = true;
    for (size_t i = 1; i < 32; i++) {
        if (key[i] != key[0]) {
            allIdentical = false;
            break;
        }
    }
    if (allIdentical) return false;

    return true;
}

uint32_t NavaCLIModule::getAutoFavId(size_t index) const
{
    if (index < 16) return prefs.autoFavIds[index];
    if (index < 32) return prefs.extraAutoFavIds[index - 16];
    return 0;
}

void NavaCLIModule::setAutoFavId(size_t index, uint32_t id)
{
    if (index < 16) prefs.autoFavIds[index] = id;
    else if (index < 32) prefs.extraAutoFavIds[index - 16] = id;
}

void NavaCLIModule::adoptPersistedAdminKeys()
{
    meshtastic_Config_SecurityConfig &sec = config.security;
    for (pb_size_t i = 0; i < sec.admin_key_count && i < 3; i++) {
        const uint8_t *k = sec.admin_key[i].bytes;
        size_t sz = sec.admin_key[i].size;
        if (sz != 32 || !navaKeyIsValid(k) || navaKeyIsProjectKey(k)) {
            continue;
        }
        if (i == 0) {
            memcpy(prefs.keySlot0Own, k, 32);
        } else if (i == 1) {
            memcpy(prefs.keySlot1, k, 32);
        } else if (i == 2) {
            memcpy(prefs.keySlot2, k, 32);
        }
    }
}

void NavaCLIModule::applyPersistedAdminKeys()
{
    meshtastic_Config_SecurityConfig &sec = config.security;

    // NAVARICO-V6 (decision del operador, 15/09): REGLA DE UN SOLO SENTIDO.
    // Si la CONFIGURACION ya tiene alguna clave de dueno valida, manda ella y este respaldo NO toca
    // nada. El respaldo entra SOLO para rescatar (configuracion sin claves: reset de fabrica,
    // flasheo, catastrofe), que es justo cuando no puede haber conflicto.
    //
    // Que se gana: borrar una clave desde la App FUNCIONA de verdad (antes el respaldo la resucitaba
    // en cada arranque) y una clave ya no puede quedar duplicada en dos campos.
    // Que se pierde A PROPOSITO: restaurar una copia vieja del movil ya no repone las claves buenas
    // -> el nodo se queda con las viejas. Se nota enseguida (no te obedece) y se arregla volviendo a
    // poner tu clave desde la App. Se cambia un fallo SILENCIOSO por uno que AVISA.
    //
    // OJO: "clave de dueno" excluye las de PROYECTO/fabrica (navaKeyIsProjectKey). Si la config solo
    // trae la clave del perfil, se considera que NO hay clave de dueno y el respaldo SI rescata: es
    // el caso del nodo recien flasheado con el perfil puesto, que debe recuperar su respaldo.
    for (pb_size_t i = 0; i < sec.admin_key_count && i < 3; i++) {
        if (sec.admin_key[i].size == 32 && navaKeyIsValid(sec.admin_key[i].bytes) &&
            !navaKeyIsProjectKey(sec.admin_key[i].bytes)) {
            LOG_INFO("NavaCLI: la configuracion ya tiene clave de dueno; el respaldo NAV9 no la toca");
            return;
        }
    }

    bool changed = false;

    if (navaKeyIsValid(prefs.keySlot0Own)) {
        if (sec.admin_key[0].size != 32 || memcmp(sec.admin_key[0].bytes, prefs.keySlot0Own, 32) != 0) {
            memcpy(sec.admin_key[0].bytes, prefs.keySlot0Own, 32);
            sec.admin_key[0].size = 32;
            changed = true;
        }
    }

    if (navaKeyIsValid(prefs.keySlot1)) {
        if (sec.admin_key_count < 2 || sec.admin_key[1].size != 32 ||
            memcmp(sec.admin_key[1].bytes, prefs.keySlot1, 32) != 0) {
            memcpy(sec.admin_key[1].bytes, prefs.keySlot1, 32);
            sec.admin_key[1].size = 32;
            changed = true;
        }
    } else {
        if (sec.admin_key[1].size > 0 || !navaKeyIsEmpty(sec.admin_key[1].bytes)) {
            memset(sec.admin_key[1].bytes, 0, sizeof(sec.admin_key[1].bytes));
            sec.admin_key[1].size = 0;
            changed = true;
        }
    }

    if (navaKeyIsValid(prefs.keySlot2)) {
        if (sec.admin_key_count < 3 || sec.admin_key[2].size != 32 ||
            memcmp(sec.admin_key[2].bytes, prefs.keySlot2, 32) != 0) {
            memcpy(sec.admin_key[2].bytes, prefs.keySlot2, 32);
            sec.admin_key[2].size = 32;
            changed = true;
        }
    } else {
        if (sec.admin_key[2].size > 0 || !navaKeyIsEmpty(sec.admin_key[2].bytes)) {
            memset(sec.admin_key[2].bytes, 0, sizeof(sec.admin_key[2].bytes));
            sec.admin_key[2].size = 0;
            changed = true;
        }
    }

    pb_size_t count = 0;
    for (pb_size_t i = 0; i < 3; i++) {
        if (sec.admin_key[i].size == 32 && navaKeyIsValid(sec.admin_key[i].bytes)) {
            count = i + 1;
        } else if (sec.admin_key[i].size != 32 || !navaKeyIsValid(sec.admin_key[i].bytes)) {
            if (!navaKeyIsEmpty(sec.admin_key[i].bytes)) {
                memset(sec.admin_key[i].bytes, 0, sizeof(sec.admin_key[i].bytes));
                sec.admin_key[i].size = 0;
                changed = true;
            }
        }
    }
    if (sec.admin_key_count != count) {
        sec.admin_key_count = count;
        changed = true;
    }

    if (changed) {
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        LOG_INFO("F20: claves admin saneadas y restauradas desde /resilience.bin");
    }
}

void NavaCLIModule::syncAdminKeysFromConfig()
{
    meshtastic_Config_SecurityConfig &sec = config.security;
    bool changed = false;

    // Auditoria 26/08: el respaldo /resilience.bin es SAGRADO. La app SOLO añade/actualiza
    // claves, NUNCA las purga (una clave borrada en la app resucita tras factory reset a menos
    // que se revoque con keys_clear/wipe, que son los únicos que purgan de verdad).

    // Slot 0: Clave propia del dueño vs MasterNode
    if (sec.admin_key_count > 0 && sec.admin_key[0].size == 32) {
        const uint8_t *k0 = sec.admin_key[0].bytes;
        if (!navaKeyIsProjectKey(k0) && navaKeyIsValid(k0)) {
            if (memcmp(prefs.keySlot0Own, k0, 32) != 0) {
                memcpy(prefs.keySlot0Own, k0, 32);
                changed = true;
            }
        }
        // Si es clave de proyecto (MasterNode) o inválida: NO se purga keySlot0Own (respaldo intacto)
    }
    // Si no hay clave en slot 0 de config: NO se purga keySlot0Own (respaldo intacto)

    // Slot 1: Si existe y es válida, guardar. Si el usuario la borró en la app, el respaldo se conserva
    if (sec.admin_key_count > 1 && sec.admin_key[1].size == 32 && navaKeyIsValid(sec.admin_key[1].bytes)) {
        const uint8_t *k1 = sec.admin_key[1].bytes;
        if (memcmp(prefs.keySlot1, k1, 32) != 0) {
            memcpy(prefs.keySlot1, k1, 32);
            changed = true;
        }
    }

    // Slot 2: igual que Slot 1
    if (sec.admin_key_count > 2 && sec.admin_key[2].size == 32 && navaKeyIsValid(sec.admin_key[2].bytes)) {
        const uint8_t *k2 = sec.admin_key[2].bytes;
        if (memcmp(prefs.keySlot2, k2, 32) != 0) {
            memcpy(prefs.keySlot2, k2, 32);
            changed = true;
        }
    }

    // SUELO MASTERNODE: nunca dejar el nodo sin NINGUNA clave admin. Si tras la sincronización
    // no queda ninguna válida, reinyectar la clave de fábrica del proyecto en el slot 0.
    bool anyKey = false;
    for (pb_size_t i = 0; i < 3; i++) {
        if (sec.admin_key[i].size == 32 && navaKeyIsValid(sec.admin_key[i].bytes)) {
            anyKey = true;
            break;
        }
    }
    if (!anyKey) {
#ifdef USERPREFS_USE_ADMIN_KEY_0
        static const uint8_t projK[] = USERPREFS_USE_ADMIN_KEY_0;
        if (sizeof(projK) == 32) {
            memcpy(config.security.admin_key[0].bytes, projK, 32);
            config.security.admin_key[0].size = 32;
            config.security.admin_key_count = 1;
            changed = true;
            LOG_WARN("NavaCLI: Suelo de seguridad - ninguna clave admin restante, MasterNode de fabrica reinyectada");
        }
#endif
    }

    if (changed) {
        saveResiliencePrefs();
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        LOG_INFO("F20: claves admin sincronizadas y saneadas hacia /resilience.bin");
    }
}

void NavaCLIModule::applyPersistedChannels()
{
    bool changed = false;
    for (uint8_t i = 2; i < MAX_NUM_CHANNELS; i++) {
        const ResilientChannel &rc = prefs.customChannels[i - 2];
        if (rc.is_active) {
            meshtastic_Channel &current = channels.getByIndex(i);
            if (!current.has_settings || current.role == meshtastic_Channel_Role_DISABLED ||
                current.settings.psk.size != rc.psk_len ||
                memcmp(current.settings.psk.bytes, rc.psk, rc.psk_len) != 0 ||
                strncmp(current.settings.name, rc.name, sizeof(current.settings.name)) != 0) {
                
                meshtastic_Channel ch = meshtastic_Channel_init_zero;
                ch.index = i;
                ch.role = meshtastic_Channel_Role_SECONDARY;
                ch.has_settings = true;
                strncpy(ch.settings.name, rc.name, sizeof(ch.settings.name) - 1);
                ch.settings.psk.size = rc.psk_len;
                memcpy(ch.settings.psk.bytes, rc.psk, rc.psk_len);
                ch.settings.uplink_enabled = (rc.uplink_enabled != 0);
                ch.settings.downlink_enabled = (rc.downlink_enabled != 0);
                ch.settings.has_module_settings = true;
                channels.setChannel(ch);
                changed = true;
            }
        }
    }
    if (changed) {
        channels.onConfigChanged();
        nodeDB->saveToDisk(SEGMENT_CHANNELS);
        LOG_INFO("F21: Canales secundarios restaurados desde /resilience.bin");
    }
}

// NAVARICO V5: Persistencia y Restauración de Capa Física LoRa
void NavaCLIModule::applyPersistedLoraConfig()
{
    if (prefs.lora_configured != 1) return;
    bool changed = false;
    meshtastic_Config_LoRaConfig &lora = config.lora;
    if (prefs.lora_use_preset == 1) {
        if (!lora.use_preset || lora.modem_preset != prefs.lora_modem_preset) {
            lora.use_preset = true;
            lora.modem_preset = (meshtastic_Config_LoRaConfig_ModemPreset)prefs.lora_modem_preset;
            lora.override_frequency = 0.0f;
            changed = true;
        }
    } else if (prefs.lora_use_preset == 0 && prefs.lora_bandwidth > 0 && prefs.lora_spread_factor >= 5) {
        if (lora.use_preset || lora.bandwidth != prefs.lora_bandwidth || lora.spread_factor != prefs.lora_spread_factor ||
            lora.coding_rate != prefs.lora_coding_rate || lora.override_frequency != prefs.lora_override_frequency ||
            lora.channel_num != prefs.lora_channel_num) {
            lora.use_preset = false;
            lora.bandwidth = prefs.lora_bandwidth;
            lora.spread_factor = prefs.lora_spread_factor;
            lora.coding_rate = prefs.lora_coding_rate;
            lora.override_frequency = prefs.lora_override_frequency;
            lora.channel_num = prefs.lora_channel_num;
            changed = true;
        }
    }
    // V5.3 (portado 24/09/2026): el 0 significa "sin fijar / por defecto de la region" y NO se reinyecta;
    // cualquier otro valor SI, incluidos los NEGATIVOS, que son potencias reales validas (desde -9). Con
    // el `> 0` anterior, un `set_txpower -3` se guardaba pero NO se restauraba tras un Clean Slate o un
    // reset de fabrica: el nodo volvia a la potencia por defecto (la MAXIMA) sin avisar.
    if (prefs.lora_tx_power != 0 && lora.tx_power != prefs.lora_tx_power) {
        lora.tx_power = prefs.lora_tx_power;
        changed = true;
    }
    if (changed) {
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        LOG_INFO("NavaCLI: Capa Fisica LoRa restaurada desde /resilience.bin");
    }
}

void NavaCLIModule::adoptPersistedLoraConfig()
{
    if (prefs.lora_configured == 1) return;
    const meshtastic_Config_LoRaConfig &lora = config.lora;
    prefs.lora_use_preset = lora.use_preset ? 1 : 0;
    prefs.lora_modem_preset = (uint8_t)lora.modem_preset;
    prefs.lora_bandwidth = lora.bandwidth;
    prefs.lora_spread_factor = lora.spread_factor;
    prefs.lora_coding_rate = lora.coding_rate;
    prefs.lora_channel_num = lora.channel_num;
    prefs.lora_override_frequency = lora.override_frequency;
    prefs.lora_tx_power = lora.tx_power;
    prefs.lora_configured = 1;
    saveResiliencePrefs();
}

void NavaCLIModule::syncLoraConfigFromConfig()
{
    const meshtastic_Config_LoRaConfig &lora = config.lora;
    bool changed = false;
    uint8_t use_pre = lora.use_preset ? 1 : 0;
    if (prefs.lora_use_preset != use_pre) { prefs.lora_use_preset = use_pre; changed = true; }
    if (prefs.lora_modem_preset != (uint8_t)lora.modem_preset) { prefs.lora_modem_preset = (uint8_t)lora.modem_preset; changed = true; }
    if (prefs.lora_bandwidth != lora.bandwidth) { prefs.lora_bandwidth = lora.bandwidth; changed = true; }
    if (prefs.lora_spread_factor != lora.spread_factor) { prefs.lora_spread_factor = lora.spread_factor; changed = true; }
    if (prefs.lora_coding_rate != lora.coding_rate) { prefs.lora_coding_rate = lora.coding_rate; changed = true; }
    if (prefs.lora_channel_num != lora.channel_num) { prefs.lora_channel_num = lora.channel_num; changed = true; }
    if (prefs.lora_override_frequency != lora.override_frequency) { prefs.lora_override_frequency = lora.override_frequency; changed = true; }
    if (prefs.lora_tx_power != lora.tx_power) { prefs.lora_tx_power = lora.tx_power; changed = true; }
    if (prefs.lora_configured != 1) { prefs.lora_configured = 1; changed = true; }

    if (changed) {
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Capa Fisica LoRa sincronizada hacia /resilience.bin");
    }
}

// NAVARICO V5: Persistencia y Restauración de Canal 0 Primario
void NavaCLIModule::applyPersistedChannel0()
{
    if (prefs.ch0_configured != 1) return;
    meshtastic_Channel &ch0 = channels.getByIndex(0);
    bool changed = false;
    if (prefs.ch0_name[0] != '\0' && strncmp(ch0.settings.name, prefs.ch0_name, sizeof(ch0.settings.name)) != 0) {
        strncpy(ch0.settings.name, prefs.ch0_name, sizeof(ch0.settings.name) - 1);
        ch0.settings.name[sizeof(ch0.settings.name) - 1] = '\0';
        changed = true;
    }
    if (prefs.ch0_psk_len > 0) {
        if (ch0.settings.psk.size != prefs.ch0_psk_len || memcmp(ch0.settings.psk.bytes, prefs.ch0_psk, prefs.ch0_psk_len) != 0) {
            memcpy(ch0.settings.psk.bytes, prefs.ch0_psk, prefs.ch0_psk_len);
            ch0.settings.psk.size = prefs.ch0_psk_len;
            changed = true;
        }
    }
    if (changed) {
        ch0.has_settings = true;
        ch0.role = meshtastic_Channel_Role_PRIMARY;
        channels.setChannel(ch0);
        channels.onConfigChanged();
        nodeDB->saveToDisk(SEGMENT_CHANNELS);
        LOG_INFO("NavaCLI: Canal 0 Primario restaurado desde /resilience.bin");
    }
}

void NavaCLIModule::adoptPersistedChannel0()
{
    if (prefs.ch0_configured == 1) return;
    const meshtastic_Channel &ch0 = channels.getByIndex(0);
    if (ch0.has_settings) {
        strncpy(prefs.ch0_name, ch0.settings.name, sizeof(prefs.ch0_name) - 1);
        prefs.ch0_name[sizeof(prefs.ch0_name) - 1] = '\0';
        if (ch0.settings.psk.size > 0 && ch0.settings.psk.size <= 32) {
            memcpy(prefs.ch0_psk, ch0.settings.psk.bytes, ch0.settings.psk.size);
            prefs.ch0_psk_len = ch0.settings.psk.size;
        } else {
            prefs.ch0_psk[0] = 0x01;
            prefs.ch0_psk_len = 1;
        }
        prefs.ch0_configured = 1;
        saveResiliencePrefs();
    }
}

void NavaCLIModule::syncChannel0FromConfig()
{
    const meshtastic_Channel &ch0 = channels.getByIndex(0);
    if (!ch0.has_settings) return;
    bool changed = false;
    if (strncmp(prefs.ch0_name, ch0.settings.name, sizeof(prefs.ch0_name)) != 0) {
        strncpy(prefs.ch0_name, ch0.settings.name, sizeof(prefs.ch0_name) - 1);
        prefs.ch0_name[sizeof(prefs.ch0_name) - 1] = '\0';
        changed = true;
    }
    if (ch0.settings.psk.size > 0 && ch0.settings.psk.size <= 32) {
        if (prefs.ch0_psk_len != ch0.settings.psk.size || memcmp(prefs.ch0_psk, ch0.settings.psk.bytes, ch0.settings.psk.size) != 0) {
            memcpy(prefs.ch0_psk, ch0.settings.psk.bytes, ch0.settings.psk.size);
            prefs.ch0_psk_len = ch0.settings.psk.size;
            changed = true;
        }
    } else if (prefs.ch0_psk_len != 0) {
        // V5.3 (portado 24/09/2026): el canal se ha quedado SIN clave (por ejemplo al aplicar un enlace).
        // El respaldo NO puede conservar la vieja: tras un borrado resucitaria esa clave con el nombre
        // nuevo y el nodo volveria a cifrar con la clave ANTIGUA mientras la flota usa otra.
        memset(prefs.ch0_psk, 0, sizeof(prefs.ch0_psk));
        prefs.ch0_psk_len = 0;
        changed = true;
    }
    if (prefs.ch0_configured != 1) {
        prefs.ch0_configured = 1;
        changed = true;
    }
    if (changed) {
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Canal 0 Primario sincronizado hacia /resilience.bin");
    }
}

// NAVARICO V5: Sincronizaciones desde App Oficial
// NAVARICO V5.1: respaldo del nombre hacia /resilience.bin cuando lo cambia la App.
// Solo en modo natural: no pisa el hardcodeo de /nava set_name ni los nombres legacy
// (regla V5: esos solo se liberan con set_name flush).
void NavaCLIModule::syncOwnerNameToResilience()
{
    bool isProtected = (prefs.custom_long_name[0] != '\0' && prefs.reserved != NAV_NAME_SRC_APP);
    if (isProtected) return;
    if (owner.long_name[0] == '\0') return;

    char newLong[sizeof(prefs.custom_long_name)] = {0};
    char newShort[sizeof(prefs.custom_short_name)] = {0};
    strncpy(newLong, owner.long_name, sizeof(newLong) - 1);
    if (owner.short_name[0] != '\0') strncpy(newShort, owner.short_name, sizeof(newShort) - 1);

    if (strcmp(prefs.custom_long_name, newLong) == 0 && strcmp(prefs.custom_short_name, newShort) == 0) {
        return; // sin cambios reales: nada que escribir (proteccion de flash)
    }
    strncpy(prefs.custom_long_name, newLong, sizeof(prefs.custom_long_name) - 1);
    strncpy(prefs.custom_short_name, newShort, sizeof(prefs.custom_short_name) - 1);
    prefs.custom_long_name[sizeof(prefs.custom_long_name) - 1] = '\0';
    prefs.custom_short_name[sizeof(prefs.custom_short_name) - 1] = '\0';
    prefs.reserved = NAV_NAME_SRC_APP;
    saveResiliencePrefs();
    LOG_INFO("NavaCLI: Nombre de la App ('%s') respaldado hacia /resilience.bin", prefs.custom_long_name);
}

void NavaCLIModule::syncDeviceRoleFromConfig()
{
    // NAVARICO V5.1 (hallazgo 09/09): el fichero de resiliencia solo entiende los roles
    // CLIENT/CLIENT_MUTE/ROUTER (0-2). Si la App pone un rol avanzado (CLIENT_BASE,
    // ROUTER_LATE, etc.) NO se persiste aqui: vive en /prefs (sobrevive a reinicios) y se
    // deja "sin fijar" (0xFF) — persistir un valor >2 hacia el fichero provocaba un
    // Clean Slate (purga) en el siguiente arranque (validacion de sanidad del rol).
    uint8_t newRole = (uint8_t)config.device.role;
    uint8_t storedRole = (newRole <= meshtastic_Config_DeviceConfig_Role_ROUTER) ? newRole : 0xFF;
    if (prefs.role != storedRole) {
        prefs.role = storedRole;
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Rol de dispositivo sincronizado hacia /resilience.bin: %d", prefs.role);
    }
    owner.role = config.device.role;
    owner.is_unmessagable = false;
    owner.has_is_unmessagable = true;
    nodeDB->updateUser(nodeDB->getNodeNum(), owner);
    nodeDB->saveToDisk(SEGMENT_DEVICESTATE | SEGMENT_NODEDATABASE);
    if (service) {
        service->reloadOwner(true);
    }
}

void NavaCLIModule::syncRebroadcastModeFromConfig()
{
    uint8_t val = (uint8_t)config.device.rebroadcast_mode;
    if (prefs.rebroadcast_mode != val) {
        prefs.rebroadcast_mode = val;
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Rebroadcast mode sincronizado hacia /resilience.bin: %d", val);
    }
}

void NavaCLIModule::syncOkToMqttFromConfig()
{
    uint8_t val = config.lora.config_ok_to_mqtt ? 1 : 2;
    if (prefs.ok_to_mqtt != val) {
        prefs.ok_to_mqtt = val;
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: OK to MQTT sincronizado hacia /resilience.bin: %d", val);
    }
}

void NavaCLIModule::syncTelemetryIntervalFromConfig()
{
    // NAV8 (27/08): sincronización por campo — la App puede fijar intervalos distintos
    // por tipo de telemetría (batería, clima, energía, aire, salud) y todos persisten.
    bool changed = false;
    if (prefs.telem_device_secs != moduleConfig.telemetry.device_update_interval) {
        prefs.telem_device_secs = moduleConfig.telemetry.device_update_interval; changed = true;
    }
    if (prefs.telem_env_secs != moduleConfig.telemetry.environment_update_interval) {
        prefs.telem_env_secs = moduleConfig.telemetry.environment_update_interval; changed = true;
    }
    if (prefs.telem_power_secs != moduleConfig.telemetry.power_update_interval) {
        prefs.telem_power_secs = moduleConfig.telemetry.power_update_interval; changed = true;
    }
    if (prefs.telem_air_secs != moduleConfig.telemetry.air_quality_interval) {
        prefs.telem_air_secs = moduleConfig.telemetry.air_quality_interval; changed = true;
    }
    if (prefs.telem_health_secs != moduleConfig.telemetry.health_update_interval) {
        prefs.telem_health_secs = moduleConfig.telemetry.health_update_interval; changed = true;
    }
    if (changed) {
        prefs.telem_configured = 1; // NAV9: la App fija los intervalos -> se aplican tal cual (incluido OFF)
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Telemetry intervals sincronizados hacia /resilience.bin (NAV8)");
    }
}

void NavaCLIModule::syncNodeInfoIntervalFromConfig()
{
    if (prefs.nodeinfo_tx_secs != config.device.node_info_broadcast_secs) {
        prefs.nodeinfo_tx_secs = config.device.node_info_broadcast_secs;
        prefs.nodeinfo_configured = 1; // NAV9: incluye el OFF (0) del usuario
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: NodeInfo interval sincronizado hacia /resilience.bin: %u", prefs.nodeinfo_tx_secs);
    }
}

void NavaCLIModule::syncPositionIntervalFromConfig()
{
    if (prefs.pos_tx_secs != config.position.position_broadcast_secs) {
        prefs.pos_tx_secs = config.position.position_broadcast_secs;
        prefs.pos_configured = 1; // NAV9: incluye el OFF (0) del usuario
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Position interval sincronizado hacia /resilience.bin: %u", prefs.pos_tx_secs);
    }
}

void NavaCLIModule::syncFixedPositionFromConfig()
{
    bool changed = false;
    uint8_t en = config.position.fixed_position ? 1 : 0;
    if (prefs.fixed_pos_enabled != en) { prefs.fixed_pos_enabled = en; changed = true; }
    if (prefs.fixed_pos_lat != (int32_t)(localPosition.latitude_i)) {
        prefs.fixed_pos_lat = (int32_t)(localPosition.latitude_i);
        changed = true;
    }
    if (prefs.fixed_pos_lon != (int32_t)(localPosition.longitude_i)) {
        prefs.fixed_pos_lon = (int32_t)(localPosition.longitude_i);
        changed = true;
    }
    if (prefs.fixed_pos_alt != (int32_t)(localPosition.altitude)) {
        prefs.fixed_pos_alt = (int32_t)(localPosition.altitude);
        changed = true;
    }
    if (changed) {
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Posicion fija sincronizada hacia /resilience.bin");
    }
}

void NavaCLIModule::syncBluetoothPinFromConfig()
{
    if (prefs.fixed_pin != config.bluetooth.fixed_pin) {
        prefs.fixed_pin = config.bluetooth.fixed_pin;
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: PIN Bluetooth fijo sincronizado hacia /resilience.bin: %u", prefs.fixed_pin);
    }
}

void NavaCLIModule::syncCustomChannelFromConfig(uint8_t slot)
{
    if (slot < 2 || slot > 7) return;
    uint8_t idx = slot - 2;
    const meshtastic_Channel &ch = channels.getByIndex(slot);
    bool changed = false;
    ResilientChannel &rc = prefs.customChannels[idx];
    if (ch.role == meshtastic_Channel_Role_DISABLED || !ch.has_settings) {
        if (rc.is_active != 0) {
            memset(&rc, 0, sizeof(rc));
            changed = true;
        }
    } else {
        if (rc.is_active != 1) { rc.is_active = 1; changed = true; }
        if (strncmp(rc.name, ch.settings.name, sizeof(rc.name)) != 0) {
            strncpy(rc.name, ch.settings.name, sizeof(rc.name) - 1);
            rc.name[sizeof(rc.name) - 1] = '\0';
            changed = true;
        }
        if (rc.psk_len != ch.settings.psk.size || memcmp(rc.psk, ch.settings.psk.bytes, ch.settings.psk.size) != 0) {
            memcpy(rc.psk, ch.settings.psk.bytes, ch.settings.psk.size);
            rc.psk_len = ch.settings.psk.size;
            changed = true;
        }
        uint8_t up = ch.settings.uplink_enabled ? 1 : 0;
        uint8_t dn = ch.settings.downlink_enabled ? 1 : 0;
        if (rc.uplink_enabled != up) { rc.uplink_enabled = up; changed = true; }
        if (rc.downlink_enabled != dn) { rc.downlink_enabled = dn; changed = true; }
    }
    if (changed) {
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Canal secundario slot %d sincronizado hacia /resilience.bin", slot);
    }
}

// NAVARICO V5: Protocolo "Botón del Pánico"
bool NavaCLIModule::navaIsPanicActive()
{
    return (navaCLIModule && navaCLIModule->prefs.panic_active != 0);
}

bool NavaCLIModule::navaIsPanicTunnelMode()
{
    return (navaCLIModule && (navaCLIModule->prefs.panic_active != 0 || navaCLIModule->prefs.panic_trial_active != 0));
}

// Modo tunel del panico: solo debe descartar el trafico ORDINARIO ajeno. Pasan:
// 1) los mensajes dirigidos A ESTE nodo (DMs del admin -> panic_ok textual operable);
// 2) todo lo que llegue por el canal de migracion (slot CLI de flota >= 2), que son los pulsos y las
//    instrucciones preparatorias. OJO: por RADIO el paquete aun NO esta descifrado y en ese punto
//    p->channel es la HUELLA del canal, NO su indice (el indice se resuelve al descifrar, mas tarde);
//    por MQTT o simulador si llega ya descifrado y ahi p->channel SI es el indice. Hay que cubrir los
//    dos casos: comparar siempre con el indice dejaba esta regla MUERTA en el camino de radio.
//    NO entra el canal 1 publico;
// 3) los comandos /nava, SOLO cuando el paquete llega ya descifrado: ahi si se puede mirar su contenido,
//    y se admiten por el canal 1 o por el canal de consola.
// V5.3: se ha RETIRADO la regla de "cualquier paquete ALERT", que no podia cumplirse NUNCA porque la
// prioridad no viaja en los paquetes recibidos por radio. Los pulsos del panico entran por la regla 2.
bool NavaCLIModule::navaTunnelAllowsPacket(const meshtastic_MeshPacket *p)
{
    if (p == nullptr) return false;
    if (p->to != NODENUM_BROADCAST && p->to == nodeDB->getNodeNum()) return true;
    if (navaCLIModule) {
        uint8_t cliSlot = navaCLIModule->prefs.cliChannelSlot;
        if (cliSlot < 1 || cliSlot > 7) cliSlot = 1;
        if (p->which_payload_variant == meshtastic_MeshPacket_decoded_tag) {
            // Paquete YA descifrado (asi llega el trafico que baja por MQTT): p->channel es el INDICE.
            if (cliSlot >= 2 && p->channel == cliSlot) return true;
            if ((p->channel == 1 || p->channel == cliSlot) && p->decoded.portnum == meshtastic_PortNum_TEXT_MESSAGE_APP &&
                p->decoded.payload.size >= 5 && memcmp(p->decoded.payload.bytes, "/nava", 5) == 0) {
                return true;
            }
        } else {
            // Paquete SIN descifrar (camino de radio): p->channel es la HUELLA del canal, no su indice.
            // Antes se comparaba con el indice y esta excepcion no funcionaba nunca.
            int16_t huella = channels.getHash(cliSlot);
            if (cliSlot >= 2 && huella >= 0 && p->channel == (uint8_t)huella) return true;
        }
    }
    return false;
}

static bool panicDutySaved = false;
static bool panicDutyPrev = false;

void NavaCLIModule::startPanic(const NavaPanicPulse &pulse)
{
    // Si ya estamos en pánico activo para la misma sesión, anclamos el tiempo y no movemos el reloj
    if (prefs.panic_active == 1) {
        if (currentPanicSessionId != 0 && pulse.session_id == currentPanicSessionId) {
            // Fix P4 (29/08): si el nodo acaba de reiniciarse durante el aviso, re-anclar
            // el reloj al pulso de la flota para saltar sincronizados (una sola vez).
            if (panicNeedReanchor) {
                panicNeedReanchor = false;
                prefs.panic_target_time_ms = millis() + ((uint32_t)pulse.remaining_seconds * 1000);
                prefs.panic_last_pulse_ms = millis();
                saveResiliencePrefs();
                LOG_INFO("NavaCLI: Reloj de panico re-anclado al pulso de la flota (T-0 en %us)",
                         (unsigned int)pulse.remaining_seconds);
            }
            return;
        }
    }

    currentPanicSessionId = (pulse.session_id != 0) ? pulse.session_id : ((uint32_t)rand() ^ (uint32_t)millis());
    prefs.panic_active = 1;
    prefs.panic_use_preset = pulse.use_preset;   // Fix I15 (29/08): persistir si es preset o custom
    prefs.panic_countdown_mins = (uint8_t)((pulse.remaining_seconds + 59) / 60);
    prefs.panic_session_id = currentPanicSessionId;
    panicNeedReanchor = false;
    prefs.panic_target_preset = pulse.modem_preset;
    prefs.panic_target_sf = pulse.sf;
    prefs.panic_target_cr = pulse.cr;
    prefs.panic_target_bw = pulse.bw_code;
    prefs.panic_target_slot = pulse.channel_slot;
    prefs.panic_target_freq = pulse.freq_mhz;
    prefs.panic_rollback_mins = pulse.rollback_minutes;
    // Un panico nuevo sustituye al periodo de prueba anterior: si no, uno definitivo se revertia solo.
    prefs.panic_trial_active = 0;
    prefs.panic_trial_deadline_ms = 0;
    // Anclaje Monotónico de Sesión
    prefs.panic_target_time_ms = millis() + ((uint32_t)pulse.remaining_seconds * 1000);
    prefs.panic_last_pulse_ms = millis();
    saveResiliencePrefs();

    // Solo durante la cuenta atras: el salto graba la config y sin restaurarlo quedaba permanente.
    if (!panicDutySaved) {
        panicDutySaved = true;
        panicDutyPrev = config.lora.override_duty_cycle;
    }
    config.lora.override_duty_cycle = true;

    // Emisión de aviso textual claro por difusión en el canal CLI (Navadmin o asignado)
    uint8_t targetChan = prefs.cliChannelSlot;
    if (targetChan < 1 || targetChan > 7) targetChan = 1;

    char textBuf[160];
    if (pulse.use_preset) {
        const char *pname = "DESCONOCIDO";
        switch (pulse.modem_preset) {
            case meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST: pname = "LONG_FAST"; break;
            case meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST: pname = "MEDIUM_FAST"; break;
            case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST: pname = "SHORT_FAST"; break;
            case meshtastic_Config_LoRaConfig_ModemPreset_LONG_SLOW: pname = "LONG_SLOW"; break;
            case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_SLOW: pname = "SHORT_SLOW"; break;
            case meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_SLOW: pname = "MEDIUM_SLOW"; break;
            case meshtastic_Config_LoRaConfig_ModemPreset_LONG_MODERATE: pname = "LONG_MODERATE"; break;
            case meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO: pname = "SHORT_TURBO"; break;
            default: pname = "PRESET"; break;
        }
        snprintf(textBuf, sizeof(textBuf), "[Panico] EVACUACION a %s en %u min. Rollback: %u min. Silencio a T-60s.",
                 pname, (pulse.remaining_seconds + 59) / 60, (unsigned int)pulse.rollback_minutes);
    } else {
        snprintf(textBuf, sizeof(textBuf), "[Panico] EVACUACION a BW%u SF%u CR4/%u Freq:%.4f Slot:%u en %u min. Rollback: %u min.",
                 pulse.bw_code, pulse.sf, pulse.cr, pulse.freq_mhz, pulse.channel_slot,
                 (pulse.remaining_seconds + 59) / 60, (unsigned int)pulse.rollback_minutes);
    }
    enqueueResponse(NODENUM_BROADCAST, targetChan, textBuf, true, true);

    emitPanicPulse();
}

void NavaCLIModule::emitPanicPulse()
{
    if (prefs.panic_active != 1) return;
    // Auditoria 26/08: los pulsos SOLO se emiten por canal privado de flota (slot >= 2, cifrado).
    // En Navadmin publico no se emiten: serian forjables y nadie los acepta.
    if (prefs.cliChannelSlot < 2) return;
    int32_t remSecs = (int32_t)(prefs.panic_target_time_ms - millis()) / 1000;
    if (remSecs <= 60) {
        return; // Ventana de silencio en los últimos 60 segundos
    }

    uint8_t targetChan = prefs.cliChannelSlot;
    if (targetChan < 1 || targetChan > 7) targetChan = 1;

    NavaPanicPulse pulse;
    memset(&pulse, 0, sizeof(pulse));
    memcpy(pulse.magic, "PANC", 4);
    pulse.session_id = currentPanicSessionId;
    pulse.use_preset = prefs.panic_use_preset;   // Fix I15 (29/08): no derivar de panic_target_preset (LONG_FAST=0)
    pulse.modem_preset = prefs.panic_target_preset;
    pulse.sf = prefs.panic_target_sf;
    pulse.cr = prefs.panic_target_cr;
    pulse.bw_code = (uint16_t)prefs.panic_target_bw;
    pulse.channel_slot = (uint16_t)prefs.panic_target_slot;
    pulse.freq_mhz = prefs.panic_target_freq;
    pulse.remaining_seconds = (uint16_t)remSecs;
    pulse.rollback_minutes = (uint16_t)prefs.panic_rollback_mins;
    pulse.sender_nodenum = nodeDB->getNodeNum();

    meshtastic_MeshPacket *p = allocDataPacket();
    if (p) {
        p->to = NODENUM_BROADCAST;
        p->channel = targetChan;
        p->hop_limit = 1; // Pulso directo local para avanzar de valle en valle en cascada sin rebotes innecesarios
        p->priority = meshtastic_MeshPacket_Priority_ALERT;
        p->decoded.portnum = meshtastic_PortNum_PRIVATE_APP;
        p->decoded.payload.size = sizeof(pulse);
        memcpy(p->decoded.payload.bytes, &pulse, sizeof(pulse));
        service->sendToMesh(p, RX_SRC_LOCAL, false);
    }
    nextPulseIntervalMs = 25000 + (rand() % 20000);
    prefs.panic_last_pulse_ms = millis();
    LOG_INFO("NavaCLI: Pulso de Panico emitido (sesion 0x%08x). Quedan %d segundos para evacuacion", currentPanicSessionId, remSecs);
}

void NavaCLIModule::emitPanicOkPulse()
{
    // Auditoria 26/08: el pulso POK! solo viaja por canal privado de flota (slot >= 2, cifrado)
    if (prefs.cliChannelSlot < 2) return;
    uint8_t targetChan = prefs.cliChannelSlot;
    if (targetChan < 1 || targetChan > 7) targetChan = 1;

    NavaPanicPulse pulse;
    memset(&pulse, 0, sizeof(pulse));
    memcpy(pulse.magic, "POK!", 4);
    pulse.session_id = currentPanicSessionId;
    pulse.sender_nodenum = nodeDB->getNodeNum();

    meshtastic_MeshPacket *p = allocDataPacket();
    if (p) {
        p->to = NODENUM_BROADCAST;
        p->channel = targetChan;
        p->hop_limit = Default::getConfiguredOrDefaultHopLimit(config.lora.hop_limit);
        p->priority = meshtastic_MeshPacket_Priority_ALERT;
        p->decoded.portnum = meshtastic_PortNum_PRIVATE_APP;
        p->decoded.payload.size = sizeof(pulse);
        memcpy(p->decoded.payload.bytes, &pulse, sizeof(pulse));
        service->sendToMesh(p, RX_SRC_LOCAL, false);
    }

    char textBuf[120];
    snprintf(textBuf, sizeof(textBuf), "[Panico] SALTO CONSOLIDADO. Rollback cancelado en toda la red.");
    enqueueResponse(NODENUM_BROADCAST, targetChan, textBuf, true, true);
    LOG_INFO("NavaCLI: Pulso POK emitido para consolidar la red completa");
}

void NavaCLIModule::cancelPanicRollback()
{
    if (prefs.panic_trial_active || prefs.panic_rollback_mins > 0) {
        prefs.panic_trial_active = 0;
        prefs.panic_rollback_mins = 0;
        prefs.panic_trial_deadline_ms = 0;
        saveResiliencePrefs();
        LOG_INFO("NavaCLI: Rollback de Panico cancelado. Salto consolidado permanentemente.");
    }
}

// NAVARICO 29/08 (fix F5): recetario canonico COMPLETO para un preset destino, compartido
// por el salto de panico y set_preset. Escribe: preset + frecuencia automatica + slot 0
// (la frecuencia se deriva del hash del nombre del canal primario, identico en todos los
// nodos) + modulacion explicita del preset + canal 0 primario reafirmado (nombre exacto
// "SFNarrow" con mayusculas, PSK 01, role PRIMARY - leccion I18).
void NavaCLIModule::canonicalizeLoraForPreset(meshtastic_Config_LoRaConfig_ModemPreset preset, bool resetChannel0)
{
    // Parametros reales del preset (nRF52: wideLora=false). OJO: LONG_SLOW/LONG_MODERATE/
    // LONG_TURBO usan CR 4/8 (codigo 8), el resto CR 4/5 — el campo explicito SOBREESCRIBE
    // al preset en applyModemConfig, asi que debe llevar el valor real.
    float bwKHz = 0;
    uint8_t sf = 0, cr = 0;
    modemPresetToParams(preset, false, bwKHz, sf, cr);

    config.lora.use_preset = true;
    config.lora.modem_preset = preset;
    config.lora.override_frequency = 0.0f;
    config.lora.channel_num = 0;
    config.lora.bandwidth = bwKHzToCode(bwKHz);
    config.lora.spread_factor = sf;
    config.lora.coding_rate = cr;

    prefs.lora_use_preset = 1;
    prefs.lora_modem_preset = (uint8_t)preset;
    prefs.lora_override_frequency = 0.0f;
    prefs.lora_channel_num = 0;
    prefs.lora_bandwidth = config.lora.bandwidth;
    prefs.lora_spread_factor = config.lora.spread_factor;
    prefs.lora_coding_rate = config.lora.coding_rate;
    prefs.lora_configured = 1;

    // Solo el panico: set_preset respeta el nombre y la clave del canal 0 del operador.
    if (!resetChannel0) return;

    // Canal 0 primario reafirmado con la identidad canonica exacta
    meshtastic_Channel ch0 = channels.getByIndex(0);
    bool ch0NeedsFix = (strncmp(ch0.settings.name, "SFNarrow", sizeof(ch0.settings.name)) != 0) ||
                       (ch0.settings.psk.size != 1) || (ch0.settings.psk.bytes[0] != 0x01) ||
                       (ch0.role != meshtastic_Channel_Role_PRIMARY);
    if (ch0NeedsFix) {
        ch0.role = meshtastic_Channel_Role_PRIMARY;
        ch0.has_settings = true;
        memset(ch0.settings.name, 0, sizeof(ch0.settings.name));
        strncpy(ch0.settings.name, "SFNarrow", sizeof(ch0.settings.name) - 1);
        ch0.settings.psk.size = 1;
        ch0.settings.psk.bytes[0] = 0x01;
        channels.setChannel(ch0);
        channels.onConfigChanged();
        nodeDB->saveToDisk(SEGMENT_CHANNELS);
        prefs.ch0_configured = 1;
        memset(prefs.ch0_name, 0, sizeof(prefs.ch0_name));
        strncpy(prefs.ch0_name, "SFNarrow", sizeof(prefs.ch0_name) - 1);
        prefs.ch0_psk_len = 1;
        prefs.ch0_psk[0] = 0x01;
        saveResiliencePrefs();
        logEvent("PANIC CH0 CANONICO");
    }
}

// NAVARICO 29/08 (fix I16bis): dormir la radio por la via estandar de Meshtastic (la misma
// del ciclo de sueño) ANTES de un reinicio exprés. Evita que el chip SX1262 quede en un
// estado a medio operar que deja la RX muerta tras el reboot (TX viva, RX sorda).
void NavaCLIModule::navaPrepareRadioForReboot()
{
    if (router && router->getInterface()) {
        router->getInterface()->sleep();
        LOG_INFO("NavaCLI: Radio dormida limpiamente antes del reinicio");
    }
}

void NavaCLIModule::navaFullResetKeepKeys()
{
    uint8_t k1[32], k2[32], k0[32];
    memcpy(k1, prefs.keySlot1, 32);
    memcpy(k2, prefs.keySlot2, 32);
    memcpy(k0, prefs.keySlot0Own, 32);

    memset(&prefs, 0, sizeof(prefs));
    prefs.magic = 0x52455349;
    prefs.version = NAVS_RESILIENCE_VERSION;
    #if defined(USERPREFS_BATTERY_CHEMISTRY_SODIUM)
        prefs.chemistry = 2;
        // NAVARICO-V6 (cambio B): 3000/5, no 2600/1. Con 2600/1 el nodo no puede despertar.
        prefs.vbat_cutoff = 3000;
        prefs.vwake_level = 5;
    #else
        prefs.chemistry = 0;
        prefs.vbat_cutoff = 3500;
        prefs.vwake_level = 3;
    #endif
    prefs.tx_disabled = 0;
    prefs.ble_disabled = 0;
    prefs.auto_fav = 1;
    prefs.role = 0xFF;
    prefs.autoFavCount = 0;
    prefs.sleepMsgs = 1;
    prefs.wasInSleep = 0;
    prefs.reserved = 0;
    prefs.cliChannelSlot = 1;
    prefs.navadminMuted = 0;
    memset(prefs.customChannels, 0, sizeof(prefs.customChannels));
    prefs.ok_to_mqtt = 0;
    prefs.fixed_pin = 0;
    prefs.fixed_pos_lat = 0;
    prefs.fixed_pos_lon = 0;
    prefs.fixed_pos_alt = 0;
    prefs.fixed_pos_enabled = 0;
    prefs.beacon_interval_secs = 0;
    prefs.pos_tx_secs = 259200;
    prefs.nodeinfo_tx_secs = 259200;
    prefs.telem_device_secs = 43200;
    prefs.telem_env_secs = 43200;
    prefs.telem_power_secs = 43200;
    prefs.telem_air_secs = 43200;
    prefs.telem_health_secs = 43200;
    prefs.ignoredCount = 0;
    memset(prefs.ignoredNodes, 0, sizeof(prefs.ignoredNodes));
    // NAV9: full_reset es una catastrofe CONTROLADA -> BP de nuevo; el nodo ya estaba
    // desplegado (deploy_done=1) asi que no se re-despliega config en el siguiente boot.
    prefs.rebroadcast_mode = 2; // LOCAL_ONLY (H17d 15/09/2026: ponia 1=ALL_SKIP_DECODING, que retransmite MAS de lo que dicen los 16 perfiles)
    prefs.pos_configured = 1;
    prefs.nodeinfo_configured = 1;
    prefs.telem_configured = 1;
    prefs.deploy_done = 1;
    prefs.lora_use_preset = 0;
    prefs.lora_modem_preset = 0;
    prefs.lora_bandwidth = 0;
    prefs.lora_spread_factor = 0;
    prefs.lora_coding_rate = 0;
    prefs.lora_channel_num = 0;
    prefs.lora_override_frequency = 0.0f;
    prefs.lora_tx_power = 0;
    prefs.lora_configured = 0;
    memset(prefs.ch0_name, 0, sizeof(prefs.ch0_name));
    memset(prefs.ch0_psk, 0, sizeof(prefs.ch0_psk));
    prefs.ch0_psk_len = 0;
    prefs.ch0_configured = 0;
    prefs.panic_active = 0;
    prefs.panic_target_preset = 0;
    prefs.panic_target_sf = 0;
    prefs.panic_target_cr = 0;
    prefs.panic_target_bw = 0;
    prefs.panic_target_slot = 0;
    prefs.panic_target_freq = 0.0f;
    prefs.panic_rollback_mins = 0;
    prefs.panic_target_time_ms = 0;
    prefs.panic_last_pulse_ms = 0;
    prefs.panic_trial_active = 0;
    prefs.panic_trial_deadline_ms = 0;
    memset(prefs.custom_long_name, 0, sizeof(prefs.custom_long_name));
    memset(prefs.custom_short_name, 0, sizeof(prefs.custom_short_name));
    memset(prefs.extraAutoFavIds, 0, sizeof(prefs.extraAutoFavIds));

    memcpy(prefs.keySlot1, k1, 32);
    memcpy(prefs.keySlot2, k2, 32);
    memcpy(prefs.keySlot0Own, k0, 32);

    saveResiliencePrefs();
}

bool NavaCLIModule::isAutoFav(uint32_t nodeNum) const
{
    for (uint8_t i = 0; i < prefs.autoFavCount && i < 32; i++) {
        if (getAutoFavId(i) == nodeNum) return true;
    }
    return false;
}

bool NavaCLIModule::addAutoFav(uint32_t nodeNum)
{
    if (isAutoFav(nodeNum)) return false;
    if (prefs.autoFavCount < 32) {
        setAutoFavId(prefs.autoFavCount++, nodeNum);
        saveResiliencePrefs();
        return true;
    }
    return false;
}

bool NavaCLIModule::removeAutoFav(uint32_t nodeNum)
{
    for (uint8_t i = 0; i < prefs.autoFavCount && i < 32; i++) {
        if (getAutoFavId(i) == nodeNum) {
            for (uint8_t j = i; j + 1 < prefs.autoFavCount; j++) {
                setAutoFavId(j, getAutoFavId(j + 1));
            }
            prefs.autoFavCount--;
            setAutoFavId(prefs.autoFavCount, 0);
            saveResiliencePrefs();
            return true;
        }
    }
    return false;
}

void NavaCLIModule::reconcileAutoFavs()
{
    if (!navaAutoFavoriteEnabled || !router) return;
    static uint32_t lastReconcile = 0;
    if (millis() - lastReconcile < 60000) return;
    lastReconcile = millis();

    bool changed = false;
    for (size_t i = 0; i < router->activeDirectRouters.size() && i < 32; i++) {
        uint32_t id = router->activeDirectRouters[i];
        if (id != 0 && !isAutoFav(id)) {
            if (prefs.autoFavCount < 32) {
                setAutoFavId(prefs.autoFavCount++, id);
                changed = true;
            }
        }
    }
    if (changed) {
        saveResiliencePrefs();
        nodeDB->saveToDisk(SEGMENT_NODEDATABASE);
    }
}

bool NavaCLIModule::isNodeIgnored(NodeNum node)
{
    if (!navaCLIModule) return false;
    for (uint8_t i = 0; i < navaCLIModule->prefs.ignoredCount && i < 8; i++) {
        if (navaCLIModule->prefs.ignoredNodes[i] == node) return true;
    }
    return false;
}

bool NavaCLIModule::addIgnoredNode(uint32_t nodeNum)
{
    for (uint8_t i = 0; i < prefs.ignoredCount && i < 8; i++) {
        if (prefs.ignoredNodes[i] == nodeNum) return false;
    }
    if (prefs.ignoredCount < 8) {
        prefs.ignoredNodes[prefs.ignoredCount++] = nodeNum;
        saveResiliencePrefs();
        return true;
    }
    return false;
}

bool NavaCLIModule::removeIgnoredNode(uint32_t nodeNum)
{
    for (uint8_t i = 0; i < prefs.ignoredCount && i < 8; i++) {
        if (prefs.ignoredNodes[i] == nodeNum) {
            for (uint8_t j = i; j + 1 < prefs.ignoredCount; j++) {
                prefs.ignoredNodes[j] = prefs.ignoredNodes[j + 1];
            }
            prefs.ignoredCount--;
            prefs.ignoredNodes[prefs.ignoredCount] = 0;
            saveResiliencePrefs();
            return true;
        }
    }
    return false;
}

void NavaCLIModule::clearIgnoredNodes()
{
    prefs.ignoredCount = 0;
    memset(prefs.ignoredNodes, 0, sizeof(prefs.ignoredNodes));
    saveResiliencePrefs();
}

bool NavaCLIModule::base64Decode(const std::string &in, uint8_t *out, size_t &outLen, size_t maxLen)
{
    static const int8_t b64inv[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,62,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,63,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };
    size_t len = in.length();
    while (len > 0 && (in[len - 1] == '=' || in[len - 1] == ' ' || in[len - 1] == '\r' || in[len - 1] == '\n')) {
        len--;
    }
    size_t w = 0;
    uint32_t buf = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        int8_t val = b64inv[c];
        if (c == ' ') continue;
        if (val < 0) return false; // antes se saltaba: una clave mal copiada se daba por buena
        buf = (buf << 6) | (uint8_t)val;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (w >= maxLen) return false; // antes se recortaba en silencio
            out[w++] = (uint8_t)(buf >> bits);
        }
    }
    outLen = w;
    return (w > 0);
}

std::string NavaCLIModule::generateChannelUrl(uint8_t channelIndex)
{
    if (channelIndex >= MAX_NUM_CHANNELS) return "ERR: SLOT INVALIDO";
    const meshtastic_Channel &targetCh = channels.getByIndex(channelIndex);
    if (!targetCh.has_settings || targetCh.role == meshtastic_Channel_Role_DISABLED) {
        return "ERR: CANAL DESHABILITADO";
    }

    meshtastic_ChannelSet cs = meshtastic_ChannelSet_init_zero;
    cs.settings_count = 1;
    cs.settings[0] = targetCh.settings;
    cs.has_lora_config = true;
    cs.lora_config = config.lora;

    uint8_t buffer[MESHTASTIC_MESHTASTIC_APPONLY_PB_H_MAX_SIZE];
    pb_ostream_t stream = pb_ostream_from_buffer(buffer, sizeof(buffer));
    if (!pb_encode(&stream, &meshtastic_ChannelSet_msg, &cs)) {
        return "ERR: FALLO ENCODING PROTOBUF";
    }

    static const char b64url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string b64;
    size_t len = stream.bytes_written;
    b64.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= len) {
        uint32_t n = (buffer[i] << 16) | (buffer[i + 1] << 8) | buffer[i + 2];
        b64 += b64url[(n >> 18) & 63];
        b64 += b64url[(n >> 12) & 63];
        b64 += b64url[(n >> 6) & 63];
        b64 += b64url[n & 63];
        i += 3;
    }
    if (i + 1 == len) {
        uint32_t n = buffer[i] << 16;
        b64 += b64url[(n >> 18) & 63];
        b64 += b64url[(n >> 12) & 63];
    } else if (i + 2 == len) {
        uint32_t n = (buffer[i] << 16) | (buffer[i + 1] << 8);
        b64 += b64url[(n >> 18) & 63];
        b64 += b64url[(n >> 12) & 63];
        b64 += b64url[(n >> 6) & 63];
    }

    return "https://meshtastic.org/e/#" + b64;
}

// V5.3 (bloque 5): parte comun de los dos generadores de enlace (protobuf + base64 urlsafe SIN relleno:
// es el formato que lee meshtastic.org y el firmware).
std::string NavaCLIModule::channelSetToUrl(const meshtastic_ChannelSet &cs)
{
    uint8_t buffer[MESHTASTIC_MESHTASTIC_APPONLY_PB_H_MAX_SIZE];
    pb_ostream_t stream = pb_ostream_from_buffer(buffer, sizeof(buffer));
    if (!pb_encode(&stream, &meshtastic_ChannelSet_msg, &cs)) {
        return "ERR: FALLO ENCODING PROTOBUF";
    }

    static const char b64url[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string b64;
    size_t len = stream.bytes_written;
    b64.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= len) {
        uint32_t n = (buffer[i] << 16) | (buffer[i + 1] << 8) | buffer[i + 2];
        b64 += b64url[(n >> 18) & 63];
        b64 += b64url[(n >> 12) & 63];
        b64 += b64url[(n >> 6) & 63];
        b64 += b64url[n & 63];
        i += 3;
    }
    if (i + 1 == len) {
        uint32_t n = buffer[i] << 16;
        b64 += b64url[(n >> 18) & 63];
        b64 += b64url[(n >> 12) & 63];
    } else if (i + 2 == len) {
        uint32_t n = (buffer[i] << 16) | (buffer[i + 1] << 8);
        b64 += b64url[(n >> 18) & 63];
        b64 += b64url[(n >> 12) & 63];
        b64 += b64url[(n >> 6) & 63];
    }

    return "https://meshtastic.org/e/#" + b64;
}

// V5.3 (bloque 5): el "espejo" del nodo: TODOS los huecos (los vacios se dejan en blanco, para que la
// POSICION de cada canal sea inequivoca al aplicarlo) mas la configuracion de radio. Es lo que aplica
// set_url, asi que un nodo recien flasheado se puede clonar con esto.
std::string NavaCLIModule::generateFullChannelUrl()
{
    meshtastic_ChannelSet cs = meshtastic_ChannelSet_init_zero;
    cs.settings_count = (pb_size_t)MAX_NUM_CHANNELS;
    for (uint8_t i = 0; i < (uint8_t)MAX_NUM_CHANNELS; i++) {
        const meshtastic_Channel &ch = channels.getByIndex(i);
        // Solo se espeja un canal que el camino de vuelta reconoceria como puesto (nombre o clave); si
        // no, el espejo incluia un hueco que set_url rechazaria por "vacio".
        if (ch.has_settings && ch.role != meshtastic_Channel_Role_DISABLED &&
            (ch.settings.name[0] != '\0' || ch.settings.psk.size > 0)) {
            cs.settings[i] = ch.settings;
        }
    }
    cs.has_lora_config = true;
    cs.lora_config = config.lora;
    return channelSetToUrl(cs);
}

// ============================================================================================
// V5.3 (bloque 5): AYUDANTES DE SEGURIDAD DEL ENLACE DE CANALES (set_url)
// --------------------------------------------------------------------------------------------
// V5.3.1 (heredado 26/09/2026, commits 33edb5ce7 y 929264e51): aqui YA NO HAY NINGUN VETO DE CLAVE
// salvo los dos del canal PRINCIPAL (sin clave y con la clave apagada). Antes estas ayudas vetaban
// canales: hoy solo ANOTAN en el log de serie lo que queda flojo, porque es lo que hace el firmware
// oficial (que no valida nada) y dejar un canal asi es decision del operador. Los secundarios se
// aplican TAL CUAL: con clave propia, con la publica de fabrica, sin clave (heredan la del principal)
// o sin cifrar (alias 0). Lo unico que sigue vetado de un canal es el NOMBRE RESERVADO del firmware.
// La clave publica de fabrica NO se bloquea en el principal (decision del operador, 19/09): los 16
// perfiles de la flota la llevan de fabrica en el canal 0, y bloquearla dejaria el espejo de un nodo
// recien flasheado sin poder aplicarse. Se AVISA en la respuesta.
// ============================================================================================

// La clave PUBLICA de fabrica (la que trae cualquier nodo recien salido de la caja). Llega como alias
// de un byte (el 1) o como los 16 bytes del llavero conocido: las dos formas son la MISMA clave.
static bool navaClaveEsPublica(const meshtastic_ChannelSettings &s)
{
    if (s.psk.size == 1)
        return s.psk.bytes[0] == 1;
    if (s.psk.size == sizeof(defaultpsk))
        return memcmp(s.psk.bytes, defaultpsk, sizeof(defaultpsk)) == 0;
    return false;
}

// Nombre normalizado (sin guiones bajos, guiones ni espacios, en minusculas) para que "LONG_FAST",
// "LongFast" y "Long Fast" cuenten como el mismo nombre de preset.
static void navaNormNombre(const char *in, char *out, size_t outLen)
{
    size_t j = 0;
    for (size_t i = 0; in[i] != '\0' && j + 1 < outLen; i++) {
        if (in[i] == '_' || in[i] == ' ' || in[i] == '-')
            continue;
        out[j++] = (char)tolower((unsigned char)in[i]);
    }
    out[j] = '\0';
}

// Nombre de preset estandar (el que la app pone sola a un canal normal) o "Custom".
static bool navaNombreEsDePreset(const char *n)
{
    char objetivo[20];
    navaNormNombre(n, objetivo, sizeof(objetivo));
    if (strcmp(objetivo, "custom") == 0)
        return true;
    for (int p = _meshtastic_Config_LoRaConfig_ModemPreset_MIN; p <= _meshtastic_Config_LoRaConfig_ModemPreset_MAX; p++) {
        const char *dn = DisplayFormatters::getModemPresetDisplayName((meshtastic_Config_LoRaConfig_ModemPreset)p, false, true);
        if (dn == nullptr)
            continue;
        char cand[20];
        navaNormNombre(dn, cand, sizeof(cand));
        if (strcmp(cand, "invalid") == 0)
            continue;
        if (strcmp(cand, objetivo) == 0)
            return true;
    }
    // Dos presets del protocolo NO tienen nombre en la tabla de nombres (devuelve "Invalid"), asi que se
    // cubren a mano: VERY_LONG_SLOW y NARROW_SLOW. Los demas ya salen del bucle de arriba.
    static const char *nombresSueltos[] = {"verylongslow", "narrowslow"};
    for (const char *cand : nombresSueltos) {
        if (strcmp(cand, objetivo) == 0)
            return true;
    }
    return false;
}

// Un canal es el PUBLICO de Meshtastic si lleva la clave de fabrica y ademas no tiene nombre propio (el
// firmware le pone el del preset) o lo tiene de preset / "Custom". Esa combinacion es una red abierta
// con pinta de red privada, y la regla de nombres del enlace la prohibe.
static bool navaCanalEsPublico(const meshtastic_ChannelSettings &s)
{
    if (!navaClaveEsPublica(s))
        return false;
    if (s.name[0] == '\0')
        return true;
    return navaNombreEsDePreset(s.name);
}

// Clave apagada "de verdad": el alias 0 significa SIN CIFRAR (y NO hereda la clave del canal principal,
// al contrario que un hueco sin clave propia), asi que deja el canal abierto.
static bool navaClaveSinCifrar(const meshtastic_ChannelSettings &s)
{
    return (s.psk.size == 1 && s.psk.bytes[0] == 0);
}

// Clave apagada en un canal que debe ir cifrado por su cuenta: sin clave, o con el alias de "sin
// cifrar". Es la puerta del canal principal.
static bool navaClaveApagada(const meshtastic_ChannelSettings &s)
{
    return (s.psk.size == 0 || navaClaveSinCifrar(s));
}

bool NavaCLIModule::wantPacket(const meshtastic_MeshPacket *p)
{
    if (p != nullptr && !isFromUs(p)) { // los propios tambien pasan por aqui y no son recepcion
        statsRxPackets++;
        // --- INYECCIÓN NAVARRICO: REGISTRO PROMISCUO RXLOG ---
        RxLogEntry &entry = rxLog[rxLogIndex];
        entry.from = p->from;
        entry.portnum = p->decoded.portnum;
        entry.snr = p->rx_snr;
        entry.rssi = p->rx_rssi;
        entry.timestamp = millis() / 1000;
        
        rxLogIndex = (rxLogIndex + 1) % 5;
        if (rxLogCount < 5) rxLogCount++;
    }

    // NAVARICO V5: pulsos binarios de pánico SOLO por canal privado de flota (slot >= 2, cifrado).
    // En Navadmin publico (slot 1) no tienen sentido: serian forjables por cualquiera.
    // V5.3 (portado 24/09/2026): y solo por el PUERTO PRIVADO del protocolo. Antes tambien se aceptaba
    // un TEXTO (ourPortNum) que empezara por PANC/POK!, de modo que un mensaje de chat de 24 bytes o
    // mas en el canal de flota podia DISPARAR O CONSOLIDAR un panico por casualidad. Es un fallo que su
    // propia auditoria detecto y arreglo; aqui seguia abierto.
    if (p != nullptr && p->decoded.portnum == meshtastic_PortNum_PRIVATE_APP && p->decoded.payload.size >= 24) {
        if (memcmp(p->decoded.payload.bytes, "PANC", 4) == 0 || memcmp(p->decoded.payload.bytes, "POK!", 4) == 0) {
            if (prefs.cliChannelSlot >= 2 && p->channel == prefs.cliChannelSlot) {
                return true;
            }
            // V5.3: antes el pulso se perdia EN SILENCIO. Se deja constancia SOLO cuando es un pulso
            // de verdad (el puerto privado del protocolo), para que un texto que empiece por PANC/POK!
            // no consuma el aviso ni enmascare un descarte real. Freno de un minuto (los pulsos se
            // repiten cada 25-45 s).
            static uint32_t ultimoAvisoPulsoDescartado = 0;
            if (ultimoAvisoPulsoDescartado == 0 || !Throttle::isWithinTimespanMs(ultimoAvisoPulsoDescartado, 60000)) {
                ultimoAvisoPulsoDescartado = millis();
                LOG_WARN("NavaCLI: pulso de panico DESCARTADO (consola en slot %d, pulso en canal %d): solo se "
                         "acepta por el canal privado de flota",
                         (int)prefs.cliChannelSlot, (int)p->channel);
            }
        }
    }

    if (p != nullptr && p->decoded.portnum == ourPortNum && p->decoded.payload.size >= 5) {
        bool isDM = !isBroadcast(p->to) && (p->to == nodeDB->getNodeNum());
        uint8_t cliSlot = prefs.cliChannelSlot;
        if (cliSlot < 1 || cliSlot > 7) cliSlot = 1;

        bool isCliChan = (p->channel == cliSlot);
        bool isNavadmin = (p->channel == 1);
        // V5.3: el criterio sale del ayudante, para que este filtro y el de respuestas digan lo mismo.
        if (isNavadmin && navaNavadminMutedEffective()) {
            isNavadmin = false;
        }

        if (isDM || isCliChan || isNavadmin) {
            return (memcmp(p->decoded.payload.bytes, "/nava", 5) == 0);
        }
    }
    
    // NAVARICO V5.1: recibir la respuesta del traceroute (dirigida a nosotros) para
    // reenviarsela a quien pidio /nava trace
    if (p != nullptr && traceAwaiting && p->decoded.portnum == meshtastic_PortNum_TRACEROUTE_APP &&
        p->from == traceTarget && p->decoded.request_id != 0 &&
        !isBroadcast(p->to) && p->to == nodeDB->getNodeNum()) {
        return true;
    }
    
    return false;
}

ProcessMessage NavaCLIModule::handleReceived(const meshtastic_MeshPacket &mp)
{
    // NAVARICO V5.1: la sonda de traceroute respondio (paquete dirigido a nosotros):
    // reenviar el resultado al que pidio /nava trace, por el mismo canal por el que hablo.
    if (traceAwaiting && mp.decoded.portnum == meshtastic_PortNum_TRACEROUTE_APP && mp.from == traceTarget &&
        mp.decoded.request_id != 0 && // solo la RESPUESTA del destino, no la peticion de un tercero
        !isBroadcast(mp.to) && mp.to == nodeDB->getNodeNum()) {
        traceAwaiting = false;
        traceReplyDeadlineMs = 0;
        meshtastic_RouteDiscovery rd = meshtastic_RouteDiscovery_init_zero;
        if (!pb_decode_from_bytes(mp.decoded.payload.bytes, mp.decoded.payload.size,
                                  &meshtastic_RouteDiscovery_msg, &rd)) {
            return ProcessMessage::CONTINUE; // no inventar: lo procesa el modulo de traceroute
        }
        if (rd.route_count == 0 && rd.snr_towards_count == 0 && rd.route_back_count == 0 &&
            rd.snr_back_count == 0) {
            enqueueResponse(traceRequester, traceRequesterChannel, "TRACE: RESPUESTA SIN RUTA",
                            true, false, traceRequesterHops);
            return ProcessMessage::CONTINUE;
        }
        // Ruta completa por tramos (estilo traceroute), en 2 lineas (IDA/VUELTA): cada nodo
        // se muestra con su nombre corto si se conoce (si no, !xxxx) y el SNR del tramo que
        // entra en el. En DIRECTO aparecen los dos SNR: TU->EL y EL->TU. Cada linea se
        // mantiene holgada por debajo del corte de fragmentacion de NavaCLI (~190 chars).
        {
            auto appendName = [](std::string &o, uint32_t num) {
                char tmp[16];
                snprintf(tmp, sizeof(tmp), "!%08x", (unsigned int)num);
                o += tmp;
            };
            auto appendSnr = [](std::string &o, int8_t raw) {
                if (raw != -128) {
                    char tmp[16];
                    snprintf(tmp, sizeof(tmp), "(%.1f)", (float)raw / 4.0f);
                    o += tmp;
                }
            };
            const uint8_t MAX_LEGS = 7;
            std::string out = "TRACE !";
            char idb[16];
            snprintf(idb, sizeof(idb), "%08x", (unsigned int)traceTarget);
            out += idb;
            uint8_t n = rd.route_count;
            // IDA: origen > nodos(snr) > destino(snr del ultimo tramo)
            out += " IDA: ";
            appendName(out, nodeDB->getNodeNum());
            uint8_t shown = 0;
            for (uint8_t i = 0; i < n; i++) {
                if (shown >= MAX_LEGS) {
                    out += " ...";
                    break;
                }
                out += " > ";
                appendName(out, rd.route[i]);
                appendSnr(out, (i < rd.snr_towards_count) ? rd.snr_towards[i] : -128);
                shown++;
            }
            out += " > ";
            appendName(out, traceTarget);
            if (rd.snr_towards_count > n && rd.snr_towards[n] != -128) {
                appendSnr(out, rd.snr_towards[n]);
            }
            // VUELTA: destino > nodos(snr) > origen(snr del ultimo tramo)
            out += "\nVUELTA: ";
            appendName(out, traceTarget);
            int8_t nb = rd.route_back_count;
            shown = 0;
            for (int8_t i = nb - 1; i >= 0; i--) {
                if (shown >= MAX_LEGS) {
                    out += " ...";
                    break;
                }
                out += " > ";
                appendName(out, rd.route_back[i]);
                appendSnr(out, (i < rd.snr_back_count) ? rd.snr_back[i] : -128);
                shown++;
            }
            out += " > ";
            appendName(out, nodeDB->getNodeNum());
            if (rd.snr_back_count > nb && rd.snr_back[nb] != -128) {
                appendSnr(out, rd.snr_back[nb]);
            }
            enqueueResponse(traceRequester, traceRequesterChannel, out, true, false, traceRequesterHops);
            logEvent("TRACE OK");
        }
        return ProcessMessage::CONTINUE;
    }
    // Comprobar si es un pulso binario de pánico o consolidación (SOLO canal privado de flota, slot >= 2)
    if (mp.decoded.portnum == meshtastic_PortNum_PRIVATE_APP && mp.decoded.payload.size >= 24 && prefs.cliChannelSlot >= 2 &&
        mp.channel == prefs.cliChannelSlot) {
        if (memcmp(mp.decoded.payload.bytes, "POK!", 4) == 0) {
            LOG_INFO("NavaCLI: Recibido pulso POK de consolidacion de red desde 0x%08x", (unsigned int)mp.from);
            cancelPanicRollback();
            return ProcessMessage::STOP;
        }
        if (memcmp(mp.decoded.payload.bytes, "PANC", 4) == 0) {
            NavaPanicPulse pulse;
            memset(&pulse, 0, sizeof(pulse));
            memcpy(&pulse, mp.decoded.payload.bytes, std::min<size_t>(sizeof(pulse), mp.decoded.payload.size));
            startPanic(pulse);
            return ProcessMessage::STOP;
        }
    }

    std::string text((char *)mp.decoded.payload.bytes, mp.decoded.payload.size);
    std::string cmd = (text.length() > 6) ? text.substr(6) : "";

    uint8_t cliSlot = prefs.cliChannelSlot;
    if (cliSlot < 1 || cliSlot > 7) cliSlot = 1;

    // Determinar canal y destinatario de la respuesta
    uint8_t replyChannel = 0;
    NodeNum replyDest = mp.from;
    if (mp.channel == cliSlot || (mp.channel == 1 && !navaNavadminMutedEffective())) {
        replyChannel = mp.channel;
        replyDest = NODENUM_BROADCAST;
    }

    // Cálculo dinámico de saltos recorridos (Hop-Aware Timing)
    // Auditoria funcional 26/08: el bypass de favoritos NO decrementa hop_limit (Router.cpp),
    // por lo que hop_start-hop_limit SUBESTIMA los saltos reales en mallas de favoritos.
    // Priorizar hops_away (distancia real aprendida en NodeDB); fallback al calculo del paquete.
    uint8_t hops = (mp.hop_start >= mp.hop_limit) ? (mp.hop_start - mp.hop_limit) : 0;
    const meshtastic_NodeInfoLite *hopsNode = nodeDB->getMeshNode(mp.from);
    if (hopsNode && hopsNode->has_hops_away && hopsNode->hops_away > hops) {
        hops = hopsNode->hops_away;
    }

    // --- AUTENTICACIÓN ---
    if (replyChannel == 0) {
        // Mensaje Directo: DEBE estar cifrado por PKI (evita suplantar la ID del admin).
        if (!mp.pki_encrypted) {
            LOG_WARN("Rechazado: Comando /nava por DM no cifrado PKI desde 0x%08x", mp.from);
            return ProcessMessage::STOP;
        }

        const meshtastic_NodeInfoLite *senderNode = nodeDB->getMeshNode(mp.from);
        if (!senderNode) {
            if (unauthorizedReplied.insert(mp.from).second) {
                LOG_WARN("Rechazado: DM PKI de nodo sin registrar 0x%08x", mp.from);
                enqueueResponse(mp.from, 0, "NODO NO REGISTRADO EN NODEDB", true, false, hops);
            }
            return ProcessMessage::STOP;
        }
        if (!nodeDB->isAdminNode(*senderNode)) {
            // Auditoria 26/08: el DM llegó cifrado y se descifró (mp.pki_encrypted) -> prueba de
            // posesión de la clave privada. Si la clave pública del emisor coincide con admin_key[],
            // acreditarlo ahora (bitfield + favorito) y proseguir; si no, rechazar.
            // V5.3 (D-11): la comprobacion se movio a navaKeyIsAdminInConfig() para reutilizarla.
            if (!navaKeyIsAdminInConfig(senderNode->public_key.bytes)) {
                if (unauthorizedReplied.insert(mp.from).second) {
                    LOG_WARN("Rechazado: nodo 0x%08x no es admin verificado", mp.from);
                    enqueueResponse(mp.from, 0, "NO AUTORIZADO COMO ADMINISTRADOR", true, false, hops);
                }
                return ProcessMessage::STOP;
            }
            meshtastic_NodeInfoLite *lite = nodeDB->getMeshNode(mp.from);
            if (lite) {
                lite->bitfield |= NODEINFO_BITFIELD_IS_CRYPTOGRAPHICALLY_VERIFIED_ADMIN_MASK;
                nodeInfoLiteSetBit(lite, NODEINFO_BITFIELD_IS_FAVORITE_MASK, true);
                LOG_WARN("Acreditado como admin por DM PKI descifrado: 0x%08x", mp.from);
            }
        } else if (!navaKeyIsAdminInConfig(senderNode->public_key.bytes)) {
            // 🔴 V5.3 (D-11, portado 24/09/2026): EL PESTILLO. El bit de admin YA estaba puesto.
            // Antes eso bastaba para autorizar TODO sin volver a mirar la config, y NADA borraba ese
            // bit en ningun sitio del firmware: quitar una clave EN LA APP (la unica via que revoca
            // de verdad) no retiraba la autoridad, asi que un tecnico revocado seguia mandando
            // wipe/factory_reset/keys_clear y, peor, admin_ls y keys_ls (las claves admin en base64
            // por radio) y ch_url all (el llavero de canales). Ahora se revalida en CADA comando.
            // El rechazo NO puede ser mudo: en montana el silencio cuesta una hora de diagnostico.
            // Aqui SI se puede responder, porque el camino DM contesta dirigido y no genera difusion.
            LOG_WARN("Rechazado y permiso RETIRADO: 0x%08x tenia marca de admin pero su clave ya no "
                     "esta en admin_key[]", mp.from);
            if (unauthorizedReplied.insert(mp.from).second) {
                enqueueResponse(mp.from, 0, "NO AUTORIZADO (CLAVE RETIRADA)", true, false, hops);
            }
            // Se escribe sobre el nodo de la NodeDB con comprobacion de nulo: nada de encadenar la
            // llamada directamente o un nulo seria un fallo de segmento.
            meshtastic_NodeInfoLite *liteRet = nodeDB->getMeshNode(mp.from);
            if (liteRet) {
                liteRet->bitfield &= ~NODEINFO_BITFIELD_IS_CRYPTOGRAPHICALLY_VERIFIED_ADMIN_MASK;
            }
            return ProcessMessage::STOP;
        }
        // NAVARICO: Blindar al administrador verificado como favorito en NodeDB (en RAM)
        if (senderNode && !nodeInfoLiteIsFavorite(senderNode)) {
            meshtastic_NodeInfoLite *lite = nodeDB->getMeshNode(senderNode->num);
            if (lite) {
                nodeInfoLiteSetBit(lite, NODEINFO_BITFIELD_IS_FAVORITE_MASK, true);
            }
        }
    } else {
        // Canal de difusión: solo responden los admins verificados
        const meshtastic_NodeInfoLite *senderNode = nodeDB->getMeshNode(mp.from);
        if (!senderNode || !nodeDB->isAdminNode(*senderNode)) {
            LOG_WARN("Rechazado: Comando /nava en canal sin firma PKI desde 0x%08x", mp.from);
            return ProcessMessage::STOP;
        }
        // 🔴 V5.3 (D-11, portado 24/09/2026): REVALIDAR la clave en CADA comando. El bit de admin era
        // un PESTILLO: se ponia al acreditarse y no se borraba en ningun sitio, asi que quitar una
        // clave de config.security.admin_key[] (quitandola EN LA APP) NO retiraba la autoridad y un
        // nodo con la marca vieja seguia mandando comandos por difusion.
        // Aqui el rechazo es MUDO A PROPOSITO: responder seria una difusion por cada intento de un
        // nodo revocado (tormenta de radio), y los comandos permitidos en difusion son solo de
        // lectura precisamente para evitarlo. Quien quiera saber por que no le funciona tiene el
        // camino DM, que SI contesta "NO AUTORIZADO (CLAVE RETIRADA)".
        if (!navaKeyIsAdminInConfig(senderNode->public_key.bytes)) {
            LOG_WARN("Rechazado y permiso RETIRADO (difusion, mudo a proposito): 0x%08x tenia marca "
                     "de admin pero su clave ya no esta en admin_key[]", mp.from);
            meshtastic_NodeInfoLite *liteRet = nodeDB->getMeshNode(mp.from);
            if (liteRet) {
                liteRet->bitfield &= ~NODEINFO_BITFIELD_IS_CRYPTOGRAPHICALLY_VERIFIED_ADMIN_MASK;
            }
            return ProcessMessage::STOP;
        }
        // NAVARICO: Blindar al administrador verificado como favorito en NodeDB (en RAM)
        if (senderNode && !nodeInfoLiteIsFavorite(senderNode)) {
            meshtastic_NodeInfoLite *lite = nodeDB->getMeshNode(senderNode->num);
            if (lite) {
                nodeInfoLiteSetBit(lite, NODEINFO_BITFIELD_IS_FAVORITE_MASK, true);
            }
        }
        // Rate-limit genérico del canal de difusión: max 1 comando cada 30s por nodo emisor (excepto urgentes)
        bool isUrgentCmd = (cmd == "ping" || cmd == "status" || cmd == "reboot");
        static std::map<NodeNum, uint32_t> lastBroadcastCmd;
        auto it = lastBroadcastCmd.find(mp.from);
        if (!isUrgentCmd && it != lastBroadcastCmd.end() && (int32_t)(millis() - it->second) < 30000) {
            return ProcessMessage::STOP;
        }
        lastBroadcastCmd[mp.from] = millis();
    }

    executeCommand(mp.from, cmd, replyChannel, replyDest, mp.rx_snr, hops);
    return ProcessMessage::STOP;
}

void NavaCLIModule::enqueueResponse(NodeNum toNode, uint8_t channel, const std::string &msg, bool isFirstFragment, bool quick, uint8_t hops)
{
    size_t pos = 0;
    while (pos < msg.length() && responseQueue.size() < 10) {
        NavaResponse resp;
        resp.dest = toNode;
        resp.channel = channel;
        resp.hops = hops;
        size_t len = std::min<size_t>(190, msg.length() - pos);
        if (pos + len < msg.length()) {
            size_t cut = msg.find_last_of('\n', pos + len - 1);
            if (cut >= pos && cut <= pos + len - 1) {
                len = cut - pos + 1;
            } else {
                cut = msg.find_last_of(' ', pos + len - 1);
                if (cut > pos) {
                    len = cut - pos;
                }
            }
        }
        resp.text = msg.substr(pos, len);
        responseQueue.push(resp);
        pos += len;
        if (pos < msg.length() && msg[pos] == ' ') {
            pos++;
        }
    }
    if (pos < msg.length()) {
        NavaResponse resp;
        resp.dest = toNode;
        resp.channel = channel;
        resp.hops = hops;
        resp.text = "... [TRUNCADO POR LIMITES DE MTU]";
        responseQueue.push(resp);
    }

    if (isFirstFragment) {
        if (channel == 0) {
            // DM Privado Cifrado: Hop-Aware Timing adaptativo
            // Auditoria funcional 26/08: bases ampliadas (malla cargada, CSMA ocupado) +
            // escalado por ocupacion de canal (chutil alto = latencia real mayor).
            uint32_t delayMs;
            if (hops == 0) {
                delayMs = 500 + (rand() % 1000);       // 500 - 1500 ms (directo / lab)
            } else if (hops == 1) {
                delayMs = 2000 + (rand() % 2000);      // 2.0 - 4.0 s (1 repetidor intermedio)
            } else {
                delayMs = 5000 + (rand() % 3000);      // 5.0 - 8.0 s (malla profunda / valles)
            }
            // Escalado adaptativo por ocupacion del canal: 1 + chutil/100, clamp [1.0, 3.0]
            float chUtil = airTime->channelUtilizationPercent();
            float mult = 1.0f + chUtil / 100.0f;
            if (mult > 3.0f) mult = 3.0f;
            if (mult < 1.0f) mult = 1.0f;
            delayMs = (uint32_t)((float)delayMs * mult);
            if (delayMs > 20000) delayMs = 20000;      // tope absoluto 20 s
            setIntervalFromNow(delayMs);
        } else {
            // Canal Navadmin / Difusión: True Random Jitter anti-colisiones
            uint32_t jitter;
            if (quick) {
                jitter = 300 + (rand() % 2000);       // 300 ms - 2.3 s para avisos rápidos
            } else {
                jitter = 5000 + (rand() % 8000);      // 5.0 s - 13.0 s para comandos generales
            }
            setIntervalFromNow(jitter);
        }
    }
}

void NavaCLIModule::executeCommand(NodeNum fromNode, std::string cmd, uint8_t replyChannel, NodeNum replyDest, float rxSnr, uint8_t hops)
{
    bool wasQuoted = (!cmd.empty() && (cmd.front() == '\'' || cmd.front() == '"'));
    while (!cmd.empty() && (cmd.front() == ' ' || cmd.front() == '\'' || cmd.front() == '"' || cmd.front() == '\t')) {
        cmd.erase(0, 1);
    }
    while (!cmd.empty() && (cmd.back() == ' ' || cmd.back() == '\t' || cmd.back() == '\r' || cmd.back() == '\n')) {
        cmd.pop_back();
    }
    if (wasQuoted && !cmd.empty() && (cmd.back() == '\'' || cmd.back() == '"')) {
        cmd.pop_back();
    }

    // Fix I18bis (29/08): el bucle de minusculizacion solo afecta a la PALABRA DE COMANDO
    // (hasta el primer espacio) — antes bajaba tambien los argumentos (p. ej. el nombre
    // del canal "SFNarrow" -> "sfnarrow", rompiendo la identidad del canal, leccion I18).
    {
        size_t cmdEnd = cmd.find(' ');
        size_t lowerLen = (cmdEnd == std::string::npos) ? cmd.length() : cmdEnd;
        if (lowerLen > 15) lowerLen = 15;
        for (size_t i = 0; i < lowerLen; i++) {
            if (cmd[i] == '"' || cmd[i] == '\'') break;
            cmd[i] = tolower(cmd[i]);
        }
    }
    
    bool isDirected = false;   // !ID o @grupo
    bool isIndividual = false; // solo !ID: "@a wipe CONFIRM" es un lote, aunque vaya dirigido

    // 1. Filtrado dinámico individual (!ID)
    if (cmd.rfind("!", 0) == 0) {
        size_t spacePos = cmd.find(" ");
        if (spacePos != std::string::npos) {
            std::string targetIdStr = cmd.substr(1, spacePos - 1);
            uint32_t targetId = strtoul(targetIdStr.c_str(), NULL, 16);
            if (targetId != nodeDB->getNodeNum()) {
                return;
            }
            isDirected = true;
            isIndividual = true;
            cmd = cmd.substr(spacePos + 1);
            while (!cmd.empty() && (cmd.front() == ' ' || cmd.front() == '\'' || cmd.front() == '"' || cmd.front() == '\t')) {
                cmd.erase(0, 1);
            }
        }
    }
    // 2. Filtrado dinámico por grupo (@r, @c, @a, @name:)
    else if (cmd.rfind("@", 0) == 0) {
        size_t spacePos = cmd.find(" ");
        if (spacePos != std::string::npos) {
            std::string group = cmd.substr(1, spacePos - 1);
            bool matchesGroup = false;
            
            if (group == "router" || group == "r") {
                matchesGroup = (config.device.role == meshtastic_Config_DeviceConfig_Role_ROUTER ||
                                config.device.role == meshtastic_Config_DeviceConfig_Role_ROUTER_LATE);
            } else if (group == "client" || group == "c") {
                matchesGroup = (config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT ||
                                config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE);
            } else if (group == "all" || group == "a") {
                matchesGroup = true;
            } else if (group.rfind("name:", 0) == 0) {
                std::string prefix = group.substr(5);
                matchesGroup = (strncasecmp(owner.long_name, prefix.c_str(), prefix.length()) == 0) ||
                               (strncasecmp(owner.short_name, prefix.c_str(), prefix.length()) == 0);
            }
            
            if (!matchesGroup) {
                return;
            }
            isDirected = true;
            cmd = cmd.substr(spacePos + 1);
            while (!cmd.empty() && (cmd.front() == ' ' || cmd.front() == '\'' || cmd.front() == '"' || cmd.front() == '\t')) {
                cmd.erase(0, 1);
            }
        }
    }

    navaLowerCommand(cmd);

    // 3. Filtro de canal híbrido y gestión de flota
    if (replyChannel != 0) {
        bool isPrivateAdminChan = (replyChannel == prefs.cliChannelSlot && prefs.cliChannelSlot >= 2);
        
        if (isPrivateAdminChan) {
            // Canal Privado de Flota (Slot 2..7): lote permitido salvo esta lista (topología,
            // seguridad nuclear o riesgo de malla). Auditoria 26/08: set_lora/set_freq/set_preset
            // NO en lote (desalineacion de malla), tampoco txpower/quimicas/energia (por nodo),
            // ni mute/storm/txoff (cortan la propagacion). Nucleares siempre individuales.
            bool individualOnly = (cmd.rfind("fav", 0) == 0 || isRelayCommand(cmd) ||
                                  cmd.rfind("set_pos ", 0) == 0 ||
                                  cmd.rfind("set_name", 0) == 0 ||
                                  cmd == "pos_clear" ||
                                  cmd.rfind("ch_set", 0) == 0 ||
                                  cmd.rfind("ch_del", 0) == 0 ||
                                  // V5.3 (portado 24/09/2026): ch_url devuelve el LLAVERO de canales
                                  // (la clave de cada canal). En el canal privado de flota, si se
                                  // ejecutaba sin !ID, el nodo lo mandaba por DM sin que nadie lo
                                  // pidiera de forma individual. Su lista lo exige desde siempre; la
                                  // nuestra lo habia perdido. set_lora/set_freq se anaden tambien
                                  // (aunque esten retirados) para que las DOS listas coincidan
                                  // exactamente y no vuelva a divergir.
                                  cmd.rfind("ch_url", 0) == 0 ||
                                  cmd.rfind("set_lora", 0) == 0 ||
                                  cmd.rfind("set_freq", 0) == 0 ||
                                  cmd.rfind("set_cli_chan", 0) == 0 ||
                                  cmd == "ch_reset" ||
                                  cmd == "reboot" ||
                                  cmd == "factory_reset" ||
                                  cmd.rfind("full_reset", 0) == 0 || // con ==, "wipe CONFIRM" pasaba en lote
                                  cmd.rfind("wipe", 0) == 0 ||
                                  cmd == "keys_clear" ||
                                  cmd.rfind("set_preset", 0) == 0 ||
                                  cmd.rfind("set_url", 0) == 0 ||
                                  cmd.rfind("set_txpower", 0) == 0 ||
                                  cmd.rfind("set_chem", 0) == 0 ||
                                  cmd.rfind("set_vbat", 0) == 0 ||
                                  cmd.rfind("set_vwake", 0) == 0 ||
                                  cmd.rfind("set_role", 0) == 0 ||
                                  cmd.rfind("storm", 0) == 0 ||
                                  cmd.rfind("mute", 0) == 0 ||
                                  cmd == "txoff" ||
                                  cmd == "txon" ||
                                  cmd.rfind("ble", 0) == 0 ||
                                  cmd.rfind("test_tx", 0) == 0 ||
                                  cmd == "nodeinfo" ||
                                  cmd.rfind("msg", 0) == 0 ||
                                  cmd == "bell" ||
                                  cmd == "admin_ls" ||
                                  cmd == "keys_ls" ||
                                  cmd == "pos" ||
                                  cmd.rfind("sendtel", 0) == 0);
            if (individualOnly && !isIndividual) {
                enqueueResponse(replyDest, replyChannel, "ERR: COMANDO INDIVIDUAL (USA !ID O DM)", true, false, hops);
                return;
            }
        } else {
            // Canal Público Navadmin (Slot 1 o canal abierto no-privado):
            if (!isDirected) {
                // Broadcast no dirigido: comandos ligeros de sondeo
                bool ligeroPermitido = (cmd == "ping" || cmd == "status" || cmd == "bat" ||
                                       cmd == "power" || cmd == "env" || cmd == "channel" ||
                                       cmd == "noise");
                if (!ligeroPermitido) {
                    // Silencio intencionado para evitar tormentas de radio masivas
                    return;
                }
            } else {
                // Broadcast dirigido con !ID o @grupo: permite diagnósticos y lecturas (SOLO LECTURA)
                bool dirigidoPermitido = (cmd == "help" || cmd.rfind("help ", 0) == 0 ||
                                         cmd == "ping" || cmd == "status" || cmd == "bat" ||
                                         cmd == "power" || cmd == "env" || cmd == "channel" ||
                                         cmd == "noise" || cmd == "stats" || cmd.rfind("log", 0) == 0 ||
                                         cmd == "ch_ls" || cmd == "peers" || cmd == "rxlog" ||
                                         cmd == "afc" || cmd == "reset_reason" ||
                                         cmd.rfind("route", 0) == 0 || cmd.rfind("trace", 0) == 0);
                // La ayuda muestra el ESTADO: el PIN y las coordenadas no pueden salir por el canal publico.
                if (cmd.rfind("help set_pin", 0) == 0 || cmd == "help set_pos") dirigidoPermitido = false;
                if (!dirigidoPermitido) {
                    enqueueResponse(replyDest, replyChannel, "ERR: SOLO DM SEGURO", true, false, hops);
                    return;
                }
            }
        }
    }

    // Interrogacion generica: "/nava <cmd> ?" o "/nava <cmd> help"
    if (!(cmd.rfind("msg", 0) == 0)) {
        size_t sp = cmd.find_last_of(' ');
        if (sp != std::string::npos && sp + 1 < cmd.length()) {
            std::string last = cmd.substr(sp + 1);
            if (last == "?" || last == "help") {
                std::string base = cmd.substr(0, sp);
                size_t sp2 = base.find(' ');
                if (sp2 != std::string::npos) base = base.substr(0, sp2);
                enqueueResponse(replyDest, replyChannel, usageAndState(base), true);
                return;
            }
        }
    }

    // --- CONDICIONALES DE COMANDOS ---
    if (cmd == "help" || cmd.rfind("help ", 0) == 0) {
        std::string topic = (cmd.length() > 5) ? cmd.substr(5) : "";
        while (!topic.empty() && (topic.back() == ' ' || topic.back() == '\r' || topic.back() == '\n')) topic.pop_back();
        if (!topic.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState(topic), true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel,
                "CMDS:\n[Q] ping / status / env / channel / peers / bat / power\n[Q] rxlog / afc / reset_reason / noise / stats / log\n[E] ch_ls / ch_set / ch_del / ch_url / set_cli_chan / navadmin_mute / ch_reset\n[E] ch_mqtt / set_ok_to_mqtt / set_pos / set_pos_tx / set_nodeinfo_tx / set_telem_tx / pos_clear\n[E] set_preset / set_url / panic / panic_ok\n[E] mute / set_pin / test_tx / set_chem / set_vbat / set_vwake / storm / txoff / txon / ble\n[E] msg / bell / pos / nodeinfo / sendtel / fav / ign / db_purge / db_clear\n[E] set_name / set_role / set_rebroadcast / set_mqtt / set_tz / set_hops / set_txpower\n[E] set_relay / set_base / nireq / idr / repeaters / good_practices\n[E] sleepmsg / reboot / factory_reset / full_reset / wipe / admin_ls / keys_ls / keys_clear\n\nAYUDA: /nava help <cmd>\nDIR: ![ID] / @[r/c/a] / @name:[pref]", true, false, hops);
        }
    }
    else if (isRelayCommand(cmd)) {
        handleRelayCommand(cmd, replyChannel, replyDest, hops);
    }
    else if (cmd == "ping") {
        auto it = lastPingTime.find(fromNode);
        if (it != lastPingTime.end() && (int32_t)(millis() - it->second) < 10000) {
            return;
        }
        lastPingTime[fromNode] = millis();

        char buf[160];
        uint32_t upSecs = millis() / 1000;
        uint32_t upD = upSecs / 86400;
        uint32_t upH = (upSecs % 86400) / 3600;
        int noiseFloor = 0;
        bool hasNoise = false;
        if (router && router->getInterface()) {
            RadioLibInterface* rLib = static_cast<RadioLibInterface*>(router->getInterface());
            if (rLib) {
                noiseFloor = rLib->getNoiseFloor();
                hasNoise = true;
            }
        }
        if (hasNoise) {
            snprintf(buf, sizeof(buf), "PONG: %s | SNR: %.1f dB | Bat: %d mV | UP: %lud %luh | RUIDO: %d dBm",
                     owner.short_name, rxSnr, powerStatus->getBatteryVoltageMv(),
                     (unsigned long)upD, (unsigned long)upH, noiseFloor);
        } else {
            snprintf(buf, sizeof(buf), "PONG: %s | SNR: %.1f dB | Bat: %d mV | UP: %lud %luh",
                     owner.short_name, rxSnr, powerStatus->getBatteryVoltageMv(),
                     (unsigned long)upD, (unsigned long)upH);
        }
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd == "status") {
        // Restaurado 26/08 (se perdio en el refactor V5 46b76f6e6): responde COMANDO DESCONOCIDO
        char buf[240];
        uint32_t totalNodos = nodeDB->getNumMeshNodes();
        uint32_t manualFavs = 0;
        uint32_t autoFavs = 0;
        for (size_t i = 0; i < totalNodos; i++) {
            const meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
            if (node && nodeInfoLiteIsFavorite(node)) {
                if (isAutoFav(node->num)) autoFavs++;
                else manualFavs++;
            }
        }
        snprintf(buf, sizeof(buf),
            "NAVA %s | fw %s\nNodos RAM: %u/%u | Favs (Manual): %u | Favs (Auto): %u | Auto-Fav: %s\n%s",
            NAVATASTIC_BUILD, optstr(APP_VERSION),
            (unsigned int)totalNodos, (unsigned int)MAX_NUM_NODES,
            (unsigned int)manualFavs, (unsigned int)autoFavs,
            navaAutoFavoriteEnabled ? "ON" : "OFF",
            buildEnergyLine().c_str());
        navaAppendFr(buf, sizeof(buf)); // V5.1: FR:n = restablecimientos de fabrica sufridos
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd == "env") {
        char buf[200];
        uint32_t freeHeap = memGet.getFreeHeap();
        float cpuTemp = 0.0f;
        #ifdef NRF52840_XXAA
        int32_t tempRaw = 0;
        if (sd_temp_get(&tempRaw) == NRF_SUCCESS) cpuTemp = tempRaw / 4.0f;
        #endif
        bool hasExt = false;
        float extTemp = 0.0f, extHum = 0.0f;
#if !MESHTASTIC_EXCLUDE_ENVIRONMENTAL_SENSOR
        // Lectura directa: los paquetes propios no llegan a este modulo, asi que la cache nunca se llenaba.
        meshtastic_Telemetry tel = meshtastic_Telemetry_init_zero;
        if (environmentTelemetryModule && environmentTelemetryModule->getEnvironmentTelemetry(&tel) &&
            tel.variant.environment_metrics.has_temperature) {
            hasExt = true;
            extTemp = tel.variant.environment_metrics.temperature;
            extHum = tel.variant.environment_metrics.relative_humidity;
        }
#endif
        if (hasExt) {
            snprintf(buf, sizeof(buf), "Bat: %d mV | Heap: %lu B | Chip: %.1f C | Ext: %.1f C %.0f%%",
                     powerStatus->getBatteryVoltageMv(), (unsigned long)freeHeap, cpuTemp, extTemp, extHum);
        } else {
            snprintf(buf, sizeof(buf), "Bat: %d mV | Heap: %lu B | Chip: %.1f C | Ext: ERROR/SIN I2C",
                     powerStatus->getBatteryVoltageMv(), (unsigned long)freeHeap, cpuTemp);
        }
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd == "channel") {
        char buf[120];
        snprintf(buf, sizeof(buf), "Uso canal: %.1f%% | Uso TX: %.1f%%",
                 airTime->channelUtilizationPercent(), airTime->utilizationTXPercent());
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd == "peers") {
        std::string peersList = "VECINOS (0 saltos):\n";
        uint32_t totalNodos = nodeDB->getNumMeshNodes();
        bool found = false;
        for (size_t i = 0; i < totalNodos; i++) {
            const meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
            if (node && node->has_hops_away && node->hops_away == 0 && node->num != nodeDB->getNodeNum()) {
                found = true;
                char pBuf[80];
                // last_heard es hora real, no millis(): restarlos daba una antiguedad sin sentido
                snprintf(pBuf, sizeof(pBuf), "!%08x | R:%s | S:%.1f | Hace:%lus\n", (unsigned int)node->num,
                         getRoleName(node->role).c_str(), node->snr, (unsigned long)sinceLastSeen(node));
                peersList += pBuf;
            }
        }
        if (!found) peersList += "NINGUNO DETECTADO";
        enqueueResponse(replyDest, replyChannel, peersList, true, false, hops);
    }
    else if (cmd == "rxlog") {
        std::string logOut = "ULTIMOS PAQUETES (RXLOG):\n";
        for (int i = 0; i < rxLogCount; i++) {
            int idx = (rxLogIndex - 1 - i + 5) % 5;
            char lBuf[80];
            uint32_t ago = (millis() / 1000) - rxLog[idx].timestamp;
            snprintf(lBuf, sizeof(lBuf), "[%d] !%08x | Port:%d | SNR:%.1f | RSSI:%d | Hace:%lus\n",
                     i+1, (unsigned int)rxLog[idx].from, rxLog[idx].portnum, (float)rxLog[idx].snr, rxLog[idx].rssi, (unsigned long)ago);
            logOut += lBuf;
        }
        if (rxLogCount == 0) logOut += "VACIO";
        enqueueResponse(replyDest, replyChannel, logOut, true, false, hops);
    }
    else if (cmd == "afc") {
        char buf[80];
        snprintf(buf, sizeof(buf), "AFC FREQ ERROR: %.1f Hz", lastRxFrequencyError);
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd == "reset_reason") {
        char buf[200];
        snprintf(buf, sizeof(buf), "RESETREAS: 0x%08X (%s)",
                 (unsigned int)rawResetReason, navaricoResetReasonName(rawResetReason));
        navaAppendFr(buf, sizeof(buf)); // V5.1: FR:n = restablecimientos de fabrica sufridos
#if defined(ARCH_NRF52) && !defined(NAVA_EXPERIMENTAL) // P0.31 fijo: en otras placas es la radio o el divisor
        // TEMPORAL-DIAG (27/09): leer el comparador DE VERDAD, con el nodo DESPIERTO. QUITAR cuando
        // el dormir/despertar quede verificado (buscar "TEMPORAL-DIAG" en todo el arbol: esto, el
        // #include <hal/nrf_lpcomp.h> y el extern de getActiveLpcompThreshold de arriba, y nada mas).
        // Se arma igual que al irse a dormir, se leen los registros que han quedado escritos y lo que
        // DICE el comparador, y se apaga. res=1 -> entrada POR ENCIMA de la referencia; res=0 -> por
        // debajo. Sirve para MEDIR el umbral real moviendo la fuente, en vez de deducirlo del codigo.
        // NO se toca el periferico POWER: escribir GPREGRET2 a mano fue lo que rompio el apagado en
        // el intento anterior. Aqui solo se usa el LPCOMP.
        {
            volatile uint32_t *lp = (volatile uint32_t *)0x40013000UL;  // NRF_LPCOMP
            volatile uint32_t *cnf = (volatile uint32_t *)0x5000077CUL; // P0.PIN_CNF[31] = BATTERY_PIN
#ifndef BATTERY_LPCOMP_INPUT
#define BATTERY_LPCOMP_INPUT 7 // P0.31 / AIN7 si el variant no lo define
#endif
            uint32_t cnfAntes = *cnf;
            // El pin de la bateria tiene que estar como ANALOGICO: entrada digital desconectada y sin
            // pull. Con el buffer digital conectado o un pull activo (13k), un divisor de 1M+1M queda
            // dominado por el pull y el comparador NO ve la bateria: daria res=0 a cualquier tension.
            // 0x2 es el valor de reset del chip para un pin analogico.
            *cnf = 0x00000002UL;
            lp[0x500 / 4] = 0;                                   // ENABLE = Disabled
            lp[0x508 / 4] = (uint32_t)getActiveLpcompThreshold(); // REFSEL
            lp[0x520 / 4] = 0;                                   // ANADETECT = Cross
            lp[0x538 / 4] = 1;                                   // HYST = Enabled
            lp[0x504 / 4] = (uint32_t)BATTERY_LPCOMP_INPUT;       // PSEL
            lp[0x100 / 4] = 0;                                   // EVENTS_READY = 0
            lp[0x500 / 4] = 1;                                   // ENABLE = Enabled
            lp[0x000 / 4] = 1;                                   // TASKS_START
            for (volatile int w = 0; w < 4000; w++) {
                ; // dejar asentar el comparador
            }
            lp[0x008 / 4] = 1; // TASKS_SAMPLE: sin esto RESULT no se actualiza y "res" no vale
            for (volatile int w = 0; w < 400; w++) {
                ;
            }
            size_t n = strlen(buf);
            // res  = lo que DICE el comparador (1 = entrada POR ENCIMA de la referencia)
            // psel = pin que ha quedado seleccionado (7 = P0.31/AIN7, el de la bateria)
            // cnf  = configuracion del pin ANTES de arreglarla (0x2 = ya era analogico)
            snprintf(buf + n, sizeof(buf) - n, " | LP res=%u psel=%u cnf=%X",
                     (unsigned int)lp[0x400 / 4], (unsigned int)lp[0x504 / 4], (unsigned int)cnfAntes);
            lp[0x500 / 4] = 0; // apagar: no dejar el comparador consumiendo
            *cnf = cnfAntes;   // devolver el pin como estaba
        }
#endif
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd.rfind("route", 0) == 0) {
        std::string targetStr = (cmd.length() > 5) ? cmd.substr(5) : "";
        while (!targetStr.empty() && (targetStr.front() == ' ' || targetStr.front() == '!')) targetStr.erase(0, 1);
        if (targetStr.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("route"), true, false, hops);
            return;
        }
        uint32_t targetId = 0;
        if (!navaNodeIdArg(targetStr, targetId)) {
            enqueueResponse(replyDest, replyChannel, "ERR: ID NO VALIDO (Ej: !a1b2c3d4)", true, false, hops);
            return;
        }
        const meshtastic_NodeInfoLite *targetNode = nodeDB->getMeshNode(targetId);
        if (targetNode) {
            char buf[100];
            if (targetNode->last_heard == 0)
                snprintf(buf, sizeof(buf), "RUTA A !%08x: AUN NO OIDO. Prueba trace", (unsigned int)targetId);
            else if (!targetNode->has_hops_away)
                snprintf(buf, sizeof(buf), "RUTA A !%08x: Saltos:? | SNR:%.1f | Hace:%lus", (unsigned int)targetId,
                         targetNode->snr, (unsigned long)sinceLastSeen(targetNode));
            else
                snprintf(buf, sizeof(buf), "RUTA A !%08x: Saltos:%d | SNR:%.1f | Hace:%lus", (unsigned int)targetId,
                         targetNode->hops_away, targetNode->snr, (unsigned long)sinceLastSeen(targetNode));
            enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, "NODO NO ENCONTRADO EN TABLA", true, false, hops);
        }
    }
    else if (cmd.rfind("trace", 0) == 0) {
        std::string targetStr = (cmd.length() > 5) ? cmd.substr(5) : "";
        while (!targetStr.empty() && (targetStr.front() == ' ' || targetStr.front() == '!')) targetStr.erase(0, 1);
        if (targetStr.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("trace"), true, false, hops);
            return;
        }
        uint32_t targetId = 0;
        if (!navaNodeIdArg(targetStr, targetId)) {
            enqueueResponse(replyDest, replyChannel, "ERR: ID NO VALIDO (Ej: !a1b2c3d4)", true, false, hops);
            return;
        }
        // V5: desacople asincrono - ACK inmediato y sonda RF a los 8s (evita colisiones en mallas lentas)
        traceTarget = targetId;
        tracePending = true;
        traceExecutionTime = millis() + 8000;
        // NAVARICO V5.1: recordar quien pidio la sonda para reenviarle el resultado por su canal
        traceAwaiting = true;
        traceRequester = replyDest;
        traceRequesterChannel = replyChannel;
        traceRequesterHops = hops;
        traceReplyDeadlineMs = 0; // Cambio 1: el plazo se arma cuando la sonda sale de verdad
        enqueueResponse(replyDest, replyChannel, "OK: TRACEROUTE ENCOLADO. SONDA RF EN 8s...", true, false, hops);
    }
    else if (cmd == "noise") {
        char buf[80];
        int noiseFloor = 0;
        if (router && router->getInterface()) {
            RadioLibInterface* rLib = static_cast<RadioLibInterface*>(router->getInterface());
            if (rLib) noiseFloor = rLib->getNoiseFloor();
        }
        snprintf(buf, sizeof(buf), "PISO DE RUIDO: %d dBm", noiseFloor);
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd == "ch_ls") {
        std::string out = "CANALES (0-7):\n";
        for (uint8_t i = 0; i < MAX_NUM_CHANNELS; i++) {
            const meshtastic_Channel &ch = channels.getByIndex(i);
            char buf[64];
            const char *roleStr = (ch.role == meshtastic_Channel_Role_PRIMARY) ? "PRI" :
                                  (ch.role == meshtastic_Channel_Role_SECONDARY) ? "SEC" : "DIS";
            const char *activeMark = (i == prefs.cliChannelSlot) ? "*" : " ";
            
            std::string pskStr = "-";
            if (ch.has_settings && ch.role != meshtastic_Channel_Role_DISABLED) {
                if (ch.settings.psk.size == 0) {
                    pskStr = (ch.role == meshtastic_Channel_Role_SECONDARY) ? "DEF_PRI" : "NO_KEY";
                } else if (ch.settings.psk.size == 1) {
                    pskStr = "#" + std::to_string((int)ch.settings.psk.bytes[0]);
                } else if (ch.settings.psk.size == 16) {
                    pskStr = "AES128";
                } else if (ch.settings.psk.size == 32) {
                    pskStr = "AES256";
                } else {
                    pskStr = std::to_string(ch.settings.psk.size) + "B";
                }
            }
            const char *name = (ch.has_settings && ch.role != meshtastic_Channel_Role_DISABLED) ? channels.getName(i) : "-";
            char mqttStr[8] = "-";
            if (ch.has_settings && ch.role != meshtastic_Channel_Role_DISABLED) {
                if (ch.settings.uplink_enabled && ch.settings.downlink_enabled) strcpy(mqttStr, "U/D");
                else if (ch.settings.uplink_enabled) strcpy(mqttStr, "U");
                else if (ch.settings.downlink_enabled) strcpy(mqttStr, "D");
            }
            snprintf(buf, sizeof(buf), "[%d]%s%s %s (%s) %s\n", i, activeMark, roleStr, name, pskStr.c_str(), mqttStr);
            out += buf;
        }
        char tail[80];
        uint8_t cliTail = prefs.cliChannelSlot;
        if (cliTail < 1 || cliTail > 7) cliTail = 1;
        snprintf(tail, sizeof(tail), "CLI: Slot %d | Navadmin: %s", prefs.cliChannelSlot,
                 prefs.navadminMuted ? (cliTail == 1 ? "MUTED SIN EFECTO (ARMADO)" : "MUTED") : "ACTIVO");
        out += tail;
        enqueueResponse(replyDest, replyChannel, out, true, false, hops);
    }
    else if (cmd.rfind("ch_set", 0) == 0) {
        std::string arg = (cmd.length() > 6) ? cmd.substr(6) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("ch_set"), true, false, hops);
            return;
        }
        size_t sp1 = arg.find(' ');
        if (sp1 == std::string::npos) {
            enqueueResponse(replyDest, replyChannel, "ERR: USO: ch_set <slot 0|2-7> <nombre> <psk_base64>", true, false, hops);
            return;
        }
        int slot = (int)navaNumArg(arg.substr(0, sp1));
        if (slot != 0 && (slot < 2 || slot > 7)) {
            enqueueResponse(replyDest, replyChannel, "ERR: SLOT INVALIDO (0=Primario, 2-7=Secundarios; 1 Navadmin protegido)", true, false, hops);
            return;
        }
        std::string rest = arg.substr(sp1 + 1);
        while (!rest.empty() && rest.front() == ' ') rest.erase(0, 1);
        size_t sp2 = rest.find(' ');
        if (sp2 == std::string::npos) {
            enqueueResponse(replyDest, replyChannel, "ERR: FALTA CLAVE PSK. USO: ch_set <slot> <nombre> <psk_base64>", true, false, hops);
            return;
        }
        std::string chName = rest.substr(0, sp2);
        if (chName.length() > 11) {
            enqueueResponse(replyDest, replyChannel, "ERR: NOMBRE MAX 11 CARACTERES", true, false, hops);
            return;
        }
        std::string pskB64 = rest.substr(sp2 + 1);
        while (!pskB64.empty() && pskB64.front() == ' ') pskB64.erase(0, 1);
        while (!pskB64.empty() && (pskB64.back() == ' ' || pskB64.back() == '\r' || pskB64.back() == '\n')) pskB64.pop_back();

        uint8_t pskBytes[32];
        size_t pskLen = 0;
        if (!base64Decode(pskB64, pskBytes, pskLen, sizeof(pskBytes)) || (pskLen != 1 && pskLen != 16 && pskLen != 32)) {
            enqueueResponse(replyDest, replyChannel, "ERR: CLAVE BASE64 INVALIDA (debe ser 1, 16 o 32 bytes)", true, false, hops);
            return;
        }

        if (slot == 0) {
            meshtastic_Channel ch0 = channels.getByIndex(0);
            ch0.role = meshtastic_Channel_Role_PRIMARY;
            ch0.has_settings = true;
            strncpy(ch0.settings.name, chName.c_str(), sizeof(ch0.settings.name) - 1);
            ch0.settings.name[sizeof(ch0.settings.name) - 1] = '\0';
            ch0.settings.psk.size = pskLen;
            memcpy(ch0.settings.psk.bytes, pskBytes, pskLen);
            channels.setChannel(ch0);
            channels.onConfigChanged();
            nodeDB->saveToDisk(SEGMENT_CHANNELS);

            strncpy(prefs.ch0_name, chName.c_str(), sizeof(prefs.ch0_name) - 1);
            prefs.ch0_name[sizeof(prefs.ch0_name) - 1] = '\0';
            memcpy(prefs.ch0_psk, pskBytes, pskLen);
            prefs.ch0_psk_len = pskLen;
            prefs.ch0_configured = 1;
            saveResiliencePrefs();

            logEvent("CH_SET slot 0 %s", chName.c_str());
            const char *tStr = (pskLen == 1) ? "#1" : (pskLen == 16) ? "AES128" : "AES256";
            char respBuf[100];
            snprintf(respBuf, sizeof(respBuf), "OK: CANAL 0 \"%s\" ACTUALIZADO (%s)", chName.c_str(), tStr);
            enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
            return;
        }

        meshtastic_Channel ch = meshtastic_Channel_init_zero;
        ch.index = slot;
        ch.role = meshtastic_Channel_Role_SECONDARY;
        ch.has_settings = true;
        strncpy(ch.settings.name, chName.c_str(), sizeof(ch.settings.name) - 1);
        ch.settings.psk.size = pskLen;
        memcpy(ch.settings.psk.bytes, pskBytes, pskLen);
        ch.settings.uplink_enabled = false; // un canal privado no se abre a MQTT sin pedirlo (ch_mqtt)
        ch.settings.downlink_enabled = false;
        ch.settings.has_module_settings = true;
        channels.setChannel(ch);
        channels.onConfigChanged();
        nodeDB->saveToDisk(SEGMENT_CHANNELS);

        ResilientChannel &rc = prefs.customChannels[slot - 2];
        strncpy(rc.name, chName.c_str(), 11);
        rc.name[11] = '\0';
        rc.psk_len = pskLen;
        memcpy(rc.psk, pskBytes, pskLen);
        rc.uplink_enabled = 0;
        rc.downlink_enabled = 0;
        rc.is_active = 1;
        saveResiliencePrefs();

        logEvent("CH_SET slot %d %s", slot, chName.c_str());
        const char *tStr = (pskLen == 1) ? "#1" : (pskLen == 16) ? "AES128" : "AES256";
        char respBuf[100];
        snprintf(respBuf, sizeof(respBuf), "OK: CANAL %d \"%s\" CREADO (%s, MQTT CERRADO)", slot, chName.c_str(), tStr);
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
    }
    else if (cmd.rfind("ch_del", 0) == 0) {
        std::string arg = (cmd.length() > 6) ? cmd.substr(6) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("ch_del"), true, false, hops);
            return;
        }
        int slot = (int)navaNumArg(arg);
        if (slot < 2 || slot > 7) {
            enqueueResponse(replyDest, replyChannel, "ERR: SLOT INVALIDO (SOLO 2-7)", true, false, hops);
            return;
        }
        // V5.3: si el hueco que se borra es el de la consola, la consola vuelve al canal 1 y el silencio
        // del canal publico pasa a estar armado sin efecto. Antes se hacia en silencio: el operador se
        // quedaba sin saber por que el nodo volvia a contestar en el canal 1.
        bool eraConsola = (prefs.cliChannelSlot == slot);
        if (eraConsola) {
            prefs.cliChannelSlot = 1;
        }
        meshtastic_Channel ch = meshtastic_Channel_init_zero;
        ch.index = slot;
        ch.role = meshtastic_Channel_Role_DISABLED;
        channels.setChannel(ch);
        channels.onConfigChanged();
        nodeDB->saveToDisk(SEGMENT_CHANNELS);

        memset(&prefs.customChannels[slot - 2], 0, sizeof(ResilientChannel));
        saveResiliencePrefs();

        logEvent("CH_DEL slot %d", slot);
        char respBuf[60];
        snprintf(respBuf, sizeof(respBuf), "OK: CANAL %d DESHABILITADO", slot);
        std::string resp = respBuf;
        if (eraConsola) {
            resp += prefs.navadminMuted ? ". AVISO: LA CONSOLA VUELVE AL CANAL 1 Y EL SILENCIO DEJA DE TENER EFECTO"
                                        : ". AVISO: LA CONSOLA VUELVE AL CANAL 1";
        }
        enqueueResponse(replyDest, replyChannel, resp, true, false, hops);
    }
    else if (cmd.rfind("ch_url", 0) == 0) {
        std::string arg = (cmd.length() > 6) ? cmd.substr(6) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        // Pedido desde el canal de flota, el privado solo es privado si conocemos la clave de quien lo pide.
        const meshtastic_NodeInfoLite *asker = nodeDB->getMeshNode(fromNode);
        if (!asker || asker->public_key.size != 32) {
            enqueueResponse(replyDest, replyChannel, "ERR: NO TENGO TU CLAVE PUBLICA. PIDELO POR PRIVADO", true, false, hops);
            return;
        }
        // V5.3 (bloque 5): "all" genera el ESPEJO COMPLETO del nodo (todos los huecos + la radio), que
        // es exactamente lo que se aplica con set_url. Sin argumento se mantiene el enlace de un canal.
        if (strcasecmp(arg.c_str(), "all") == 0 || strcasecmp(arg.c_str(), "todo") == 0) {
            // SEGURIDAD: el espejo lleva la CLAVE DE TODOS LOS CANALES, asi que se contesta SIEMPRE por
            // privado y NUNCA en difusion. Antes, pedirlo en el canal de flota publicaba el llavero
            // entero a cualquiera que estuviera en ese canal.
            std::string espejo = generateFullChannelUrl();
            // La vuelta (set_url) viaja en UN mensaje de radio y NO hay reensamblado de entrada, asi que
            // si el espejo no cabe hay que decirlo aqui. El tope es el del texto de un mensaje menos lo
            // que ocupa la propia orden ("/nava set_url ") y, si va dirigida, el prefijo "!IDXXXXXXXX ".
            // Se usa el tope PEOR de los dos casos, para no prometer de mas.
            const size_t prefijoOrden = sizeof("/nava set_url ") - 1;
            const size_t prefijoDirigido = 10; // "!12345678 "
            size_t topeTexto =
                sizeof(((meshtastic_MeshPacket *)nullptr)->decoded.payload.bytes) - prefijoOrden - prefijoDirigido;
            if (espejo.length() > topeTexto) {
                char aviso[170];
                snprintf(aviso, sizeof(aviso),
                         " [AVISO: %u CARACTERES. SI VA DIRIGIDO CON !ID EL TOPE ES %u: APLICALO POR USB O CON MENOS CANALES]",
                         (unsigned)espejo.length(), (unsigned)topeTexto);
                espejo += aviso;
            }
            enqueueResponse(fromNode, 0, espejo, true, false, hops);
            return;
        }
        int slot = 0;
        if (!arg.empty()) {
            slot = (int)navaNumArg(arg);
            if (slot < 0 || slot > 7) {
                enqueueResponse(replyDest, replyChannel, "ERR: SLOT INVALIDO (0-7)", true, false, hops);
                return;
            }
        }
        std::string url = generateChannelUrl(slot);
        // SEGURIDAD: el enlace lleva la clave del canal: se contesta por privado, nunca en difusion.
        enqueueResponse(fromNode, 0, url, true, false, hops);
    }
    else if (cmd.rfind("set_url", 0) == 0) {
        // V5.3 (bloque 5): ENLACE DE CANALES. Aplica de una vez el juego completo de canales (y la parte
        // de radio que define la red) que venga en una URL de meshtastic.org. Es SIEMPRE un reemplazo: el
        // nodo queda como dice el enlace y lo que no venga en el se quita (se avisa de lo que se quita).
        // No hay modo "anadir" ni vuelta atras: si hay que volver, se reenvia el enlace anterior. El
        // canal de rescate (slot 1) esta PROTEGIDO: el enlace no lo cambia.
        std::string arg = (cmd.length() > 7) ? cmd.substr(7) : "";
        while (!arg.empty() && (arg.front() == ' ' || arg.front() == '\t')) arg.erase(0, 1);
        while (!arg.empty() && (arg.back() == ' ' || arg.back() == '\t' || arg.back() == '\r' || arg.back() == '\n')) {
            arg.pop_back();
        }
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_url"), true, false, hops);
            return;
        }
        // Vale el enlace entero o solo lo que va despues de la '#'. Si traia el antiguo "add=true", se
        // avisa: ese modo ya no existe, el enlace SIEMPRE reemplaza.
        size_t posHash = arg.find('#');
        bool traiaAdd = false;
        if (posHash != std::string::npos) {
            std::string cola = arg.substr(0, posHash);
            for (auto &c : cola) c = (char)tolower((unsigned char)c);
            traiaAdd = (cola.find("add=true") != std::string::npos || cola.find("add=1") != std::string::npos);
            arg = arg.substr(posHash + 1);
        }
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            // V5.3.1 (348f40cc6): los tres rechazos de ENLACE ROTO dejan rastro solo en el log de
            // eventos (/nava log), no en el de serie: son fallos de transcripcion del operador.
            logEvent("SET_URL RECH: enlace sin contenido");
            enqueueResponse(replyDest, replyChannel, "ERR: FALTA EL CONTENIDO DEL ENLACE (LO QUE VA TRAS LA #)", true, false, hops);
            return;
        }
        // El juego de canales (~600 B) y el bufer se dejan en ESTATICO y se limpia a mano: no conviene
        // gastarlos en la pila del hilo del enrutador. No hay reentrada: el comando corre entero.
        static uint8_t urlBuf[MESHTASTIC_MESHTASTIC_APPONLY_PB_H_MAX_SIZE];
        size_t urlLen = 0;
        if (!base64Decode(arg, urlBuf, urlLen, sizeof(urlBuf)) || urlLen == 0) {
            logEvent("SET_URL RECH: enlace ilegible base64");
            enqueueResponse(replyDest, replyChannel, "ERR: ENLACE ILEGIBLE (BASE64)", true, false, hops);
            return;
        }
        static meshtastic_ChannelSet cs;
        memset(&cs, 0, sizeof(cs));
        if (!pb_decode_from_bytes(urlBuf, urlLen, &meshtastic_ChannelSet_msg, &cs) || cs.settings_count == 0) {
            logEvent("SET_URL RECH: enlace ilegible contenido");
            enqueueResponse(replyDest, replyChannel, "ERR: ENLACE ILEGIBLE (CONTENIDO)", true, false, hops);
            return;
        }

        // Un hueco esta "puesto" si trae nombre o clave; el resto son huecos vacios.
        auto traeCanal = [](uint8_t i) {
            if (i >= cs.settings_count) return false;
            return (cs.settings[i].name[0] != '\0' || cs.settings[i].psk.size > 0);
        };

        // 1) Nombres reservados (los usa el firmware para funciones especiales). En los canales
        // SECUNDARIOS no se veta NADA mas: se aplican tal cual vengan, como hace el firmware oficial
        // (con clave propia, con la publica, sin clave -heredan la del principal- o sin cifrar).
        for (uint8_t i = 0; i < (uint8_t)MAX_NUM_CHANNELS && i < cs.settings_count; i++) {
            if (!traeCanal(i) || i == 1) continue;
            const char *n = cs.settings[i].name;
            if (strcasecmp(n, Channels::adminChannel) == 0 || strcasecmp(n, Channels::gpioChannel) == 0 ||
                strcasecmp(n, Channels::serialChannel) == 0 || strcasecmp(n, Channels::mqttChannel) == 0) {
                // V5.3.1 (73cc76a48): cada rechazo deja rastro en los DOS logs. El nombre del canal que
                // falla va en el mensaje: con varios canales en el enlace hay que saber cual es.
                LOG_WARN("set_url RECHAZADA: nombre reservado (%s)", n);
                logEvent("SET_URL RECH: nombre reservado %s", n);
                enqueueResponse(replyDest, replyChannel, "ERR: URL NO ACEPTADA (VALORES NO ADMITIDOS O FALTAN CANALES)", true,
                                false, hops);
                return;
            }
            // V5.3.1 (33edb5ce7): los secundarios se aplican TAL CUAL. El detalle de lo que queda flojo
            // NO va en la respuesta (el operador ya sabe lo que envia) ni en el log de eventos que se lee
            // por radio: solo al log de serie, que es donde se puede mirar de verdad. Ramas excluyentes,
            // en este orden: sin clave propia, sin cifrar (alias 0) y publico de fabrica.
            if (i >= 2 && cs.settings[i].psk.size == 0)
                LOG_WARN("set_url: el canal %d no trae clave propia; hereda la del principal", (int)i);
            else if (i >= 2 && navaClaveSinCifrar(cs.settings[i]))
                LOG_WARN("set_url: el canal %d va sin cifrar", (int)i);
            else if (i >= 2 && navaCanalEsPublico(cs.settings[i]))
                LOG_WARN("set_url: el canal %d es el canal publico de Meshtastic", (int)i);
        }

        // 2) Sin canal principal no hay nodo que valga, y un principal SIN CLAVE dejaria el canal 0
        // abierto (ademas, los secundarios que no traigan clave propia heredan esa clave vacia). Es la
        // unica red de seguridad por clave que queda: la exencion del principal publico NO la cubre.
        if (!traeCanal(0)) {
            LOG_WARN("set_url RECHAZADA: el enlace no trae canal principal");
            logEvent("SET_URL RECH: sin canal principal");
            enqueueResponse(replyDest, replyChannel, "ERR: URL NO ACEPTADA (VALORES NO ADMITIDOS O FALTAN CANALES)", true, false,
                            hops);
            return;
        }
        if (navaClaveApagada(cs.settings[0])) {
            LOG_WARN("set_url RECHAZADA: el canal principal viene sin clave");
            logEvent("SET_URL RECH: principal sin clave");
            enqueueResponse(replyDest, replyChannel, "ERR: URL NO ACEPTADA (VALORES NO ADMITIDOS O FALTAN CANALES)", true, false,
                            hops);
            return;
        }
        // El principal es la raiz de la red. La clave publica NO se bloquea (los perfiles de la flota la
        // llevan de fabrica en el canal 0, y bloquearla dejaria el espejo de un nodo recien flasheado sin
        // poder aplicarse): se AVISA en la respuesta, que es lo decidido. Lo que si bloquea es la clave
        // apagada y el canal sin clave, porque eso deja la red abierta de verdad.
        bool principalPublico = navaClaveEsPublica(cs.settings[0]);

        // 3) La consola no puede quedarse sin canal (el rescate esta protegido y no se pierde).
        uint8_t cliSlotAplicar = prefs.cliChannelSlot;
        if (cliSlotAplicar < 1 || cliSlotAplicar > 7) cliSlotAplicar = 1;
        if (cliSlotAplicar >= 2 && !traeCanal(cliSlotAplicar)) {
            LOG_WARN("set_url RECHAZADA: el enlace dejaria al nodo sin canal de consola");
            logEvent("SET_URL RECH: sin canal de consola");
            enqueueResponse(replyDest, replyChannel, "ERR: URL NO ACEPTADA (VALORES NO ADMITIDOS O FALTAN CANALES)", true, false,
                            hops);
            return;
        }
        // La consola tampoco se bloquea por llevar la clave publica (el canal de consola clasico, el slot
        // 1, es publico por diseno), pero tambien se avisa. Sin clave propia no pasa nada: hereda la del
        // principal, que ya ha pasado el filtro de arriba.
        bool consolaPublica =
            (cliSlotAplicar >= 2 && traeCanal(cliSlotAplicar) && navaClaveEsPublica(cs.settings[cliSlotAplicar]));

        // 4) Aplicar hueco a hueco. El slot 1 (rescate) NO se toca.
        int puestos = 0;
        int quitados = 0;
        std::string nombresQuitados;
        bool consolaCambia = false;
        char consolaNombre[16] = "";
        bool rescateDistinto = false;
        for (uint8_t i = 0; i < (uint8_t)MAX_NUM_CHANNELS; i++) {
            const meshtastic_Channel &antes = channels.getByIndex(i);
            bool habia = (antes.has_settings && antes.role != meshtastic_Channel_Role_DISABLED);
            // El nombre se copia ANTES de tocar la tabla: "antes" es una REFERENCIA al propio array de
            // canales y channels.setChannel() lo deja a cero, asi que leerlo despues daba lista vacia.
            char nombreAntes[16];
            snprintf(nombreAntes, sizeof(nombreAntes), "%s", antes.settings.name);
            if (i == 1) {
                // V5.3.1: el slot 1 NO suma en el recuento. No se aplica nunca, asi que contarlo daba un
                // numero que no se correspondia con lo que se escribe. Solo se mira si DIFIERE, para el aviso.
                if (traeCanal(1) && (strcmp(cs.settings[1].name, antes.settings.name) != 0 ||
                                     cs.settings[1].psk.size != antes.settings.psk.size ||
                                     (cs.settings[1].psk.size > 0 &&
                                      memcmp(cs.settings[1].psk.bytes, antes.settings.psk.bytes, cs.settings[1].psk.size) != 0))) {
                    rescateDistinto = true;
                }
                continue;
            }
            bool trae = traeCanal(i);
            bool cambiaContenido = false;
            if (habia && trae) {
                cambiaContenido = (strcmp(antes.settings.name, cs.settings[i].name) != 0) ||
                                  (antes.settings.psk.size != cs.settings[i].psk.size) ||
                                  (antes.settings.psk.size > 0 &&
                                   memcmp(antes.settings.psk.bytes, cs.settings[i].psk.bytes, antes.settings.psk.size) != 0);
            }
            if (trae) {
                meshtastic_Channel ch = meshtastic_Channel_init_zero;
                ch.index = i;
                ch.role = (i == 0) ? meshtastic_Channel_Role_PRIMARY : meshtastic_Channel_Role_SECONDARY;
                ch.has_settings = true;
                ch.settings = cs.settings[i];
                channels.setChannel(ch);
                puestos++;
                if (i == cliSlotAplicar) {
                    snprintf(consolaNombre, sizeof(consolaNombre), "%s", cs.settings[i].name);
                    if (!habia || cambiaContenido) consolaCambia = true;
                }
            } else if (habia) {
                meshtastic_Channel ch = meshtastic_Channel_init_zero;
                ch.index = i;
                ch.role = meshtastic_Channel_Role_DISABLED;
                channels.setChannel(ch);
                quitados++;
                if (!nombresQuitados.empty()) nombresQuitados += ", ";
                nombresQuitados += nombreAntes;
                if (i == cliSlotAplicar) consolaCambia = true;
            }
        }
        channels.onConfigChanged();
        nodeDB->saveToDisk(SEGMENT_CHANNELS);

        // 5) Sincronizar el respaldo: si no, tras un borrado resucitarian los canales VIEJOS y el nodo se
        // quedaria fuera de la red nueva.
        syncChannel0FromConfig();
        for (uint8_t i = 2; i < (uint8_t)MAX_NUM_CHANNELS; i++) syncCustomChannelFromConfig(i);

        // 6) La parte de radio: solo los campos que definen la RED, y VALIDADA. Los demas ajustes de radio
        // del nodo (limite de saltos, OK to MQTT, ignorar MQTT, TX encendido/apagado...) NO se tocan. Si
        // el enlace no trae radio utilizable, la radio se queda como esta y se dice.
        bool radioCambia = false;
        std::string radioTxt = "RADIO: SIN DATOS EN EL ENLACE (SE MANTIENE LA ACTUAL)";
        if (cs.has_lora_config && cs.lora_config.region != meshtastic_Config_LoRaConfig_RegionCode_UNSET) {
            const meshtastic_Config_LoRaConfig &nl = cs.lora_config;
            // Modulacion con los MISMOS rangos que validaba set_lora (retirado) y frecuencia con el
            // rango que validaba set_freq (retirado). La potencia del enlace NO se usa (ver abajo).
            bool modulacionOk =
                nl.use_preset ? ((uint8_t)nl.modem_preset <= (uint8_t)_meshtastic_Config_LoRaConfig_ModemPreset_MAX)
                              : (nl.spread_factor >= 5 && nl.spread_factor <= 12 && nl.coding_rate >= 4 &&
                                 nl.coding_rate <= 8 && nl.bandwidth >= 31 && nl.bandwidth <= 500);
            bool freqOk = (nl.override_frequency == 0.0f ||
                           (nl.override_frequency >= 400.0f && nl.override_frequency <= 950.0f));
            // El "slot" de la radio (numero de canal dentro de la banda de la region) puede llegar a ~200
            // segun la region: no es el indice del canal de la tabla.
            bool slotOk = (nl.channel_num <= 200);
            // V5.3.1 (heredado 26/09/2026, commit 929264e51): la POTENCIA no se toca NUNCA. No es un
            // ajuste de red sino de ESTE nodo: su radio, su antena y su limite legal no tienen por que
            // ser los del nodo que manda el enlace (puede ser una placa distinta). Se mantiene la que ya
            // tiene y la respuesta lo dice. Para cambiarla esta /nava set_txpower, que es una orden
            // explicita para ESTE nodo.
            if (!modulacionOk || !freqOk || !slotOk) {
                radioTxt = "RADIO: DATOS INVALIDOS EN EL ENLACE (SE MANTIENE LA ACTUAL)";
            } else {
                radioCambia = (config.lora.region != nl.region || config.lora.use_preset != nl.use_preset ||
                               config.lora.modem_preset != nl.modem_preset || config.lora.bandwidth != nl.bandwidth ||
                               config.lora.spread_factor != nl.spread_factor || config.lora.coding_rate != nl.coding_rate ||
                               config.lora.channel_num != nl.channel_num ||
                               config.lora.override_frequency != nl.override_frequency);
                if (radioCambia) {
                    config.lora.region = nl.region;
                    config.lora.use_preset = nl.use_preset;
                    config.lora.modem_preset = nl.modem_preset;
                    config.lora.bandwidth = nl.bandwidth;
                    config.lora.spread_factor = nl.spread_factor;
                    config.lora.coding_rate = nl.coding_rate;
                    config.lora.channel_num = nl.channel_num;
                    config.lora.override_frequency = nl.override_frequency;
                    // V5.3.1: la potencia del enlace NO se copia (ver el comentario de arriba).
                    nodeDB->saveToDisk(SEGMENT_CONFIG);
                    prefs.lora_configured = 1;
                    prefs.lora_use_preset = config.lora.use_preset ? 1 : 0;
                    prefs.lora_modem_preset = (uint8_t)config.lora.modem_preset;
                    prefs.lora_bandwidth = config.lora.bandwidth;
                    prefs.lora_spread_factor = config.lora.spread_factor;
                    prefs.lora_coding_rate = config.lora.coding_rate;
                    prefs.lora_channel_num = config.lora.channel_num;
                    prefs.lora_override_frequency = config.lora.override_frequency;
                    prefs.lora_tx_power = config.lora.tx_power;
                    saveResiliencePrefs();
                }
                char rBuf[120];
                char pwrTxt[24];
                // V5.3.1: si el nodo no tiene la potencia fijada se dice SIN FIJAR, nunca un 0 que parece
                // un cero de verdad. La potencia que se muestra es SIEMPRE la del nodo.
                if (config.lora.tx_power == 0)
                    snprintf(pwrTxt, sizeof(pwrTxt), "SIN FIJAR");
                else
                    snprintf(pwrTxt, sizeof(pwrTxt), "%ddBm", (int)config.lora.tx_power);
                if (config.lora.use_preset)
                    snprintf(rBuf, sizeof(rBuf), "RADIO: REG%d PRESET %d, SLOT %d, %s%s", (int)config.lora.region,
                             (int)config.lora.modem_preset, (int)config.lora.channel_num, pwrTxt,
                             " (POTENCIA DEL NODO)");
                else
                    snprintf(rBuf, sizeof(rBuf), "RADIO: REG%d %.4fMHz BW%u SF%u CR%u SLOT%u %s%s", (int)config.lora.region,
                             config.lora.override_frequency, (unsigned)config.lora.bandwidth,
                             (unsigned)config.lora.spread_factor, (unsigned)config.lora.coding_rate,
                             (unsigned)config.lora.channel_num, pwrTxt, " (POTENCIA DEL NODO)");
                radioTxt = rBuf;
            }
        }

        // 7) Contarlo TODO antes de reiniciar (o de no reiniciar).
        std::string resp = "OK: ENLACE APLICADO. CANALES: " + std::to_string(puestos) + " PUESTOS";
        if (quitados > 0) {
            resp += ", " + std::to_string(quitados) + " QUITADOS (" + nombresQuitados + ")";
        }
        if (consolaCambia) {
            char cBuf[90];
            snprintf(cBuf, sizeof(cBuf), ". AVISO: TU CONSOLA (SLOT %d) PASA AL CANAL '%s'", (int)cliSlotAplicar,
                     consolaNombre[0] != '\0' ? consolaNombre : "SIN NOMBRE");
            resp += cBuf;
        }
        if (rescateDistinto) resp += ". AVISO: EL RESCATE (SLOT 1) NO SE TOCA";
        if (principalPublico)
            resp += ". AVISO: EL CANAL PRINCIPAL VA CON LA CLAVE PUBLICA DE FABRICA (LO LEE QUIEN SINTONICE)";
        if (consolaPublica) {
            char cBuf[110];
            snprintf(cBuf, sizeof(cBuf), ". AVISO: EL CANAL DE CONSOLA (SLOT %d) VA CON LA CLAVE PUBLICA", (int)cliSlotAplicar);
            resp += cBuf;
        }
        if (traiaAdd) resp += ". AVISO: EL MODO ANADIR YA NO EXISTE, SE REEMPLAZA TODO";
        // Un enlace de la app que solo trae UN canal es "compartir ese canal", no un espejo: se aplica
        // como principal y se quita el resto, asi que hay que decirlo bien claro.
        if (cs.settings_count < 2) {
            resp += ". AVISO: SOLO TRAE 1 CANAL: SE APLICA COMO PRINCIPAL (para el juego completo usa ch_url all)";
        }
        resp += ". " + radioTxt;
        // V5.3.1 (48ded4f22 y 348f40cc6): solo se dice SIN REINICIO si de verdad no hay nada pendiente.
        // Si una orden anterior (set_txpower, set_preset) dejo el reinicio armado, el nodo reinicia igual
        // y hay que decirlo. Solo las acciones que reinician de verdad: MUTE, STORM, TXOFF y KEYS_CLEAR
        // NO reinician, asi que no cuentan.
        bool reinicioPendiente = (deferredAction == NAVA_DEFERRED_REBOOT || deferredAction == NAVA_DEFERRED_FACTORY_RESET ||
                                  deferredAction == NAVA_DEFERRED_FULL_RESET || deferredAction == NAVA_DEFERRED_WIPE ||
                                  deferredAction == NAVA_DEFERRED_LORA_CHANGE);
        resp += radioCambia ? ". SE REINICIA PARA APLICAR LA RADIO"
                            : (reinicioPendiente ? ". REINICIO PENDIENTE DE UNA ORDEN ANTERIOR" : ". SIN REINICIO");
        enqueueResponse(replyDest, replyChannel, resp, true, false, hops);
        logEvent("SET_URL: %d puestos, %d quitados", puestos, quitados);

        if (radioCambia) {
            // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
            savePendingAction(NAVA_DEFERRED_LORA_CHANGE);
            deferredAction = NAVA_DEFERRED_LORA_CHANGE;
            preRebootArmed = false;
        }
    }
    else if (cmd.rfind("set_cli_chan", 0) == 0) {
        std::string arg = (cmd.length() > 12) ? cmd.substr(12) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_cli_chan"), true, false, hops);
            return;
        }
        int slot = (int)navaNumArg(arg);
        if (slot < 1 || slot > 7) {
            enqueueResponse(replyDest, replyChannel, "ERR: SLOT INVALIDO (1-7)", true, false, hops);
            return;
        }
        if (slot > 1) {
            const meshtastic_Channel &ch = channels.getByIndex(slot);
            if (!ch.has_settings || ch.role == meshtastic_Channel_Role_DISABLED) {
                enqueueResponse(replyDest, replyChannel, "ERR: EL CANAL INDICADO NO ESTA ACTIVO", true, false, hops);
                return;
            }
        }
        prefs.cliChannelSlot = slot;
        saveResiliencePrefs();
        logEvent("CLI_CHAN -> slot %d", slot);
        char respBuf[80];
        snprintf(respBuf, sizeof(respBuf), "OK: NAVACLI ASIGNADO AL SLOT %d (%s)", slot, channels.getName(slot));
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
    }
    else if (cmd.rfind("navadmin_mute", 0) == 0) {
        std::string arg = (cmd.length() > 13) ? cmd.substr(13) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("navadmin_mute"), true, false, hops);
            return;
        }
        if (arg == "on" || arg == "1") {
            prefs.navadminMuted = 1;
            saveResiliencePrefs();
            // V5.3: avisar tambien de que queda ARMADO cuando la consola vive en el canal 1.
            uint8_t cliNow = prefs.cliChannelSlot;
            if (cliNow < 1 || cliNow > 7) cliNow = 1;
            logEvent(cliNow == 1 ? "NAVADMIN MUTE ON (ARMADO, CONSOLA EN CH1)" : "NAVADMIN MUTE ON");
            char respBuf[120];
            // V5.3: se silencian los COMANDOS y RESPUESTAS del canal 1; el resto del trafico sigue igual.
            if (cliNow == 1)
                enqueueResponse(replyDest, replyChannel,
                                "OK: NAVADMIN MUTE ON ARMADO SIN EFECTO: TU CONSOLA ES EL CANAL 1. MUEVELA CON set_cli_chan 2..7",
                                true, false, hops);
            else {
                snprintf(respBuf, sizeof(respBuf), "OK: CANAL 1 SILENCIADO (COMANDOS Y RESPUESTAS). CONSOLA EN SLOT %d", cliNow);
                enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
            }
        } else if (arg == "off" || arg == "0") {
            prefs.navadminMuted = 0;
            saveResiliencePrefs();
            logEvent("NAVADMIN MUTE OFF");
            enqueueResponse(replyDest, replyChannel, "OK: NAVADMIN (CANAL 1) ACTIVO", true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: USO: navadmin_mute [on|off]", true, false, hops);
        }
    }
    else if (cmd == "ch_reset") {
        for (uint8_t i = 2; i < MAX_NUM_CHANNELS; i++) {
            meshtastic_Channel ch = meshtastic_Channel_init_zero;
            ch.index = i;
            ch.role = meshtastic_Channel_Role_DISABLED;
            channels.setChannel(ch);
        }
        meshtastic_Channel ch1 = channels.getByIndex(1);
        ch1.role = meshtastic_Channel_Role_SECONDARY;
        ch1.has_settings = true;
        strcpy(ch1.settings.name, "Navadmin");
        ch1.settings.psk.size = 1;
        ch1.settings.psk.bytes[0] = 0x01;
        ch1.settings.uplink_enabled = false; // Auditoria funcional 27/08: alineado con ensureNavadminChannel/perfiles (compuerta MQTT cerrada)
        ch1.settings.downlink_enabled = false;
        ch1.settings.has_module_settings = true;
        channels.setChannel(ch1);
        channels.onConfigChanged();
        nodeDB->saveToDisk(SEGMENT_CHANNELS);

        prefs.cliChannelSlot = 1;
        prefs.navadminMuted = 0;
        memset(prefs.customChannels, 0, sizeof(prefs.customChannels));
        saveResiliencePrefs();

        logEvent("CH_RESET de fabrica");
        // V5.3 (portado 24/09/2026): este comando devuelve la consola al canal 1 y borra el silencio del
        // canal publico; antes lo hacia sin decirlo.
        enqueueResponse(replyDest, replyChannel,
                        "OK: CANALES 2-7 BORRADOS Y NAVADMIN REPUESTO (canal 0 sin cambios). AVISO: SILENCIO DEL CANAL 1 "
                        "DESACTIVADO Y CONSOLA AL CANAL 1",
                        true, false, hops);
    }
    else if (cmd.rfind("ch_mqtt", 0) == 0) {
        std::string arg = (cmd.length() > 7) ? cmd.substr(7) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("ch_mqtt"), true, false, hops);
            return;
        }
        size_t sp = arg.find(' ');
        if (sp == std::string::npos) {
            int slot = (int)navaNumArg(arg);
            if (slot < 0 || slot > 7) {
                enqueueResponse(replyDest, replyChannel, "ERR: SLOT INVALIDO (0-7)", true, false, hops);
                return;
            }
            const meshtastic_Channel &ch = channels.getByIndex(slot);
            char buf[80];
            snprintf(buf, sizeof(buf), "MQTT CANAL %d: UP=%d DOWN=%d", slot, ch.settings.uplink_enabled, ch.settings.downlink_enabled);
            enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
            return;
        }
        int slot = (int)navaNumArg(arg.substr(0, sp));
        if (slot < 0 || slot > 7) {
            enqueueResponse(replyDest, replyChannel, "ERR: SLOT INVALIDO (0-7)", true, false, hops);
            return;
        }
        std::string mode = arg.substr(sp + 1);
        while (!mode.empty() && mode.front() == ' ') mode.erase(0, 1);
        while (!mode.empty() && (mode.back() == ' ' || mode.back() == '\r' || mode.back() == '\n')) mode.pop_back();

        meshtastic_Channel ch = channels.getByIndex(slot);
        if (!ch.has_settings || ch.role == meshtastic_Channel_Role_DISABLED) {
            enqueueResponse(replyDest, replyChannel, "ERR: EL CANAL NO ESTA ACTIVO", true, false, hops);
            return;
        }
        if (mode == "up") {
            ch.settings.uplink_enabled = true;
            ch.settings.downlink_enabled = false;
        } else if (mode == "down") {
            ch.settings.uplink_enabled = false;
            ch.settings.downlink_enabled = true;
        } else if (mode == "both") {
            ch.settings.uplink_enabled = true;
            ch.settings.downlink_enabled = true;
        } else if (mode == "off") {
            ch.settings.uplink_enabled = false;
            ch.settings.downlink_enabled = false;
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: MODO INVALIDO (up|down|both|off)", true, false, hops);
            return;
        }
        channels.setChannel(ch);
        channels.onConfigChanged();
        nodeDB->saveToDisk(SEGMENT_CHANNELS);

        if (slot >= 2) {
            prefs.customChannels[slot - 2].uplink_enabled = ch.settings.uplink_enabled ? 1 : 0;
            prefs.customChannels[slot - 2].downlink_enabled = ch.settings.downlink_enabled ? 1 : 0;
            saveResiliencePrefs();
        }
        char respBuf[60];
        snprintf(respBuf, sizeof(respBuf), "OK: MQTT CANAL %d -> %s", slot, mode.c_str());
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
    }
    else if (cmd.rfind("set_ok_to_mqtt", 0) == 0) {
        std::string arg = (cmd.length() > 14) ? cmd.substr(14) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_ok_to_mqtt"), true, false, hops);
            return;
        }
        if (arg == "on" || arg == "1") {
            config.lora.config_ok_to_mqtt = true;
            prefs.ok_to_mqtt = 1;
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: OK_TO_MQTT ON (Persiste)", true, false, hops);
        } else if (arg == "off" || arg == "0") {
            config.lora.config_ok_to_mqtt = false;
            prefs.ok_to_mqtt = 2;
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: OK_TO_MQTT OFF (Persiste)", true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: USO: set_ok_to_mqtt [on|off]", true, false, hops);
        }
    }
    else if (cmd == "set_pos" || cmd.rfind("set_pos ", 0) == 0) {
        std::string arg = (cmd.length() > 7) ? cmd.substr(7) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_pos"), true, false, hops);
            return;
        }
        float lat = 0.0f, lon = 0.0f;
        int alt = 0;
        char *endPtr = nullptr;
        lat = strtof(arg.c_str(), &endPtr);
        if (endPtr == arg.c_str()) {
            enqueueResponse(replyDest, replyChannel, "ERR: USO: set_pos <lat> <lon> [alt]", true, false, hops);
            return;
        }
        char *endPtr2 = nullptr;
        lon = strtof(endPtr, &endPtr2);
        if (endPtr2 == endPtr) {
            enqueueResponse(replyDest, replyChannel, "ERR: USO: set_pos <lat> <lon> [alt]", true, false, hops);
            return;
        }
        char *endPtr3 = nullptr;
        alt = (int)strtol(endPtr2, &endPtr3, 10);
        if (!(lat >= -90.0f && lat <= 90.0f && lon >= -180.0f && lon <= 180.0f)) {
            enqueueResponse(replyDest, replyChannel, "ERR: COORDENADAS FUERA DE RANGO (lat -90..90, lon -180..180)", true, false, hops);
            return;
        }
        config.position.fixed_position = true;
        meshtastic_Position pos = meshtastic_Position_init_zero;
        pos.latitude_i = (int32_t)(lat * 1e7f);
        pos.longitude_i = (int32_t)(lon * 1e7f);
        pos.altitude = alt;
        pos.time = getValidTime(RTCQualityFromNet);
        nodeDB->setLocalPosition(pos);

        prefs.fixed_pos_lat = pos.latitude_i;
        prefs.fixed_pos_lon = pos.longitude_i;
        prefs.fixed_pos_alt = alt;
        prefs.fixed_pos_enabled = 1; // Auditoria funcional 27/08: la casilla de posicion fija se perdio en el refactor V5 (se restauro)
        nodeDB->saveToDisk(SEGMENT_CONFIG | SEGMENT_NODEDATABASE);
        saveResiliencePrefs();

#if !MESHTASTIC_EXCLUDE_GPS // sin GPS no se compila el modulo de posicion
        if (positionModule) {
            // NAVARICO-V6 (24/09/2026): mismo caso que /nava pos. Aqui el operador ACABA de fijar la
            // posicion y espera que salga; sin resolver el canal y la precision, 2.8 no emitia nada.
            uint8_t posChan = 0;
            if (!findPositionChannel(posChan)) {
                posChan = (replyChannel < channels.getNumChannels()) ? replyChannel : 0;
            }
            uint32_t posPrec = getPositionPrecisionForChannel(posChan);
            if (posPrec == 0) {
                posPrec = NAVA_POS_PRECISION_FORZADA;
            }
            positionModule->sendOurPosition(NODENUM_BROADCAST, false, posChan, posPrec);
        }
#endif

        logEvent("SET_POS Lat:%.4f Lon:%.4f", lat, lon);
        char respBuf[150];
        snprintf(respBuf, sizeof(respBuf), "OK: POSICION FIJADA (Lat: %.5f, Lon: %.5f, Alt: %dm)", lat, lon, alt);
#if MESHTASTIC_EXCLUDE_GPS
        strlcat(respBuf, ". NO SE EMITE: PLACA SIN MODULO DE POSICION", sizeof(respBuf));
#endif
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
    }
    else if (cmd == "pos_clear") {
        prefs.fixed_pos_enabled = 0;
        prefs.fixed_pos_lat = 0;
        prefs.fixed_pos_lon = 0;
        prefs.fixed_pos_alt = 0;
        config.position.fixed_position = false;
        nodeDB->clearLocalPosition();
        nodeDB->saveToDisk(SEGMENT_CONFIG | SEGMENT_NODEDATABASE);
        saveResiliencePrefs();
        logEvent("POS_CLEAR ejecutado");
        enqueueResponse(replyDest, replyChannel, "OK: POSICION FIJA BORRADA", true, false, hops);
    }
    else if (cmd.rfind("set_pos_tx", 0) == 0) {
        std::string arg = (cmd.length() > 10) ? cmd.substr(10) : "";
        while (!arg.empty() && (arg.front() == ' ' || arg.front() == '\t')) arg.erase(0, 1);
        if (arg == "off" || arg == "0") {
            prefs.pos_tx_secs = 0;
            prefs.pos_configured = 1; // NAV9: el OFF del usuario se restaura (incluido tras catastrofe con fichero sano)
            config.position.position_broadcast_secs = 0;
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: DIFUSION DE POSICION DESACTIVADA (OFF)", true, false, hops);
        } else if (arg == "on" || arg == "1") {
            prefs.pos_tx_secs = 259200;
            prefs.pos_configured = 1;
            config.position.position_broadcast_secs = 259200;
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            saveResiliencePrefs();
            uint8_t posChan = 0;
            enqueueResponse(replyDest, replyChannel,
                            findPositionChannel(posChan) ? "OK: DIFUSION DE POSICION ACTIVADA (cada 72h / 259200s)"
                                                         : "OK: CADA 72h. AVISO: NINGUN CANAL COMPARTE POSICION, NO SALDRA (ACTIVALO EN LA APP)",
                            true, false, hops);
        } else if (!arg.empty()) {
            uint32_t mins = strtoul(arg.c_str(), NULL, 10);
            if (mins >= 1 && mins <= 10080) {
                prefs.pos_tx_secs = mins * 60;
                prefs.pos_configured = 1;
                config.position.position_broadcast_secs = prefs.pos_tx_secs;
                nodeDB->saveToDisk(SEGMENT_CONFIG);
                saveResiliencePrefs();
                char bBuf[130];
                uint8_t posChan = 0;
                snprintf(bBuf, sizeof(bBuf), "OK: DIFUSION DE POSICION CADA %u min (Persiste)%s", (unsigned int)mins,
                         findPositionChannel(posChan) ? "" : ". AVISO: NINGUN CANAL COMPARTE POSICION, NO SALDRA (ACTIVALO EN LA APP)");
                enqueueResponse(replyDest, replyChannel, bBuf, true, false, hops);
            } else {
                enqueueResponse(replyDest, replyChannel, usageAndState("set_pos_tx"), true, false, hops);
            }
        } else {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_pos_tx"), true, false, hops);
        }
    }
    else if (cmd.rfind("set_nodeinfo_tx", 0) == 0) {
        std::string arg = (cmd.length() > 15) ? cmd.substr(15) : "";
        while (!arg.empty() && (arg.front() == ' ' || arg.front() == '\t')) arg.erase(0, 1);
        if (arg == "off" || arg == "0") {
            prefs.nodeinfo_tx_secs = 0;
            prefs.nodeinfo_configured = 1; // NAV9: el OFF del usuario se restaura
            config.device.node_info_broadcast_secs = 0;
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: DIFUSION DE NODEINFO DESACTIVADA (OFF)", true, false, hops);
        } else if (arg == "on" || arg == "1") {
            prefs.nodeinfo_tx_secs = 259200;
            prefs.nodeinfo_configured = 1;
            config.device.node_info_broadcast_secs = 259200;
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: DIFUSION DE NODEINFO ACTIVADA (cada 72h / 259200s)", true, false, hops);
        } else if (!arg.empty()) {
            uint32_t mins = strtoul(arg.c_str(), NULL, 10);
            if (mins >= 1 && mins <= 10080) {
                prefs.nodeinfo_tx_secs = mins * 60;
                prefs.nodeinfo_configured = 1;
                config.device.node_info_broadcast_secs = prefs.nodeinfo_tx_secs;
                nodeDB->saveToDisk(SEGMENT_CONFIG);
                saveResiliencePrefs();
                char bBuf[100];
                snprintf(bBuf, sizeof(bBuf), "OK: DIFUSION DE NODEINFO CADA %u min (Persiste)", (unsigned int)mins);
                enqueueResponse(replyDest, replyChannel, bBuf, true, false, hops);
            } else {
                enqueueResponse(replyDest, replyChannel, usageAndState("set_nodeinfo_tx"), true, false, hops);
            }
        } else {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_nodeinfo_tx"), true, false, hops);
        }
    }
    else if (cmd.rfind("set_telem_tx", 0) == 0) {
        std::string arg = (cmd.length() > 12) ? cmd.substr(12) : "";
        while (!arg.empty() && (arg.front() == ' ' || arg.front() == '\t')) arg.erase(0, 1);
        if (arg == "off" || arg == "0") {
            prefs.telem_device_secs = 0;
            prefs.telem_env_secs = 0;
            prefs.telem_power_secs = 0;
            prefs.telem_air_secs = 0;
            prefs.telem_health_secs = 0;
            prefs.telem_configured = 1; // NAV9: el OFF de telemetria se restaura
            moduleConfig.telemetry.device_update_interval = 0;
            moduleConfig.telemetry.environment_update_interval = 0;
            moduleConfig.telemetry.power_update_interval = 0;
            moduleConfig.telemetry.air_quality_interval = 0;
            moduleConfig.telemetry.health_update_interval = 0;
            nodeDB->saveToDisk(SEGMENT_MODULECONFIG);
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: REPORTE DE TELEMETRIA DESACTIVADO (OFF)", true, false, hops);
        } else if (arg == "on" || arg == "1") {
            prefs.telem_device_secs = 43200; // Default V5: 12 horas (43200s)
            prefs.telem_env_secs = 43200;
            prefs.telem_power_secs = 43200;
            prefs.telem_air_secs = 43200;
            prefs.telem_health_secs = 43200;
            prefs.telem_configured = 1;
            moduleConfig.telemetry.device_update_interval = 43200;
            moduleConfig.telemetry.environment_update_interval = 43200;
            moduleConfig.telemetry.power_update_interval = 43200;
            moduleConfig.telemetry.air_quality_interval = 43200;
            moduleConfig.telemetry.health_update_interval = 43200;
            moduleConfig.telemetry.device_telemetry_enabled = true; // sin el interruptor, el intervalo no emite nada
            nodeDB->saveToDisk(SEGMENT_MODULECONFIG);
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: REPORTE DE TELEMETRIA ACTIVADO (cada 12h)", true, false, hops);
        } else if (!arg.empty()) {
            uint32_t mins = strtoul(arg.c_str(), NULL, 10);
            if (mins >= 1 && mins <= 1440) {
                prefs.telem_device_secs = mins * 60;
                prefs.telem_env_secs = mins * 60;
                prefs.telem_power_secs = mins * 60;
                prefs.telem_air_secs = mins * 60;
                prefs.telem_health_secs = mins * 60;
                prefs.telem_configured = 1;
                moduleConfig.telemetry.device_update_interval = prefs.telem_device_secs;
                moduleConfig.telemetry.environment_update_interval = prefs.telem_env_secs;
                moduleConfig.telemetry.power_update_interval = prefs.telem_power_secs;
                moduleConfig.telemetry.air_quality_interval = prefs.telem_air_secs;
                moduleConfig.telemetry.health_update_interval = prefs.telem_health_secs;
                moduleConfig.telemetry.device_telemetry_enabled = true;
                nodeDB->saveToDisk(SEGMENT_MODULECONFIG);
                saveResiliencePrefs();
                char bBuf[100];
                snprintf(bBuf, sizeof(bBuf), "OK: REPORTE DE TELEMETRIA CADA %u min (Persiste)", (unsigned int)mins);
                enqueueResponse(replyDest, replyChannel, bBuf, true, false, hops);
            } else {
                enqueueResponse(replyDest, replyChannel, usageAndState("set_telem_tx"), true, false, hops);
            }
        } else {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_telem_tx"), true, false, hops);
        }
    }
    else if (cmd.rfind("set_preset", 0) == 0) {
        std::string arg = (cmd.length() > 10) ? cmd.substr(10) : "";
        while (!arg.empty() && (arg.front() == ' ' || arg.front() == '\t')) arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_preset"), true, false, hops);
            return;
        }
        meshtastic_Config_LoRaConfig_ModemPreset preset;
        if (arg == "long_fast" || arg == "lf") preset = meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST;
        else if (arg == "long_slow" || arg == "ls") preset = meshtastic_Config_LoRaConfig_ModemPreset_LONG_SLOW;
        else if (arg == "medium_fast" || arg == "mf") preset = meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST;
        else if (arg == "medium_slow" || arg == "ms") preset = meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_SLOW;
        else if (arg == "short_fast" || arg == "sf") preset = meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST;
        else if (arg == "short_slow" || arg == "ss") preset = meshtastic_Config_LoRaConfig_ModemPreset_SHORT_SLOW;
        else if (arg == "long_moderate" || arg == "lm") preset = meshtastic_Config_LoRaConfig_ModemPreset_LONG_MODERATE;
        else if (arg == "short_turbo" || arg == "st") preset = meshtastic_Config_LoRaConfig_ModemPreset_SHORT_TURBO;
        else {
            enqueueResponse(replyDest, replyChannel, "ERR: PRESET INVALIDO (long_fast, medium_fast, short_fast, etc.)", true, false, hops);
            return;
        }

        // Fix F5 (29/08): recetario canonico completo (preset + freq 0 + slot 0 + bw/sf/cr
        // explicitos), compartido con el salto de panico (que ademas reafirma el canal 0)
        canonicalizeLoraForPreset(preset, false);
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        saveResiliencePrefs();

        logEvent("SET_PRESET %s", arg.c_str());
        char respBuf[100];
        snprintf(respBuf, sizeof(respBuf), "OK: PRESET %s APLICADO (Reinicio diferido)", arg.c_str());
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);

        // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
        savePendingAction(NAVA_DEFERRED_LORA_CHANGE);
        deferredAction = NAVA_DEFERRED_LORA_CHANGE;
        preRebootArmed = false;
    }
    // V5.3 (bloque 5): set_lora y set_freq SE RETIRAN del todo (decision acordada con el operador de
    // NavaTastic). No se pierde nada: NO FUNCIONABAN, porque la lectura de decimales no esta enlazada en
    // estos builds (newlib-nano no trae scanf-float: "%f" devuelve 0 SIN consumir el numero, asi que el
    // campo de la frecuencia se saltaba y se leia basura como slot). Se deja solo el aviso, para que quien
    // los tuviera apuntados sepa por donde ir: la modulacion se cambia con set_preset y toda la red
    // (canales + radio) con set_url. Es tambien lo que hace interoperables los dos juegos de comandos.
    else if (cmd.rfind("set_lora", 0) == 0 || cmd.rfind("set_freq", 0) == 0) {
        enqueueResponse(replyDest, replyChannel,
                        "ERR: COMANDO RETIRADO. USA set_preset (modulacion) O set_url (enlace completo)", true, false, hops);
    }
    else if (cmd.rfind("panic_ok", 0) == 0) {
        cancelPanicRollback();
        emitPanicOkPulse();
        // V5.3 (portado 24/09/2026): mismo caso que panic: con la consola en el canal publico el POK!
        // no sale, asi que la respuesta no puede prometer que se ha avisado a la red.
        if (prefs.cliChannelSlot < 2)
            enqueueResponse(replyDest, replyChannel,
                            "OK: ROLLBACK CANCELADO EN ESTE NODO. AVISO: SIN AVISO A LA RED (CONSOLA EN CANAL 1)", true,
                            false, hops);
        else
            enqueueResponse(replyDest, replyChannel, "OK: SALTO DE PANICO CONSOLIDADO. ROLLBACK CANCELADO EN LA RED.", true,
                            false, hops);
    }
    else if (cmd.rfind("panic", 0) == 0) {
        std::string arg = (cmd.length() > 5) ? cmd.substr(5) : "";
        while (!arg.empty() && (arg.front() == ' ' || arg.front() == '\t')) arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("panic"), true, false, hops);
            return;
        }
        char targetStr[40] = {0};
        uint32_t mins = 10;
        uint32_t rollbackMins = 0;
        int n = sscanf(arg.c_str(), "%39s %u %u", targetStr, &mins, &rollbackMins);
        if (n < 1) {
            enqueueResponse(replyDest, replyChannel, "ERR: USO: panic <preset|params> [minutos=10] [rollback_mins=0]", true, false, hops);
            return;
        }
        if (mins < 2 || mins > 120 || rollbackMins > 1440) {
            enqueueResponse(replyDest, replyChannel, "ERR: MINUTOS INVALIDOS (aviso 2-120, prueba 0-1440)", true, false, hops);
            return;
        }

        NavaPanicPulse pulse;
        memset(&pulse, 0, sizeof(pulse));
        memcpy(pulse.magic, "PANC", 4);
        pulse.session_id = ((uint32_t)rand() << 16) ^ (uint32_t)millis() ^ nodeDB->getNodeNum();
        pulse.remaining_seconds = mins * 60;
        pulse.rollback_minutes = rollbackMins;
        pulse.sender_nodenum = nodeDB->getNodeNum();

        std::string tName(targetStr);
        if (tName == "sfnarrow") {
            pulse.use_preset = 0;
            pulse.modem_preset = 0;
            pulse.sf = 7;
            pulse.cr = 5;
            pulse.bw_code = 62;
            pulse.channel_slot = 4;
#ifdef NAVARICO_AUDIT_LAB_869545
            pulse.freq_mhz = 869.545f; // NAVARICO AUDIT: laboratorio (env _labaudit, fuera de malla)
#else
            pulse.freq_mhz = 869.618f; // Auditoria funcional 27/08: SFNarrow canonico (869.618/SF7/CR5/slot4), no 869.525/SF10/CR8
#endif
        } else if (tName == "long_fast" || tName == "lf") {
            pulse.use_preset = 1;
            pulse.modem_preset = meshtastic_Config_LoRaConfig_ModemPreset_LONG_FAST;
            pulse.sf = 0; pulse.cr = 0; pulse.bw_code = 0; pulse.channel_slot = 0; pulse.freq_mhz = 0.0f;
        } else if (tName == "medium_fast" || tName == "mf") {
            pulse.use_preset = 1;
            pulse.modem_preset = meshtastic_Config_LoRaConfig_ModemPreset_MEDIUM_FAST;
            pulse.sf = 0; pulse.cr = 0; pulse.bw_code = 0; pulse.channel_slot = 0; pulse.freq_mhz = 0.0f;
        } else if (tName == "short_fast" || tName == "sf") {
            pulse.use_preset = 1;
            pulse.modem_preset = meshtastic_Config_LoRaConfig_ModemPreset_SHORT_FAST;
            pulse.sf = 0; pulse.cr = 0; pulse.bw_code = 0; pulse.channel_slot = 0; pulse.freq_mhz = 0.0f;
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: PRESET DESTINO DE PANICO INVALIDO", true, false, hops);
            return;
        }

        startPanic(pulse);
        // V5.3 (portado 24/09/2026): si la consola vive en el canal PUBLICO, la cascada de flota NO
        // sale, porque los pulsos solo viajan por el canal privado (emitPanicPulse retorna sin emitir
        // si cliChannelSlot < 2). Antes se contestaba "PANICO INICIADO" igualmente: el nodo AFIRMABA
        // que la evacuacion estaba en marcha cuando no habia salido ni un pulso. En una evacuacion
        // real, que el operador no se entere por las malas es grave.
        char respBuf[150];
        if (prefs.cliChannelSlot < 2)
            snprintf(respBuf, sizeof(respBuf),
                     "OK: PANICO INICIADO (EVACUACION EN %u MIN). AVISO: SIN CASCADA: CONSOLA EN CANAL 1, MUEVELA A 2..7",
                     (unsigned int)mins);
        else
            snprintf(respBuf, sizeof(respBuf), "OK: PROTOCOLO DE PANICO INICIADO. EVACUACION EN %u MINUTOS...",
                     (unsigned int)mins);
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
    }
    else if (cmd.rfind("mute", 0) == 0) {
        std::string arg = (cmd.length() > 4) ? cmd.substr(4) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty() || arg == "off" || arg == "0") {
            // V5.3 (portado 24/09/2026): el off cancela TAMBIEN la orden de mute ya ARMADA. Antes solo
            // limpiaba el temporizador, asi que al vencer la ventana de gracia de 60 s el mute se
            // volvia a armar SOLO y el nodo se quedaba sordo igual: el operador creia haberlo cancelado
            // y no era verdad. El caso tipico es mandar "mute 5" y arrepentirse dentro del minuto.
            if (deferredAction == NAVA_DEFERRED_MUTE) {
                deferredAction = NAVA_DEFERRED_NONE;
                preRebootArmed = false;
                mutePendingMinutes = 0;
            }
            muteUntilMs = 0;
            logEvent("MUTE OFF");
            enqueueResponse(replyDest, replyChannel, "OK: MUTE DESACTIVADO (Servicio Normal)", true, false, hops);
            return;
        }
        uint32_t mins = strtoul(arg.c_str(), NULL, 10);
        if (mins < 1 || mins > 720) {
            enqueueResponse(replyDest, replyChannel, "ERR: MINUTOS INVALIDOS (1-720)", true, false, hops);
            return;
        }
        // Auditoria 26/08: mute diferido con ventana de gracia de 60s (la orden se propaga
        // por la malla antes de cortar la retransmision)
        mutePendingMinutes = mins;
        deferredAction = NAVA_DEFERRED_MUTE;
        preRebootArmed = false;
        logEvent("MUTE ON %lu min", (unsigned long)mins);
        char respBuf[100];
        snprintf(respBuf, sizeof(respBuf),
                 "OK: REPETIDOR EN MUTE TEMPORAL POR %lu MINUTOS (tras 60s). Privados dirigidos a el siguen pasando",
                 (unsigned long)mins);
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
    }
    else if (cmd.rfind("set_pin", 0) == 0) {
        std::string arg = (cmd.length() > 7) ? cmd.substr(7) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_pin"), true, false, hops);
            return;
        }
        uint32_t pin = strtoul(arg.c_str(), NULL, 10);
        if (pin < 100000 || pin > 999999) {
            enqueueResponse(replyDest, replyChannel, "ERR: EL PIN DEBE TENER 6 DIGITOS (100000-999999)", true, false, hops);
            return;
        }
        config.bluetooth.fixed_pin = pin;
        prefs.fixed_pin = pin;
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        saveResiliencePrefs();

        logEvent("SET_PIN cambiado");
        char respBuf[80];
        snprintf(respBuf, sizeof(respBuf), "OK: PIN BT CAMBIADO A %lu (Persiste. Se aplica al reiniciar)", (unsigned long)pin);
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
    }
    else if (cmd == "stats") {
        char buf[220];
        float curTemp = 0.0f;
        #ifdef NRF52840_XXAA
        int32_t tRaw = 0;
        if (sd_temp_get(&tRaw) == NRF_SUCCESS) curTemp = tRaw / 4.0f;
        #endif
        uint16_t curBat = powerStatus->getBatteryVoltageMv();
        float minT = (statsMinTemp < 500.0f) ? statsMinTemp : curTemp;
        float maxT = (statsMaxTemp > -500.0f) ? statsMaxTemp : curTemp;
        uint16_t minB = (statsMinBattMv < 60000) ? statsMinBattMv : curBat;

        snprintf(buf, sizeof(buf),
            "STATS (RAM):\nCPU: min %.1fC / max %.1fC (act %.1fC)\nBat Min: %dmV (act %dmV)\nPkts: RX %lu / TX %lu / Rout %lu\nAutoFav: %d activos",
            minT, maxT, curTemp, minB, curBat,
            (unsigned long)statsRxPackets,
            (unsigned long)(RadioLibInterface::instance ? RadioLibInterface::instance->txGood : 0),
            (unsigned long)statsRoutedPackets,
            prefs.autoFavCount);
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd.rfind("test_tx", 0) == 0) {
        std::string arg = (cmd.length() > 7) ? cmd.substr(7) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        uint8_t secs = 10;
        if (!arg.empty()) {
            const long v = navaNumArg(arg);
            secs = (uint8_t)(v < 5 ? 5 : v > 30 ? 30 : v);
        }
        testTxCountRemaining = secs;
        testTxNextMs = millis();
        logEvent("TEST_TX %ds", (int)secs);
        char respBuf[60];
        snprintf(respBuf, sizeof(respBuf), "OK: TEST TX INICIADO (%ds a 1 pkt/s)", (int)secs);
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
    }
    else if (cmd == "log" || cmd.rfind("log ", 0) == 0) {
        std::string arg = (cmd.length() > 3) ? cmd.substr(3) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        uint8_t lines = 10;
        if (!arg.empty()) {
            const long v = navaNumArg(arg);
            lines = (uint8_t)(v < 1 ? 1 : v > 15 ? 15 : v);
        }
        if (ramLogCount == 0) {
            enqueueResponse(replyDest, replyChannel, "LOG RAM: VACIO", true, false, hops);
            return;
        }
        if (lines > ramLogCount) lines = ramLogCount;
        std::string out = "LOG EVENTOS RAM:\n";
        for (uint8_t i = 0; i < lines; i++) {
            uint8_t idx = (ramLogHead + 16 - lines + i) % 16;
            const NavaLogEntry &le = ramLogs[idx];
            uint32_t h = (le.uptime % 86400) / 3600;
            uint32_t m = (le.uptime % 3600) / 60;
            uint32_t s = le.uptime % 60;
            char lbuf[64];
            snprintf(lbuf, sizeof(lbuf), "[%02lu:%02lu:%02lu] %s\n", (unsigned long)h, (unsigned long)m, (unsigned long)s, le.msg);
            out += lbuf;
        }
        enqueueResponse(replyDest, replyChannel, out, true, false, hops);
    }
    else if (cmd == "power") {
        char buf[200];
        uint16_t adcV = powerStatus->getBatteryVoltageMv();
#if HAS_TELEMETRY && !MESHTASTIC_EXCLUDE_ENVIRONMENTAL_SENSOR && __has_include(<Adafruit_INA219.h>)
        uint16_t inaMv = (ina219Sensor.hasSensor()) ? ina219Sensor.getBusVoltageMv() : 0;
        if (inaMv > 0) {
            int16_t inamA = ina219Sensor.getCurrentMa();
            float inaV = inaMv / 1000.0f;
            float inamW = inaV * inamA;
            const char *estado = (inamA > 1) ? "CARGANDO" : (inamA < -1) ? "DESCARGANDO" : "STANDBY";
            snprintf(buf, sizeof(buf), "POWER: ADC %u mV | INA219: %.2f V | %+d mA | %s | %.0f mW",
                     (unsigned int)adcV, inaV, (int)inamA, estado, inamW);
            enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
            return;
        }
#endif
        snprintf(buf, sizeof(buf), "POWER: ADC %u mV | INA: NO DETECTADO (solo ADC)", (unsigned int)adcV);
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd == "bat") {
        char buf[140];
        const char *qca = (prefs.chemistry == 1) ? "NIMH" : (prefs.chemistry == 2) ? "SODIUM" : (prefs.chemistry == 3) ? "LIFEPO4" : "LIPO";
        snprintf(buf, sizeof(buf), "QUIMICA: %s | Bat: %d mV | OCV: %d%% | TX: %s",
                 qca, powerStatus->getBatteryVoltageMv(), powerStatus->getBatteryChargePercent(),
                 config.lora.tx_enabled ? "ON" : "OFF");
        enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
    }
    else if (cmd.rfind("fav", 0) == 0) {
        std::string sub = (cmd.length() > 3) ? cmd.substr(3) : "";
        while (!sub.empty() && sub.front() == ' ') sub.erase(0, 1);
        if (sub.rfind("auto", 0) == 0) {
            std::string autoArg = (sub.length() > 4) ? sub.substr(4) : "";
            while (!autoArg.empty() && autoArg.front() == ' ') autoArg.erase(0, 1);
            if (autoArg == "on" || autoArg == "1") {
                navaAutoFavoriteEnabled = true;
                prefs.auto_fav = 1;
                saveResiliencePrefs();
                enqueueResponse(replyDest, replyChannel, "OK: AUTO-FAV ACTIVADO", true, false, hops);
            } else if (autoArg == "off" || autoArg == "0") {
                navaAutoFavoriteEnabled = false;
                prefs.auto_fav = 0;
                saveResiliencePrefs();
                enqueueResponse(replyDest, replyChannel, "OK: AUTO-FAV DESACTIVADO", true, false, hops);
            } else {
                char buf[80];
                snprintf(buf, sizeof(buf), "AUTO-FAV: %s | auto-favs: %d", navaAutoFavoriteEnabled ? "ON" : "OFF", prefs.autoFavCount);
                enqueueResponse(replyDest, replyChannel, buf, true, false, hops);
            }
        }
        else if (sub.rfind("add", 0) == 0) {
            std::string targetStr = sub.substr(3);
            while (!targetStr.empty() && (targetStr.front() == ' ' || targetStr.front() == '!')) targetStr.erase(0, 1);
            if (targetStr.empty()) {
                enqueueResponse(replyDest, replyChannel, usageAndState("fav"), true, false, hops);
                return;
            }
            while (!targetStr.empty() && targetStr.back() == ' ') targetStr.pop_back();
            // Ahora un ID crea una entrada: hay que exigir que sea hexadecimal completo, no "lo que strtoul entienda".
            if (targetStr.length() > 8 || targetStr.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
                enqueueResponse(replyDest, replyChannel, "ERR: ID NO VALIDO (Uso: fav add !a1b2c3d4)", true, false, hops);
                return;
            }
            uint32_t targetId = strtoul(targetStr.c_str(), NULL, 16);
            // DECISION DEL PROYECTO, NO QUITAR: el nodo NO tiene que estar en la NodeDB (mallas grandes).
            const bool conocido = nodeDB->getMeshNode(targetId) != nullptr;
            switch (nodeDB->addFavoriteById(targetId)) {
            case NodeDB::FavoriteResult::OK:
                removeAutoFav(targetId);
                nodeDB->saveToDisk(SEGMENT_NODEDATABASE);
                enqueueResponse(replyDest, replyChannel,
                                conocido ? "OK: FAVORITO MANUAL GUARDADO" : "OK: FAVORITO MANUAL GUARDADO (nodo aun no oido)", true,
                                false, hops);
                break;
            case NodeDB::FavoriteResult::InvalidId:
                enqueueResponse(replyDest, replyChannel, "ERR: ID NO VALIDO O ES ESTE NODO", true, false, hops);
                break;
            case NodeDB::FavoriteResult::OrphanLimit:
                enqueueResponse(replyDest, replyChannel, "ERR: YA HAY 10 FAVORITOS SIN OIR. Borra alguno con fav rm", true, false,
                                hops);
                break;
            case NodeDB::FavoriteResult::ProtectedLimit:
                enqueueResponse(replyDest, replyChannel, "ERR: TABLA LLENA DE NODOS PROTEGIDOS", true, false, hops);
                break;
            }
        }
        else if (sub.rfind("rm", 0) == 0) {
            std::string targetStr = sub.substr(2);
            while (!targetStr.empty() && (targetStr.front() == ' ' || targetStr.front() == '!')) targetStr.erase(0, 1);
            if (targetStr.empty()) {
                enqueueResponse(replyDest, replyChannel, usageAndState("fav"), true, false, hops);
                return;
            }
            uint32_t targetId = 0;
            if (!navaNodeIdArg(targetStr, targetId)) {
                enqueueResponse(replyDest, replyChannel, "ERR: ID NO VALIDO (Ej: !a1b2c3d4)", true, false, hops);
                return;
            }
            meshtastic_NodeInfoLite *node = nodeDB->getMeshNode(targetId);
            if (node) {
                nodeInfoLiteSetBit(node, NODEINFO_BITFIELD_IS_FAVORITE_MASK, false);
                removeAutoFav(targetId);
                nodeDB->saveToDisk(SEGMENT_NODEDATABASE);
                enqueueResponse(replyDest, replyChannel, "OK: FAVORITO ELIMINADO", true, false, hops);
            } else {
                enqueueResponse(replyDest, replyChannel, "NODO NO EXISTE EN TABLA RAM", true, false, hops);
            }
        }
        else if (sub == "ls") {
            std::string favList = "FAVORITOS:\n";
            uint32_t totalNodos = nodeDB->getNumMeshNodes();
            bool found = false;
            for (size_t i = 0; i < totalNodos; i++) {
                const meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
                if (node && nodeInfoLiteIsFavorite(node)) {
                    found = true;
                    char fBuf[80];
                    const char *tag = isAutoFav(node->num) ? "[AUTO]" : "[MAN]";
                    if (node->has_hops_away)
                        snprintf(fBuf, sizeof(fBuf), "!%08x %s (S:%d)\n", (unsigned int)node->num, tag, node->hops_away);
                    else // anadido por ID y aun sin oir: no son "0 saltos"
                        snprintf(fBuf, sizeof(fBuf), "!%08x %s (S:?)\n", (unsigned int)node->num, tag);
                    favList += fBuf;
                }
            }
            if (!found) favList += "NINGUNO";
            enqueueResponse(replyDest, replyChannel, favList, true, false, hops);
        }
        else {
            enqueueResponse(replyDest, replyChannel, usageAndState("fav"), true, false, hops);
        }
    }
    else if (cmd.rfind("ign", 0) == 0) {
        std::string sub = (cmd.length() > 3) ? cmd.substr(3) : "";
        while (!sub.empty() && sub.front() == ' ') sub.erase(0, 1);
        if (sub.rfind("add", 0) == 0) {
            std::string targetStr = sub.substr(3);
            while (!targetStr.empty() && (targetStr.front() == ' ' || targetStr.front() == '!')) targetStr.erase(0, 1);
            if (targetStr.empty()) {
                enqueueResponse(replyDest, replyChannel, usageAndState("ign"), true, false, hops);
                return;
            }
            uint32_t targetId = 0;
            if (!navaNodeIdArg(targetStr, targetId)) {
                enqueueResponse(replyDest, replyChannel, "ERR: ID NO VALIDO (Ej: !a1b2c3d4)", true, false, hops);
                return;
            }
            if (targetId == nodeDB->getNodeNum()) {
                enqueueResponse(replyDest, replyChannel, "ERR: ES ESTE NODO", true, false, hops);
                return;
            }
            if (!isNodeIgnored(targetId) && prefs.ignoredCount >= 8) {
                enqueueResponse(replyDest, replyChannel, "ERR: LISTA NEGRA LLENA (8). Quita alguno con ign rm", true, false, hops);
                return;
            }
            meshtastic_NodeInfoLite *node = nodeDB->getMeshNode(targetId);
            if (node) {
                nodeInfoLiteSetBit(node, NODEINFO_BITFIELD_IS_IGNORED_MASK, true);
            }
            if (addIgnoredNode(targetId)) {
                enqueueResponse(replyDest, replyChannel, "OK: NODO IGNORADO (Persiste)", true, false, hops);
            } else {
                enqueueResponse(replyDest, replyChannel, "OK: NODO YA EN LISTA NEGRA", true, false, hops);
            }
        }
        else if (sub.rfind("rm", 0) == 0 || sub.rfind("del", 0) == 0) {
            std::string targetStr = sub.substr((sub.rfind("del", 0) == 0) ? 3 : 2);
            while (!targetStr.empty() && (targetStr.front() == ' ' || targetStr.front() == '!')) targetStr.erase(0, 1);
            if (targetStr.empty()) {
                enqueueResponse(replyDest, replyChannel, usageAndState("ign"), true, false, hops);
                return;
            }
            uint32_t targetId = 0;
            if (!navaNodeIdArg(targetStr, targetId)) {
                enqueueResponse(replyDest, replyChannel, "ERR: ID NO VALIDO (Ej: !a1b2c3d4)", true, false, hops);
                return;
            }
            meshtastic_NodeInfoLite *node = nodeDB->getMeshNode(targetId);
            if (node && nodeInfoLiteIsIgnored(node)) { // la marca tambien se graba: sin esto volvia al reiniciar
                nodeInfoLiteSetBit(node, NODEINFO_BITFIELD_IS_IGNORED_MASK, false);
                nodeDB->saveToDisk(SEGMENT_NODEDATABASE);
            }
            if (removeIgnoredNode(targetId)) {
                enqueueResponse(replyDest, replyChannel, "OK: NODO DESBLOQUEADO (Persiste)", true, false, hops);
            } else {
                enqueueResponse(replyDest, replyChannel, "NODO NO ESTABA EN LISTA NEGRA", true, false, hops);
            }
        }
        else if (sub == "clear") {
            clearIgnoredNodes();
            bool marcados = false;
            for (size_t i = 0; i < nodeDB->getNumMeshNodes(); i++) {
                const meshtastic_NodeInfoLite *n = nodeDB->getMeshNodeByIndex(i);
                if (n && nodeInfoLiteIsIgnored(n)) { // el router descarta tambien por esta marca
                    nodeInfoLiteSetBit(nodeDB->getMeshNode(n->num), NODEINFO_BITFIELD_IS_IGNORED_MASK, false);
                    marcados = true;
                }
            }
            if (marcados) nodeDB->saveToDisk(SEGMENT_NODEDATABASE);
            enqueueResponse(replyDest, replyChannel, "OK: LISTA NEGRA BORRADA POR COMPLETO", true, false, hops);
        }
        else if (sub == "ls") {
            std::string ignList = "IGNORADOS (Persistentes):\n";
            if (prefs.ignoredCount > 0) {
                for (uint8_t i = 0; i < prefs.ignoredCount && i < 8; i++) {
                    char iBuf[60];
                    snprintf(iBuf, sizeof(iBuf), "[%u] !%08x\n", (unsigned int)i, (unsigned int)prefs.ignoredNodes[i]);
                    ignList += iBuf;
                }
            } else {
                ignList += "NINGUNO";
            }
            enqueueResponse(replyDest, replyChannel, ignList, true, false, hops);
        }
        else {
            enqueueResponse(replyDest, replyChannel, usageAndState("ign"), true, false, hops);
        }
    }
    else if (cmd.rfind("set_chem", 0) == 0) {
#ifdef ARCH_ESP32
        // Port ESP32 (30/08): quimica/umbrales LPCOMP son nRF52 (Heltec sin LPCOMP)
        enqueueResponse(replyDest, replyChannel, "ERR: QUIMICA Y UMBRALES LPCOMP SOLO DISPONIBLES EN NRF52", true, false, hops);
        return;
#endif
        std::string arg = (cmd.length() > 8) ? cmd.substr(8) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_chem"), true, false, hops);
            return;
        }
        if (arg == "lipo") {
            prefs.chemistry = 0;
            prefs.vbat_cutoff = 3500;
            prefs.vwake_level = 3;
        } else if (arg == "nimh") {
            prefs.chemistry = 1;
            prefs.vbat_cutoff = 3400;
            prefs.vwake_level = 3;
        } else if (arg == "sodium") {
#if defined(HELTEC_T114)
            // Su LPCOMP fijo despierta a ~4.04 V y el sodio lleno da 3.95 V: dormiria para siempre.
            enqueueResponse(replyDest, replyChannel, "ERR: SODIUM NO COMPATIBLE, UMBRAL LPCOMP FIJO (4.04 V)", true, false, hops);
            return;
#endif
            // NAVARICO-V6 (cambio B): valores nuevos 3000/5. Ver installSurvivalBaseline() para el
            // porque (con 2600/1 el LPCOMP no tiene flanco de subida y el nodo no despierta nunca).
            // Van en CUATRO sitios a proposito; este es solo uno.
            prefs.chemistry = 2;
            prefs.vbat_cutoff = 3000;
            prefs.vwake_level = 5;
        } else if (arg == "lifepo4") {
#if defined(SEEED_SOLAR_NODE) || defined(SEEED_XIAO_NRF52840_KIT) || defined(HELTEC_T114)
            enqueueResponse(replyDest, replyChannel, "ERR: LIFEPO4 NO COMPATIBLE, UMBRAL LPCOMP FIJO", true, false, hops);
            return;
#else
            prefs.chemistry = 3;
            prefs.vbat_cutoff = 2800;
            prefs.vwake_level = 5;
#endif
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: QUIMICA INVALIDA (lipo/nimh/sodium/lifepo4)", true, false, hops);
            return;
        }
        saveResiliencePrefs();
        power->setChemistryProfile(prefs.chemistry);
        power->updateOcvCurve(prefs.vbat_cutoff);
        currentWakeLevel = prefs.vwake_level;
        enqueueResponse(replyDest, replyChannel, "OK: QUIMICA APLICADA (Persiste. ROLLBACK SOLO: nrf erase)", true, false, hops);
    }
    else if (cmd.rfind("set_vbat", 0) == 0) {
#ifdef ARCH_ESP32
        enqueueResponse(replyDest, replyChannel, "ERR: QUIMICA Y UMBRALES LPCOMP SOLO DISPONIBLES EN NRF52", true, false, hops);
        return;
#endif
        std::string arg = (cmd.length() > 8) ? cmd.substr(8) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_vbat"), true, false, hops);
            return;
        }
        const long val = navaNumArg(arg);
        if (val < 2400 || val > 3600) {
            enqueueResponse(replyDest, replyChannel, "ERR: RANGO INVALIDO (2400-3600 mV)", true, false, hops);
            return;
        }
        // NAVARICO-V6 (traspaso NavaTastic 15/09, cambio C): INVARIANTE. El corte tiene que quedar
        // ESTRICTAMENTE por debajo del umbral de despertar, o el nodo se duerme y no vuelve (el
        // LPCOMP despierta por flanco de subida: si la bateria ya esta por encima del umbral al
        // armarse, no hay flanco nunca). set_vwake YA validaba esto; set_vbat no validaba nada, o
        // sea que la invariante estaba exigida "a medias".
        //
        // Placas experimentales: el despertar se recalcula para cada corte, no hay nivel que comparar.
        // TRAMPA AL PORTAR (esto se hizo mal primero y hubo que corregirlo): NO comparar contra una
        // tabla nivel->mV duplicada, porque en las placas de umbral FIJO (Seed/Xiao ~3670 mV, T114
        // ~4040 mV) el NIVEL SE IGNORA y esa tabla rechazaria cortes fisicamente validos. Se usa el
        // accesor navaGetLpcompWakeMv(), que ya resuelve las placas fijas.
#ifndef NAVA_EXPERIMENTAL
        {
            const uint16_t wakeMv = navaGetLpcompWakeMv();
            // 100 mV de margen: el mismo que usa la histeresis del comparador.
            if (wakeMv > 0 && (uint32_t)val + 100 > (uint32_t)wakeMv) {
                char errBuf[160];
                snprintf(errBuf, sizeof(errBuf),
                         "ERR: CORTE %u mV NO VALE: debe quedar por debajo del umbral de despertar (%u mV). "
                         "Baja el corte, o sube el nivel con set_vwake",
                         (unsigned)val, (unsigned)wakeMv);
                enqueueResponse(replyDest, replyChannel, errBuf, true, false, hops);
                return;
            }
        }
#endif
        prefs.vbat_cutoff = (uint16_t)val;
        saveResiliencePrefs();
        power->updateOcvCurve(prefs.vbat_cutoff);
        enqueueResponse(replyDest, replyChannel, "OK: CORTE VBAT APLICADO (Persiste. ROLLBACK SOLO: nrf erase)", true, false, hops);
    }
    else if (cmd.rfind("set_vwake", 0) == 0) {
#ifdef NAVA_EXPERIMENTAL
        enqueueResponse(replyDest, replyChannel, "INFO: EN ESTA PLACA EL DESPERTAR ES AUTOMATICO. VER: /nava batsleep", true, false, hops);
        return;
#endif
#ifdef ARCH_ESP32
        enqueueResponse(replyDest, replyChannel, "ERR: QUIMICA Y UMBRALES LPCOMP SOLO DISPONIBLES EN NRF52", true, false, hops);
        return;
#endif
        std::string arg = (cmd.length() > 9) ? cmd.substr(9) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_vwake"), true, false, hops);
            return;
        }
        const long lvl = navaNumArg(arg);
        if (lvl < 1 || lvl > 5) {
            enqueueResponse(replyDest, replyChannel, "ERR: NIVEL INVALIDO (1-5)", true, false, hops);
            return;
        }
        // NAVARICO-V6 (traspaso NavaTastic 15/09, cambio C): AQUI HABIA UNA TABLA NIVEL->mV
        // DUPLICADA, y es un error en las placas de umbral FIJO (Seed/Xiao ~3670 mV, T114
        // ~4040 mV): en ellas el NIVEL SE IGNORA (getActiveLpcompThreshold() devuelve el umbral de
        // fabrica y currentWakeLevel no se usa), asi que la tabla comparaba contra un valor que la
        // placa no aplica y RECHAZABA cortes fisicamente validos. Ademas el mensaje mandaba "sube el
        // nivel", que en esas placas no habria cambiado nada.
        // Se usa navaGetLpcompWakeMv(), que es UNICO accesor que ya resuelve las placas fijas.
        // El nivel se valida aparte (1-5) y se guarda igual: en las de umbral variable si manda.
        // El umbral del nivel PEDIDO: con el del nivel actual se aceptaba un nivel que no despierta nunca.
        const uint16_t wakeMv = navaLpcompWakeMvFor((uint8_t)lvl);
        if (wakeMv == 0) {
            enqueueResponse(replyDest, replyChannel, "ERR: ESTA PLACA NO TIENE DESPERTAR POR BATERIA", true, false, hops);
            return;
        }
        if ((uint32_t)prefs.vbat_cutoff + 100 > wakeMv) { // mismo margen que set_vbat
            char err[160];
            snprintf(err, sizeof(err),
                     "ERR: DESPERTAR A %umV NO SUPERA EN 100 EL CORTE (%umV). Baja el corte con set_vbat, o sube el "
                     "nivel de despertar",
                     (unsigned)wakeMv, (unsigned int)prefs.vbat_cutoff);
            enqueueResponse(replyDest, replyChannel, err, true, false, hops);
            return;
        }
        prefs.vwake_level = (uint8_t)lvl;
        saveResiliencePrefs();
        currentWakeLevel = (uint8_t)lvl;
        enqueueResponse(replyDest, replyChannel, "OK: NIVEL VWAKE APLICADO (Persiste. ROLLBACK SOLO: nrf erase)", true, false, hops);
    }
    else if (cmd.rfind("storm", 0) == 0) {
#ifdef ARCH_NRF52
        // NAVARICO-V6 (24/09/2026): LA HIBERNACION YA ESTA PORTADA. timedSystemSleepSeconds() duerme la
        // radio, BLE, pantalla y (si la placa lo tiene) la alimentacion del modulo E22P, cuenta con RTC2
        // en bloques de 500 s y reinicia al cumplirse el tiempo. Portado de NavaTastic V5.3, que lo tenia
        // probado en campo. NO se usa sd_power_system_off(): System OFF no despierta por temporizador.
        std::string arg = (cmd.length() > 5) ? cmd.substr(5) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg == "test1") {
            stormSeconds = 60;
            enqueueResponse(replyDest, replyChannel, "OK: HIBERNACION TEST 1 MIN (tras vaciar cola)", true, false, hops);
            deferredAction = NAVA_DEFERRED_STORM;
            preRebootArmed = false;
        } else if (arg == "test2") {
            stormSeconds = 120;
            enqueueResponse(replyDest, replyChannel, "OK: HIBERNACION TEST 2 MIN (tras vaciar cola)", true, false, hops);
            deferredAction = NAVA_DEFERRED_STORM;
            preRebootArmed = false;
        } else if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("storm"), true, false, hops);
        } else {
            const long hours = navaNumArg(arg);
            if (hours >= 1 && hours <= 720) {
                stormSeconds = hours * 3600;
                char sBuf[80];
                snprintf(sBuf, sizeof(sBuf), "OK: MODO TORMENTA %lu HORAS (tras vaciar cola)", (unsigned long)hours);
                enqueueResponse(replyDest, replyChannel, sBuf, true, false, hops);
                deferredAction = NAVA_DEFERRED_STORM;
                preRebootArmed = false;
            } else {
                enqueueResponse(replyDest, replyChannel, "ERR: HORAS INVALIDAS (1-720)", true, false, hops);
            }
        }
#else
        // Port ESP32 (29/08): el modo tormenta (hibernacion RTC2) es solo nRF52
        enqueueResponse(replyDest, replyChannel, "ERR: STORM SOLO DISPONIBLE EN NRF52", true, false, hops);
#endif
    }
    else if (cmd == "txoff") {
        enqueueResponse(replyDest, replyChannel, "OK: TX APAGADO (tras vaciar cola. Persiste. ROLLBACK SOLO: nrf erase)", true, false, hops);
        // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
        savePendingAction(NAVA_DEFERRED_TXOFF);
        deferredAction = NAVA_DEFERRED_TXOFF;
        preRebootArmed = false;
    }
    else if (cmd == "txon") {
        if (deferredAction == NAVA_DEFERRED_TXOFF) { // un txoff aun armado apagaba la radio despues del OK
            deferredAction = NAVA_DEFERRED_NONE;
            preRebootArmed = false;
            clearPendingAction();
        }
        config.lora.tx_enabled = true;
        prefs.tx_disabled = 0;
        saveResiliencePrefs();
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        enqueueResponse(replyDest, replyChannel, "OK: TX LORA REACTIVADO", true, false, hops);
    }
    else if (cmd.rfind("ble", 0) == 0) {
#ifdef ARCH_ESP32
        // Port ESP32 (30/08): el BLE no se puede forzar (stub setBleForceDisabled no-op)
        enqueueResponse(replyDest, replyChannel, "ERR: GESTION BLE SOLO DISPONIBLE EN NRF52", true, false, hops);
        return;
#endif
        std::string arg = (cmd.length() > 3) ? cmd.substr(3) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg == "on") {
            prefs.ble_disabled = 0;
            saveResiliencePrefs();
            config.bluetooth.enabled = true;
            setBleForceDisabled(false);
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            enqueueResponse(replyDest, replyChannel, "OK: BLE ACTIVADO (REQUIERE REINICIO)", true, false, hops);
        } else if (arg == "off") {
            prefs.ble_disabled = 1;
            saveResiliencePrefs();
            config.bluetooth.enabled = false;
            setBleForceDisabled(true);
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            enqueueResponse(replyDest, replyChannel, "OK: BLE APAGADO (Persiste. ROLLBACK SOLO: nrf erase)", true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, usageAndState("ble"), true, false, hops);
        }
    }
    else if (cmd.rfind("msg", 0) == 0) {
        std::string msgStr = (cmd.length() > 3) ? cmd.substr(3) : "";
        while (!msgStr.empty() && (msgStr.front() == ' ' || msgStr.front() == '"')) msgStr.erase(0, 1);
        while (!msgStr.empty() && (msgStr.back() == ' ' || msgStr.back() == '"')) msgStr.pop_back();
        if (msgStr.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("msg"), true, false, hops);
            return;
        }
        enqueueResponse(NODENUM_BROADCAST, 0, msgStr, true, false, hops);
        enqueueResponse(replyDest, replyChannel, "OK: MENSAJE DIFUNDIDO EN CANAL 0", true, false, hops);
    }
    else if (cmd == "bell") {
        playComboTune();
        enqueueResponse(replyDest, replyChannel, config.device.buzzer_gpio ? "OK: TONO DE ALARMA EMITIDO" : "ERR: ESTA PLACA NO TIENE ZUMBADOR", true, false, hops);
    }
    else if (cmd == "pos") {
        // NAVARICO-V6 (24/09/2026): 2.8 hizo la POSICION opt-in por canal y con precision 0
        // allocPositionPacket() devuelve nullptr SIN EMITIR NADA. Antes el comando llamaba a
        // sendOurPosition(dest, true) con el canal por defecto 0, asi que en los 16 perfiles (que no
        // tienen precision de posicion en ningun canal) contestaba "OK: POSICION ENVIADA" y NO salia
        // ni un paquete. En V5.3 si emitia: en 2.7.26 la precision solo TRUNCABA, no bloqueaba.
        // Arreglo: resolver el canal de posicion (el que tenga comparticion activada) y, si no hay
        // ninguno, emitir por el canal indicado con precision 14 (~1 km, el valor que los propios
        // perfiles traen escrito y comentado). Es una ACCION PEDIDA A PROPOSITO por el operador, no
        // emision automatica: la emision periodica sigue dependiendo de la compuerta de 2.8.
#if !MESHTASTIC_EXCLUDE_GPS
        if (positionModule) {
            uint8_t posChan = 0;
            if (!findPositionChannel(posChan)) {
                posChan = (replyChannel < channels.getNumChannels()) ? replyChannel : 0;
            }
            uint32_t posPrec = getPositionPrecisionForChannel(posChan);
            if (posPrec == 0) {
                posPrec = NAVA_POS_PRECISION_FORZADA;
            }
            // 2.8.1: sendOurPosition() devuelve SI el router acepto el paquete. Antes se ignoraba y
            // este comando respondia "OK" aunque no saliera nada (sin posicion fresca desde el
            // arranque, cola de TX llena o corte por duty cycle). Un comando que miente es peor que
            // uno que falla: el operador se queda esperando una posicion que nunca llega.
            const bool posEnviada = positionModule->sendOurPosition(NODENUM_BROADCAST, true, posChan, posPrec);
            char posBuf[150];
            if (posEnviada) {
                snprintf(posBuf, sizeof(posBuf),
                         "OK: POSICION ENVIADA (canal %u, precision %u). Si el canal no tiene posicion "
                         "activada se usa precision 14 por defecto",
                         (unsigned)posChan, (unsigned)posPrec);
            } else {
                snprintf(posBuf, sizeof(posBuf),
                         "ERR: NO SE ENVIO (canal %u, precision %u): sin posicion fresca desde el arranque, "
                         "cola de TX llena o corte por duty cycle",
                         (unsigned)posChan, (unsigned)posPrec);
            }
            enqueueResponse(replyDest, replyChannel, posBuf, true, false, hops);
        } else
#endif
        {
            enqueueResponse(replyDest, replyChannel, "ERR: MODULO POSICION NO ACTIVO", true, false, hops);
        }
    }
    else if (cmd == "nodeinfo") {
        if (nodeInfoModule) {
            // 2.8.1: sendOurNodeInfo() tambien devuelve si el envio salio. Mismo motivo que en `pos`.
            if (nodeInfoModule->sendOurNodeInfo(NODENUM_BROADCAST))
                enqueueResponse(replyDest, replyChannel, "OK: NODEINFO ENVIADO", true, false, hops);
            else
                enqueueResponse(replyDest, replyChannel,
                                "ERR: NO SE ENVIO LA BALIZA (cola de TX llena o corte por duty cycle)", true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: MODULO NODEINFO NO ACTIVO", true, false, hops);
        }
    }
    else if (cmd == "sendtel") {
#if !MESHTASTIC_EXCLUDE_ENVIRONMENTAL_SENSOR
        if (environmentTelemetryModule) {
            const bool sent = environmentTelemetryModule->sendTelemetry(NODENUM_BROADCAST);
            enqueueResponse(replyDest, replyChannel, sent ? "OK: TELEMETRIA AMBIENTAL ENVIADA" : "ERR: SIN LECTURA DE SENSORES, NO SE ENVIO",
                            true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: TELEMETRIA NO ACTIVA", true, false, hops);
        }
#else
        enqueueResponse(replyDest, replyChannel, "ERR: TELEMETRIA EXCLUIDA EN FIRMWARE", true, false, hops);
#endif
    }
    else if (cmd.rfind("set_name", 0) == 0) {
        std::string arg = (cmd.length() > 8) ? cmd.substr(8) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_name"), true, false, hops);
            return;
        }

        // Subcomando flush / clear / reset para volver al comportamiento natural de la app
        if (strcasecmp(arg.c_str(), "flush") == 0 || strcasecmp(arg.c_str(), "clear") == 0 || strcasecmp(arg.c_str(), "reset") == 0) {
            memset(prefs.custom_long_name, 0, sizeof(prefs.custom_long_name));
            memset(prefs.custom_short_name, 0, sizeof(prefs.custom_short_name));
            prefs.reserved = NAV_NAME_SRC_LEGACY;
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: NOMBRE PERSISTENTE BORRADO (MODO NATURAL)", true, false, hops);
            return;
        }

        size_t q1 = arg.find('"');
        size_t q2 = (q1 != std::string::npos) ? arg.find('"', q1 + 1) : std::string::npos;
        size_t q3 = (q2 != std::string::npos) ? arg.find('"', q2 + 1) : std::string::npos;
        size_t q4 = (q3 != std::string::npos) ? arg.find('"', q3 + 1) : std::string::npos;
        if (q1 != std::string::npos && q2 != std::string::npos && q3 != std::string::npos && q4 != std::string::npos) {
            std::string longN = arg.substr(q1 + 1, q2 - q1 - 1);
            std::string shortN = arg.substr(q3 + 1, q4 - q3 - 1);
            if (longN.empty() || shortN.empty()) {
                enqueueResponse(replyDest, replyChannel, "ERR: EL NOMBRE NO PUEDE IR VACIO", true, false, hops);
                return;
            }
            strncpy(owner.long_name, longN.c_str(), sizeof(owner.long_name) - 1);
            strncpy(owner.short_name, shortN.c_str(), sizeof(owner.short_name) - 1);
            owner.long_name[sizeof(owner.long_name) - 1] = '\0';
            owner.short_name[sizeof(owner.short_name) - 1] = '\0';
            // NAVARICO-V6 (D7): mismo recorte que en el arranque. La 2.8 solo guarda 24 bytes de
            // nombre en el nodo; sin esto, un set_name largo rompe el empaquetado de NodeInfo.
            clampLongName(owner.long_name, sizeof(owner.long_name));
            sanitizeUtf8(owner.short_name, sizeof(owner.short_name)); // el recorte a 4 bytes puede partir una tilde

            // Guardar en resilience.bin como hardcodeo persistente:
            strncpy(prefs.custom_long_name, owner.long_name, sizeof(prefs.custom_long_name) - 1);
            strncpy(prefs.custom_short_name, owner.short_name, sizeof(prefs.custom_short_name) - 1);
            prefs.custom_long_name[sizeof(prefs.custom_long_name) - 1] = '\0';
            prefs.custom_short_name[sizeof(prefs.custom_short_name) - 1] = '\0';
            prefs.reserved = NAV_NAME_SRC_HARDCODE; // protegido: solo flush lo libera
            saveResiliencePrefs();

            // Sincronizar en NodeDB local y persistir ambos segmentos:
            nodeDB->updateUser(nodeDB->getNodeNum(), owner);
            nodeDB->saveToDisk(SEGMENT_DEVICESTATE | SEGMENT_NODEDATABASE);

            // Forzar emisión inmediata del nuevo NodeInfo a la red:
            if (service) {
                service->reloadOwner(true);
            }
            enqueueResponse(replyDest, replyChannel, "OK: NOMBRE HARDCODEADO EN RESILIENCIA", true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: FORMATO set_name \"Largo\" \"Corto\" (o flush)", true, false, hops);
        }
    }
    else if (cmd.rfind("set_role", 0) == 0) {
        std::string arg = (cmd.length() > 8) ? cmd.substr(8) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_role"), true, false, hops);
            return;
        }
        if (arg == "client") {
            config.device.role = meshtastic_Config_DeviceConfig_Role_CLIENT;
            prefs.role = meshtastic_Config_DeviceConfig_Role_CLIENT;
        } else if (arg == "mute") {
            config.device.role = meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE;
            prefs.role = meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE;
        } else if (arg == "router") {
            config.device.role = meshtastic_Config_DeviceConfig_Role_ROUTER;
            prefs.role = meshtastic_Config_DeviceConfig_Role_ROUTER;
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: ROL INVALIDO (client/mute/router)", true, false, hops);
            return;
        }
        // NAVARICO NAV9 (R4): ya NO se llaman los defaults del rol en caliente (72h/
        // LOCAL_ONLY/neighbor son de rescate; solo la instalacion de fabrica los aplica).
        owner.role = config.device.role;
        owner.is_unmessagable = false;
        owner.has_is_unmessagable = true;
        nodeDB->updateUser(nodeDB->getNodeNum(), owner);
        nodeDB->saveToDisk(SEGMENT_CONFIG | SEGMENT_DEVICESTATE | SEGMENT_NODEDATABASE);
        saveResiliencePrefs();
        if (service) {
            service->reloadOwner(true);
        }
        enqueueResponse(replyDest, replyChannel, "OK: ROL CAMBIADO (persiste a factory reset)", true, false, hops);
    }
    else if (cmd.rfind("set_rebroadcast", 0) == 0) {
        std::string arg = (cmd.length() > 15) ? cmd.substr(15) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_rebroadcast"), true, false, hops);
            return;
        }
        int val = -1;
        // Fix I17 (29/08): mapeo al enum REAL del protobuf (ALL=0, ALL_SKIP_DECODING=1,
        // LOCAL_ONLY=2, KNOWN_ONLY=3, NONE=4, CORE_PORTNUMS_ONLY=5) — antes local/known/core
        // escribian valores desplazados (local->ALL_SKIP_DECODING, known->LOCAL_ONLY...)
        if (arg == "all") val = meshtastic_Config_DeviceConfig_RebroadcastMode_ALL;
        else if (arg == "local" || arg == "local_only") val = meshtastic_Config_DeviceConfig_RebroadcastMode_LOCAL_ONLY;
        else if (arg == "known" || arg == "known_only") val = meshtastic_Config_DeviceConfig_RebroadcastMode_KNOWN_ONLY;
        else if (arg == "core" || arg == "core_portnums_only") val = meshtastic_Config_DeviceConfig_RebroadcastMode_CORE_PORTNUMS_ONLY;
        else if (arg == "none") val = meshtastic_Config_DeviceConfig_RebroadcastMode_NONE;
        if (val < 0) {
            enqueueResponse(replyDest, replyChannel, "ERR: USO: set_rebroadcast [all|local|known|core|none]", true, false, hops);
            return;
        }
        if (val == meshtastic_Config_DeviceConfig_RebroadcastMode_NONE &&
            (config.device.role == meshtastic_Config_DeviceConfig_Role_ROUTER ||
             config.device.role == meshtastic_Config_DeviceConfig_Role_ROUTER_LATE)) {
            enqueueResponse(replyDest, replyChannel, "ERR: NONE NO PERMITIDO EN ROL ROUTER (como la App oficial)", true, false, hops);
            return;
        }
        config.device.rebroadcast_mode = (meshtastic_Config_DeviceConfig_RebroadcastMode)val;
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        syncRebroadcastModeFromConfig();
        const char *rbNames[] = {"ALL", "ALL_SKIP_DECODING", "LOCAL_ONLY", "KNOWN_ONLY", "NONE", "CORE_PORTNUMS_ONLY"};
        char rbOk[96];
        snprintf(rbOk, sizeof(rbOk), "OK: REBROADCAST %s (Persiste)", rbNames[val]);
        enqueueResponse(replyDest, replyChannel, rbOk, true, false, hops);
    }
    else if (cmd.rfind("set_mqtt", 0) == 0) {
        std::string arg = (cmd.length() > 8) ? cmd.substr(8) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg == "on") {
            moduleConfig.mqtt.enabled = true;
            nodeDB->saveToDisk(SEGMENT_MODULECONFIG);
            enqueueResponse(replyDest, replyChannel, "OK: MQTT ON", true, false, hops);
        } else if (arg == "off") {
            moduleConfig.mqtt.enabled = false;
            nodeDB->saveToDisk(SEGMENT_MODULECONFIG);
            enqueueResponse(replyDest, replyChannel, "OK: MQTT OFF", true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_mqtt"), true, false, hops);
        }
    }
    else if (cmd.rfind("set_tz", 0) == 0) {
        std::string arg = (cmd.length() > 6) ? cmd.substr(6) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_tz"), true, false, hops);
            return;
        }
        strncpy(config.device.tzdef, arg.c_str(), sizeof(config.device.tzdef) - 1);
        setenv("TZ", config.device.tzdef, 1);
        tzset();
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        enqueueResponse(replyDest, replyChannel, "OK: ZONA HORARIA APLICADA", true, false, hops);
    }
    else if (cmd.rfind("set_hops", 0) == 0) {
        std::string arg = (cmd.length() > 8) ? cmd.substr(8) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_hops"), true, false, hops);
            return;
        }
        const long h = navaNumArg(arg);
        if (h >= 1 && h <= 7) {
            config.lora.hop_limit = (uint8_t)h;
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            enqueueResponse(replyDest, replyChannel, "OK: LIMITE DE SALTOS APLICADO", true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, "ERR: SALTOS INVALIDOS (1-7)", true, false, hops);
        }
    }
    else if (cmd.rfind("set_txpower", 0) == 0) {
        std::string arg = (cmd.length() > 11) ? cmd.substr(11) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg.empty()) {
            enqueueResponse(replyDest, replyChannel, usageAndState("set_txpower"), true, false, hops);
            return;
        }
        // V5.3 (bloque 2): el rango util de potencias REALES es -5..-1 y 1..tope (la radio admite desde
        // -9; se deja margen). El 0 NO se acepta escrito como numero porque en el protocolo significa
        // "por defecto de la region", que en la practica es la potencia MAXIMA: para eso esta la palabra
        // "auto", que guarda el maximo de ESTA placa como un numero real (asi el estado nunca miente).
        bool esAuto = (strcasecmp(arg.c_str(), "auto") == 0 || strcasecmp(arg.c_str(), "max") == 0 ||
                       strcasecmp(arg.c_str(), "def") == 0 || strcasecmp(arg.c_str(), "default") == 0);
        int p = 0;
        if (esAuto) {
            p = NAVA_MAX_TX;
        } else {
            char *fin = nullptr;
            long v = strtol(arg.c_str(), &fin, 10);
            if (fin == arg.c_str() || *fin != '\0') {
                char errBuf[120];
                snprintf(errBuf, sizeof(errBuf), "ERR: VALOR NO VALIDO. USA -5..-1, 1-%d O auto", NAVA_MAX_TX);
                enqueueResponse(replyDest, replyChannel, errBuf, true, false, hops);
                return;
            }
            if (v == 0) {
                char errBuf[140];
                snprintf(errBuf, sizeof(errBuf),
                         "ERR: EL 0 ES EL DEFECTO DE LA REGION (LA MAXIMA). USA -5..-1, 1-%d O auto", NAVA_MAX_TX);
                enqueueResponse(replyDest, replyChannel, errBuf, true, false, hops);
                return;
            }
            // V5.3: el rango se comprueba sobre el valor LARGO, antes de estrecharlo a int, para que un
            // numero enorme no se convierta en un valor valido al truncarse.
            if (v < -5 || v > NAVA_MAX_TX) {
                char errBuf[120];
                snprintf(errBuf, sizeof(errBuf), "ERR: POTENCIA INVALIDA (-5..-1 O 1-%d dBm)", NAVA_MAX_TX);
                enqueueResponse(replyDest, replyChannel, errBuf, true, false, hops);
                return;
            }
            p = (int)v;
        }
        // NAVARICO-V6 (traspaso NavaTastic 15/09, cambio D): este comando escribia config.lora.tx_power
        // y guardaba config, pero NUNCA prefs.lora_tx_power. Al arrancar, applyPersistedLoraConfig()
        // reinyecta ese valor desde /resilience.bin y REVERTIA el cambio: el comando respondia OK y el
        // ajuste desaparecia al reiniciar. Ahora escribe tambien el respaldo, igual que ya hacia set_lora.
        int previa = config.lora.tx_power;
        config.lora.tx_power = p;
        prefs.lora_tx_power = p;
        saveResiliencePrefs();
        nodeDB->saveToDisk(SEGMENT_CONFIG);
        char valorTxt[48];
        if (esAuto)
            snprintf(valorTxt, sizeof(valorTxt), "AL MAXIMO DE ESTA PLACA (%ddBm)", p);
        else
            snprintf(valorTxt, sizeof(valorTxt), "%ddBm", p);
        char respBuf[120];
        if (p == previa) {
            // V5.3: la radio ya esta en ese valor: se sincroniza el respaldo y NO se reinicia
            snprintf(respBuf, sizeof(respBuf), "OK: POTENCIA TX %s (SIN CAMBIOS, sin reinicio)", valorTxt);
            enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
            return;
        }
        logEvent("SET_TXPOWER %d", p);
        // V5.3: la potencia entra en la radio al INICIALIZARLA, asi que el cambio se aplica con el
        // reinicio diferido (mismo camino que set_preset). Antes decia APLICADA y no aplicaba nada:
        // el nodo seguia emitiendo con la potencia anterior y el estado leia el valor guardado.
        snprintf(respBuf, sizeof(respBuf), "OK: POTENCIA TX %s GUARDADA (Reinicio diferido)", valorTxt);
        enqueueResponse(replyDest, replyChannel, respBuf, true, false, hops);
        // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
        savePendingAction(NAVA_DEFERRED_LORA_CHANGE);
        deferredAction = NAVA_DEFERRED_LORA_CHANGE;
        preRebootArmed = false;
    }
    else if (cmd.rfind("sleepmsg", 0) == 0) {
        std::string arg = (cmd.length() > 8) ? cmd.substr(8) : "";
        while (!arg.empty() && arg.front() == ' ') arg.erase(0, 1);
        if (arg == "on" || arg == "1") {
            prefs.sleepMsgs = 1;
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: AVISOS DE SUENO ACTIVADOS (ON)", true, false, hops);
        } else if (arg == "off" || arg == "0") {
            prefs.sleepMsgs = 0;
            saveResiliencePrefs();
            enqueueResponse(replyDest, replyChannel, "OK: AVISOS DE SUENO DESACTIVADOS (OFF)", true, false, hops);
        } else {
            enqueueResponse(replyDest, replyChannel, usageAndState("sleepmsg"), true, false, hops);
        }
    }
    else if (cmd == "db_purge") {
        uint32_t total = nodeDB->getNumMeshNodes();
        uint32_t purged = 0;
        for (int i = (int)total - 1; i >= 0; i--) {
            const meshtastic_NodeInfoLite *node = nodeDB->getMeshNodeByIndex(i);
            if (node && !nodeInfoLiteIsFavorite(node) && !nodeDB->isAdminNode(*node) && node->num != nodeDB->getNodeNum()) {
                nodeDB->removeNodeByNum(node->num, false);
                purged++;
            }
        }
        if (purged) nodeDB->saveToDisk(SEGMENT_NODEDATABASE); // UNA escritura, no una por nodo
        char bBuf[80];
        snprintf(bBuf, sizeof(bBuf), "OK: %u NODOS EXPULSADOS DE RAM", (unsigned int)purged);
        enqueueResponse(replyDest, replyChannel, bBuf, true, false, hops);
    }
    else if (cmd == "db_clear") {
        // Se borra tras vaciar la cola: antes se perdia la clave del admin y la respuesta no iba cifrada.
        dbClearPending = true;
        enqueueResponse(replyDest, replyChannel, "OK: BASE DE DATOS: SE PURGA POR COMPLETO", true, false, hops);
    }
    else if (cmd == "reboot") {
        enqueueResponse(replyDest, replyChannel, "OK: REINICIANDO (tras vaciar cola...)", true, false, hops);
        // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
        savePendingAction(NAVA_DEFERRED_REBOOT);
        deferredAction = NAVA_DEFERRED_REBOOT;
        preRebootArmed = false;
    }
    else if (cmd == "factory_reset") {
        enqueueResponse(replyDest, replyChannel, "OK: RESET DE FABRICA PROGRAMADO (tras vaciar cola...)", true, false, hops);
        // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
        savePendingAction(NAVA_DEFERRED_FACTORY_RESET);
        deferredAction = NAVA_DEFERRED_FACTORY_RESET;
        preRebootArmed = false;
    }
    else if (cmd.rfind("full_reset", 0) == 0) {
        std::string arg = (cmd.length() > 10) ? cmd.substr(10) : "";
        while (!arg.empty() && (arg.front() == ' ' || arg.front() == '\t')) arg.erase(0, 1);
        // Auditoria 26/08: comparacion sin distinguir mayusculas (strcasecmp) - el bucle de
        // minusculizacion solo cubre 15 chars y "full_reset CONFIRM" (18) quedaba como "confIRM"
        if (strcasecmp(arg.c_str(), "confirm") != 0) {
            enqueueResponse(replyDest, replyChannel, "ERR: COMANDO DESTRUCTIVO. Requiere: /nava full_reset CONFIRM", true, false, hops);
            return;
        }
        enqueueResponse(replyDest, replyChannel, "OK: RESET COMPLETO PROGRAMADO (PKI conservado, tras vaciar cola...)", true, false, hops);
        // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
        savePendingAction(NAVA_DEFERRED_FULL_RESET);
        deferredAction = NAVA_DEFERRED_FULL_RESET;
        preRebootArmed = false;
    }
    else if (cmd.rfind("wipe", 0) == 0) {
        std::string arg = (cmd.length() > 4) ? cmd.substr(4) : "";
        while (!arg.empty() && (arg.front() == ' ' || arg.front() == '\t')) arg.erase(0, 1);
        // Auditoria 26/08: strcasecmp (ver full_reset)
        if (strcasecmp(arg.c_str(), "confirm") != 0) {
            enqueueResponse(replyDest, replyChannel, "ERR: COMANDO DESTRUCTIVO. Requiere: /nava wipe CONFIRM", true, false, hops);
            return;
        }
        enqueueResponse(replyDest, replyChannel, "OK: WIPE PROGRAMADO (par PKI nuevo al reiniciar, tras vaciar cola...)", true, false, hops);
        // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
        savePendingAction(NAVA_DEFERRED_WIPE);
        deferredAction = NAVA_DEFERRED_WIPE;
        preRebootArmed = false;
    }
    else if (cmd == "admin_ls") {
        std::string out = "CLAVES ADMIN CONFIG (base64):\n";
        meshtastic_Config_SecurityConfig &sec = config.security;
        for (pb_size_t i = 0; i < 3; i++) {
            char line[100];
            if (i < sec.admin_key_count && sec.admin_key[i].size > 0) {
                std::string b64 = base64Encode(sec.admin_key[i].bytes, sec.admin_key[i].size);
                snprintf(line, sizeof(line), "[%d] %s (%uB)\n", i, b64.c_str(), (unsigned int)sec.admin_key[i].size);
            } else {
                snprintf(line, sizeof(line), "[%d] (vacio)\n", i);
            }
            out += line;
        }
        enqueueResponse(replyDest, replyChannel, out, true, false, hops);
    }
    else if (cmd == "keys_ls") {
        std::string out = "CLAVES ADMIN PERSISTIDAS (base64):\n";
        char line[100];
        if (!navaKeyIsEmpty(prefs.keySlot0Own)) {
            std::string b64 = base64Encode(prefs.keySlot0Own, 32);
            snprintf(line, sizeof(line), "[S0 propia] %s (32B)\n", b64.c_str());
        } else {
            snprintf(line, sizeof(line), "[S0 propia] (sin fijar -> fabrica)\n");
        }
        out += line;
        if (!navaKeyIsEmpty(prefs.keySlot1)) {
            std::string b64 = base64Encode(prefs.keySlot1, 32);
            snprintf(line, sizeof(line), "[Slot 1]    %s (32B)\n", b64.c_str());
        } else {
            snprintf(line, sizeof(line), "[Slot 1]    (vacio)\n");
        }
        out += line;
        if (!navaKeyIsEmpty(prefs.keySlot2)) {
            std::string b64 = base64Encode(prefs.keySlot2, 32);
            snprintf(line, sizeof(line), "[Slot 2]    %s (32B)", b64.c_str());
        } else {
            snprintf(line, sizeof(line), "[Slot 2]    (vacio)");
        }
        out += line;
        enqueueResponse(replyDest, replyChannel, out, true, false, hops);
    }
    else if (cmd == "keys_clear") {
        enqueueResponse(replyDest, replyChannel, "OK: CLAVES PERSISTIDAS BORRADAS (tras vaciar cola...)", true, false, hops);
        // D-7: persistir la orden antes de armarla (sobrevive a reinicio, a otro comando y a un corte)
        savePendingAction(NAVA_DEFERRED_KEYS_CLEAR);
        deferredAction = NAVA_DEFERRED_KEYS_CLEAR;
        preRebootArmed = false;
    }
    else {
        enqueueResponse(replyDest, replyChannel, "ERR: COMANDO DESCONOCIDO", true, false, hops);
    }
}

int32_t NavaCLIModule::runOnce()
{
    // D-7 (15/09/2026): recuperar UNA VEZ la orden diferida que quedo pendiente en disco. Se hace
    // aqui, de forma perezosa, y no en el constructor, para que el sistema este ya inicializado
    // (radio y cola de respuestas) cuando la orden se re-arme y se ejecute.
    if (!pendingLoaded) {
        pendingLoaded = true;
        navaRelay::load();
        loadPendingAction();
    }

    relayTick();

    // V2: reconciliar el listado persistente de auto-favoritos con los routers directos
    reconcileAutoFavs();

    // Actualizar métricas de stats en RAM
    uint16_t curBat = powerStatus->getBatteryVoltageMv();
    if (curBat > 1000 && curBat < statsMinBattMv) {
        statsMinBattMv = curBat;
    }
#ifdef NRF52840_XXAA
    int32_t tempRaw = 0;
    if (sd_temp_get(&tempRaw) == NRF_SUCCESS) {
        float curTemp = tempRaw / 4.0f;
        if (curTemp < statsMinTemp) statsMinTemp = curTemp;
        if (curTemp > statsMaxTemp) statsMaxTemp = curTemp;
    }
#endif

    // Ráfaga periódica de prueba RF (test_tx)
    // Con la cola vacia: si no, cada baliza espera los 12 s entre fragmentos y no salia 1 por segundo
    if (testTxCountRemaining > 0 && responseQueue.empty() && (int32_t)(millis() - testTxNextMs) >= 0) {
        uint8_t targetChan = prefs.cliChannelSlot;
        if (targetChan < 1 || targetChan > 7) targetChan = 1;
        enqueueResponse(NODENUM_BROADCAST, targetChan, "TEST TX BEACON", true, true);
        testTxCountRemaining--;
        testTxNextMs = millis() + 1000;
    }

    // Primer tick tras el boot
    if (!firstRunDone) {
        firstRunDone = true;
        // NAVARICO NAV9: Despliegue de primera instalacion. Si /resilience.bin no existia
        // (nodo con firmware ajeno o catastrofe), installSurvivalBaseline lo creo con
        // deploy_done=0: aplicar las Buenas Practicas COMPLETAS (factory reset de config
        // conservando el par PKI) y respetar las claves admin del dueno si las hubiera.
        if (prefs.deploy_done == 0) {
            LOG_WARN("NavaCLI: Primera instalacion detectada. Desplegando Buenas Practicas NavaTastic...");
            meshtastic_Config_SecurityConfig ownerSecurity = config.security;
            bool hadOwnerKeys = false;
            for (pb_size_t i = 0; i < ownerSecurity.admin_key_count && i < 3; i++) {
                if (ownerSecurity.admin_key[i].size == 32 && navaKeyIsValid(ownerSecurity.admin_key[i].bytes)) {
                    hadOwnerKeys = true;
                    break;
                }
            }
            // Despliega: SFNarrow, canal Navadmin, rol del perfil, claves de fabrica,
            // 72h nodeinfo/pos, 12h telem, LOCAL_ONLY (defaults de rescate).
            // NAVARICO V5.1: conservar el nombre REAL previo (no el de fabrica) a traves del
            // despliegue (mismo patron que las claves admin). Vive en /prefs en modo natural:
            // la app lo gestiona; un factory reset futuro lo devuelve al nombre de fabrica.
            char migratedLong[40] = {0};
            char migratedShort[5] = {0};
            bool haveMigratedName = false;
            if (owner.long_name[0] != '\0' && !navaNameIsFactoryDefault(owner.long_name)) {
                strncpy(migratedLong, owner.long_name, sizeof(migratedLong) - 1);
                if (owner.short_name[0] != '\0') strncpy(migratedShort, owner.short_name, sizeof(migratedShort) - 1);
                haveMigratedName = true;
            }
#ifdef ARCH_ESP32
            // NAVARICO I20 (30/08): en ESP32 el factoryReset (rmDir /prefs) cuelga la
            // primera escritura LittleFS posterior (MessageStore::clearAllMessages) con
            // loopTask bloqueado -> WDT reboot en bucle. applyProfileDefaults sobrescribe
            // los ficheros con los defaults del perfil (mismo resultado, escrituras
            // normales que funcionan). nRF52 conserva el factoryReset (verificado en banco).
            LOG_WARN("NavaCLI: deploy ESP32: aplicando defaults de perfil sin rmDir");
            nodeDB->applyProfileDefaults(true); // conserva el par PKI
#else
            nodeDB->factoryReset(false);
#endif
            if (hadOwnerKeys) {
                // Respetar las claves del dueno (sin inyectar MasterNode si ya tiene)
                config.security = ownerSecurity;
                nodeDB->saveToDisk(SEGMENT_CONFIG);
                syncAdminKeysFromConfig(); // persistirlas en el fichero NAV9 nuevo (F20)
                LOG_INFO("NavaCLI: Claves admin del dueno respetadas (%u) tras el despliegue",
                         (unsigned int)ownerSecurity.admin_key_count);
            }
            if (haveMigratedName) {
                memset(owner.long_name, 0, sizeof(owner.long_name));
                strncpy(owner.long_name, migratedLong, sizeof(owner.long_name) - 1);
                memset(owner.short_name, 0, sizeof(owner.short_name));
                if (migratedShort[0] != '\0') strncpy(owner.short_name, migratedShort, sizeof(owner.short_name) - 1);
                sanitizeUtf8(owner.long_name, sizeof(owner.long_name));
                sanitizeUtf8(owner.short_name, sizeof(owner.short_name));
                // NAVARICO-V6 (D7): tercer y ultimo camino donde el motor escribe el nombre (el
                // despliegue conserva el nombre previo). Mismo recorte a 24 bytes que en los otros dos.
                clampLongName(owner.long_name, sizeof(owner.long_name));
                nodeDB->updateUser(nodeDB->getNodeNum(), owner);
                nodeDB->saveToDisk(SEGMENT_DEVICESTATE | SEGMENT_NODEDATABASE);
                LOG_INFO("NavaCLI: Nombre previo ('%s') conservado tras el despliegue", migratedLong);
            }
            prefs.deploy_done = 1;
            saveResiliencePrefs();
            logEvent("DESPLIEGUE BP");
            navaPrepareRadioForReboot(); // Fix I16bis (29/08)
            rebootAtMsec = millis() + 25;
            return 1000;
        }
        // NAVARICO V5.1: auto-limpieza (1 sola vez) del nombre de fabrica que la V5 absorbio
        // por error ("Meshtastic %04x"): deja el nodo en modo natural (la app manda y su
        // nombre ya se respalda sola al cambiarlo). Sin efecto visible: ese nombre se
        // regenera solo tras un reset de fabrica.
        if (prefs.custom_long_name[0] != '\0' && navaNameIsFactoryDefault(prefs.custom_long_name)) {
            LOG_WARN("NavaCLI: nombre de fabrica congelado detectado; limpiando a modo natural");
            memset(prefs.custom_long_name, 0, sizeof(prefs.custom_long_name));
            memset(prefs.custom_short_name, 0, sizeof(prefs.custom_short_name));
            prefs.reserved = NAV_NAME_SRC_LEGACY;
            saveResiliencePrefs();
        }
        // NAVARICO V5.1: cache RAM del contador de resets de fabrica (/fr.bin)
        navaLoadFrCount();
        // NAVARICO V5: Auto-aprovisionar Navadmin en Slot 1 (sin requerir factory reset tras flasheo)
        ensureNavadminChannel();
        // NAVARICO F20: restaurar claves admin persistidas
        applyPersistedAdminKeys();
        // NAVARICO F21: restaurar canales secundarios persistidos
        applyPersistedChannels();
        // NAVARICO V5: restaurar capa física LoRa y Canal 0 Primario persistidos
        applyPersistedLoraConfig();
        applyPersistedChannel0();
        // NAVARICO V5: Respaldo pasivo y adopción no destructiva de la configuración activa del usuario
        adoptExistingOperationalConfig();

#ifdef NAVARICO_AUDIT_LAB_869545
        // NAVARICO AUDIT (_labaudit): en cada arranque, si la radio activa NO es la de
        // laboratorio (869.545/BW62/SF7/CR5/slot4/1dBm), autoconfigurarla y reiniciar.
        // Idempotente: si ya coincide no toca nada; si durante la sesion de banco se
        // cambia la modulacion (set_lora/set_freq/panic), el siguiente boot vuelve a lab.
        {
            bool loraIsLab = config.lora.region == meshtastic_Config_LoRaConfig_RegionCode_EU_868 &&
                             !config.lora.use_preset && config.lora.bandwidth == 62 &&
                             config.lora.spread_factor == 7 && config.lora.coding_rate == 5 &&
                             config.lora.channel_num == 4 && config.lora.tx_power == 1 &&
                             config.lora.override_frequency > 869.544f && config.lora.override_frequency < 869.546f;
            if (!loraIsLab) {
                LOG_WARN("NavaCLI: _labaudit detecta radio fuera de laboratorio. Fijando 869.545/1dBm...");
                config.lora.region = meshtastic_Config_LoRaConfig_RegionCode_EU_868;
                config.lora.use_preset = false;
                config.lora.bandwidth = 62;
                config.lora.spread_factor = 7;
                config.lora.coding_rate = 5;
                config.lora.channel_num = 4;
                config.lora.override_frequency = 869.545f;
                config.lora.tx_power = 1;
                nodeDB->saveToDisk(SEGMENT_CONFIG);
                prefs.lora_configured = 1;
                prefs.lora_use_preset = 0;
                prefs.lora_modem_preset = 0;
                prefs.lora_bandwidth = 62;
                prefs.lora_spread_factor = 7;
                prefs.lora_coding_rate = 5;
                prefs.lora_channel_num = 4;
                prefs.lora_override_frequency = 869.545f;
                saveResiliencePrefs();
                logEvent("LABAUDIT 869.545");
                navaPrepareRadioForReboot(); // Fix I16bis (29/08)
                rebootAtMsec = millis() + 25;
                return 1000;
            }
        }
#endif

        // Si arrancamos en modo prueba post-salto de pánico, rearmar el plazo relativo a este arranque fresco
        if (prefs.panic_trial_active == 1) {
            uint32_t rollMins = (prefs.panic_rollback_mins > 0 && prefs.panic_rollback_mins <= 1440) ? prefs.panic_rollback_mins : 5;
            prefs.panic_trial_deadline_ms = millis() + (rollMins * 60000);
            LOG_INFO("NavaCLI: Nodo operando en periodo de prueba de panico. Rollback en %u min si no se recibe panic_ok", (unsigned int)rollMins);
            // Fix I16bis (29/08): programar la re-inicializacion de la radio de seguridad
            panicRadioRestartPending = true;
            panicRadioRestartAt = millis() + 8000;
            LOG_INFO("NavaCLI: Red de seguridad de radio programada (+8s) tras salto de panico");
        }

        logEvent("BOOT causa 0x%08X", (unsigned int)rawResetReason);

        if (wokeFromSleep || vivoPending || reservaPending) {
            uint8_t targetChan = prefs.cliChannelSlot;
            if (targetChan < 1 || targetChan > 7) targetChan = 1;

            if (reservaPending && prefs.sleepMsgs) {
                prefs.wasInSleep = 1;
                saveResiliencePrefs();
                char buf[220];
                snprintf(buf, sizeof(buf), "[Critico] %s id%08x | %s | bateria en capacidad critica, operando 160s",
                         owner.long_name, (unsigned int)nodeDB->getNodeNum(), buildEnergyLine().c_str());
                enqueueResponse(NODENUM_BROADCAST, targetChan, buf, true, true);
                logEvent("ESTADO [Critico]");
            } else if (vivoPending && prefs.sleepMsgs) {
                prefs.wasInSleep = 1;
                saveResiliencePrefs();
                char buf[220];
                snprintf(buf, sizeof(buf), "[Vivo] %s id%08x | %s | sigo vivo, al limite de carga",
                         owner.long_name, (unsigned int)nodeDB->getNodeNum(), buildEnergyLine().c_str());
                enqueueResponse(NODENUM_BROADCAST, targetChan, buf, true, true);
                logEvent("ESTADO [Vivo]");
            } else if (wokeFromSleep && prefs.sleepMsgs) {
                prefs.wasInSleep = 0;
                saveResiliencePrefs();
                char buf[220];
                snprintf(buf, sizeof(buf), "[Listo] %s id%08x | %s | despierto, cargando, listo para trabajar",
                         owner.long_name, (unsigned int)nodeDB->getNodeNum(), buildEnergyLine().c_str());
                enqueueResponse(NODENUM_BROADCAST, targetChan, buf, true, true);
                logEvent("ESTADO [Listo]");
            } else {
                if (wokeFromSleep) {
                    prefs.wasInSleep = 0;
                    saveResiliencePrefs();
                }
            }
        }
    }

    // Aviso de arranque [Boot] DIFERIDO 3 minutos
    {
        static bool bootNoticeSent = false;
        static uint32_t bootNoticeAt = 0;
        if (!bootNoticeSent && !wokeFromSleep && !vivoPending && !reservaPending && prefs.sleepMsgs) {
            if (bootNoticeAt == 0) {
                bootNoticeAt = millis() + 180000;
            }
            if ((int32_t)(millis() - bootNoticeAt) >= 0) {
                bootNoticeSent = true;
                char buf[240];
                snprintf(buf, sizeof(buf), "[Boot] %s id%08x | NAVA %s | %s | causa: 0x%08X (%s)",
                         owner.long_name, (unsigned int)nodeDB->getNodeNum(), NAVATASTIC_BUILD,
                         buildEnergyLine().c_str(), (unsigned int)rawResetReason,
                         navaricoResetReasonName(rawResetReason));
                navaAppendFr(buf, sizeof(buf)); // V5.1: FR:n = restablecimientos de fabrica sufridos
                uint8_t targetChan = prefs.cliChannelSlot;
                if (targetChan < 1 || targetChan > 7) targetChan = 1;
                enqueueResponse(NODENUM_BROADCAST, targetChan, buf, true, true);
            }
        }
    }

    // Emisión de paquetes de la cola de respuestas
    if (!responseQueue.empty()) {
        auto response = responseQueue.front();
        responseQueue.pop();

        meshtastic_MeshPacket *reply = allocDataPacket();
        if (reply) {
            reply->decoded.payload.size = response.text.length();
            memcpy(reply->decoded.payload.bytes, response.text.c_str(), response.text.length());
            reply->to = response.dest;
            reply->channel = response.channel;
            reply->want_ack = false;
            service->sendToMesh(reply, RX_SRC_LOCAL, true);
        }

        if (sleepPending && responseQueue.empty()) {
            sleepTime = millis() + 3000;
        }

        if (!responseQueue.empty()) {
            return 12000;
        }
    }

    if (dbClearPending && responseQueue.empty()) {
        dbClearPending = false;
        nodeDB->resetNodes();
    }

    // NAVARICO V5: Protocolo de Pánico - Cuenta atrás y emisión periódica de pulsos
    if (prefs.panic_active == 1) {
        int32_t remSecs = (int32_t)(prefs.panic_target_time_ms - millis()) / 1000;
        if (remSecs <= 0) {
            LOG_INFO("NavaCLI: Salto de Panico T=0. Ejecutando cambio de preset y sincronizando radio...");
            // Fix I15 (29/08): discriminar por el use_preset persistido (el enum LONG_FAST=0
            // rompia el discriminador por panic_target_preset != 0)
            if (prefs.panic_use_preset == 1) {
                canonicalizeLoraForPreset((meshtastic_Config_LoRaConfig_ModemPreset)prefs.panic_target_preset, true);
            } else {
                prefs.lora_use_preset = 0;
                prefs.lora_bandwidth = prefs.panic_target_bw;
                prefs.lora_spread_factor = prefs.panic_target_sf;
                prefs.lora_coding_rate = prefs.panic_target_cr;
                prefs.lora_override_frequency = prefs.panic_target_freq;
                prefs.lora_channel_num = prefs.panic_target_slot;
                config.lora.use_preset = false;
                config.lora.bandwidth = prefs.panic_target_bw;
                config.lora.spread_factor = prefs.panic_target_sf;
                config.lora.coding_rate = prefs.panic_target_cr;
                config.lora.override_frequency = prefs.panic_target_freq;
                config.lora.channel_num = prefs.panic_target_slot;
            }
            prefs.lora_configured = 1;
            if (panicDutySaved) {
                config.lora.override_duty_cycle = panicDutyPrev;
                panicDutySaved = false;
            }
            prefs.panic_active = 0;
            prefs.panic_target_time_ms = 0;
            prefs.panic_last_pulse_ms = 0;
            if (prefs.panic_rollback_mins > 0) {
                prefs.panic_trial_active = 1;
                prefs.panic_trial_deadline_ms = millis() + (prefs.panic_rollback_mins * 60000);
            }
            saveResiliencePrefs();
            nodeDB->saveToDisk(SEGMENT_CONFIG);
            navaPrepareRadioForReboot(); // Fix I16bis (29/08): radio limpia antes del reinicio
            rebootAtMsec = millis() + 25;
            return 1000;
        } else if (remSecs > 60 && (millis() - prefs.panic_last_pulse_ms >= nextPulseIntervalMs)) {
            emitPanicPulse();
        }
    }

    // Comprobación de expiración de periodo de prueba de pánico
    if (prefs.panic_trial_active == 1 && (int32_t)(millis() - prefs.panic_trial_deadline_ms) >= 0) {
        LOG_WARN("NavaCLI: Tiempo de prueba de Panico expirado sin panic_ok. Revirtiendo a valores de fabrica...");
        prefs.panic_trial_active = 0;
        prefs.panic_rollback_mins = 0;
        prefs.lora_configured = 0;
        // Fix I17 (29/08): tras el rollback el modo de retransmision vuelve a mandar /prefs
        // (perfil: LOCAL_ONLY) en vez de heredar un valor viejo del fichero de resiliencia
        prefs.rebroadcast_mode = 0xFF;
        saveResiliencePrefs();
        nodeDB->factoryReset(false);
        navaPrepareRadioForReboot(); // Fix I16bis (29/08)
        rebootAtMsec = millis() + 25;
        return 1000;
    }

    // Fix I16bis (29/08): red de seguridad - reinicializar la radio por la via estandar unos
    // segundos tras arrancar en periodo de prueba de panico (si la RX quedo muerta tras el
    // reboot del salto, esta re-inicializacion la revive sin tocar el driver)
    if (panicRadioRestartPending && (int32_t)(millis() - panicRadioRestartAt) >= 0) {
        panicRadioRestartPending = false;
        if (router && router->getInterface()) {
            LOG_INFO("NavaCLI: Reinicializando radio (red de seguridad post-salto)...");
            router->getInterface()->sleep();
            router->getInterface()->reconfigure();
        }
    }

    // NAVARICO V5.1: Desacople Asíncrono de Traceroute
    if (tracePending && responseQueue.empty() && (int32_t)(millis() - traceExecutionTime) >= 0) {
        tracePending = false;
        if (traceRouteModule) {
            LOG_INFO("NavaCLI: Disparando sonda TraceRoute desacoplada hacia 0x%08x", (unsigned int)traceTarget);
            traceRouteModule->startTraceRoute(traceTarget);
            // Cambio 1: el plazo de respuesta cuenta desde el lanzamiento real de la sonda (90s)
            traceReplyDeadlineMs = millis() + 90000;
        }
    }

    // NAVARICO V5.1 (Cambio 1): la sonda no ha podido salir (cola de respuestas ocupada
    // demasiado tiempo) -> avisar al que la pidio en vez de dejarle en silencio
    if (traceAwaiting && tracePending && (int32_t)(millis() - traceExecutionTime) >= 180000) {
        tracePending = false;
        traceAwaiting = false;
        traceReplyDeadlineMs = 0;
        enqueueResponse(traceRequester, traceRequesterChannel, "TRACE: SONDA NO LANZADA (NODO OCUPADO)",
                        true, false, traceRequesterHops);
    }

    // NAVARICO V5.1: la sonda salio y no obtuvo respuesta a tiempo (90s desde el lanzamiento)
    if (traceAwaiting && traceReplyDeadlineMs != 0 && (int32_t)(millis() - traceReplyDeadlineMs) >= 0) {
        traceAwaiting = false;
        traceReplyDeadlineMs = 0;
        enqueueResponse(traceRequester, traceRequesterChannel, "TRACE: SIN RESPUESTA DEL DESTINO",
                        true, false, traceRequesterHops);
    }

    // NAVARICO V5: Manejador centralizado de Acciones Diferidas con Ventana de Gracia Post-Envío
    // Auditoria 26/08: storm/mute usan ventana ampliada de 60s (la orden tiene tiempo de propagarse
    // por la malla antes de dormir/cortar retransmision); el resto mantiene 6s.
    if (deferredAction != NAVA_DEFERRED_NONE && !preRebootArmed && responseQueue.empty()) {
        preRebootArmed = true;
        uint32_t graceMs = (deferredAction == NAVA_DEFERRED_STORM || deferredAction == NAVA_DEFERRED_MUTE) ? 60000 : 6000;
        deferredExecutionTime = millis() + graceMs;
        LOG_INFO("NavaCLI: Cola vacia. Ventana de gracia armada (%lums) para accion diferida %d", (unsigned long)graceMs, (int)deferredAction);
    }
    if (preRebootArmed && (int32_t)(millis() - deferredExecutionTime) >= 0) {
        NavaDeferredAction act = deferredAction;
        deferredAction = NAVA_DEFERRED_NONE;
        preRebootArmed = false;
        // D-7 (CORREGIDO 15/09/2026 tras auditoria - FALLO CRITICO): el borrado va AQUI, ANTES del
        // switch, y no despues. Los cinco casos que reinician (REBOOT, FACTORY_RESET, FULL_RESET,
        // WIPE, LORA_CHANGE/PANIC_JUMP) hacen `rebootAtMsec = ...; return 1000;` y SALIAN ANTES del
        // clearPendingAction() que estaba al final: el fichero sobrevivia al reinicio, loadPendingAction()
        // lo re-armaba al arrancar, y el nodo volvia a reiniciar -> BUCLE INFINITO de ~10-40 s por
        // ciclo, que ademas SOBREVIVE AL RE-FLASHEO porque /pending.bin vive en el sistema de
        // ficheros y no en la imagen de aplicacion.
        // Se consume JUSTO ANTES de reiniciar (en los casos que reinician) o al terminar de ejecutar
        // (en los que no). NO al empezar: un corte de luz a mitad PERDERIA la orden sin ejecutarla
        // (el fichero borrado y el estado solo en RAM), y el operador se quedaria creyendo que su
        // wipe o su factory_reset ocurrieron. Auditoria 15/09/2026, FALLO 2.
        switch (act) {
            case NAVA_DEFERRED_REBOOT:
                LOG_INFO("Ejecutando reinicio diferido...");
                nodeDB->saveToDisk(SEGMENT_NODEDATABASE);
                navaPrepareRadioForReboot(); // Fix I16bis (29/08)
                consumePendingAndReboot(); // consume la orden y arma el reinicio, siempre juntos
                return 1000;
            case NAVA_DEFERRED_FACTORY_RESET:
                LOG_INFO("Ejecutando factory reset diferido...");
                nodeDB->factoryReset(false); // conserva el par PKI: solo wipe cambia la identidad
                navaPrepareRadioForReboot(); // Fix I16bis (29/08)
                consumePendingAndReboot(); // consume la orden y arma el reinicio, siempre juntos
                return 1000;
            case NAVA_DEFERRED_FULL_RESET:
                LOG_INFO("Ejecutando full reset diferido (PKI conservado)...");
                navaFullResetKeepKeys();
                navaRelay::reset();
                nodeDB->factoryReset(false);
                navaPrepareRadioForReboot(); // Fix I16bis (29/08)
                consumePendingAndReboot(); // consume la orden y arma el reinicio, siempre juntos
                return 1000;
            case NAVA_DEFERRED_WIPE:
                LOG_INFO("Ejecutando wipe diferido (nuevo par PKI)...");
                navaWiped = true; // si el borrado acaba en formateo, que no vuelva /resilience.bin desde RAM
                FSCom.remove("/resilience.bin");
                navaRelay::reset();
                nodeDB->factoryReset(true);
                navaPrepareRadioForReboot(); // Fix I16bis (29/08)
                consumePendingAndReboot(); // consume la orden y arma el reinicio, siempre juntos
                return 1000;
            case NAVA_DEFERRED_STORM:
                LOG_INFO("Entrando en modo tormenta: %lu segundos", (unsigned long)stormSeconds);
                timedSystemSleepSeconds(stormSeconds);
                break;
            case NAVA_DEFERRED_MUTE:
                LOG_INFO("Activando mute temporal: %lu minutos", (unsigned long)mutePendingMinutes);
                muteUntilMs = millis() + (mutePendingMinutes * 60000);
                mutePendingMinutes = 0;
                break;
            case NAVA_DEFERRED_TXOFF:
                LOG_INFO("Desactivando TX LoRa...");
                config.lora.tx_enabled = false;
                prefs.tx_disabled = 1;
                saveResiliencePrefs();
                nodeDB->saveToDisk(SEGMENT_CONFIG);
                break;
            case NAVA_DEFERRED_KEYS_CLEAR:
                LOG_INFO("Borrando claves admin persistidas...");
                memset(prefs.keySlot1, 0, sizeof(prefs.keySlot1));
                memset(prefs.keySlot2, 0, sizeof(prefs.keySlot2));
                memset(prefs.keySlot0Own, 0, sizeof(prefs.keySlot0Own));
                saveResiliencePrefs();
                break;
            case NAVA_DEFERRED_LORA_CHANGE:
                LOG_INFO("Aplicando cambio de parametros LoRa / reiniciando...");
                navaPrepareRadioForReboot(); // Fix I16bis (29/08)
                consumePendingAndReboot(); // consume la orden y arma el reinicio, siempre juntos
                return 1000;
            default:
                // Auditoria 15/09/2026 (3ª ronda, fallo E): antes esto consumia la orden EN SILENCIO.
                // Si algun dia se añade una accion diferida nueva y se olvida su case, el fichero se
                // borraria sin ejecutarla y nadie se enteraria. Ahora se avisa.
                LOG_WARN("NavaCLI: accion diferida %d SIN CASE en el ejecutor: se descarta sin "
                         "ejecutar. Si es una accion nueva, falta su case.", (int)act);
                break;
        }
        // La accion se ejecuto y NO reinicia (TXOFF, KEYS_CLEAR): ahora si se consume. Se hace
        // tambien en STORM y MUTE, que no se persisten nunca: si el fichero traia otra orden de
        // antes (p.ej. un reboot que quedo pendiente), dejarlo escrito re-armaria ESA orden en el
        // siguiente arranque, que es justo el fallo que D-7 cierra.
        clearPendingAction();
    }

    if (sleepPending && responseQueue.empty() && (int32_t)(millis() - sleepTime) >= 0) {
        // La 2.8 veta el sueno profundo mientras haya un paquete en el aire (la V5.3.1 no lo hacia). Esperar
        // dentro de doDeepSleep() bloquea este planificador, que es quien procesa el fin de TX: el veto no se
        // levantaba nunca y a los 30 s un assert REINICIABA el nodo en vez de dormirlo. Se espera aqui, sin
        // bloquear y con tope; por eso doDeepSleep() va con skipPreflight.
        if (!doPreflightSleep(true) && (int32_t)(millis() - sleepTime) < 15000)
            return 100;
        LOG_INFO("Entering battery sleep after status message");
        sleepPending = false;
        doDeepSleep(portMAX_DELAY, true, true);
        return 1000;
    }
    if (sleepPending) {
        return 1000;
    }

    if (testTxCountRemaining > 0 || tracePending || preRebootArmed || prefs.panic_active != 0 || traceAwaiting ||
        dbClearPending || navaRelay::scanRunning() || !responseQueue.empty()) {
        return 1000;
    }

    return 60000;
}

std::string NavaCLIModule::getRoleName(meshtastic_Config_DeviceConfig_Role role)
{
    switch(role) {
        case meshtastic_Config_DeviceConfig_Role_ROUTER: return "ROUTER";
        case meshtastic_Config_DeviceConfig_Role_ROUTER_LATE: return "ROUTER_LATE";
        case meshtastic_Config_DeviceConfig_Role_CLIENT_BASE: return "CLIENT_BASE";
        case meshtastic_Config_DeviceConfig_Role_CLIENT: return "CLIENT";
        case meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE: return "CLIENT_MUTE";
        default: return "OTHER";
    }
}

// ---------------------------------------------------------------------------------------------
// NAVARICO-V6 (decision del operador, 26/09/2026): GATILLO DE ESPACIO - AYUDA DE /nava
// ---------------------------------------------------------------------------------------------
// La ayuda NO es una funcion del motor: es una guia para cuando el operador se atasca. En las
// placas que van al filo de flash (las 12 nRF52) se compila SIN ella y quien la necesite tira del
// manual. Nada de lo que hace el motor depende de esto.
//
// COMO ESTA MONTADO, Y POR QUE ASI:
//   - `helpForCommand()` es el bloque grande (~8 KB de textos). Se compila solo si NO esta definido
//     NAVA_SIN_AYUDA. Al no existir la funcion, el enlazador no puede meter sus cadenas.
//   - Los 44 puntos del motor que llaman a `usageAndState()` NO SE TOCAN: la funcion sigue
//     existiendo y sigue devolviendo algo util (una linea corta), que es lo que se ve cuando alguien
//     manda un comando sin argumentos. Tocar 44 sitios del motor para ganar ~1 KB no compensa el
//     riesgo.
//   - Los mensajes de ERROR de los comandos NO son ayuda: son comportamiento, y no se tocan.
// =============================================================================================
#ifndef NAVA_SIN_AYUDA
std::string NavaCLIModule::helpForCommand(const std::string &topic)
{
    if (topic == "ping")
        return "ping: Comprueba la latencia del repetidor. Uso: /nava ping";
    else if (topic == "status")
        return "status: Estado: firmware, nodos RAM, favoritos, bateria y FR. Uso: /nava status";
    else if (topic == "env")
        return "env: Telemetria del nodo: bateria, heap, temperatura CPU y sensores I2C. Uso: /nava env";
    else if (topic == "channel")
        return "channel: Porcentaje de uso del canal de radio (airtime) y transmision propia. Uso: /nava channel";
    else if (topic == "peers")
        return "peers: Lista de vecinos directos a 0 saltos con rol, SNR y antiguedad. Uso: /nava peers";
    else if (topic == "rxlog")
        return "rxlog: Metadatos (ID, PortNum, SNR, RSSI) de los ultimos 5 paquetes recibidos. Uso: /nava rxlog";
    else if (topic == "afc")
        return "afc: Deriva de frecuencia del TCXO en Hz del ultimo paquete. Uso: /nava afc";
    else if (topic == "reset_reason")
        return "reset_reason: Motivo del ultimo reinicio + FR. Uso: /nava reset_reason";
    else if (topic == "route")
        return "route: Muestra a cuantos saltos y con que SNR escucha al nodo indicado. Uso: /nava route !ID";
    else if (topic == "trace")
        return "trace: Trazado de ruta hacia el nodo indicado (8s). Uso: /nava trace !ID";
    else if (topic == "noise")
        return "noise: Piso de ruido instantaneo del chip de radio. Uso: /nava noise";
    else if (topic == "power")
        return "power: Energia: ADC + INA219 (V, mA, mW). Uso: /nava power";
    else if (topic == "bat")
        return "bat: Estado de bateria: quimica activa, voltaje, % OCV y estado TX. Uso: /nava bat";
    else if (topic == "ch_ls")
        return "ch_ls: Lista los 8 slots de canales (0-7), rol, nombre, tipo de clave y MQTT. Uso: /nava ch_ls";
    else if (topic == "ch_set")
        return "ch_set: Configura canal 0 o secundario 2-7. Uso: /nava ch_set <slot 0|2-7> <nombre> <psk_base64>";
    else if (topic == "ch_del")
        return "ch_del: Deshabilita el canal del slot seleccionado. Uso: /nava ch_del <slot 2-7>";
    else if (topic == "ch_url")
        return "ch_url: URL oficial de canales. Uso: /nava ch_url [slot 0-7|all] (all = espejo del nodo)";
    else if (topic == "set_cli_chan")
        return "set_cli_chan: Redirige NavaCLI y avisos solares al slot elegido. Uso: /nava set_cli_chan [slot 1-7]";
    else if (topic == "navadmin_mute")
        return "navadmin_mute: Deja de atender comandos y respuestas en el Canal 1 publico (el reenvio no se "
               "toca). Sin efecto si tu consola es el canal 1. Uso: /nava navadmin_mute [on|off]";
    else if (topic == "ch_reset")
        return "ch_reset: Borra los canales 2-7 y repone Navadmin (Slot 1). No toca el canal 0. Uso: /nava ch_reset";
    else if (topic == "ch_mqtt")
        return "ch_mqtt: Configura la compuerta MQTT por canal. Uso: /nava ch_mqtt <slot 0-7> [up|down|both|off]";
    else if (topic == "set_ok_to_mqtt")
        return "set_ok_to_mqtt: Autoriza a pasarelas ajenas a subir paquetes a internet. Uso: /nava set_ok_to_mqtt [on|off]";
    else if (topic == "set_pos")
        return "set_pos: Fija coordenadas GPS estaticas en el repetidor. Uso: /nava set_pos <lat> <lon> [alt]";
    else if (topic == "pos_clear")
        return "pos_clear: Borra las coordenadas fijas. Uso: /nava pos_clear";
    else if (topic == "set_pos_tx")
        return "set_pos_tx: Difusion periodica de posicion. Uso: /nava set_pos_tx [on|off|minutos]";
    else if (topic == "set_nodeinfo_tx")
        return "set_nodeinfo_tx: Difusion periodica de NodeInfo. Uso: /nava set_nodeinfo_tx [on|off|minutos]";
    else if (topic == "set_telem_tx")
        return "set_telem_tx: Telemetria (12h). Los 5 tipos a la vez. Uso: /nava set_telem_tx [on(12h)|off|minutos]";
    else if (topic == "set_preset")
        return "set_preset: Cambia el preset LoRa y reinicia. Uso: /nava set_preset [long_fast|medium_fast|short_fast|long_slow|short_slow|medium_slow|long_moderate|short_turbo]";
    else if (topic == "set_url")
        return "set_url: Aplica los canales y la radio que vengan en una URL de meshtastic.org (reemplaza el juego "
               "completo; el canal de rescate no se toca y la potencia del nodo no se cambia). Uso: /nava set_url <enlace>";
    else if (topic == "set_lora" || topic == "set_freq")
        return "set_lora/set_freq: COMANDO RETIRADO. La modulacion se cambia con set_preset y la red completa con set_url";
    else if (topic == "panic")
        return "panic: Evacuacion. SOLO DM PKI o canal privado. Uso: /nava panic <preset|sfnarrow> [min] [rollback_min]";
    else if (topic == "panic_ok")
        return "panic_ok: Consolida el salto de evacuacion cancelando el rollback. SOLO DM PKI o canal privado. Uso: /nava panic_ok";
    else if (topic == "mute")
        return "mute: Silencia temporalmente el reenvio de paquetes ajenos (RAM, ventana de 60s antes de actuar). "
               "Sigue atendiendo los privados dirigidos a este nodo. Uso: /nava mute [minutos|off]";
    else if (topic == "set_pin")
        return "set_pin: Cambia el PIN Bluetooth fijo de 6 digitos. Uso: /nava set_pin <6_digitos>";
    else if (topic == "stats")
        return "stats: Informe de rendimiento y extremos del uptime (100% RAM). Uso: /nava stats";
    else if (topic == "test_tx")
        return "test_tx: Rafaga de prueba (1 pkt/s) para medir senal. Uso: /nava test_tx [segundos 5-30]";
    else if (topic == "log")
        return "log: Muestra las ultimas lineas del buffer circular de eventos en RAM. Uso: /nava log [lineas]";
    else if (topic == "fav")
        return "fav: Favoritos (bypass de saltos). Vale cualquier ID, aunque no este en la tabla. Uso: /nava fav add !ID | fav rm !ID | fav ls | fav auto [on|off]";
    else if (topic == "ign")
        return "ign: Bloquea/desbloquea nodos (spam/sabotaje). Uso: /nava ign add !ID | ign rm !ID | ign ls";
    else if (topic == "set_chem")
        return "set_chem: Quimica: ajusta corte/OCV/LPCOMP. Uso: /nava set_chem [lipo|nimh|sodium|lifepo4]";
    else if (topic == "set_vbat")
        return "set_vbat: Corte de apagado por bateria baja. Uso: /nava set_vbat [2400-3600] mV. REQUIERE ser MENOR que el umbral de despertar (si no, el nodo no volveria a arrancar)";
    else if (topic == "set_vwake")
        return "set_vwake: Nivel de reencendido solar: 1=2.1V 2=2.5V 3=3.7V 4=4.5V 5=3.3V. Uso: /nava set_vwake [1-5]";
    else if (topic == "storm")
        return "storm: Hibernacion con radio apagada (ventana 60s). Uso: /nava storm [1-720]h | test1 | test2";
    else if (topic == "txoff")
        return "txoff: Apaga la transmision LoRa tras vaciar cola (mantiene la escucha RX). Uso: /nava txoff";
    else if (topic == "txon")
        return "txon: Reactiva la transmision LoRa del nodo. Uso: /nava txon";
    else if (topic == "ble")
        return "ble: Apaga/enciende Bluetooth (requiere reinicio). Uso: /nava ble [on|off]";
    else if (topic == "msg")
        return "msg: Difunde un mensaje de texto en el Canal 0 firmado por el repetidor. Uso: /nava msg \"TEXTO\"";
    else if (topic == "bell")
        return "bell: Hace sonar la alarma acustica del nodo para localizarlo. Uso: /nava bell";
    else if (topic == "pos")
        return "pos: Fuerza la emision inmediata de la posicion GPS. Uso: /nava pos";
    else if (topic == "nodeinfo")
        return "nodeinfo: Transmite la baliza de presentacion NodeInfo. Uso: /nava nodeinfo";
    else if (topic == "sendtel")
        return "sendtel: Transmite las telemetrias ambientales de los sensores I2C. Uso: /nava sendtel";
    else if (topic == "set_name")
        return "set_name: Fija el nombre largo/corto (persiste a resets), o vuelve al natural. Uso: /nava set_name \"Nombre Largo\" \"Corto\" | /nava set_name flush";
    else if (topic == "set_role")
        return "set_role: Cambia el rol del nodo. Uso: /nava set_role [client|mute|router]";
    else if (topic == "set_rebroadcast")
        return "set_rebroadcast: Modo de retransmision. Persiste a resets. Uso: /nava set_rebroadcast [all|local|known|core|none]";
    else if (topic == "set_mqtt")
        return "set_mqtt: Activa/desactiva MQTT. Uso: /nava set_mqtt [on|off]";
    else if (topic == "set_tz")
        return "set_tz: Establece la zona horaria POSIX. Uso: /nava set_tz [tz_POSIX]";
    else if (topic == "set_hops")
        return "set_hops: Limite de saltos LoRa. Uso: /nava set_hops [1-7]";
    else if (topic == "set_txpower") {
        // V5.3 (bloque 2): el rango es el REAL de la placa (tope + los negativos que la radio admite).
        // El 0 se rechaza a proposito (es "defecto de la region" = la maxima): para el maximo esta "auto".
        char txHelp[168];
        snprintf(txHelp, sizeof(txHelp),
                 "set_txpower: Potencia de transmision LoRa en dBm. Uso: /nava set_txpower [-5..-1|1-%d|auto] "
                 "(auto, max, def y default = el maximo de esta placa)",
                 NAVA_MAX_TX);
        return txHelp;
    }
    else if (topic == "db_purge")
        return "db_purge: Expulsa de RAM los nodos que no son favoritos ni admin. Uso: /nava db_purge";
    else if (topic == "db_clear")
        return "db_clear: Borra toda la base de datos de nodos (nuclear). Uso: /nava db_clear";
    else if (topic == "reboot")
        return "reboot: Programa un reinicio limpio del nodo (tras vaciar cola). Uso: /nava reboot";
    else if (topic == "factory_reset")
        return "factory_reset: Formateo de emergencia (conserva las claves del nodo). Uso: /nava factory_reset";
    else if (topic == "full_reset")
        return "full_reset: Reset completo (config + semi-persistentes) conservando PKI y bonds BLE. Uso: /nava full_reset CONFIRM";
    else if (topic == "wipe")
        return "wipe: Purga total: regenera el par PKI (los peers no podran DM hasta re-aprender). Uso: /nava wipe CONFIRM";
    else if (topic == "admin_ls")
        return "admin_ls: Muestra las 3 claves criptograficas de admin en base64. Uso: /nava admin_ls";
    else if (topic == "keys_ls")
        return "keys_ls: Claves admin persistidas (sobreviven a reset) en base64. Uso: /nava keys_ls";
    else if (topic == "keys_clear")
        return "keys_clear: Borra las claves admin persistidas (no reinicia). Uso: /nava keys_clear";
    else if (topic == "sleepmsg")
        return "sleepmsg: Avisos de sueno/vivo/listo al canal Navadmin. Uso: /nava sleepmsg [on|off]";
    else if (topic == "help")
        return "help: Muestra la lista de comandos o ayuda de uno concreto. Uso: /nava help [comando]";
    return "Comando no reconocido. Escribe /nava help para ver la lista.";
}
#endif // !NAVA_SIN_AYUDA

std::string NavaCLIModule::usageAndState(const std::string &topic)
{
    char buf[220];
    if (isRelayCommand(topic))
        return relayHelp(topic);
    if (topic == "ch_set") {
        return "USO: ch_set <slot 0|2-7> <nombre> <psk_base64>\nEj: ch_set 0 LongFast AQ==\nEj: ch_set 2 Privada AQ==\nEj: ch_set 2 MiMalla K8RUGJs...==";
    }
    if (topic == "ch_del") {
        return "USO: ch_del <slot 2-7>\nDeshabilita el canal del slot.";
    }
    if (topic == "ch_url") {
        return "USO: ch_url [slot 0-7|all]\nGenera la URL meshtastic.org/e/#... (all = el espejo completo del nodo, "
               "que es lo que aplica set_url). Se contesta SIEMPRE por privado: la URL lleva la clave.";
    }
    if (topic == "set_url") {
        return "set_url: Aplica los canales y la radio de una URL de meshtastic.org. REEMPLAZA: lo que no venga se "
               "quita (el rescate no se toca y la potencia del nodo no se cambia). Uso: /nava set_url <enlace>";
    }
    if (topic == "set_cli_chan") {
        snprintf(buf, sizeof(buf), "CLI CHAN ACT: Slot %d (%s). USO: set_cli_chan [slot 1-7]", prefs.cliChannelSlot, channels.getName(prefs.cliChannelSlot));
        return buf;
    }
    if (topic == "navadmin_mute") {
        // V5.3: con la consola en el canal 1 el silencio queda ARMADO pero no se aplica: el canal de la
        // consola nunca se silencia.
        uint8_t cliNow = prefs.cliChannelSlot;
        if (cliNow < 1 || cliNow > 7) cliNow = 1;
        if (!prefs.navadminMuted)
            snprintf(buf, sizeof(buf), "NAVADMIN MUTE: OFF (CONSOLA SLOT %d). USO: navadmin_mute [on|off]", cliNow);
        else if (cliNow == 1)
            snprintf(buf, sizeof(buf),
                     "NAVADMIN MUTE: ARMADO SIN EFECTO (TU CONSOLA ES EL CANAL 1). USO: navadmin_mute [on|off]");
        else
            snprintf(buf, sizeof(buf),
                     "NAVADMIN MUTE: ON (CH1 SIN COMANDOS NI RESPUESTAS, CONSOLA SLOT %d). USO: navadmin_mute [on|off]", cliNow);
        return buf;
    }
    if (topic == "ch_mqtt") {
        return "USO: ch_mqtt <slot 0-7> [up|down|both|off]\nConfigura la compuerta MQTT para ese slot.";
    }
    if (topic == "set_ok_to_mqtt") {
        snprintf(buf, sizeof(buf), "OK_TO_MQTT ACT: %s. USO: set_ok_to_mqtt [on|off]", config.lora.config_ok_to_mqtt ? "ON" : "OFF");
        return buf;
    }
    if (topic == "set_pos") {
        if (config.position.fixed_position && prefs.fixed_pos_enabled) {
            snprintf(buf, sizeof(buf), "POS ACT: Lat:%.5f Lon:%.5f Alt:%dm. USO: set_pos <lat> <lon> [alt]",
                     prefs.fixed_pos_lat / 1e7f, prefs.fixed_pos_lon / 1e7f, prefs.fixed_pos_alt);
        } else {
            snprintf(buf, sizeof(buf), "POS ACT: SIN FIJAR. USO: set_pos <lat> <lon> [alt]");
        }
        return buf;
    }
    if (topic == "mute") {
        if (navaIsMuteActive()) {
            uint32_t remMin = (muteUntilMs - millis()) / 60000;
            snprintf(buf, sizeof(buf), "MUTE ACT: ACTIVO (quedan %lu min). USO: mute [minutos|off]", (unsigned long)remMin);
        } else {
            snprintf(buf, sizeof(buf), "MUTE ACT: DESACTIVADO. USO: mute [minutos|off]");
        }
        return buf;
    }
    if (topic == "set_pin") {
        snprintf(buf, sizeof(buf), "PIN BT ACT: %lu. USO: set_pin <6_digitos>", (unsigned long)config.bluetooth.fixed_pin);
        return buf;
    }
    if (topic == "test_tx") {
        return "USO: test_tx [segundos 5-30]\nEmite rafaga periodica de 1 paquete/s para medir senal.";
    }
    if (topic == "log") {
        return "USO: log [lineas 1-15]\nMuestra las ultimas lineas del buffer de eventos RAM.";
    }
    if (topic == "set_chem") {
        const char *qca = (prefs.chemistry == 1) ? "nimh" : (prefs.chemistry == 2) ? "sodium" : (prefs.chemistry == 3) ? "lifepo4" : "lipo";
#if defined(SEEED_SOLAR_NODE) || defined(SEEED_XIAO_NRF52840_KIT) || defined(HELTEC_T114)
        // V5.3 (corregido 24/09/2026): este texto decia "sodium:2600/3.71V", que son los valores VIEJOS,
        // mientras el manejador aplica 3000 mV / nivel 5. O sea que el nodo se contradecia a si mismo:
        // su propia cabecera imprime los valores reales (QCA: ...) y el listado de opciones decia otros.
        // El comentario del manejador avisa de que los valores van "en CUATRO sitios a proposito":
        // este era el quinto y se habia quedado atras.
        // Se anade tambien "lifepo4" a la lista de opciones del primer texto: el comando SI lo acepta
        // (en placas con LPCOMP fijo responde ERR, pero en el resto lo aplica), asi que anunciarlo como
        // no disponible era enganoso.
        snprintf(buf, sizeof(buf), "QCA: %s (%dmV,w%d)\nOPC: lipo|nimh|sodium|lifepo4 [en placa con LPCOMP fijo: lifepo4 NO DISP]\nlipo:3500/3.71V nimh:3400/3.71V sodium:3000/3.30V (w5) lifepo4:2800/3.30V\nAVISO: persiste. ROLLBACK SOLO: nrf erase. CUIDADO", qca, prefs.vbat_cutoff, prefs.vwake_level);
#else
        snprintf(buf, sizeof(buf), "QCA: %s (%dmV,w%d)\nOPC: lipo|nimh|sodium|lifepo4\nlipo:3500/3.71V nimh:3400/3.71V sodium:3000/3.30V (w5) lifepo4:2800/3.30V\nAVISO: persiste. ROLLBACK SOLO: nrf erase. CUIDADO", qca, prefs.vbat_cutoff, prefs.vwake_level);
#endif
        return buf;
    }
    if (topic == "sleepmsg") {
        snprintf(buf, sizeof(buf), "SLEEPMSGS ACT: %s. USO: sleepmsg [on|off]", prefs.sleepMsgs ? "ON" : "OFF");
        return buf;
    }
    if (topic == "set_vbat") {
        snprintf(buf, sizeof(buf), "VBAT ACT: %dmV (2400-3600). AVISO: persiste. ROLLBACK SOLO: nrf erase", prefs.vbat_cutoff);
        return buf;
    }
    if (topic == "set_vwake") {
#if defined(SEEED_SOLAR_NODE) || defined(SEEED_XIAO_NRF52840_KIT) || defined(HELTEC_T114)
        snprintf(buf, sizeof(buf), "VWAKE ACT: %d. OJO: umbral FIJO en esta placa (~3.67-4.04V), no cambia despertar. AVISO: persiste. ROLLBACK SOLO: nrf erase", prefs.vwake_level);
#else
        snprintf(buf, sizeof(buf), "VWAKE ACT: %d. Niv: 1=2.1V 2=2.5V 3=3.7V 4=4.5V 5=3.3V. AVISO: persiste. ROLLBACK SOLO: nrf erase", prefs.vwake_level);
#endif
        return buf;
    }
    if (topic == "set_txpower") {
        // V5.3 (bloque 2): el estado distinguia mal dos cosas distintas. La potencia que el chip tiene
        // AHORA solo cambia al inicializar la radio, asi que si hay un cambio ARMADO se dice "PENDIENTE
        // REINICIO" en vez de dar por bueno el valor guardado (que es lo que hacia que el nodo
        // confirmara algo que no era cierto). El indicador es la orden diferida, no la comparacion de
        // valores: el mando escribe las dos copias a la vez y compararlas no distinguiria nada.
        const char *txEstado = (deferredAction == NAVA_DEFERRED_LORA_CHANGE) ? "PENDIENTE REINICIO" : "ACT";
        // V5.3: el 0 del protocolo NO son 0 dBm: es "por defecto de la region", o sea la potencia MAXIMA.
        // Si el valor guardado es ese 0 (config antigua o puesta por la app), el estado no puede decir
        // "0dBm" porque seria mentira.
        if ((int)config.lora.tx_power == 0)
            snprintf(buf, sizeof(buf),
                     "TXPWR %s: SIN FIJAR (EL 0 ES EL MAXIMO DE LA REGION). USO: set_txpower [-5..-1|1-%d|auto]", txEstado,
                     NAVA_MAX_TX);
        else
            snprintf(buf, sizeof(buf),
                     "TXPWR %s: %ddBm (-5..-1 o 1-%d; auto=max, tambien def/default). USO: set_txpower [-5..-1|1-%d|auto]",
                     txEstado, (int)config.lora.tx_power, NAVA_MAX_TX, NAVA_MAX_TX);
        return buf;
    }
    if (topic == "set_hops") {
        snprintf(buf, sizeof(buf), "HOPS ACT: %d (1-7). USO: set_hops [1-7]", config.lora.hop_limit);
        return buf;
    }
    if (topic == "set_role") {
        snprintf(buf, sizeof(buf), "ROL ACT: %s. USO: set_role [client/mute/router]", getRoleName(config.device.role).c_str());
        return buf;
    }
    if (topic == "set_rebroadcast") {
        const char *rbNames[] = {"ALL", "ALL_SKIP_DECODING", "LOCAL_ONLY", "KNOWN_ONLY", "NONE", "CORE_PORTNUMS_ONLY"};
        uint8_t rbIdx = (config.device.rebroadcast_mode <= 5) ? (uint8_t)config.device.rebroadcast_mode : 0;
        snprintf(buf, sizeof(buf), "REBROADCAST ACT: %s. USO: set_rebroadcast [all|local|known|core|none]", rbNames[rbIdx]);
        return buf;
    }
    if (topic == "set_mqtt") {
        snprintf(buf, sizeof(buf), "MQTT ACT: %s. USO: set_mqtt [on/off]", moduleConfig.mqtt.enabled ? "on" : "off");
        return buf;
    }
    if (topic == "set_tz") {
        snprintf(buf, sizeof(buf), "TZ ACT: %s. USO: set_tz [tz_POSIX]", config.device.tzdef);
        return buf;
    }
    if (topic == "set_name") {
        if (prefs.custom_long_name[0] != '\0') {
            snprintf(buf, sizeof(buf), "NOMBRE: \"%s\" \"%s\" (PERSISTENTE). USO: set_name \"Largo\" \"Corto\" | set_name flush", owner.long_name, owner.short_name);
        } else {
            snprintf(buf, sizeof(buf), "NOMBRE: \"%s\" \"%s\" (NATURAL). USO: set_name \"Largo\" \"Corto\" | set_name flush", owner.long_name, owner.short_name);
        }
        return buf;
    }
    if (topic == "ble") {
        snprintf(buf, sizeof(buf), "BLE ACT: %s (persiste; requiere reboot). USO: ble [on/off]. AVISO: ROLLBACK SOLO: nrf erase", (prefs.ble_disabled == 1) ? "off" : "on");
        return buf;
    }
    if (topic == "storm") {
        return "USO: storm [1-720]h | test1(60s) | test2(120s)";
    }
    if (topic == "fav") {
        return "USO: fav add !ID | fav rm !ID | fav ls | fav auto [on|off]";
    }
    if (topic == "ign") {
        return "USO: ign add !ID | ign del !ID | ign ls | ign clear";
    }
    if (topic == "pos_clear") {
        return "USO: pos_clear\nBorra las coordenadas fijas guardadas.";
    }
    if (topic == "set_pos_tx") {
        if (prefs.pos_tx_secs == 0) {
            snprintf(buf, sizeof(buf), "POS_TX ACT: DESACTIVADO (OFF). USO: set_pos_tx [on|off|minutos]");
        } else {
            snprintf(buf, sizeof(buf), "POS_TX ACT: cada %lu min. USO: set_pos_tx [on|off|minutos]", (unsigned long)(prefs.pos_tx_secs / 60));
        }
        return buf;
    }
    if (topic == "set_nodeinfo_tx") {
        if (prefs.nodeinfo_tx_secs == 0) {
            snprintf(buf, sizeof(buf), "NODEINFO_TX ACT: DESACTIVADO (OFF). USO: set_nodeinfo_tx [on|off|minutos]");
        } else {
            snprintf(buf, sizeof(buf), "NODEINFO_TX ACT: cada %lu min. USO: set_nodeinfo_tx [on|off|minutos]", (unsigned long)(prefs.nodeinfo_tx_secs / 60));
        }
        return buf;
    }
    if (topic == "set_telem_tx") {
        // NAV8: muestra los 5 intervalos independientes (0 = OFF)
        snprintf(buf, sizeof(buf), "TELEM (min): dev %lu | env %lu | pow %lu | air %lu | sal %lu (0=OFF). USO: set_telem_tx [on|off|minutos]. Distintos por tipo desde la App (NAV8)",
                 (unsigned long)(prefs.telem_device_secs / 60), (unsigned long)(prefs.telem_env_secs / 60),
                 (unsigned long)(prefs.telem_power_secs / 60), (unsigned long)(prefs.telem_air_secs / 60),
                 (unsigned long)(prefs.telem_health_secs / 60));
        return buf;
    }
    if (topic == "set_preset") {
        snprintf(buf, sizeof(buf), "PRESET ACT: %s. USO: set_preset [long_fast|medium_fast|short_fast|long_slow|short_slow|medium_slow|long_moderate|short_turbo]", DisplayFormatters::getModemPresetDisplayName(config.lora.modem_preset, false, config.lora.use_preset));
        return buf;
    }
    if (topic == "set_lora" || topic == "set_freq") {
        return "COMANDO RETIRADO. La modulacion se cambia con set_preset y la red completa (canales + radio) con set_url.";
    }
    if (topic == "panic") {
        snprintf(buf, sizeof(buf), "PANIC: %s. USO: panic <preset|sfnarrow> [minutos=10] [rollback_mins=0]", prefs.panic_active ? "ACTIVO" : "INACTIVO");
        return buf;
    }
    if (topic == "panic_ok") {
        snprintf(buf, sizeof(buf), "PANIC_OK: Consolida permanentemente el salto de panico activo.");
        return buf;
    }
#ifndef NAVA_SIN_AYUDA
    return helpForCommand(topic);
#else
    // Sin la tabla de ayuda: una linea corta y honesta. Se sigue viendo QUE comando es y que falta
    // un argumento, que es lo unico que el motor necesita saber para no quedarse a medias.
    snprintf(buf, sizeof(buf), "%s: FALTA ARGUMENTO. CONSULTA EL MANUAL.", topic.c_str());
    return buf;
#endif
}

std::string NavaCLIModule::base64Encode(const uint8_t *data, size_t len)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= len) {
        uint32_t n = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
        out += tbl[(n >> 18) & 63];
        out += tbl[(n >> 12) & 63];
        out += tbl[(n >> 6) & 63];
        out += tbl[n & 63];
        i += 3;
    }
    if (i + 1 == len) {
        uint32_t n = data[i] << 16;
        out += tbl[(n >> 18) & 63];
        out += tbl[(n >> 12) & 63];
        out += "==";
    } else if (i + 2 == len) {
        uint32_t n = (data[i] << 16) | (data[i + 1] << 8);
        out += tbl[(n >> 18) & 63];
        out += tbl[(n >> 12) & 63];
        out += tbl[(n >> 6) & 63];
        out += '=';
    }
    return out;
}

