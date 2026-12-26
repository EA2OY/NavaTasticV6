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

[Qué es](#-qué-es-esto) · [Qué añade](#-qué-le-añade-al-firmware-normal) · [Simulador](#-pruébalo-sin-tener-un-nodo) · [Qué versión uso](#-qué-versión-uso) · [Instalar](#-instalar) · [Comandos](#-comandos-nava) · [Manuales](#-manuales) · [English](#-english)

</div>

## 👋 ¿Qué es esto?

**NavaTastic es un firmware**: el programa que se graba en la placa de un nodo de radio. No es una placa ni un aparato que se compre. Está hecho a partir de [Meshtastic](https://meshtastic.org) y pensado para los **repetidores solares** que se dejan en una cumbre.

**¿No conoces Meshtastic?** Imagina que vas al monte con dos amigos y no hay cobertura. Cada uno lleva una radio pequeña, conectada al móvil por Bluetooth, y os escribís mensajes desde una app. Sin internet, sin operadora y sin cuota. Si un mensaje no llega directo, otras radios lo van repitiendo por el camino: a eso se le llama **malla**.

**¿Dónde entra NavaTastic?** Una radio en lo alto de un monte une valles que no se ven entre sí. Pero vive sola, con una batería y un panel solar. Si se queda colgada tras una semana de niebla, alguien tiene que subir a pie a arreglarla. NavaTastic está hecho para ahorrarse ese viaje.

| Si eres… | Empieza por aquí |
| :--- | :--- |
| 🥾 Alguien que va al monte y siente curiosidad | [El simulador](https://ea2oy.github.io/NavaTasticV6/): manda un mensaje y mira cómo salta de cumbre en cumbre |
| 📱 Nuevo en Meshtastic, con ganas de tener una radio | [meshtastic.es](https://meshtastic.es): para llevar encima basta el firmware oficial |
| ⛰️ Quien monta o mantiene repetidores | [Qué le añade al firmware normal](#-qué-le-añade-al-firmware-normal), [qué versión uso](#-qué-versión-uso) y [cómo se instala](#-instalar) |

<sub>Una malla la montan voluntarios y puede fallar. En el monte no sustituye al 112 ni a un equipo de emergencia.</sub>

> [!WARNING]
> **Para un repetidor que vaya a quedarse en una cumbre, usa la [V5.3.1](https://github.com/EA2OY/NavaTastic/releases/tag/v5.3.1).** Es la que más tiempo lleva funcionando ahí arriba.
> La **V6.2 beta** ya **duerme y despierta bien en placa real** en Faketec, Promicro + E22P y Xiao Kit (i2c y E22P). Le faltan semanas al sol. La **V6** a secas no la uses: puede reiniciarse en bucle con la batería baja o no despertar.

## 🧠 ¿Qué le añade al firmware normal?

Meshtastic está pensado para que cualquiera lleve una radio encima, y para eso basta el oficial. Un repetidor solar en una cumbre es otra cosa: nadie lo mira, nadie lo enchufa, y cada fallo cuesta una subida a pie. NavaTastic trabaja en esos fallos.

| Cuando… | Meshtastic oficial 2.8.4 | NavaTastic V6.2 |
| :--- | :--- | :--- |
| **se acaba la batería** | Se duerme a unos 3,1 V, sin avisar. En una Promicro, Faketec o Xiao **no vuelve solo** al recargarse | Avisa por radio, se duerme antes (3,4 V en LiPo; 3,5 V con E22P) y está hecho para **volver solo** en las seis placas nRF52840 ¹ |
| **la malla es grande** | Guarda la lista de nodos en la flash hasta **una vez por minuto** mientras haya cambios | Guarda solo los nodos importantes, como mucho **cada 6 horas** |
| **un fallo lo deja de fábrica** | Pierde canales, radio y claves de administración. Sin región puesta, no transmite | Recupera del respaldo interno lo que tenías y **sigue en la malla** |
| **hay que cambiarle algo** | App o programa de administración | Lo mismo, y además **un mensaje de texto**: `/nava …` |
| **hay varios repetidores** | Los favoritos se ponen a mano, uno a uno | Cada router hace favoritos a los que oye en directo, **él solo** |
| **el canal está lleno** | Se presenta cada 3 horas | Se presenta cada **72 horas** y deja sitio a los mensajes |
| **hay que mover toda la red de canal de radio** | Nodo por nodo | **Una sola orden**, que pasa de repetidor en repetidor |

<sub>¹ Con la V6.2, probado en placa real en Faketec, Promicro + E22P y Xiao Kit (i2c y E22P). Falta probarlo en la Seed Solar y la T114. Las Heltec V3 y V4 (ESP32-S3) no despiertan solas con ningún firmware NavaTastic V6.</sub>

### ☀️ Aguanta sin sol

Tras varios días de niebla, un nodo normal apura la batería hasta caerse, y puede quedarse así aunque vuelva el sol. NavaTastic se adelanta:

1. **Avisa** por la malla de que está bajo de batería, con la tensión exacta.
2. **Se duerme** entero, radio incluida: unos **0,4 mA**.
3. **Espera al sol.** Un comparador del propio chip vigila la batería sin gastar casi nada.
4. **Despierta** cuando se ha recargado de verdad (unos **3,7 V** en LiPo) y escribe que está listo. No lo hace antes, para no estar encendiéndose y apagándose con cada rayo de sol.

Vale para **LiPo, NiMH, sodio y LiFePO4** según la placa, y se elige con un mensaje.

### 💾 Cuida la memoria flash

La memoria de la placa aguanta un número limitado de escrituras. En una malla con mucha gente, apuntar cada novedad la va gastando, y una memoria gastada acaba en una placa muerta en lo alto de un monte. NavaTastic tiene en RAM la lista de nodos, el historial y los diagnósticos. A la flash solo van los nodos que importan (favoritos, administradores, routers directos) y tus ajustes cuando los cambias.

### 📡 Se maneja entero por radio

Más de **50 comandos** que se mandan como un mensaje normal desde la App: batería, ruido, vecinos, canales, potencia, favoritos, nodos que molestan, reinicio. Sin cable, sin ordenador y sin subir. Si prefieres botones, [MeshNavarra Utility](https://github.com/EA2OY/MeshNavarra-Utility) los manda por ti.

### 🛡️ Vuelve solo tras un reset

Un fallo de memoria puede devolver un nodo a los valores de fábrica. Con el firmware normal, ese repetidor desaparece de tu red. NavaTastic guarda aparte tus claves de administración, canales, radio y nombre, y los repone. Lo que cambias en la App también pasa a ese respaldo.

Si el daño es tan grave que ni el respaldo se puede leer, el nodo vuelve a la malla **SFNarrow** con una **clave de rescate** para que puedas entrar y dejarlo como estaba. Es una red de seguridad: mientras tu clave esté puesta, la de rescate no manda.

### ⭐ Los repetidores se reconocen entre ellos

En Meshtastic, un mensaje tiene un número limitado de saltos. Entre routers que son favoritos ese salto no se descuenta, y el mensaje llega más lejos. NavaTastic lo hace solo: el router que oye a otro en directo lo añade a favoritos (hasta 32). También puedes hacerlo por radio con `/nava fav`.

### 📊 Deja sitio para los mensajes

Nombre y posición salen cada **72 horas**. La telemetría viene apagada, como en Meshtastic 2.8; si la enciendes con `/nava set_telem_tx`, sale cada **12 horas**. La posición solo se emite en los canales donde decidas compartirla. Todos esos tiempos se cambian desde la App o por radio.

### 🚨 Botón del pánico

Si el canal de radio se satura o alguien lo estropea, una orden lleva toda tu malla a otro preset (MediumFast, LongFast…). Pasa de repetidor en repetidor aunque tú solo llegues a uno, y puede volver sola al cabo de un rato por si algo sale mal.

### 🔁 Control de la repetición <sub>(desde la V6.1, apagado de fábrica)</sub>

Para quien quiera afinar: que un nodo repita siempre los textos (`set_relay`), en qué momento repite a sus favoritos (`set_base`), que ignore las peticiones de presentación (`nireq`) o que diga qué vecinos lo repiten y con qué señal (`repeaters`).

<details>
<summary><b>Los avisos que manda un repetidor solar</b></summary>

<br>

Salen por el canal `Navadmin` o por tu canal privado. El **corte** es la tensión a la que se duerme (en LiPo, 3,4 V; 3,5 V en las placas con E22P).

| Aviso | Cuándo | Qué hace |
| :--- | :--- | :--- |
| `[Sueño]` | La batería llega al corte | Se despide con la tensión y la temperatura del chip, apaga la radio y duerme |
| `[Listo]` | Se ha recargado (unos 3,7 V) | Despierto, cargando y trabajando |
| `[Vivo]` | Arranca hasta 0,1 V por debajo del corte | Avisa y, si no remonta, vuelve a dormir |
| `[Critico]` | Arranca más de 0,1 V por debajo del corte | Funciona unos 160 s y se apaga limpiamente |
| `[Boot]` | A los 3 minutos de cualquier arranque | Dice por qué se reinició y qué versión lleva |

Con `[Vivo]` y `[Critico]` puedes seguir desde casa cómo se recupera la batería en una semana de nubes. Se apagan con `/nava sleepmsg off`.

</details>

<details>
<summary><b>Baterías, panel y químicas</b></summary>

<br>

| Radio | Batería mínima | Panel (pico) |
| :--- | :--- | :--- |
| SX1262 / HT-RA62 | 3000 mAh | unos 300 mA |
| E22P-868M30S | 6000 mAh | unos 1000 mA |

| Química | Se duerme a | Despierta a | Placas |
| :--- | :--- | :--- | :--- |
| LiPo / Li-Ion | 3,4 V (3,5 V con E22P) | ~3,7 V | Todas |
| NiMH (3 celdas) | 3,4 V | ~3,7 V | Faketec o Xiao Kit i2c |
| Sodio | 3,0 V | ~3,3 V en Promicro y Faketec, ~3,7 V en Seed y Xiao | Todas menos la T114 |
| LiFePO4 | 2,8 V | ~3,3 V | Solo Promicro y Faketec |

Se elige con `/nava set_chem`. La electrónica de cada placa tiene su tolerancia: el despertar puede variar unas décimas. **Tapa el panel antes de conectar la batería la primera vez** y destápalo cuando el nodo haya arrancado.

</details>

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
<td valign="top"><a href="https://ea2oy.github.io/NavaTasticV6/emulador.html"><img src="branding/simulador/banco.jpg" alt="Banco de pruebas de V5.3.1 y V6.2"></a><br><b><a href="https://ea2oy.github.io/NavaTasticV6/emulador.html">V5.3.1 frente a V6.2</a></b><br>El código real de los dos firmwares, ejecutado en un chip emulado. No sustituye al banco.</td>
</tr>
</table>

## 🧭 ¿Qué versión uso?

| | Base | Para qué | Dónde |
| :--- | :--- | :--- | :--- |
| ✅ **V5.3.1** | Meshtastic 2.7.26 | **Repetidores de verdad.** Duerme y despierta bien | [Release](https://github.com/EA2OY/NavaTastic/releases/tag/v5.3.1) · [flasher web](https://ea2oy.github.io/NavaTastic-Flasher/) (sale elegida) |
| 🧪 **V6.2 beta** | Meshtastic 2.8.4 | Lo último, para quien quiera ir probándolo. Duerme y despierta bien en [cuatro placas](#-placas). Las Heltec V3 y V4, sin despertar por batería | [Release y changelog](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-beta1) · [flasher web](https://ea2oy.github.io/NavaTastic-Flasher/) (elígela en la lista) |
| ⚠️ **V6.2 experimental** | Meshtastic 2.8.4 | 38 placas más, **sin probar en ninguna**. Solo para quien quiera ayudar a probarlas | [Release y lista de placas](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-experimental1) · [flasher web](https://ea2oy.github.io/NavaTastic-Flasher/) (elígela en la lista) |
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

## 🔌 Placas

| Placa | V5.3.1 | V6.2 beta |
| :--- | :---: | :---: |
| Faketec (HT-RA62) | ✅ | ✅ |
| Promicro nRF52840 + E22P (Albatastic) | ✅ | ✅ |
| Seeed Xiao nRF52840 Kit i2c | ✅ | ✅ |
| Seeed Xiao nRF52840 + E22P | ✅ | ✅ |
| Seed Solar Node P1 | ✅ | 🧪 |
| Heltec T114 | ✅ | 🧪 |
| Heltec V3 y V4 (ESP32-S3) | ✅ | 🧪 sin despertar por batería |

En la columna de la V6.2: ✅ = duerme y despierta bien en placa real · 🧪 = sin probar todavía en placa.

<sub>En la V6.2, la prueba de la Xiao se hizo con la E22P; la Kit i2c lleva la misma placa y el mismo despertar. Los archivos están en el [release de la V6.2](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-beta1).</sub>

> [!IMPORTANT]
> **Las Heltec V3 y V4 no llevan la resiliencia solar.** Tienen los comandos `/nava`, pero su chip no puede vigilar la batería mientras duerme. Por debajo de unos 3,4 V se duermen y **no vuelven solas al recargarse**: hay que pulsar el botón. Tampoco tienen `storm`. Van bien en casa o con alimentación fija; para el monte, usa una placa nRF52840.

> [!CAUTION]
> **¿Tu placa no está en la tabla?** Hay una [descarga experimental](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-experimental1) para 38 placas nRF52840 más (RAK, T-Echo, Heltec, Wio Tracker, T1000-E…). **Nadie las ha probado en una placa real**: puede que alguna no arranque. No la pongas en el monte.

## 🚀 Instalar

### 1. Elige el archivo

- **Tu placa** va en el nombre: `Faketec`, `Promicro.NRF52+E22P`, `XiaoKitI2c`, `XiaoKitI2c+E22P`, `Seed.Solar.Node.P1`, `Heltec.T114`, `HeltecV3` o `HeltecV4`.
- **`R2IG`** es un repetidor fijo, el que se queda en el monte. **`R1IG`** es un cliente, el de casa o el coche, que puedes convertir en repetidor.
- **`.uf2`** se graba por cable USB y **`.zip`** por Bluetooth. En Heltec V3 y V4 es **`.FACTORY.bin`** por cable; `.APP.bin` solo actualiza una que ya lleve NavaTastic.
- **Los montajes caseros** necesitan un divisor de batería de **1 MΩ + 1 MΩ**. Sin él, el nodo no mide bien la batería ni sabe cuándo despertar.

### 2. Grábalo

- **Lo más fácil:** el **[flasher web](https://ea2oy.github.io/NavaTastic-Flasher/)**, desde el navegador de un ordenador. Sale la V5.3.1, y la V6.2 beta se elige en la lista.
- **A mano:** pulsa RESET dos veces seguidas y arrastra el `.uf2` a la unidad USB que aparece.
- **Por Bluetooth:** con el `.zip`, desde la App de Meshtastic.

### 3. Espera un minuto

Se configura solo, sin reset de fábrica. El PIN de Bluetooth es `654321`.

- **Si ya llevaba NavaTastic,** no se borra nada: canales, modulación, rol, claves y nombre siguen igual.
- **Si venía con Meshtastic oficial,** se le pone la configuración del proyecto (**SFNarrow**, EU_868, y el canal `Navadmin`). Conserva su identidad, sus claves de administración y su nombre. Sus canales y su modulación se sustituyen.

### 4. Añade el canal `Navadmin`

En la App de tu móvil, crea un canal secundario llamado `Navadmin` (con esa mayúscula) y la clave `AQ==`. Escribe `/nava ping` en él: si el nodo contesta, ya lo tienes.

### 5. Hazlo tuyo

El nodo sale de fábrica con la clave de rescate del proyecto. **Pon en su lugar la clave pública de tu mando**, en los ajustes de administración remota, y comprueba con `/nava admin_ls` cuáles mandan. Con la tuya puesta, la de rescate no autoriza nada.

> [!IMPORTANT]
> **¿Actualizas desde la V6.1 o anterior?** Manda al nodo un mensaje directo, por ejemplo `/nava ping`. Hasta entonces ignora tus comandos por canal, sin avisar.

> [!CAUTION]
> **No uses «Restaurar copia de seguridad» de la App de Meshtastic.** Puede dejar el nodo sin responder y obligarte a subir a por él. NavaTastic ya lleva su propio respaldo. Si quieres guardar tu identidad, copia tu clave privada desde la App.

## 💬 Comandos `/nava`

Se manejan desde el móvil, escribiendo un mensaje normal: por privado al repetidor o en el canal de tu flota, a varios a la vez. No hace falta cable, ordenador ni abrir los ajustes. Puedes practicar en el [simulador](https://ea2oy.github.io/NavaTasticV6/).

Las consultas sencillas las puede hacer cualquiera. Lo delicado, como borrar claves o restablecer el nodo, solo un administrador por mensaje directo.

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
> **On a deployed repeater, use [V5.3.1](https://github.com/EA2OY/NavaTastic/releases/tag/v5.3.1).** It has the longest track record. **V6.2 beta** now **sleeps and wakes correctly on real hardware** (Faketec, Promicro + E22P, Xiao Kit i2c and E22P), but it still needs weeks out in the sun. Avoid plain V6: it can reboot in a loop on low battery or fail to wake up.

<details>
<summary><b>Features, install and downloads</b></summary>

<br>

**What it adds to the stock firmware**

| When… | Official Meshtastic 2.8.4 | NavaTastic V6.2 |
| :--- | :--- | :--- |
| **the battery runs out** | Sleeps at about 3.1 V with no warning. A Promicro, Faketec or Xiao **does not come back** by itself | Warns over the air, sleeps earlier (3.4 V on LiPo, 3.5 V on E22P boards) at about 0.4 mA, and is built to **wake by itself** at about 3.7 V on the six nRF52840 boards (confirmed on hardware for Faketec, Promicro + E22P and Xiao Kit; Seed Solar and T114 not tested yet) |
| **the mesh is large** | Writes the node list to flash up to **once a minute** while there are changes | Saves only the nodes that matter, at most **every 6 hours** |
| **a fault wipes the settings** | Loses channels, radio settings and admin keys. With no region set, it does not transmit | Restores them from an internal backup and **stays on the mesh** |
| **you need to change something** | App or admin tool | The same, plus **a plain text message**: 50+ `/nava` commands |
| **there are several repeaters** | Favourites are set by hand | Routers add the ones they hear directly (up to 32), **by themselves** |
| **the channel is busy** | Announces itself every 3 hours | Every **72 hours** |
| **the whole mesh must change preset** | Node by node | **One command**, passed on from repeater to repeater |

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

**Experimental boards:** there is a [separate download](https://github.com/EA2OY/NavaTasticV6/releases/tag/v6.2-experimental1) for 38 more nRF52840 boards (RAK, T-Echo, Heltec, Wio Tracker, T1000-E…). **None has been tested on real hardware**, so some may not boot. For testing at home only.

**Manuals** (with an English section): [`/nava` commands](docs/pdf/Manual_NavaTastic.pdf) · [use and installation](docs/pdf/Manual_uso_NavaTastic.pdf)

**License:** [GPL v3](LICENSE), without warranty of any kind. Thanks to **JBAU92** for [firmware_solar_fix](https://github.com/JBAU92/firmware_solar_fix), the Navarra mesh and the Meshtastic team.

</details>
