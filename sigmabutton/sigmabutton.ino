/*
 * ============================================================
 *   SIGMAFAM — Firmware Botón de Pánico v3.0
 *   Portal de configuración con WiFi + fallback GSM (SIM800L)
 *   CETI Plantel Tonalá — 2026
 * ============================================================
 *
 *  PRIMER ENCENDIDO (sin configuración):
 *    1. El ESP32 crea una red Wi-Fi abierta "SIGMAFAM-CONFIG"
 *    2. El usuario conecta su celular a esa red
 *    3. Se abre automáticamente la página de configuración
 *    4. Sección A: ingresa/escanea UID y Token del dispositivo
 *    5. Sección B: elige red Wi-Fi cercana e ingresa contraseña
 *    6. El dispositivo guarda todo y reinicia en modo pánico
 *
 *  USO NORMAL (ya configurado):
 *    - Doble pulsación → GPS → WiFi (preferido) o SIM800L (fallback)
 *    - Si Wi-Fi falla, siempre queda GSM como respaldo
 *
 *  RESETEAR CONFIGURACIÓN:
 *    - Mantener el botón presionado 8 s al encender
 *    - El LED parpadea rápido para confirmar el borrado
 *    - El dispositivo vuelve al modo de configuración
 *
 *  Hardware:
 *    - ESP32-C3 Super Mini
 *    - GPS NEO-6M  (GPS TX → GPIO 6, GPS RX → GPIO 7)
 *    - SIM800L     (SIM TX → GPIO 4, SIM RX → GPIO 5)
 *    - Botón       → GPIO 3  (INPUT_PULLUP, activo LOW)
 *    - LED interno → GPIO 8
 *
 *  Librerías (instalar en Arduino IDE):
 *    - TinyGPSPlus  (Mikal Hart)
 *    — El resto viene incluido con el core ESP32
 * ============================================================
 */

// ── Includes ────────────────────────────────────────────────
#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <HardwareSerial.h>
#include <TinyGPSPlus.h>
#include "esp_sleep.h"

// ── Pines ───────────────────────────────────────────────────
#define PIN_BOTON       3
#define PIN_LED         8   // LED interno (portal / GPS / parpadeos de estado)
#define PIN_LED_ALERTA  10  // LED externo — encendido mientras se envía la alerta
#define PIN_BATERIA     2   // ADC — divisor 100kΩ + 100kΩ → Vpin = Vbat / 2

#define GPS_RX_PIN      6
#define GPS_TX_PIN      7
#define SIM_RX_PIN      4
#define SIM_TX_PIN      5

// ── Red / API ───────────────────────────────────────────────
#define AP_SSID         "SIGMAFAM-CONFIG"
#define API_HOST        "castoresceti.com"
#define API_PORT        80
#define API_ENDPOINT    "/api/v1/iot/alert"

// ── Operador GSM ────────────────────────────────────────────
#define APN             "internet"   // Telcel — cambiar según operador
#define APN_USER        ""
#define APN_PASS        ""

// ── Tiempos ─────────────────────────────────────────────────
#define DEBOUNCE_MS         50
#define DOBLE_PULSO_MS      600
#define GPS_TIMEOUT_MS      60000   // 60 s — más margen para cold/warm start
#define SIM_REINTENTOS      3
#define HTTP_TIMEOUT_MS     15000
#define WIFI_CONNECT_MS     12000   // Tiempo máximo para conectar WiFi
#define RESET_HOLD_MS       8000    // Reset en arranque (boot)
#define RESET_HOLD_NORMAL_MS 10000  // Reset en operación normal (botón 10 s)
#define PORTAL_TIMEOUT_MS   300000  // 5 min sin actividad → reiniciar

// ── Objetos globales ────────────────────────────────────────
// NOTA: ESP32-C3 solo tiene UART0 (Serial/USB) y UART1.
// GPS y SIM800L comparten UART1 — nunca se usan al mismo tiempo,
// así que reasignamos los pines entre una lectura y la otra.
Preferences     prefs;
WebServer       webServer(80);
DNSServer       dnsServer;
TinyGPSPlus     gps;
HardwareSerial  uart1(1);   // UART1 compartido: GPS primero, luego SIM800L

// ── Estado ──────────────────────────────────────────────────
String  g_deviceUID;
String  g_wifiSSID;
String  g_wifiPass;
bool    g_configurado    = false;
bool    g_wifiConectado  = false;
bool    g_alertaEnviada  = false;
int     g_contadorPulsos = 0;
unsigned long g_tUltimoPulso  = 0;
unsigned long g_tPortalInicio = 0;

// ── Prototipos ──────────────────────────────────────────────
void   iniciarPortal();
void   guardarCredenciales(const String &uid);
void   borrarCredenciales();
bool   cargarCredenciales();
void   guardarWiFi(const String &ssid, const String &pass);
bool   cargarWiFi();
bool   intentarConexionWiFi();
void   activarProtocoloAlerta();
bool   leerGPS(double &lat, double &lon);
int    leerBateria();
bool   inicializarSIM800L();
bool   enviarAlertaGSM(double lat, double lon, int bateria);
bool   enviarAlertaWiFi(double lat, double lon, int bateria);
String comandoAT(const String &cmd, unsigned long timeout_ms, const String &esperar = "OK");
void   parpadearLED(int veces, int on_ms = 200, int off_ms = 200);
void   entrarDeepSleep();
bool   detectarDoblePresion();
bool   detectarResetFabrica();
bool   detectarResetLargo();

// ════════════════════════════════════════════════════════════
//   HTML DEL PORTAL DE CONFIGURACIÓN (PROGMEM)
//   Sección A: Credenciales del dispositivo (UID + Token + QR)
//   Sección B: Configuración Wi-Fi (scan + selección + clave)
// ════════════════════════════════════════════════════════════

const char PORTAL_HTML[] PROGMEM = R"rawhtml(
<!DOCTYPE html>
<html lang="es">
<head>
  <meta charset="UTF-8">
  <meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
  <title>SIGMAFAM — Configurar dispositivo</title>
  <style>
    *{box-sizing:border-box;margin:0;padding:0}
    body{min-height:100vh;background:#0f172a;font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;display:flex;flex-direction:column;align-items:center;padding:20px 16px 40px}
    .header{display:flex;align-items:center;gap:10px;margin-bottom:24px;width:100%;max-width:440px}
    .logo-box{background:#ef4444;border-radius:10px;width:42px;height:42px;min-width:42px;display:flex;align-items:center;justify-content:center;font-size:22px}
    .logo-text{color:#fff;font-size:22px;font-weight:800;letter-spacing:-0.5px}
    .logo-sub{color:#94a3b8;font-size:11px;font-weight:500;margin-top:1px}
    .card{background:#1e293b;border-radius:20px;padding:28px 24px;width:100%;max-width:440px;box-shadow:0 25px 60px rgba(0,0,0,.5);margin-bottom:16px}
    .section-title{color:#f1f5f9;font-size:16px;font-weight:700;margin-bottom:4px;display:flex;align-items:center;gap:8px}
    .section-sub{color:#64748b;font-size:12px;margin-bottom:20px}
    label{color:#cbd5e1;font-size:12px;font-weight:600;text-transform:uppercase;letter-spacing:.5px;display:block;margin-bottom:6px}
    input[type=text],input[type=password]{width:100%;background:#0f172a;border:1.5px solid #334155;border-radius:10px;padding:12px 14px;color:#f1f5f9;font-size:15px;font-family:monospace;outline:none;transition:border .2s;margin-bottom:16px}
    input:focus{border-color:#3b82f6}
    input.ok{border-color:#22c55e}
    .btn{width:100%;padding:13px;border-radius:12px;border:none;font-size:14px;font-weight:700;cursor:pointer;transition:opacity .2s;display:block}
    .btn+.btn{margin-top:8px}
    .btn-primary{background:#3b82f6;color:#fff}
    .btn-primary:hover{opacity:.85}
    .btn-green{background:#16a34a;color:#fff}
    .btn-green:hover{opacity:.85}
    .btn-outline{background:transparent;color:#94a3b8;border:1.5px solid #334155;font-size:13px;padding:11px}
    .btn-outline:hover{border-color:#3b82f6;color:#3b82f6}
    .status{padding:11px 14px;border-radius:10px;font-size:13px;font-weight:600;margin-bottom:14px;display:none}
    .status.ok{background:#14532d;color:#86efac;display:block}
    .status.err{background:#450a0a;color:#fca5a5;display:block}
    .status.info{background:#1e3a5f;color:#93c5fd;display:block}
    .qr-tip{background:#1e293b;border:1.5px solid #334155;border-radius:12px;padding:14px 16px;margin-bottom:16px}
    .qr-tip p{color:#94a3b8;font-size:12px;line-height:1.7}
    .qr-tip strong{color:#cbd5e1}
    .net-list{margin-bottom:16px;display:none;flex-direction:column;gap:6px;max-height:220px;overflow-y:auto}
    .net-item{background:#0f172a;border:1.5px solid #334155;border-radius:10px;padding:11px 14px;cursor:pointer;display:flex;align-items:center;justify-content:space-between;transition:border .2s}
    .net-item:hover,.net-item.sel{border-color:#3b82f6}
    .net-item.sel{background:#1e3a5f}
    .net-ssid{color:#f1f5f9;font-size:14px;font-weight:600}
    .net-meta{color:#64748b;font-size:11px;display:flex;align-items:center;gap:6px}
    .spinner{display:inline-block;width:14px;height:14px;border:2px solid #334155;border-top-color:#3b82f6;border-radius:50%;animation:spin .7s linear infinite;margin-right:6px;vertical-align:middle}
    @keyframes spin{to{transform:rotate(360deg)}}
    .badge{background:#1e3a5f;color:#93c5fd;font-size:10px;font-weight:700;padding:2px 7px;border-radius:20px}
    .divider{display:flex;align-items:center;gap:10px;margin:14px 0}
    .divider span{color:#475569;font-size:11px;white-space:nowrap}
    .divider::before,.divider::after{content:'';flex:1;height:1px;background:#334155}
  </style>
</head>
<body>

<div class="header">
  <div class="logo-box">🛡️</div>
  <div>
    <div class="logo-text">SIGMAFAM</div>
    <div class="logo-sub">Configuración del dispositivo</div>
  </div>
</div>

<!-- ═══ SECCIÓN A: UID DEL DISPOSITIVO ═══ -->
<div class="card">
  <div class="section-title">🔑 Vincular dispositivo</div>
  <div class="section-sub">Ingresa el UID generado en la plataforma web, o escanea el QR con la cámara de tu celular</div>

  <div id="statusA" class="status"></div>

  <div class="qr-tip">
    <p>📷 <strong>¿Cómo usar el QR?</strong><br>
    Abre la cámara de tu celular (no esta página), escanea el código QR de la plataforma y se abrirá esta página con el UID ya rellenado automáticamente.</p>
  </div>

  <form id="cfgForm" onsubmit="guardarUID(event)">
    <label>UID del dispositivo</label>
    <input id="uid" type="text" placeholder="SFAM-XXXXXXXX" autocomplete="off" autocapitalize="characters" spellcheck="false">
    <button type="submit" class="btn btn-primary">💾 Guardar y continuar</button>
  </form>

  <div id="btnReiniciar" style="display:none;margin-top:10px">
    <button class="btn btn-outline" onclick="reiniciar()">🔄 Reiniciar dispositivo ahora</button>
  </div>
</div>

<!-- ═══ SECCIÓN B: WIFI ═══ -->
<div class="card">
  <div class="section-title">📶 Red Wi-Fi <span class="badge">Recomendado</span></div>
  <div class="section-sub">El dispositivo usará Wi-Fi para enviar alertas. El SIM800L queda como respaldo automático.</div>

  <div id="statusW" class="status"></div>

  <button class="btn btn-outline" id="btnScan" onclick="buscarRedes()">🔍 Buscar redes cercanas</button>

  <div class="net-list" id="netList"></div>

  <div id="wifiForm" style="display:none">
    <label style="margin-top:12px">Red seleccionada</label>
    <input id="wssid" type="text" placeholder="SSID" autocomplete="off" autocapitalize="none" spellcheck="false" readonly>
    <label>Contraseña</label>
    <input id="wpass" type="password" placeholder="Contraseña Wi-Fi" autocomplete="off">
    <button class="btn btn-green" onclick="guardarWiFi()">✅ Guardar Wi-Fi y reiniciar</button>
  </div>

  <div class="divider" id="wifiDivider"><span>o</span></div>
  <button class="btn btn-outline" onclick="wifiManual()">⌨️ Ingresar SSID manualmente</button>
</div>

<script>
// ── Auto-fill desde URL cuando el celular escanea el QR con la cámara nativa ──
(function(){
  const p = new URLSearchParams(location.search);
  const u = p.get('uid');
  if(u){ setVal('uid', u.toUpperCase()); showStatus('A','ok','✅ UID detectado desde el QR. Presiona Guardar.'); }
})();

function setVal(id,v){
  const el=document.getElementById(id);
  el.value=v; el.classList.add('ok');
}

function showStatus(sec,tipo,msg){
  const s=document.getElementById(sec==='A'?'statusA':'statusW');
  s.className='status '+tipo; s.textContent=msg;
}

// ═══ SECCIÓN A: UID ═══
function guardarUID(e){
  e.preventDefault();
  const uid = document.getElementById('uid').value.trim().toUpperCase();
  if(!uid || uid.length < 5){ showStatus('A','err','⚠️ UID no válido.'); return; }
  showStatus('A','info','⏳ Guardando...');
  fetch('/save',{
    method:'POST',
    headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'uid='+encodeURIComponent(uid)
  }).then(r=>r.json()).then(d=>{
    if(d.ok){
      showStatus('A','ok','✅ UID guardado. Configura el Wi-Fi abajo, o reinicia el dispositivo ahora.');
      document.getElementById('cfgForm').style.opacity='.4';
      document.getElementById('cfgForm').style.pointerEvents='none';
      document.getElementById('btnReiniciar').style.display='block';
    } else showStatus('A','err','❌ '+d.error);
  }).catch(()=>showStatus('A','err','❌ No se pudo conectar con el dispositivo.'));
}

// ═══ SECCIÓN B: WIFI ═══
function buscarRedes(){
  const btn=document.getElementById('btnScan');
  btn.disabled=true;
  btn.innerHTML='<span class="spinner"></span>Buscando redes...';
  showStatus('W','info','⏳ Escaneando redes Wi-Fi cercanas...');
  fetch('/wifi-scan')
    .then(r=>r.json())
    .then(redes=>{
      btn.disabled=false; btn.innerHTML='🔍 Buscar redes cercanas';
      if(!redes||redes.length===0){ showStatus('W','err','No se encontraron redes. Intenta de nuevo.'); return; }
      showStatus('W','ok','✅ '+redes.length+' redes encontradas. Selecciona una.');
      const list=document.getElementById('netList');
      list.innerHTML='';
      redes.sort((a,b)=>b.rssi-a.rssi);
      redes.forEach(r=>{
        const bars=r.rssi>=-55?'▂▄▆█':r.rssi>=-70?'▂▄▆_':r.rssi>=-85?'▂▄__':'▂___';
        const div=document.createElement('div');
        div.className='net-item';
        div.innerHTML='<div class="net-ssid">'+esc(r.ssid)+'</div>'
          +'<div class="net-meta"><span>'+bars+'</span><span>'+(r.enc?'🔒':'🔓')+'</span></div>';
        div.onclick=()=>selRed(r.ssid,r.enc,div);
        list.appendChild(div);
      });
      list.style.display='flex';
    })
    .catch(()=>{ btn.disabled=false; btn.innerHTML='🔍 Buscar redes cercanas'; showStatus('W','err','Error al escanear.'); });
}

function selRed(ssid,enc,el){
  document.querySelectorAll('.net-item').forEach(i=>i.classList.remove('sel'));
  el.classList.add('sel');
  const wssid=document.getElementById('wssid');
  wssid.value=ssid; wssid.classList.add('ok');
  const wpass=document.getElementById('wpass');
  wpass.placeholder=enc?'Contraseña Wi-Fi':'Sin contraseña (red abierta)';
  document.getElementById('wifiForm').style.display='block';
  document.getElementById('wifiDivider').style.display='none';
}

function wifiManual(){
  const wssid=document.getElementById('wssid');
  wssid.removeAttribute('readonly'); wssid.value=''; wssid.placeholder='Nombre de la red (SSID)';
  document.getElementById('wifiForm').style.display='block';
  document.getElementById('wifiDivider').style.display='none';
  document.getElementById('netList').style.display='none';
}

function guardarWiFi(){
  const ssid=document.getElementById('wssid').value.trim();
  const pass=document.getElementById('wpass').value;
  if(!ssid){ showStatus('W','err','⚠️ Ingresa el nombre de la red.'); return; }
  showStatus('W','info','⏳ Guardando Wi-Fi...');
  fetch('/wifi-save',{
    method:'POST',
    headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'ssid='+encodeURIComponent(ssid)+'&pass='+encodeURIComponent(pass)
  }).then(r=>r.json()).then(d=>{
    if(d.ok){
      showStatus('W','ok','✅ Wi-Fi guardado. Reiniciando dispositivo...');
      setTimeout(()=>fetch('/restart'),1200);
    } else showStatus('W','err','❌ '+d.error);
  }).catch(()=>showStatus('W','err','❌ No se pudo guardar.'));
}

function reiniciar(){
  fetch('/restart');
  showStatus('A','info','⏳ Reiniciando... Espera unos segundos.');
}

function esc(s){
  return s.replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/"/g,'&quot;');
}
</script>
</body>
</html>
)rawhtml";

// ════════════════════════════════════════════════════════════
//   SETUP
// ════════════════════════════════════════════════════════════

void setup() {
  Serial.begin(115200);
  delay(2000);   // ESP32-C3 USB CDC necesita tiempo para inicializar

  Serial.println(F("\n========================================"));
  Serial.println(F("  SIGMAFAM — Botón de Pánico v3.0"));
  Serial.println(F("========================================"));

  pinMode(PIN_BOTON,      INPUT_PULLUP);
  pinMode(PIN_LED,        OUTPUT);
  pinMode(PIN_LED_ALERTA, OUTPUT);
  analogSetPinAttenuation(PIN_BATERIA, ADC_11db);   // rango ~0–2.5 V, suficiente para Vbat/2

  digitalWrite(PIN_LED,        LOW);
  digitalWrite(PIN_LED_ALERTA, LOW);

  // ── Detectar reset de fábrica (botón presionado al encender) ──
  if (detectarResetFabrica()) {
    borrarCredenciales();
    Serial.println(F("[RESET] Configuración borrada. Entrando en modo configuración."));
    parpadearLED(10, 60, 60);
  }

  // ── Cargar credenciales del dispositivo y WiFi ─────────────
  g_configurado = cargarCredenciales();
  cargarWiFi();

  if (g_configurado) {
    Serial.printf("[INFO] Dispositivo: %s\n", g_deviceUID.c_str());

    // Intentar conectar por WiFi primero
    g_wifiConectado = intentarConexionWiFi();

    Serial.println(g_wifiConectado
      ? F("[INFO] Modo pánico activo — canal: WiFi")
      : F("[INFO] Modo pánico activo — canal: GSM"));
    parpadearLED(2, 300, 150);

  } else {
    Serial.println(F("[INFO] Sin configuración. Iniciando portal..."));
    iniciarPortal();
  }
}

// ════════════════════════════════════════════════════════════
//   LOOP
// ════════════════════════════════════════════════════════════

void loop() {
  if (!g_configurado) {
    dnsServer.processNextRequest();
    webServer.handleClient();

    if (millis() - g_tPortalInicio > PORTAL_TIMEOUT_MS) {
      Serial.println(F("[PORTAL] Tiempo agotado. Reiniciando..."));
      ESP.restart();
    }
    return;
  }

  // Reset en caliente: mantener botón 10 s borra config y vuelve al portal
  if (detectarResetLargo()) {
    Serial.println(F("[RESET] Botón 10 s — borrando configuración..."));
    borrarCredenciales();
    parpadearLED(10, 60, 60);
    ESP.restart();
  }

  // Modo pánico normal
  if (detectarDoblePresion() && !g_alertaEnviada) {
    g_alertaEnviada = true;
    Serial.println(F("\n[ALERTA] Doble pulsación — iniciando protocolo SIGMAFAM..."));
    parpadearLED(5, 70, 50);
    activarProtocoloAlerta();
    delay(3000);
    entrarDeepSleep();
  }

  delay(10);
}

// ════════════════════════════════════════════════════════════
//   PORTAL DE CONFIGURACIÓN
// ════════════════════════════════════════════════════════════

void iniciarPortal() {
  // AP_STA permite escanear redes mientras mantenemos el AP activo
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID);
  delay(500);

  IPAddress ip = WiFi.softAPIP();
  Serial.printf("[PORTAL] Red: %s  IP: %s\n", AP_SSID, ip.toString().c_str());

  dnsServer.start(53, "*", ip);

  // ── Rutas ──────────────────────────────────────────────────

  webServer.on("/", HTTP_GET, []() {
    webServer.send(200, "text/html", FPSTR(PORTAL_HTML));
  });

  // Captive portal detection (Android / iOS / Windows)
  webServer.on("/generate_204",        HTTP_GET, []() { webServer.sendHeader("Location","/"); webServer.send(302); });
  webServer.on("/fwlink",              HTTP_GET, []() { webServer.sendHeader("Location","/"); webServer.send(302); });
  webServer.on("/connecttest.txt",     HTTP_GET, []() { webServer.sendHeader("Location","/"); webServer.send(302); });
  webServer.on("/hotspot-detect.html", HTTP_GET, []() { webServer.send(200,"text/html",FPSTR(PORTAL_HTML)); });
  webServer.on("/ncsi.txt",            HTTP_GET, []() { webServer.sendHeader("Location","/"); webServer.send(302); });
  webServer.on("/success.txt",         HTTP_GET, []() { webServer.send(200,"text/plain","success"); });

  // Guardar UID del dispositivo
  webServer.on("/save", HTTP_POST, []() {
    String uid = webServer.arg("uid");
    uid.trim(); uid.toUpperCase();

    if (uid.length() < 5) {
      webServer.send(200, "application/json", "{\"ok\":false,\"error\":\"UID inválido\"}");
      return;
    }

    Serial.printf("[PORTAL] UID recibido: %s\n", uid.c_str());
    guardarCredenciales(uid);
    webServer.send(200, "application/json", "{\"ok\":true}");
  });

  // Escanear redes WiFi cercanas
  webServer.on("/wifi-scan", HTTP_GET, []() {
    Serial.println(F("[PORTAL] Escaneando redes WiFi..."));
    int n = WiFi.scanNetworks(false, false);   // blocking, no hidden
    String json = "[";
    for (int i = 0; i < n; i++) {
      if (i > 0) json += ",";
      String ssid = WiFi.SSID(i);
      ssid.replace("\"", "\\\"");             // escapar comillas en el SSID
      bool enc = (WiFi.encryptionType(i) != WIFI_AUTH_OPEN);
      json += "{\"ssid\":\"" + ssid + "\",\"rssi\":" + String(WiFi.RSSI(i)) + ",\"enc\":" + (enc ? "true" : "false") + "}";
    }
    json += "]";
    Serial.printf("[PORTAL] %d redes encontradas.\n", n);
    webServer.send(200, "application/json", json);
  });

  // Guardar credenciales WiFi
  webServer.on("/wifi-save", HTTP_POST, []() {
    String ssid = webServer.arg("ssid");
    String pass = webServer.arg("pass");
    ssid.trim();

    if (ssid.length() == 0) {
      webServer.send(200, "application/json", "{\"ok\":false,\"error\":\"SSID vacío\"}");
      return;
    }

    Serial.printf("[PORTAL] WiFi → SSID: %s\n", ssid.c_str());
    guardarWiFi(ssid, pass);
    webServer.send(200, "application/json", "{\"ok\":true}");
  });

  // Reinicio manual (el JS lo llama luego de guardar todo)
  webServer.on("/restart", HTTP_GET, []() {
    webServer.send(200, "text/plain", "Reiniciando...");
    delay(500);
    ESP.restart();
  });

  // Cualquier otra ruta → redirigir al portal
  webServer.onNotFound([]() {
    webServer.sendHeader("Location", "/");
    webServer.send(302);
  });

  webServer.begin();
  g_tPortalInicio = millis();
  parpadearLED(3, 500, 500);
  Serial.println(F("[PORTAL] Listo. Conecta tu celular a SIGMAFAM-CONFIG"));
}

// ════════════════════════════════════════════════════════════
//   NVS — Credenciales del dispositivo
// ════════════════════════════════════════════════════════════

bool cargarCredenciales() {
  prefs.begin("sigmafam", true);
  g_deviceUID = prefs.getString("device_uid", "");
  prefs.end();
  return (g_deviceUID.length() > 0);
}

void guardarCredenciales(const String &uid) {
  prefs.begin("sigmafam", false);
  prefs.putString("device_uid", uid);
  prefs.end();
  Serial.println(F("[NVS] UID guardado."));
}

void borrarCredenciales() {
  prefs.begin("sigmafam", false);
  prefs.clear();
  prefs.end();
  Serial.println(F("[NVS] Configuración borrada."));
}

// ════════════════════════════════════════════════════════════
//   NVS — Credenciales WiFi
// ════════════════════════════════════════════════════════════

bool cargarWiFi() {
  prefs.begin("sfam_wifi", true);
  g_wifiSSID = prefs.getString("ssid", "");
  g_wifiPass = prefs.getString("pass", "");
  prefs.end();
  return (g_wifiSSID.length() > 0);
}

void guardarWiFi(const String &ssid, const String &pass) {
  prefs.begin("sfam_wifi", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.end();
  Serial.println(F("[NVS] WiFi guardado."));
}

// ════════════════════════════════════════════════════════════
//   CONEXIÓN WiFi (en modo pánico)
// ════════════════════════════════════════════════════════════

bool intentarConexionWiFi() {
  if (g_wifiSSID.length() == 0) {
    Serial.println(F("[WiFi] Sin SSID configurado — se usará GSM."));
    return false;
  }

  Serial.printf("[WiFi] Conectando a '%s'...\n", g_wifiSSID.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.begin(g_wifiSSID.c_str(), g_wifiPass.c_str());

  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < WIFI_CONNECT_MS) {
    digitalWrite(PIN_LED, (millis() / 300) % 2);
    delay(100);
  }
  digitalWrite(PIN_LED, LOW);

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[WiFi] Conectado. IP: %s\n", WiFi.localIP().toString().c_str());
    return true;
  }

  Serial.println(F("[WiFi] No se pudo conectar — se usará GSM."));
  return false;
}

// ════════════════════════════════════════════════════════════
//   RESET DE FÁBRICA
// ════════════════════════════════════════════════════════════

bool detectarResetFabrica() {
  if (digitalRead(PIN_BOTON) != LOW) return false;

  Serial.println(F("[RESET] Mantén presionado 8 s para borrar configuración..."));
  unsigned long inicio = millis();

  while (digitalRead(PIN_BOTON) == LOW) {
    digitalWrite(PIN_LED, (millis() / 200) % 2);
    if (millis() - inicio >= RESET_HOLD_MS) {
      digitalWrite(PIN_LED, LOW);
      return true;
    }
    delay(50);
  }

  digitalWrite(PIN_LED, LOW);
  Serial.println(F("[RESET] Cancelado."));
  return false;
}

// ════════════════════════════════════════════════════════════
//   RESET EN CALIENTE — mantener botón 10 s durante operación
//   El LED parpadea rápido mientras se cuenta; al soltar antes
//   de los 10 s no pasa nada.
// ════════════════════════════════════════════════════════════

bool detectarResetLargo() {
  static unsigned long tPresionado = 0;
  static bool contando = false;

  if (digitalRead(PIN_BOTON) == LOW) {
    if (!contando) {
      tPresionado = millis();
      contando    = true;
    }
    // Parpadeo rápido como retroalimentación visual
    digitalWrite(PIN_LED, (millis() / 150) % 2);

    if (millis() - tPresionado >= RESET_HOLD_NORMAL_MS) {
      contando = false;
      digitalWrite(PIN_LED, LOW);
      return true;
    }
  } else {
    if (contando) {
      // Soltó antes de los 10 s — cancela
      contando = false;
      digitalWrite(PIN_LED, LOW);
    }
  }
  return false;
}

// ════════════════════════════════════════════════════════════
//   DETECCIÓN DE DOBLE PULSACIÓN (RF-8)
// ════════════════════════════════════════════════════════════

bool detectarDoblePresion() {
  static bool estadoAnterior = HIGH;
  static bool estadoEstable  = HIGH;
  static unsigned long tDebounce = 0;

  bool estadoActual = digitalRead(PIN_BOTON);
  if (estadoActual != estadoAnterior) tDebounce = millis();

  if ((millis() - tDebounce) > DEBOUNCE_MS) {
    if (estadoActual != estadoEstable) {
      estadoEstable = estadoActual;
      if (estadoEstable == LOW) {
        unsigned long ahora = millis();
        if (g_contadorPulsos > 0 && (ahora - g_tUltimoPulso) <= DOBLE_PULSO_MS)
          g_contadorPulsos++;
        else
          g_contadorPulsos = 1;
        g_tUltimoPulso = ahora;
        Serial.printf("[BTN] Pulso #%d\n", g_contadorPulsos);
      }
    }
  }
  estadoAnterior = estadoActual;

  if (g_contadorPulsos >= 2) { g_contadorPulsos = 0; return true; }
  if (g_contadorPulsos == 1 && (millis() - g_tUltimoPulso) > DOBLE_PULSO_MS + 200)
    g_contadorPulsos = 0;
  return false;
}

// ════════════════════════════════════════════════════════════
//   PROTOCOLO DE ALERTA (WiFi primero, GSM de respaldo)
// ════════════════════════════════════════════════════════════

void activarProtocoloAlerta() {
  double lat = 0.0, lon = 0.0;
  bool gpsOk = false;

  // ── LED de alerta encendido durante todo el proceso ───────
  digitalWrite(PIN_LED_ALERTA, HIGH);

  // ── Leer batería antes de arrancar GPS/GSM ────────────────
  int bateria = leerBateria();

  Serial.println(F("[GPS] Buscando señal..."));
  digitalWrite(PIN_LED, HIGH);
  gpsOk = leerGPS(lat, lon);
  if (gpsOk)  Serial.printf("[GPS] %.6f, %.6f\n", lat, lon);
  else        Serial.println(F("[GPS] Sin fix — coordenadas 0,0"));

  bool ok = false;

  // ── Intento 1: WiFi ──────────────────────────────────────
  if (g_wifiConectado || intentarConexionWiFi()) {
    Serial.println(F("[HTTP] Enviando alerta por WiFi..."));
    ok = enviarAlertaWiFi(lat, lon, bateria);
    if (ok) {
      Serial.println(F("[OK] Alerta enviada por WiFi."));
      parpadearLED(3, 400, 200);
      digitalWrite(PIN_LED,        LOW);
      digitalWrite(PIN_LED_ALERTA, LOW);
      return;
    }
    Serial.println(F("[WARN] WiFi falló — intentando GSM..."));
  }

  // ── Intento 2: GSM (SIM800L) ─────────────────────────────
  bool simOk = false;
  for (int i = 1; i <= SIM_REINTENTOS; i++) {
    Serial.printf("[SIM] Intento %d/%d...\n", i, SIM_REINTENTOS);
    if (inicializarSIM800L()) { simOk = true; break; }
    delay(3000);
  }

  if (!simOk) {
    Serial.println(F("[ERROR] Sin red GSM ni WiFi."));
    parpadearLED(10, 70, 70);
    digitalWrite(PIN_LED,        LOW);
    digitalWrite(PIN_LED_ALERTA, LOW);
    return;
  }

  ok = enviarAlertaGSM(lat, lon, bateria);

  if (ok) {
    Serial.println(F("[OK] Alerta enviada por GSM."));
    parpadearLED(3, 400, 200);
  } else {
    Serial.println(F("[ERROR] Fallo al enviar."));
    parpadearLED(8, 80, 80);
  }
  digitalWrite(PIN_LED,        LOW);
  digitalWrite(PIN_LED_ALERTA, LOW);
}

// ════════════════════════════════════════════════════════════
//   HTTP vía WiFi (HTTPClient)
// ════════════════════════════════════════════════════════════

bool enviarAlertaWiFi(double lat, double lon, int bateria) {
  String url  = "https://" + String(API_HOST) + String(API_ENDPOINT);
  String json = "{";
  json += "\"device_uid\":\"" + g_deviceUID + "\",";
  json += "\"lat\":"          + String(lat, 6) + ",";
  json += "\"lng\":"          + String(lon, 6) + ",";
  json += "\"battery\":"      + String(bateria);
  json += "}";

  Serial.println("[WiFi-HTTPS] " + json);

  WiFiClientSecure client;
  client.setInsecure();   // Sin validación de certificado — suficiente para IoT

  HTTPClient http;
  http.begin(client, url);
  http.addHeader("Content-Type", "application/json");
  http.setTimeout(HTTP_TIMEOUT_MS);

  int code = http.POST(json);
  http.end();

  Serial.printf("[WiFi-HTTPS] Respuesta: %d\n", code);
  return (code == 200 || code == 201);
}

// ════════════════════════════════════════════════════════════
//   GPS — NEO-6M
// ════════════════════════════════════════════════════════════

bool leerGPS(double &lat, double &lon) {
  // UART1 → modo GPS
  uart1.begin(9600, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
  unsigned long inicio = millis();
  while (millis() - inicio < GPS_TIMEOUT_MS) {
    while (uart1.available()) gps.encode(uart1.read());
    if (gps.location.isValid() && gps.location.age() < 5000) {
      lat = gps.location.lat();
      lon = gps.location.lng();
      uart1.end();
      return true;
    }
    digitalWrite(PIN_LED, (millis() / 600) % 2);
    delay(50);
  }
  uart1.end();
  digitalWrite(PIN_LED, LOW);
  return false;
}

// ════════════════════════════════════════════════════════════
//   BATERÍA — divisor 100kΩ + 100kΩ
//   Circuito: Vbat → R1(100k) → PIN_BATERIA → R2(100k) → GND
//   Vpin = Vbat / 2   →   LiPo 4.2V→2.1V (100%), 3.0V→1.5V (0%)
// ════════════════════════════════════════════════════════════

int leerBateria() {
  // analogReadMilliVolts() usa la calibración de fábrica del ESP32-C3,
  // mucho más preciso que la fórmula manual con raw/4095.
  long suma = 0;
  for (int i = 0; i < 10; i++) { suma += analogReadMilliVolts(PIN_BATERIA); delay(5); }
  int mvpin = (int)(suma / 10);   // mV en el punto medio del divisor

  float vbat = (mvpin * 2.0f) / 1000.0f;   // deshacer divisor → voltaje real de la batería

  int pct = (int)(((vbat - 3.0f) / (4.2f - 3.0f)) * 100.0f);
  if (pct < 0)   pct = 0;
  if (pct > 100) pct = 100;

  Serial.printf("[BAT] %d mV en pin  Vbat=%.2fV  %d%%\n", mvpin, vbat, pct);
  return pct;
}

// ════════════════════════════════════════════════════════════
//   SIM800L — comandos AT
// ════════════════════════════════════════════════════════════

String comandoAT(const String &cmd, unsigned long timeout_ms, const String &esperar) {
  while (uart1.available()) uart1.read();
  uart1.println(cmd);
  Serial.print(F("  [AT] ")); Serial.println(cmd);

  String r = "";
  unsigned long t = millis();
  while (millis() - t < timeout_ms) {
    while (uart1.available()) r += (char)uart1.read();
    if (r.indexOf(esperar) != -1 || r.indexOf("ERROR") != -1) break;
    delay(10);
  }
  return r;
}

bool inicializarSIM800L() {
  // UART1 → modo SIM800L (GPS ya terminó y llamó uart1.end())
  uart1.begin(9600, SERIAL_8N1, SIM_RX_PIN, SIM_TX_PIN);

  if (comandoAT("AT",        3000).indexOf("OK")    == -1) return false;
  comandoAT("ATE0",          2000);
  if (comandoAT("AT+CPIN?", 5000).indexOf("READY") == -1) return false;

  bool reg = false;
  for (int i = 0; i < 15 && !reg; i++) {
    String r = comandoAT("AT+CREG?", 3000);
    reg = (r.indexOf(",1") != -1 || r.indexOf(",5") != -1);
    if (!reg) delay(2000);
  }
  if (!reg) return false;

  comandoAT("AT+CGATT=1",                                   3000);
  comandoAT("AT+SAPBR=0,1",                                 3000);
  comandoAT("AT+SAPBR=3,1,\"Contype\",\"GPRS\"",            3000);
  comandoAT("AT+SAPBR=3,1,\"APN\",\"" + String(APN) + "\"", 3000);
  comandoAT("AT+SAPBR=1,1",                                 12000);
  delay(1500);
  return true;
}

bool enviarAlertaGSM(double lat, double lon, int bateria) {
  String json = "{";
  json += "\"device_uid\":\"" + g_deviceUID + "\",";
  json += "\"lat\":"          + String(lat, 6) + ",";
  json += "\"lng\":"          + String(lon, 6) + ",";
  json += "\"battery\":"      + String(bateria);
  json += "}";

  Serial.println("[GSM-HTTP] " + json);

  comandoAT("AT+HTTPTERM", 2000);
  delay(300);
  if (comandoAT("AT+HTTPINIT", 5000).indexOf("OK") == -1) return false;

  comandoAT("AT+HTTPSSL=1",                                                                     3000);  // HTTPS
  comandoAT("AT+HTTPPARA=\"CID\",1",                                                            2000);
  comandoAT("AT+HTTPPARA=\"URL\",\"https://" + String(API_HOST) + String(API_ENDPOINT) + "\"", 3000);
  comandoAT("AT+HTTPPARA=\"CONTENT\",\"application/json\"",                                   2000);

  String r = comandoAT("AT+HTTPDATA=" + String(json.length()) + ",10000", 8000, "DOWNLOAD");
  if (r.indexOf("DOWNLOAD") == -1) { comandoAT("AT+HTTPTERM", 2000); return false; }

  uart1.print(json);
  delay(1500);

  r = comandoAT("AT+HTTPACTION=1", HTTP_TIMEOUT_MS, "+HTTPACTION");
  bool ok = (r.indexOf("+HTTPACTION: 1,200") != -1 || r.indexOf("+HTTPACTION: 1,201") != -1);

  comandoAT("AT+HTTPTERM", 2000);
  comandoAT("AT+SAPBR=0,1", 3000);
  uart1.end();
  return ok;
}

// ════════════════════════════════════════════════════════════
//   UTILIDADES
// ════════════════════════════════════════════════════════════

void parpadearLED(int veces, int on_ms, int off_ms) {
  for (int i = 0; i < veces; i++) {
    digitalWrite(PIN_LED, HIGH); delay(on_ms);
    digitalWrite(PIN_LED, LOW);  delay(off_ms);
  }
}

void entrarDeepSleep() {
  Serial.println(F("[SLEEP] Entrando en deep-sleep. Presiona el botón para despertar."));
  Serial.flush();
  digitalWrite(PIN_LED, LOW);
  esp_deep_sleep_enable_gpio_wakeup(BIT(PIN_BOTON), ESP_GPIO_WAKEUP_GPIO_LOW);
  esp_deep_sleep_start();
}
