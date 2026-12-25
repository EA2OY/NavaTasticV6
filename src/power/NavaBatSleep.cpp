#include "configuration.h"

#ifdef NAVA_EXPERIMENTAL
#include "FSCommon.h"
#include "NavaBatSleep.h"
#include "NodeDB.h"
#include "SPILock.h"
#include "concurrency/LockGuard.h"

#ifndef NAVA_EXP_AIN
#error "NAVA_EXPERIMENTAL necesita NAVA_EXP_AIN: la entrada analogica (0-7) a la que llega la bateria"
#endif
static_assert(NAVA_EXP_AIN >= 0 && NAVA_EXP_AIN <= 7, "NAVA_EXP_AIN fuera de rango");

uint16_t getVDDVoltage(); // main-nrf52.cpp

namespace navaBat
{
static constexpr const char *FILE_NAME = "/navabat.on"; // si existe, esta encendido
static constexpr uint16_t MARGEN_MV = 150;              // minimo entre el corte y el despertar
static constexpr uint16_t VDD_RECUPERADO_MV = 3300;     // regulador fuera de caida
static constexpr uint16_t OBJETIVO_MV = 350;            // lo deseado: 3750 mV en LiPo

static int8_t state = -1; // -1 = aun sin leer
static uint8_t chemistry = 0;
static uint16_t cutoff = USERPREFS_LOW_BATTERY_SLEEP_THRESHOLD_MV;
static Plan lastPlan = {}; // el ultimo que canWakeFrom() dio por bueno
static Plan armedPlan = {};

bool enabled()
{
    if (state < 0) {
        concurrency::LockGuard g(spiLock);
        state = FSCom.exists(FILE_NAME) ? 1 : 0;
    }
    return state == 1;
}

bool setEnabled(bool on)
{
    if (enabled() == on)
        return true; // sin cambios: ni una escritura
    concurrency::LockGuard g(spiLock);
    if (on) {
        File f = FSCom.open(FILE_NAME, FILE_O_WRITE);
        if (!f)
            return false;
        const uint8_t uno = 1;
        const bool ok = f.write(&uno, 1) == 1;
        f.close();
        if (!ok)
            return false;
    } else if (!FSCom.remove(FILE_NAME)) {
        return false;
    }
    state = on;
    return true;
}

void setChemistry(uint8_t chem)
{
    chemistry = chem;
}

uint16_t cutoffMv()
{
    return cutoff;
}

void setCutoff(uint16_t mv)
{
    // Como en el resto de placas: el corte elegido baja el del perfil, nunca lo sube.
    cutoff = mv < USERPREFS_LOW_BATTERY_SLEEP_THRESHOLD_MV ? mv : USERPREFS_LOW_BATTERY_SLEEP_THRESHOLD_MV;
}

Plan makePlan()
{
    Plan best = {};
    best.vddMv = getVDDVoltage();
    static const uint8_t AIN_GPIO[8] = {2, 3, 4, 5, 28, 29, 30, 31}; // AIN0-AIN7 = P0.xx en el nRF52840
    if (g_ADigitalPinMap[BATTERY_PIN] != AIN_GPIO[NAVA_EXP_AIN] || best.vddMv < 1700 || best.vddMv > 3600)
        return best;

    const float mult = config.power.adc_multiplier_override > 0 ? config.power.adc_multiplier_override : (float)(ADC_MULTIPLIER);
    // Por encima de esto una celda cargada quiza no llegue nunca: 2 = sodio, 3 = LiFePO4
    const uint16_t maxMv = chemistry == 3 ? 3350 : chemistry == 2 ? 3800 : 4080;
    const int target = cutoff + OBJETIVO_MV;
    const uint16_t vddWake = best.vddMv > VDD_RECUPERADO_MV ? best.vddMv : VDD_RECUPERADO_MV;
    int bestDist = 0x7FFF;
    for (uint8_t n = 1; n <= 15; n++) {
        const int mv = (int)(vddWake * mult * n / 16.0f);
        const int dist = mv > target ? mv - target : target - mv;
        if (mv >= cutoff + MARGEN_MV && mv <= maxMv && dist < bestDist) {
            bestDist = dist;
            best.ref16 = n;
            best.wakeMv = mv;
            best.nowMv = (uint16_t)(best.vddMv * mult * n / 16.0f);
        }
    }
    return best;
}

bool canWakeFrom(uint16_t vbat)
{
    const Plan p = makePlan();
    if (!p.ref16 || vbat + 100 > p.nowMv) // debe empezar por debajo de la referencia de AHORA
        return false;
    lastPlan = p;
    return true;
}

void arm()
{
    armedPlan = lastPlan; // sin volver a medir: se arma justo lo que se comprobo
}

const Plan &armed()
{
    return armedPlan;
}
} // namespace navaBat
#endif
