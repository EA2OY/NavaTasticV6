// NAVARICO: comandos /nava de repeticion y buenas practicas. Logica en mesh/NavaRelay.
#include "NavaCLIModule.h"
#include "NodeDB.h"
#include "NodeInfoModule.h"
#include "configuration.h"
#include "main.h"
#include "mesh/NavaRelay.h"
#include "power/NavaBatSleep.h"
#include <stdlib.h>
#include <string.h>

static bool startsWithWord(const std::string &cmd, const char *word, std::string &arg)
{
    const size_t n = strlen(word);
    if (cmd.compare(0, n, word) != 0 || (cmd.length() > n && cmd[n] != ' '))
        return false;
    arg = cmd.substr(n);
    while (!arg.empty() && arg.front() == ' ')
        arg.erase(0, 1);
    while (!arg.empty() && arg.back() == ' ')
        arg.pop_back();
    return true;
}

bool NavaCLIModule::isRelayCommand(const std::string &cmd)
{
    std::string arg;
    for (const char *w : {"set_relay", "set_base", "nireq", "idr", "repeaters", "good_practices"})
        if (startsWithWord(cmd, w, arg))
            return true;
#ifdef NAVA_EXPERIMENTAL
    if (startsWithWord(cmd, "batsleep", arg))
        return true;
#endif
    return false;
}

std::string NavaCLIModule::relayHelp(const std::string &topic)
{
#ifdef NAVA_EXPERIMENTAL
    if (topic == "batsleep") {
        const navaBat::Plan p = navaBat::makePlan();
        char b[230], w[80];
        if (p.ref16)
            snprintf(w, sizeof(w), "despertaria a %u mV (%u/16; ahora %u)", (unsigned)p.wakeMv, (unsigned)p.ref16,
                     (unsigned)p.nowMv);
        else
            snprintf(w, sizeof(w), "SIN UMBRAL VALIDO: no se dormira");
        snprintf(b, sizeof(b), "BATSLEEP (EXPERIMENTAL, SIN PROBAR): %s\nCorte %u mV, VDD %u mV, AIN%d, %s\nUSO: batsleep [on|off]",
                 navaBat::enabled() ? "ON" : "OFF", (unsigned)navaBat::cutoffMv(), (unsigned)p.vddMv, NAVA_EXP_AIN, w);
        return b;
    }
#endif
    const navaRelay::Settings &s = navaRelay::get();
    char buf[220];
    if (topic == "set_relay") {
        const char *m = s.mode == 2 ? "ALWAYS" : s.mode == 1 ? "TEXT" : "NORMAL";
        snprintf(buf, sizeof(buf),
                 "REPETICION ACT: %s. USO: set_relay [normal|text|always]\ntext: repite siempre los textos. always: repite "
                 "siempre todo (SATURA la malla: solo si el nodo no puede ser router)",
                 m);
        return buf;
    }
    if (topic == "set_base") {
        snprintf(buf, sizeof(buf), "CLIENT_BASE ACT: %s. USO: set_base [late|early]\nVentana al repetir a sus favoritos (oficial: late)",
                 s.baseEarly ? "EARLY" : "LATE");
        return buf;
    }
    if (topic == "nireq") {
        snprintf(buf, sizeof(buf),
                 "FILTRO DE PETICIONES NODEINFO: %s. USO: nireq [on|off]\non: ni contesta ni repite las peticiones por difusion. OJO: tampoco repite la presentacion de un nodo cuando pide respuesta",
                 s.dropNodeInfoReq ? "ON" : "OFF");
        return buf;
    }
    if (topic == "idr")
        return "USO: idr add XX | idr rm XX | idr ls | idr clear\nXX = ultimo byte (hex) de un repetidor cuyos duplicados no "
               "deben cancelar los nuestros";
    if (topic == "repeaters")
        return "USO: repeaters [30-300 s]\nEnvia la baliza de este nodo y dice que vecinos la repiten y con que senal";
    if (topic == "good_practices")
        return "good_practices: NodeInfo y posicion a 72h como minimo, posicion inteligente OFF y telemetria activa a 24h como minimo";
    return "";
}

void NavaCLIModule::handleRelayCommand(const std::string &cmd, uint8_t ch, NodeNum dest, uint8_t hops)
{
    navaRelay::Settings s = navaRelay::get();
    std::string arg;
    auto reply = [&](const std::string &t) { enqueueResponse(dest, ch, t, true, false, hops); };
    auto store = [&](const char *ok) {
        reply(navaRelay::set(s) ? std::string(ok) : std::string(ok) + " (SOLO EN RAM: no se pudo guardar)");
    };

#ifdef NAVA_EXPERIMENTAL
    if (startsWithWord(cmd, "batsleep", arg)) {
        if (arg != "on" && arg != "off")
            reply(relayHelp("batsleep"));
        else if (arg == "on" && navaBat::makePlan().nowMv < navaBat::cutoffMv() + 100)
            reply("ERR: SIN UMBRAL DE DESPERTAR VALIDO EN ESTA PLACA. VER: /nava batsleep");
        else if (!navaBat::setEnabled(arg == "on"))
            reply("ERR: NO SE PUDO GUARDAR");
        else
            reply(arg == "on" ? "OK: DORMIR POR BATERIA ACTIVADO. SIN PROBAR EN ESTA PLACA: pruebalo a mano antes de colgarla"
                              : "OK: DORMIR POR BATERIA DESACTIVADO");
        return;
    }
#endif

    if (startsWithWord(cmd, "set_relay", arg)) {
        if (arg == "normal" || arg == "text" || arg == "always") {
            s.mode = arg == "always" ? 2 : arg == "text" ? 1 : 0;
            const bool noRepite = config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT_MUTE ||
                                  config.device.rebroadcast_mode == meshtastic_Config_DeviceConfig_RebroadcastMode_NONE;
            if (s.mode && noRepite)
                store("OK: GUARDADO, PERO SIN EFECTO: este nodo no repite (rol MUTE o rebroadcast NONE)");
            else
                store(s.mode == 2   ? "OK: REPITE SIEMPRE TODO. Usar solo si no puede ser router"
                      : s.mode == 1 ? "OK: REPITE SIEMPRE LOS TEXTOS"
                                    : "OK: REPETICION NORMAL");
        } else
            reply(relayHelp("set_relay"));
    } else if (startsWithWord(cmd, "set_base", arg)) {
        if (arg == "late" || arg == "early") {
            s.baseEarly = arg == "early";
            store(config.device.role == meshtastic_Config_DeviceConfig_Role_CLIENT_BASE
                      ? "OK: VENTANA DE CLIENT_BASE CAMBIADA"
                      : "OK: GUARDADO, PERO SOLO ACTUA CON EL ROL CLIENT_BASE");
        } else
            reply(relayHelp("set_base"));
    } else if (startsWithWord(cmd, "nireq", arg)) {
        if (arg == "on" || arg == "off") {
            s.dropNodeInfoReq = arg == "on";
            store(s.dropNodeInfoReq ? "OK: FILTRO DE PETICIONES NODEINFO ACTIVADO" : "OK: FILTRO DE PETICIONES NODEINFO DESACTIVADO");
        } else
            reply(relayHelp("nireq"));
    } else if (startsWithWord(cmd, "idr", arg)) {
        const bool add = arg.rfind("add ", 0) == 0, rm = arg.rfind("rm ", 0) == 0;
        if (arg == "ls") {
            std::string out = "IDR:";
            char b[8];
            for (uint8_t i = 0; i < s.ignoredCount; i++) {
                snprintf(b, sizeof(b), " %02x", s.ignoredRelays[i]);
                out += b;
            }
            reply(s.ignoredCount ? out : "IDR: NINGUNO");
        } else if (arg == "clear") {
            s.ignoredCount = 0;
            memset(s.ignoredRelays, 0, sizeof(s.ignoredRelays));
            store("OK: LISTA IDR VACIA");
        } else if (add || rm) {
            const std::string hex = arg.substr(add ? 4 : 3);
            const uint8_t id = (uint8_t)strtoul(hex.c_str(), nullptr, 16);
            if (hex.empty() || hex.length() > 2 || hex.find_first_not_of("0123456789abcdef") != std::string::npos || id == 0) {
                reply("ERR: USA EL ULTIMO BYTE EN HEX (01-ff). Ej: idr add a4");
                return;
            }
            uint8_t pos = 0;
            while (pos < s.ignoredCount && s.ignoredRelays[pos] != id)
                pos++;
            const bool found = pos < s.ignoredCount;
            if (add && found) {
                reply("OK: YA ESTABA EN LA LISTA");
            } else if (add && s.ignoredCount >= navaRelay::MAX_IGNORED_RELAYS) {
                reply("ERR: LISTA LLENA (8)");
            } else if (add) {
                s.ignoredRelays[s.ignoredCount++] = id;
                store("OK: DUPLICADOS DE ESE REPETIDOR IGNORADOS");
            } else if (!found) {
                reply("ERR: NO ESTABA EN LA LISTA");
            } else {
                for (; pos + 1 < s.ignoredCount; pos++)
                    s.ignoredRelays[pos] = s.ignoredRelays[pos + 1];
                s.ignoredRelays[--s.ignoredCount] = 0;
                store("OK: REPETIDOR QUITADO DE LA LISTA");
            }
        } else
            reply(relayHelp("idr"));
    } else if (startsWithWord(cmd, "repeaters", arg)) {
        const uint32_t secs = arg.empty() ? 60 : strtoul(arg.c_str(), nullptr, 10);
        if (secs < 30 || secs > 300) {
            reply(relayHelp("repeaters"));
        } else if (navaRelay::scanRunning()) {
            reply("ERR: YA HAY UN ESCANEO EN MARCHA");
        } else if (!nodeInfoModule || !nodeInfoModule->sendOurNodeInfo(NODENUM_BROADCAST)) {
            reply("ERR: NO SE PUDO ENVIAR LA BALIZA DE PRUEBA");
        } else {
            navaRelay::startScan(secs * 1000);
            relayScanDest = dest;
            relayScanChannel = ch;
            relayScanHops = hops;
            char b[60];
            snprintf(b, sizeof(b), "OK: ESCUCHANDO REPETIDORES %u s", (unsigned)secs);
            reply(b);
        }
    } else if (startsWithWord(cmd, "good_practices", arg)) {
        if (!arg.empty()) {
            reply(relayHelp("good_practices"));
            return;
        }
        applyGoodPractices(ch, dest, hops);
    }
}

void NavaCLIModule::applyGoodPractices(uint8_t ch, NodeNum dest, uint8_t hops)
{
    static constexpr uint32_t H72 = 72UL * 3600, H24 = 24UL * 3600;
    bool cfg = false, mod = false, pr = false;
    // Solo se alargan intervalos: quien ya emite menos que esto se queda como esta.
    auto fix = [](uint32_t &v, uint32_t want, bool &flag) {
        if (v < want) {
            v = want;
            flag = true;
        }
    };
    // El respaldo guarda SIEMPRE el valor activo; si no, el arranque siguiente lo desharia.
    auto keep = [&](uint32_t &saved, uint32_t live) {
        if (saved != live) {
            saved = live;
            pr = true;
        }
    };
    // 0 = apagado por el operador: se respeta, no se enciende nada.
    if (config.device.node_info_broadcast_secs != 0) {
        fix(config.device.node_info_broadcast_secs, H72, cfg);
        keep(prefs.nodeinfo_tx_secs, config.device.node_info_broadcast_secs);
        if (prefs.nodeinfo_configured != 1) {
            prefs.nodeinfo_configured = 1;
            pr = true;
        }
    }
    if (config.position.position_broadcast_secs != 0) {
        fix(config.position.position_broadcast_secs, H72, cfg);
        keep(prefs.pos_tx_secs, config.position.position_broadcast_secs);
        if (prefs.pos_configured != 1) {
            prefs.pos_configured = 1;
            pr = true;
        }
    }
    if (config.position.position_broadcast_smart_enabled) {
        config.position.position_broadcast_smart_enabled = false;
        cfg = true;
    }
    auto &t = moduleConfig.telemetry;
    auto tel = [&](uint32_t &live, uint32_t &saved) {
        if (live != 0 && live < H24) {
            fix(live, H24, mod);
            keep(saved, live);
            if (prefs.telem_configured != 1) {
                prefs.telem_configured = 1;
                pr = true;
            }
        }
    };
    tel(t.device_update_interval, prefs.telem_device_secs);
    tel(t.environment_update_interval, prefs.telem_env_secs);
    tel(t.power_update_interval, prefs.telem_power_secs);
    tel(t.air_quality_interval, prefs.telem_air_secs);
    tel(t.health_update_interval, prefs.telem_health_secs);

    // Una sola tanda de escrituras, y ninguna si ya estaba todo aplicado.
    if (cfg || mod)
        nodeDB->saveToDisk((cfg ? SEGMENT_CONFIG : 0) | (mod ? SEGMENT_MODULECONFIG : 0));
    if (pr)
        saveResiliencePrefs();
    enqueueResponse(dest, ch,
                    (cfg || mod || pr) ? "OK: BUENAS PRACTICAS APLICADAS (NodeInfo/pos >= 72h, pos inteligente OFF, telemetria >= 24h)"
                                       : "OK: YA ESTABAN APLICADAS",
                    true, false, hops);
}

void NavaCLIModule::relayTick()
{
    if (!navaRelay::scanFinished())
        return;
    const navaRelay::ScanEntry *e = nullptr;
    const uint8_t n = navaRelay::scanResults(e);
    std::string out = n ? "REPETIDORES DE ESTE NODO:\n" : "NINGUN VECINO HA REPETIDO LA BALIZA";
    for (uint8_t i = 0; i < n; i++) {
        char b[80];
        NodeNum num = 0;
        const meshtastic_NodeInfoLite *node =
            nodeDB->resolveUniqueLastByte(e[i].relay, true, &num) ? nodeDB->getMeshNode(num) : nullptr;
        snprintf(b, sizeof(b), "*%02x %s x%u SNR %.1f RSSI %d\n", e[i].relay, node ? node->short_name : "?", e[i].count, e[i].snr,
                 e[i].rssi);
        out += b;
    }
    enqueueResponse(relayScanDest, relayScanChannel, out, true, false, relayScanHops);
}
