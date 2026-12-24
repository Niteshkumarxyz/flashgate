// Firmware update over Wi-Fi from the other board, while the periodic jobs run.
#include <WiFi.h>
#include "esp_wifi.h"
#include <Update.h>
#include "esp_ota_ops.h"
static const char *AP = "flashgate-test", *PW = "measure-only";

void netServe(uint32_t bytes, uint32_t count, uint32_t channel) {                          // waits up to 4 h for the first client; ends after count clients or 5 min without one
  WiFi.persistent(false); WiFi.mode(WIFI_AP);
  if (!WiFi.softAP(AP, PW, channel ? channel : 6)) { Serial.println("ERROR,access point did not start"); return; }
  WiFiServer srv(5000); srv.begin(); srv.setNoDelay(true);
  Serial.println("SERVE,ready"); uint32_t t0 = millis(); uint32_t n = 0;
  while (n < count && millis() - t0 < (n ? 300000u : 14400000u)) {
    WiFiClient c = srv.accept();
    if (!c) { vTaskDelay(5); continue; }
    uint32_t sent = 0; const uint32_t a = millis();
    while (sent < bytes && c.connected()) { const uint32_t m = bytes - sent < 1024 ? bytes - sent : 1024; if (esp_partition_read(bench, sent, rbuf, m) != ESP_OK) break; if (!sent && rbuf[0] == 0x16) rbuf[0] = 0xE9; uint32_t o = 0; while (o < m && c.connected()) { int w = c.write(rbuf + o, m - o); if (w > 0) o += w; else vTaskDelay(2); } sent += o; }
    const uint32_t q = millis(); while (c.connected() && millis() - q < 3000) vTaskDelay(5);
    c.stop(); Serial.printf("SERVE,client,%u,bytes,%u,ms,%u\n", (unsigned)n++, (unsigned)sent, (unsigned)(millis() - a)); t0 = millis();
  }
  srv.end(); WiFi.softAPdisconnect(true); WiFi.mode(WIFI_OFF);
}
static bool fetch(const char *how, uint32_t bytes, const char **why) {
  WiFiClient c; c.setTimeout(20000); *why = "ok";
  if (!c.connect(WiFi.gatewayIP(), 5000, 10000)) { *why = "connect"; return false; }
  esp_ota_handle_t h = 0; const bool lib = !strcmp(how, "ota_update"); esp_err_t e = ESP_OK;
  if (lib) { if (!Update.begin(bytes, U_FLASH)) { *why = "begin"; return false; } }
  else { e = esp_ota_begin(bench, !strcmp(how, "ota_seq") ? OTA_WITH_SEQUENTIAL_WRITES : OTA_SIZE_UNKNOWN, &h); if (e != ESP_OK) { *why = "begin"; return false; } }
  uint32_t got = 0, idle = millis();
  while (got < bytes) {
    int n = c.read(wbuf2, bytes - got < 1024 ? bytes - got : 1024);
    if (n <= 0) { if (millis() - idle > 20000 || (!c.connected() && !c.available())) { *why = "network"; break; } vTaskDelay(1); continue; }
    idle = millis();
    if (lib) { if (Update.write(wbuf2, n) != (size_t)n) { *why = "write"; break; } } else if ((e = esp_ota_write(h, wbuf2, n)) != ESP_OK) { *why = "write"; break; }
    got += n;
  }
  c.stop();
  if (strcmp(*why, "ok")) { if (lib) Update.abort(); else esp_ota_abort(h); return false; }
  if (lib) { if (!Update.end()) { *why = "verify"; return false; } esp_ota_set_boot_partition(esp_ota_get_running_partition()); }   // keep starting from the same partition
  else if (esp_ota_end(h) != ESP_OK) { *why = "verify"; return false; }
  return true;
}
void netOta(uint32_t bytes, uint32_t rounds) {
  if (strcmp(esp_ota_get_running_partition()->label, "app0")) { Serial.println("ERROR,not running from app0"); return; }
#if CONFIG_IDF_TARGET_ESP32
  // The older chip has less free memory. The radio needs most of it, so the recorders get shorter.
  const uint32_t LOGN = 150, TRN = 600; free(fgLog); free(trace); fgLog = (FgOp *)heap_caps_malloc(LOGN * sizeof(FgOp), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); trace = (uint32_t *)heap_caps_malloc(TRN * 4, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
#else
  const uint32_t LOGN = 1200, TRN = 4000;
#endif
  if (!wbuf2) wbuf2 = (uint8_t *)heap_caps_malloc(1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  WiFi.persistent(false); WiFi.mode(WIFI_STA); WiFi.setSleep(false);
  for (int i = 0; i < 144000 && WiFi.status() != WL_CONNECTED; i++) { if (i % 150 == 0) { WiFi.disconnect(); WiFi.begin(AP, PW); } vTaskDelay(100); }
  if (WiFi.status() != WL_CONNECTED) { Serial.println("ERROR,no connection to the other board"); return; }
  Serial.printf("NET,rssi,%d\nHEAD,O,cond,how,mode,round,ok,where,total_ms\n", (int)WiFi.RSSI());
  for (uint32_t r = 0; r < rounds; r++) for (const char *how : {"ota_begin", "ota_seq", "ota_update"}) for (FgMode m : {FG_NATIVE, FG_IDLE, FG_FIXED, FG_SLICED}) {
    if (skip(m)) continue;
    fillBench(); appSet(); rec = m == FG_SLICED; missLeft = -1; fgLogFrozen = false; fgLogRing = rec; fgLogMax = rec ? LOGN : 0; traceMax = rec ? TRN : 0;
    Serial.printf("MEM,%u,%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    rtBegin(m); const char *why; const int64_t a = esp_timer_get_time(); const bool ok = fetch(how, bytes, &why); const int64_t b = esp_timer_get_time();
    rtEnd("ota", modeName[m], how, (uint32_t)(b - statFrom) + 1000, ok ? 0 : 1, bytes);
    Serial.printf("MEM2,%u,%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    Serial.printf("O,%u,%s,%s,%u,%d,%s,%u\n", (unsigned)(cond - 1), how, modeName[m], (unsigned)r, (int)ok, why, (unsigned)((b - a) / 1000));
    if (rec && missLeft >= 0) dumpFault();
    rec = false; fgLogRing = false; vTaskDelay(500);
  }
  WiFi.disconnect(true); WiFi.mode(WIFI_OFF); isFull = false;
#if CONFIG_IDF_TARGET_ESP32
  Serial.flush(); vTaskDelay(100);                                       // the recorders are short now: the board is restarted before the next experiment
#endif
}
