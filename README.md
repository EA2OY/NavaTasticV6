<div align="center">

<a href="https://ea2oy.github.io/NavaTasticV6/"><img src="branding/cartel_navatastic_github.jpg" alt="NavaTastic: firmware para repetidores solares Meshtastic" width="100%"></a>

# NavaTastic V6

**El firmware para que un repetidor solar Meshtastic aguante solo en el monte.**

Se duerme antes de agotar la batería, vuelve con el sol y se maneja entero por radio.

[![Simulador en vivo](https://img.shields.io/badge/Simulador%20en%20vivo-Abrir-ff7a55?style=for-the-badge&logo=googlechrome&logoColor=white)](https://ea2oy.github.io/NavaTasticV6/)
[![Descargar la V6.2 beta](https://img.shields.io/badge/V6.2%20beta-Descargar-4a3fa8?style=for-the-badge&logo=github&logoColor=white)](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-beta1)
[![Flasher web](https://img.shields.io/badge/Flasher%20web-Grabar%20un%20nodo-0EA5E9?style=for-the-badge&logo=usb&logoColor=white)](https://ea2oy.github.io/NavaTastic-Flasher/)

[![Base: Meshtastic 2.8.4](https://img.shields.io/badge/base-Meshtastic%202.8.4-2ea44f)](https://github.com/meshtastic/firmware)
[![Licencia GPL v3](https://img.shields.io/badge/licencia-GPL%20v3-blue)](LICENSE)
[![Estable: V5.3.1](https://img.shields.io/badge/estable-V5.3.1-2ea44f)](https://github.com/EA2OY/NavaTastic/releases/tag/v5.3.1)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-invítame%20a%20un%20café-ff5e5b?logo=kofi&logoColor=white)](https://ko-fi.com/ea2oy)

[Qué es](#-qué-es-esto) · [Simulador](#-pruébalo-sin-tener-un-nodo) · [Qué versión uso](#-qué-versión-uso) · [Qué añade](#-qué-añade) · [Instalar](#-instalar) · [Comandos](#-comandos-nava) · [Manuales](#-manuales) · [English](#-english)

</div>

## 👋 ¿Qué es esto?

**NavaTastic es un firmware**: el programa que se graba en la placa de un nodo de radio. No es una placa ni un aparato que se compre. Está hecho a partir de [Meshtastic](https://meshtastic.org) y pensado para los **repetidores solares** que se dejan en una cumbre.

**¿No conoces Meshtastic?** Imagina que vas al monte con dos amigos y no hay cobertura. Cada uno lleva una radio pequeña, conectada al móvil por Bluetooth, y os escribís mensajes desde una app. Sin internet, sin operadora y sin cuota. Si un mensaje no llega directo, otras radios lo van repitiendo por el camino: a eso se le llama **malla**.

**¿Dónde entra NavaTastic?** Una radio en lo alto de un monte une valles que no se ven entre sí. Pero vive sola, con una batería y un panel solar. Si se queda colgada tras una semana de niebla, alguien tiene que subir a pie a arreglarla. NavaTastic está hecho para ahorrarse ese viaje.

| Si eres… | Empieza por aquí |
| :--- | :--- |
| 🥾 Alguien que va al monte y siente curiosidad | [El simulador](https://ea2oy.github.io/NavaTasticV6/): manda un mensaje y mira cómo salta de cumbre en cumbre |
| 📱 Nuevo en Meshtastic, con ganas de tener una radio | [meshtastic.es](https://meshtastic.es): para llevar encima basta el firmware oficial |
| ⛰️ Quien monta o mantiene repetidores | [Qué versión uso](#-qué-versión-uso) y [cómo se instala](#-instalar) |

<sub>Una malla la montan voluntarios y puede fallar. En el monte no sustituye al 112 ni a un equipo de emergencia.</sub>

> [!WARNING]
> **Para un repetidor que vaya a quedarse en una cumbre, usa la [V5.3.1](https://github.com/EA2OY/NavaTastic/releases/tag/v5.3.1).** Es la que duerme y despierta bien en una placa de verdad.
> La **V6** falla justo ahí: puede reiniciarse en bucle con la batería baja o no despertar. La **V6.2** (y antes la V6.1) trae el arreglo, pero **aún no está confirmado en banco**: úsala solo para pruebas.

## 🗻 Pruébalo sin tener un nodo

<div align="center">

<a href="https://ea2oy.github.io/NavaTasticV6/"><img src="branding/simulador/simulador_malla.gif" alt="Una sierra con quince nodos: el mensaje sale de una mochila y salta de cumbre en cumbre" width="100%"></a>

**[Abrir el simulador](https://ea2oy.github.io/NavaTasticV6/)** · funciona en el navegador y en el móvil, sin instalar nada

</div>

Quince nodos en una sierra inventada. Manda un mensaje, síguelo de cumbre en cumbre, cambia roles, apaga repetidores o escribe comandos `/nava`.

<table>
<tr>
<td width="50%" valign="top"><a href="https://ea2oy.github.io/NavaTasticV6/"><img src="branding/simulador/temporal.jpg" alt="La sierra de noche con cuatro repetidores dormidos"></a><br><b><a href="https://ea2oy.github.io/NavaTasticV6/">Cinco días sin sol</a></b><br>Un temporal de invierno sobre toda la malla. ¿Quién aguanta despierto?</td>
<td width="50%" valign="top"><a href="https://ea2oy.github.io/NavaTasticV6/#agua"><img src="branding/simulador/estanque.jpg" alt="Ondas de radio dibujadas como ondas en un estanque"></a><br><b><a href="https://ea2oy.github.io/NavaTasticV6/#agua">Como una piedra en un estanque</a></b><br>Así viaja un mensaje a todos: en ondas que se cruzan y a veces chocan.</td>
</tr>
<tr>
<td valign="top"><a href="https://ea2oy.github.io/NavaTasticV6/#rolbox"><img src="branding/simulador/roles.jpg" alt="Selector de rol según el sitio del nodo"></a><br><b><a href="https://ea2oy.github.io/NavaTasticV6/#rolbox">¿Qué rol le pongo?</a></b><br>Elige el sitio (cumbre, azotea, mochila o casa) y mira qué hace cada rol.</td>
<td valign="top"><a href="https://ea2oy.github.io/NavaTasticV6/#dos"><img src="branding/simulador/duelo.jpg" alt="Dos mallas iguales con distinto reparto de roles"></a><br><b><a href="https://ea2oy.github.io/NavaTasticV6/#dos">Dos mallas, el mismo mensaje</a></b><br>Los roles recomendados frente a poner a todo el mundo de ROUTER.</td>
</tr>
<tr>
<td valign="top"><a href="https://ea2oy.github.io/NavaTasticV6/invierno.html"><img src="branding/simulador/invierno.jpg" alt="Un repetidor solar de noche"></a><br><b><a href="https://ea2oy.github.io/NavaTasticV6/invierno.html">Invierno en el monte</a></b><br>Un repetidor solar, su batería y las horas de sol de diciembre.</td>
<td valign="top"><a href="https://ea2oy.github.io/NavaTasticV6/emulador.html"><img src="branding/simulador/banco.jpg" alt="Banco de pruebas de V5.3.1 y V6.1"></a><br><b><a href="https://ea2oy.github.io/NavaTasticV6/emulador.html">V5.3.1 frente a V6.1</a></b><br>El código real de los dos firmwares, ejecutado en un chip emulado. No sustituye al banco.</td>
</tr>
</table>

## 🧭 ¿Qué versión uso?

| | Base | Para qué | Dónde |
| :--- | :--- | :--- | :--- |
| ✅ **V5.3.1** | Meshtastic 2.7.26 | **Repetidores de verdad.** Duerme y despierta bien | [Release](https://github.com/EA2OY/NavaTastic/releases/tag/v5.3.1) · [flasher web](https://ea2oy.github.io/NavaTastic-Flasher/) (sale elegida) |
| 🧪 **V6.2 beta** | Meshtastic 2.8.4 | Pruebas en casa y en banco. Las Heltec V3 y V4, sin despertar por batería | [Release y changelog](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-beta1) · [flasher web](https://ea2oy.github.io/NavaTastic-Flasher/) (elígela en la lista) |
| ⚠️ **V6.1 experimental** | Meshtastic 2.8.3 | 39 placas más, **sin probar en ninguna**. Solo para quien quiera ayudar a probarlas | [Release y lista de placas](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.1-experimental1) · [flasher web](https://ea2oy.github.io/NavaTastic-Flasher/) (elígela en la lista) |
| ⛔ **V6** | Meshtastic 2.8.0 | Sustituida por la V6.2. Ya no está en el flasher | [Release](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6) |

**Novedades de la V6.2**

- **Base Meshtastic 2.8.4**, con sus arreglos de seguridad y de memoria.
- **Los ajustes de `/nava` sobreviven a una reparación de la memoria.** La 2.8.4 formatea si la encuentra dañada; NavaTastic los vuelve a guardar después.
- **Al actualizar, manda a cada nodo un mensaje directo** (por ejemplo `/nava ping`). Hasta entonces ignora tus comandos por canal, sin avisar.

**Lo que ya traía la V6.1**

- **Dormir y despertar rehechos.** Recupera la secuencia de la V5.3.1 y, si hay un mensaje saliendo, espera a que termine antes de dormirse.
- **Menos desgaste de la flash.** Fuera la escritura que podía repetirse cada minuto y la de cada arranque.
- **Favoritos por ID.** Puedes añadir un nodo aunque el repetidor todavía no lo haya oído.
- **Control de la repetición.** Comandos nuevos: `set_relay`, `set_base`, `nireq`, `idr`, `repeaters` y `good_practices`. De fábrica vienen apagados.
- **Repaso de `/nava`.** Corregidos los comandos que no hacían lo que decía el manual.

## 🌄 Qué añade

| | |
| :--- | :--- |
| ☀️ **Aguanta sin sol** | Con la batería baja avisa, apaga la radio y duerme con unos **0,4 mA**. Un comparador del propio chip lo despierta cuando la batería se recupera (unos 3,7 V en LiPo). |
| 💾 **Cuida la flash** | La lista de nodos y los diagnósticos viven en RAM. La memoria no se gasta escribiendo lo que se oye en la malla. |
| 📡 **Todo por radio** | Más de 50 comandos `/nava` en un mensaje de texto: batería, ruido, vecinos, canales, potencia, reinicio. Sin cable ni ordenador. |
| ⭐ **Favoritos automáticos** | Un router reconoce a los routers que oye en directo y los hace favoritos (hasta 32), para que entre ellos no se gasten saltos. |
| 🛡️ **Vuelve tras un reset** | Claves, canales, radio y nombre tienen respaldo interno. Si todo falla, vuelve a la malla con una clave de rescate. |
| 📊 **Malla limpia** | NodeInfo y posición cada 72 h y telemetría cada 12 h. Se presenta sin pedir respuesta a toda la red. |
| 🚨 **Botón del pánico** | Una orden pasa toda la malla a otro preset LoRa, de repetidor en repetidor, con vuelta automática si quieres. |

<details>
<summary><b>Los avisos que manda un repetidor solar</b></summary>

<br>

Salen por el canal `Navadmin` o por tu canal privado:

| Aviso | Qué significa |
| :--- | :--- |
| `[Listo]` | Batería recuperada. Despierto, cargando y trabajando. |
| `[Vivo]` | Ha arrancado con la batería al límite. Si no remonta, vuelve a dormir. |
| `[Critico]` | Batería muy baja. Funciona unos 160 s y se apaga limpiamente. |
| `[Sueño]` | Se va a dormir. Incluye la tensión y la temperatura del chip. |
| `[Boot]` | A los 3 minutos de arrancar: motivo del reinicio y versión. |

</details>

## 🔌 Placas

| Placa | V5.3.1 | V6.2 beta |
| :--- | :---: | :---: |
| Faketec (HT-RA62) | ✅ | 🧪 |
| Promicro nRF52840 + E22P | ✅ | 🧪 |
| Seeed Xiao nRF52840 Kit i2c | ✅ | 🧪 |
| Seeed Xiao nRF52840 + E22P | ✅ | 🧪 |
| Seed Solar Node P1 | ✅ | 🧪 |
| Heltec T114 | ✅ | 🧪 |
| Heltec V3 y V4 (ESP32-S3) | ✅ | 🧪 sin despertar por batería |

🧪 = se compila, pendiente de banco. Están en el [release de la V6.2](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-beta1).

> [!IMPORTANT]
> **Las Heltec V3 y V4 no llevan la resiliencia solar.** Tienen los comandos `/nava`, pero su chip no puede vigilar la batería mientras duerme. Por debajo de unos 3,4 V se duermen y **no vuelven solas al recargarse**: hay que pulsar el botón. Tampoco tienen `storm`. Van bien en casa o con alimentación fija; para el monte, usa una placa nRF52840.

> [!CAUTION]
> **¿Tu placa no está en la tabla?** Hay una [descarga experimental](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.1-experimental1) para 39 placas nRF52840 más (RAK, T-Echo, Heltec, Wio Tracker, T1000-E…). **Nadie las ha probado en una placa real**: puede que alguna no arranque. No la pongas en el monte.

Cada placa va en dos versiones: **`R2IG`** es un repetidor fijo y **`R1IG`** un cliente que puedes convertir en repetidor. Los montajes caseros necesitan un divisor de batería de **1 MΩ + 1 MΩ**.

## 🚀 Instalar

1. **Elige el archivo** de tu placa y rama. `.uf2` es para cable USB; `.zip`, para actualizar por Bluetooth. En Heltec V3 y V4 es `.FACTORY.bin`, desde el flasher web.
2. **Grábalo.** Lo más fácil es el **[flasher web](https://ea2oy.github.io/NavaTastic-Flasher/)**: sale la V5.3.1, y la V6.2 beta se elige en la lista. A mano: pulsa RESET dos veces seguidas y arrastra el `.uf2` a la unidad USB que aparece.
3. **Espera un minuto.** Se configura solo, sin reset de fábrica. El PIN de Bluetooth es `654321`.
4. **Añade el canal `Navadmin`** en tu móvil, con la clave `AQ==`, y manda `/nava ping`.
5. **Pon tu clave de administración.** Mientras la tuya esté puesta, la de rescate del proyecto no manda. Compruébalo con `/nava admin_ls`.

> [!CAUTION]
> **No uses «Restaurar copia de seguridad» de la App de Meshtastic.** Puede dejar el nodo sin responder y obligarte a subir a por él.

<details>
<summary><b>Qué se conserva al grabar, y otros detalles</b></summary>

<br>

- **Si el nodo ya llevaba NavaTastic**, no se borra nada: canales, modulación, rol, claves y nombre siguen igual.
- **Si venía con Meshtastic oficial**, se le pone la configuración del proyecto (**SFNarrow**, EU_868, y el canal `Navadmin`). Conserva su identidad, sus claves de administración y su nombre. Sus canales y su modulación se sustituyen.
- **¿Quieres guardar tu identidad por si acaso?** Copia antes tu clave privada desde la App.
- **Los cambios que hagas en la App** (rol, canales, posición, PIN…) pasan solos al respaldo interno.
- **La clave de rescate** solo vuelve si el nodo se queda sin ninguna clave tuya, por un fallo grave de memoria o un borrado total. Es una red de seguridad, no tu llave de diario.
- **Baterías:** el mismo archivo sirve para LiPo y NiMH. La química se elige con `/nava set_chem`. Para NiMH usa Faketec o Xiao Kit i2c.
- **Gestión con botones:** [MeshNavarra Utility](https://github.com/EA2OY/MeshNavarra-Utility).

</details>

## 💬 Comandos `/nava`

Mándalos como un mensaje normal, por privado o en el canal de tu flota. Puedes practicar en el [simulador](https://ea2oy.github.io/NavaTasticV6/).

```text
/nava status            salud del nodo y versión
/nava bat               batería
/nava peers             vecinos que oye en directo
/nava repeaters         quién te repite, y con qué señal   (V6.1+)
/nava fav add !a1b2c3d4 añade un favorito por su ID
/nava reboot            reinicia, con 6 s de margen
```

<details>
<summary><b>Ver la tabla de comandos y quién puede usarlos</b></summary>

<br>

| Comando | Qué hace | Nivel de Acceso |
| :--- | :--- | :--- |
| **`ping` · `status` · `bat` · `power`** | Métricas rápidas: latencia · salud de memoria y versión · % OCV · energía ADC + INA219 | **Canal Abierto / Privado / DM** |
| **`env` · `channel` · `noise`** | Telemetría sensores I2C · ocupación de canal airtime % · piso de ruido LoRa en dBm | **Canal Abierto / Privado / DM** |
| **`peers` · `rxlog` · `afc` · `reset_reason`** | Vecinos directos · últimos 5 paquetes recibidos · deriva TCXO Hz · motivo del reinicio (RESETREAS) | **Broadcast con `!ID` / Privado / DM** |
| **`stats` · `log [n]` · `route` · `trace`** | Auditoría de extremos (temperatura, batería, tráfico RX/TX/Enrutados) · buffer RAM · traceroute desacoplado (8s) | **Broadcast con `!ID` / Privado / DM** |
| **`set_preset` · `set_url`** | Preset LoRa estándar · canales y radio de una vez con un enlace de Meshtastic (la potencia no se toca) | **Canal Privado / DM** · `set_url` solo DM de Administrador |
| **`set_relay` · `set_base` · `nireq` · `idr`** 🆕 | Cómo repite el nodo: textos siempre, ventana de favoritos, peticiones de NodeInfo, duplicados | **Individual (`!ID`) / DM** |
| **`repeaters` · `good_practices`** 🆕 | Qué vecinos te repiten y con qué señal · intervalos recomendados de un golpe | **Individual (`!ID`) / DM** |
| **`panic` · `panic_ok`** | Evacuación simultánea de toda la cordillera en $T$ minutos · consolidación / cancelación de retorno | **Canal Privado / DM** |
| **`ch_ls` · `ch_set` · `ch_del` · `ch_url`** | Gestión de Canal 0 y secundarios (0-7) · configuración con clave Base64 · exportación URL Meshtastic | **Canal Privado / DM** |
| **`set_cli_chan` · `navadmin_mute` · `ch_reset`** | Redirección de CLI a canal privado · silenciamiento de Navadmin · reset de canales a fábrica | **Canal Privado / DM** |
| **`set_ok_to_mqtt` · `ch_mqtt`** | Autorización global MQTT de la flota · conmutación granular de pasarela por canal | **Canal Privado (Lote) / DM** |
| **`set_pos_tx` · `set_nodeinfo_tx` · `set_telem_tx`** | Control de difusión periódica de posición (72h/off) · NodeInfo de flota · cadencia telemetría | **Canal Privado (Lote) / DM** |
| **`ign add/del/clear/ls`** | Lista negra persistente contra nodos saboteadores/spam (descarte inmediato en enrutador) | **Canal Privado (Lote) / DM** |
| **`mute` · `test_tx` · `db_purge`** | Silenciado temporal de reenvío · ráfaga de prueba RF · purga de memoria RAM | **Canal Privado (Lote) / DM** |
| **`set_pos` · `pos_clear` · `set_name` · `set_pin`** | Coordenadas fijas persistentes · borrado de posición fija · nombre persistente a resets (`set_name flush`) · PIN BLE fijo | **Individual (`!ID`) / DM** |
| **`set_chem` · `set_vbat` · `set_vwake`** | Cambio de química de batería (`lipo/nimh/sodium/lifepo4`) · umbral de corte mV · despertar LPCOMP | **Canal Privado / DM** |
| **`set_txpower` · `set_hops` · `set_role` · `set_tz`** | Potencia de transmisión LoRa · límite de saltos · cambio de rol semi-permanente · zona horaria | **Canal Privado / DM** |
| **`storm` · `txoff` · `txon` · `ble` · `sleepmsg`** | Hibernación por tormenta · control de transmisión LoRa · Bluetooth on/off · avisos solares | **Canal Privado / DM** |
| **`fav add/rm/ls/auto`** | Gestión de favoritos con bypass 0-Hop y auto-favoriteo de routers vecinos directos (hasta 32) | **Individual (`!ID`) / DM** |
| **`admin_ls` · `keys_ls` · `keys_clear`** | Consulta de claves admin activas · claves persistidas en disco · borrado de claves persistidas | **Solo DM de Administrador** |
| **`reboot` · `factory_reset` · `full_reset` · `wipe`** | Reinicio suave (gracia 6s) · reset de fábrica · reset completo sin perder claves PKI · purga nuclear | **Solo DM de Administrador** |

</details>

## 📚 Manuales

| | PDF | Texto |
| :--- | :--- | :--- |
| **Comandos `/nava`** | [Descargar](docs/pdf/Manual_NavaTastic.pdf) | [Leer](docs/Manual_NavaTastic.md) |
| **Uso e instalación** | [Descargar](docs/pdf/Manual_uso_NavaTastic.pdf) | [Leer](docs/Manual_uso_NavaTastic.md) |

<details>
<summary><b>🧩 Compilar y cómo está hecho el repositorio</b></summary>

<br>

- **Base:** [meshtastic/firmware](https://github.com/meshtastic/firmware) **2.8.4** (commit `24904d0`), con los cambios de NavaTastic encima.
- **Qué es nuestro:** el motor `src/modules/NavaCLI*`, `src/mesh/NavaRelay.*`, las variantes `variants/nrf52840/navarrico.ini` y `variants/esp32s3/navarrico_esp32.ini`, los perfiles de `profiles/` y cambios en NodeDB, Router, radio, energía, posición y telemetría.
- **Compilar una placa:** `pio run -e navarrico_faketec_sx1262_r2ig`
- **Compilar las 16 variantes:** `pio run` (12 nRF52840 y 4 ESP32).
- **Tu clave de administración** se puede dejar compilada en el perfil de `profiles/`.
- **El simulador** vive en la rama [`gh-pages`](https://github.com/EA2OY/NavaTasticV6/tree/gh-pages).

</details>

## 🤝 Gracias

A **JBAU92** y su [firmware_solar_fix](https://github.com/JBAU92/firmware_solar_fix): sin esa base, NavaTastic no existiría. A la **malla de Navarra** y a las mallas vecinas, a toda la gente de **Meshtastic España** que ha probado, ayudado e inspirado, y al equipo de **[Meshtastic](https://meshtastic.org)** por el firmware libre sobre el que se construye todo esto.

El proyecto es libre, gratuito y sin ánimo de lucro. Si te apetece ayudar con las placas de prueba:

<div align="center">

[![Apoyar en Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/ea2oy)

</div>

<details>
<summary><b>Licencia y descargo de responsabilidad</b></summary>

<br>

- **Licencia:** [GPL v3](LICENSE), la misma de Meshtastic. El código de los binarios publicados está en este repositorio.
- **Sin garantía.** Se distribuye tal cual; úsalo bajo tu responsabilidad.
- **Montaje:** un repetidor solar va en altura, con baterías. El montaje, el dimensionado, el mantenimiento y cumplir la normativa son cosa de quien lo instala.
- NavaTastic es un proyecto independiente, sin vínculo oficial con Meshtastic ni con meshtastic.es, y ajeno a los montajes de terceros.

</details>

---

## 🇬🇧 English

**NavaTastic is firmware**, not a board: a [Meshtastic](https://meshtastic.org) fork for **solar repeaters** that nobody can easily reach. Meshtastic lets small, low-cost radios paired with a phone exchange text messages with no mobile coverage or internet, relaying them from radio to radio. NavaTastic puts the repeater to sleep before the battery dies, wakes it when the sun returns, and lets you manage it entirely over the air. The default setup is **SFNarrow, EU_868**.

**[Open the live mesh simulator](https://ea2oy.github.io/NavaTasticV6/)** (in Spanish, no install needed).

> [!WARNING]
> **On a deployed repeater, use [V5.3.1](https://github.com/EA2OY/NavaTastic/releases/tag/v5.3.1).** V6 can reboot in a loop on low battery or fail to wake up. **V6.2 beta** carries the fix, but it is **not yet confirmed on the bench**: use it for testing only.

<details>
<summary><b>Features, install and downloads</b></summary>

<br>

**What it adds**

- **Energy resilience.** On low battery it warns you and goes into deep sleep at about 0.4 mA. A hardware comparator wakes it when the battery recovers (about 3.7 V on LiPo).
- **Flash protection.** The node list and diagnostics stay in RAM.
- **50+ `/nava` commands** sent as plain text messages. No cable, no computer.
- **Automatic favourites** between routers that hear each other directly (up to 32).
- **Survives resets.** Keys, channels, radio settings and name have an internal backup.
- **Quiet by default.** NodeInfo and position every 72 h, telemetry every 12 h.
- **Panic button.** One command moves the whole mesh to another LoRa preset.

**New in V6.2:** Meshtastic 2.8.4 base, and `/nava` settings now survive a flash repair. After updating, send each node a direct message (such as `/nava ping`); until then it silently ignores your channel commands.

**Since V6.1:** reworked sleep and wake sequence, fewer flash writes, favourites by ID, and new relay commands (`set_relay`, `set_base`, `nireq`, `idr`, `repeaters`, `good_practices`).

**Install**

1. Pick the file for your board. `R2IG` is a fixed repeater; `R1IG` is a client you can turn into one.
2. Flash it with the **[web flasher](https://ea2oy.github.io/NavaTastic-Flasher/)** (V5.3.1 is preselected; pick V6.2 beta from the list to test it), or double-tap RESET and drag the `.uf2` onto the USB drive. V6.2 beta files are in [its release](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-beta1). The `.zip` is for Bluetooth OTA.
3. Wait a minute. It sets itself up, no factory reset needed. The Bluetooth PIN is `654321`.
4. Add a channel called `Navadmin` with key `AQ==` and send `/nava ping`.
5. Set your own admin key. While yours is in place, the project's rescue key has no power. Check with `/nava admin_ls`.

**Do not use "Restore backup" in the Meshtastic app**: it can leave the node unresponsive.

A node that already ran NavaTastic keeps everything. One coming from official Meshtastic keeps its identity, admin keys and name; its channels and modulation are replaced.

**Boards:** Faketec, Promicro + E22P, Xiao Kit i2c, Xiao + E22P, Seed Solar Node P1, Heltec T114 and Heltec V3/V4. The Heltec V3/V4 (ESP32-S3) have the `/nava` commands but **no solar resilience**: below about 3.4 V they sleep and do not come back by themselves when recharged. DIY builds need a 1 MΩ + 1 MΩ battery divider.

**Experimental boards:** there is a [separate download](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.1-experimental1) for 39 more nRF52840 boards (RAK, T-Echo, Heltec, Wio Tracker, T1000-E…). **None has been tested on real hardware**, so some may not boot. For testing at home only.

**Manuals** (with an English section): [`/nava` commands](docs/pdf/Manual_NavaTastic.pdf) · [use and installation](docs/pdf/Manual_uso_NavaTastic.pdf)

**License:** [GPL v3](LICENSE), without warranty of any kind. Thanks to **JBAU92** for [firmware_solar_fix](https://github.com/JBAU92/firmware_solar_fix), the Navarra mesh and the Meshtastic team.

</details>
