#pragma once
#include <stdint.h>

/**
 * NAVARICO: dormir y despertar por bateria en placas EXPERIMENTALES (-DNAVA_EXPERIMENTAL en su env).
 *
 * Nadie ha probado estas placas en banco, asi que:
 *  - Viene APAGADO. Se enciende con /nava batsleep on y se guarda en un fichero propio.
 *  - El comparador va referido a VDD, y VDD cae con la bateria baja y se recupera al cargar. La referencia se
 *    elige para el VDD recuperado; el permiso para dormirse se comprueba con el VDD de ese momento.
 *  - Si ningun umbral queda por encima de la bateria actual, el nodo NO se duerme: no despertaria.
 */
#ifdef NAVA_EXPERIMENTAL
namespace navaBat
{
struct Plan {
    uint8_t ref16;   // referencia del comparador en dieciseisavos de VDD. 0 = no hay ninguna valida
    uint16_t wakeMv; // despertar previsto, con el regulador ya recuperado (VDD >= 3300 mV)
    uint16_t nowMv;  // la misma referencia con el VDD de este momento
    uint16_t vddMv;  // VDD medido
};

constexpr uint16_t OFICIAL_MIN_MV = 3100; // corte de Meshtastic cuando esto esta apagado
constexpr uint8_t OFICIAL_LECTURAS = 10;

bool enabled();
bool setEnabled(bool on);
void setChemistry(uint8_t chem);
uint16_t cutoffMv();
void setCutoff(uint16_t mv);

Plan makePlan();                 // mide VDD y elige la referencia para el corte y la quimica actuales
bool canWakeFrom(uint16_t vbat); // hay plan y esta bateria queda por debajo del despertar, con margen
void arm();                      // fija para cpuDeepSleep() el plan que acaba de validar canWakeFrom()
const Plan &armed();             // ref16 = 0 si el sueno no lo ha pedido la bateria
} // namespace navaBat
#endif
