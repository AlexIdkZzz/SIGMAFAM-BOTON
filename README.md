# 🛡️ SIGMAFAM — Botón de Pánico IoT

<p align="center">
  <img src="https://img.shields.io/badge/versión-1.0.0-blue?style=for-the-badge" />
  <img src="https://img.shields.io/badge/plataforma-ESP32--C3-red?style=for-the-badge&logo=espressif" />
  <img src="https://img.shields.io/badge/conectividad-WiFi%20%2B%20GSM-green?style=for-the-badge" />
  <img src="https://img.shields.io/badge/CETI-Tonalá%202026-orange?style=for-the-badge" />
</p>

Firmware del botón de pánico físico del sistema **SIGMAFAM** — un dispositivo IoT que, con una doble pulsación, obtiene la ubicación GPS del usuario y envía una alerta de emergencia al servidor en tiempo real.

---

## ¿Cómo funciona?

```
Doble pulsación
      │
      ▼
  Obtiene GPS
  (NEO-6M, 30s timeout)
      │
      ▼
  ¿WiFi disponible? ──────────► Envío HTTPS por WiFi ──► Servidor SIGMAFAM
      │ No                                                       │
      ▼                                                          │
  Fallback GSM                                                   │
  (SIM800L + GPRS) ───────────────────────────────────────────► │
      │                                                          │
      ▼                                                    Twilio dispara
  Deep Sleep                                            mensajes de emergencia
  (despierta con botón)
```

---

## Hardware

| Componente | Modelo | Pines |
|---|---|---|
| Microcontrolador | ESP32-C3 Super Mini | — |
| GPS | NEO-6M | TX → GPIO 6, RX → GPIO 7 |
| GSM | SIM800L | TX → GPIO 4, RX → GPIO 5 |
| Botón | — | GPIO 3 (INPUT_PULLUP) |
| LED | Interno | GPIO 8 |
| Regulador de voltaje | LM2596 | Salida: 4.0 – 4.5 V |
| Cargador LiPo | TP4056 | Entrada: 5 V |
| Batería | LiPo 1000 mAh | — |

> ⚠️ El SIM800L se alimenta **directamente de la batería LiPo** con un capacitor de 2200 µF para absorber los picos de corriente del GSM.

---

## Primer encendido — Portal de configuración

Al encender sin configuración previa, el dispositivo crea la red Wi-Fi abierta **`SIGMAFAM-CONFIG`**.

1. Conecta tu celular a esa red
2. Se abre automáticamente el portal de configuración
3. **Sección A — Vincular dispositivo:** ingresa el UID generado en la plataforma web (`SFAM-XXXXXXXX`), o escanea el código QR con la cámara nativa de tu celular
4. **Sección B — WiFi:** busca redes cercanas, selecciona la tuya e ingresa la contraseña
5. El dispositivo guarda todo, reinicia y queda listo

> 📷 El escáner QR usa la cámara nativa del celular (no la del navegador) porque el portal corre en HTTP sin HTTPS. Al escanear, la página se abre con el UID ya rellenado automáticamente.

---

## Uso

| Acción | Resultado |
|---|---|
| **Doble pulsación** (< 600 ms entre pulsaciones) | Activa el protocolo de alerta |
| **Botón 8 s al encender** | Reset de fábrica — borra config y vuelve al portal |
| **Botón 10 s en operación** | Reset en caliente — el LED parpadea rápido mientras cuenta |

---

## Instalación

### Requisitos

- [Arduino IDE 2.x](https://www.arduino.cc/en/software)
- Core ESP32 by Espressif Systems

### Agregar el core ESP32

En Arduino IDE → **File → Preferences** → Additional boards manager URLs:

```
https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
```

Luego **Tools → Board → Boards Manager** → busca `esp32` → instala.

### Librería requerida

En **Sketch → Include Library → Manage Libraries**:

- **TinyGPSPlus** (Mikal Hart)

El resto (`WiFi`, `WebServer`, `DNSServer`, `HTTPClient`, `WiFiClientSecure`, `Preferences`, `HardwareSerial`) viene incluido con el core ESP32.

### Configuración del board

| Ajuste | Valor |
|---|---|
| Board | ESP32C3 Dev Module |
| USB CDC On Boot | **Enabled** |
| Upload Speed | 921600 |
| Monitor baudios | 115200 |

### Subir el firmware

1. Abre `sigmafam_boton.ino` en Arduino IDE
2. Conecta el ESP32 por USB
3. Selecciona el puerto COM correcto en **Tools → Port**
4. Cambia el APN si tu operador no es Telcel:
   ```cpp
   #define APN  "internet"   // Telcel — cambia aquí si usas otro operador
   ```
5. Haz clic en **Upload**

---

## API

El dispositivo hace una petición `POST` a `/api/v1/iot/alert`:

```json
{
  "device_uid": "SFAM-XXXXXXXX",
  "lat": 20.610038,
  "lng": -103.301641
}
```

El servidor valida el `device_uid`, registra la alerta con coordenadas y dispara los mensajes de emergencia vía Twilio.

---

## Notas técnicas

**UART compartido** — El ESP32-C3 solo tiene UART0 (USB/debug) y UART1. El GPS y el SIM800L comparten UART1 con reasignación de pines en runtime: primero lee el GPS, luego reinicializa con los pines del SIM800L. Nunca se usan simultáneamente.

**Conectividad dual** — El dispositivo intenta WiFi primero (más rápido, HTTPS nativo con `WiFiClientSecure`). Si falla o no hay WiFi configurado, cae automáticamente a GSM con `AT+HTTPSSL=1` para HTTPS en el SIM800L.

**Captive portal** — Usa modo `WIFI_AP_STA` para poder escanear redes cercanas mientras mantiene el punto de acceso activo.

**Persistencia** — Las credenciales del dispositivo y el WiFi se guardan en NVS (flash interna del ESP32). Sobreviven reinicios, cortes de corriente y deep sleep.

---

## Estructura del proyecto

```
SIGMAFAM - 2/
├── sigmafam_boton.ino   # Firmware del botón de pánico
├── backend/
│   └── server.js        # Backend Node.js (Hostinger)
├── README.md
└── RELEASE_NOTES.md
```

---

## Proyecto académico

Desarrollado como parte del proyecto **SIGMAFAM** en el **CETI Plantel Tonalá**, 2026.

Sistema completo de alertas de pánico familiar con aplicación web, notificaciones SMS/WhatsApp vía Twilio y dispositivo IoT físico.
