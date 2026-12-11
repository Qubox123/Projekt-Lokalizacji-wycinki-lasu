#pragma once
// Gateway uplink (NODE_ID=0, WIFI_UPLINK=1): POST every verified envelope straight to the
// backend over Wi-Fi, instead of gateway_bridge.py on a USB-attached computer.
// The ENVELOPE_JSON line is still printed on USB in both modes.
//
// Settings live in NVS (survive reflash of the same partition layout and power loss),
// defaults come from include/secrets.h (gitignored). Serial commands, one per line:
//   MODE wifi | MODE usb          switch uplink (usb = Wi-Fi off, run gateway_bridge.py)
//   SET url https://host          backend base URL, /packets is appended
//   SET key <api key>             X-API-Key ("SET key" with no value clears it)
//   SET ssid <name> | SET pass <password>
//   STATUS
// gateway_bridge.py sends "MODE usb" when it starts, so starting the bridge is the fallback.
#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <esp_timer.h>
#include <sys/time.h>
#include <time.h>
#include <memory>
#include "envelope_transport.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASS
#define WIFI_PASS ""
#endif
#ifndef BACKEND_URL
#define BACKEND_URL ""
#endif
#ifndef BACKEND_API_KEY
#define BACKEND_API_KEY ""
#endif

class WifiUplink {
 public:
  void begin() {
    prefs_.begin("uplink", false);
    wifi_ = prefs_.getString("mode", "wifi") != "usb";
    ssid_ = prefs_.getString("ssid", WIFI_SSID);
    pass_ = prefs_.getString("pass", WIFI_PASS);
    url_ = prefs_.getString("url", BACKEND_URL);
    key_ = prefs_.getString("key", BACKEND_API_KEY);
    queue_ = xQueueCreate(kQueueLen, sizeof(EnvelopeEvent));
    configTime(0, 0, "pool.ntp.org", "time.cloudflare.com");
    xTaskCreate(taskEntry, "uplink", 12288, this, 1, nullptr);
    applyMode();
    status();
  }

  bool wifiMode() const { return wifi_; }

  // From loop(): never blocks the radio. Dropped (with a log line) when the queue is full.
  void submit(const EnvelopeEvent& e) {
    if (!wifi_) return;
    if (xQueueSend(queue_, &e, 0) != pdTRUE)
      Serial.printf("UPLINK_QUEUE_FULL dropped node%u id=%lu\n", unsigned(e.origin),
                    static_cast<unsigned long>(e.event_id));
  }

  // From loop(): non-blocking serial command reader.
  void poll() {
    while (Serial.available()) {
      const int c = Serial.read();
      if (c == '\r') continue;
      if (c != '\n') {
        if (line_.length() < 200) line_ += char(c);
        continue;
      }
      line_.trim();
      if (line_.length()) command(line_);
      line_ = "";
    }
  }

 private:
  static constexpr int kQueueLen = 8;
  static constexpr int kMaxClientErrors = 3;  // 4xx: bad data/key/unknown node, retrying won't help
  Preferences prefs_;
  QueueHandle_t queue_ = nullptr;
  volatile bool wifi_ = true;
  // ponytail: url_/key_ are read by the uplink task without a lock; a SET during a POST
  // could race. Fine for occasional manual config, add a mutex if set remotely/often.
  String ssid_, pass_, url_, key_, line_;

  void applyMode() {
    if (wifi_ && ssid_.length()) {
      WiFi.mode(WIFI_STA);
      WiFi.setAutoReconnect(true);
      WiFi.begin(ssid_.c_str(), pass_.c_str());
    } else {
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
    }
  }

  static bool timeValid() { return time(nullptr) > 1700000000; }

  void status() {
    Serial.printf("UPLINK_STATUS mode=%s wifi=%s ssid=%s ip=%s rssi=%d ntp=%s url=%s key=%s queued=%u\n",
                  wifi_ ? "wifi" : "usb",
                  WiFi.status() == WL_CONNECTED ? "connected" : "down", ssid_.c_str(),
                  WiFi.localIP().toString().c_str(), int(WiFi.RSSI()),
                  timeValid() ? "ok" : "no", url_.length() ? url_.c_str() : "(unset)",
                  key_.length() ? "set" : "unset", unsigned(uxQueueMessagesWaiting(queue_)));
  }

  void command(String cmd) {
    String verb = cmd, arg;
    const int sp = cmd.indexOf(' ');
    if (sp > 0) { verb = cmd.substring(0, sp); arg = cmd.substring(sp + 1); arg.trim(); }
    verb.toUpperCase();
    if (verb == "MODE") {
      arg.toLowerCase();
      if (arg != "wifi" && arg != "usb") { Serial.println("UPLINK_ERR use: MODE wifi|usb"); return; }
      wifi_ = arg == "wifi";
      prefs_.putString("mode", arg);
      applyMode();
      Serial.printf("UPLINK_MODE %s\n", arg.c_str());
    } else if (verb == "SET") {
      String name = arg, value;
      const int s2 = arg.indexOf(' ');
      if (s2 > 0) { name = arg.substring(0, s2); value = arg.substring(s2 + 1); value.trim(); }
      name.toLowerCase();
      if (name == "url") { while (value.endsWith("/")) value.remove(value.length() - 1); url_ = value; }
      else if (name == "key") key_ = value;
      else if (name == "ssid") ssid_ = value;
      else if (name == "pass") pass_ = value;
      else { Serial.println("UPLINK_ERR use: SET url|key|ssid|pass <value>"); return; }
      prefs_.putString(name.c_str(), value);
      if (name == "ssid" || name == "pass") applyMode();
      Serial.printf("UPLINK_SET %s\n", name.c_str());  // never echo key/password
    } else if (verb == "STATUS") {
      status();
    } else {
      Serial.println("UPLINK_ERR commands: MODE wifi|usb, SET url|key|ssid|pass <v>, STATUS");
    }
  }

  // Same payload as gateway_bridge.py builds for POST /packets.
  // Unix time = gateway uptime + (system clock - uptime) after NTP; one mapping for
  // all nodes, as in the bridge, so relative times (TDOA) are untouched.
  int post(const EnvelopeEvent& e) {
    timeval tv;
    gettimeofday(&tv, nullptr);
    const std::int64_t unix_now = std::int64_t(tv.tv_sec) * 1000000LL + tv.tv_usec;
    const std::int64_t window_start = unix_now - esp_timer_get_time() + e.start_parent_us;
    static char body[1300];
    int n = snprintf(body, sizeof body,
                     "{\"node_id\":\"node%u\",\"window_start_us\":%lld,\"sample_rate_hz\":%u,"
                     "\"lora_event_id\":%lu,\"demo\":%s,\"sync_age_ms\":%lu,\"hops\":%u,\"envelope\":[",
                     unsigned(e.origin), (long long)window_start, unsigned(e.rate_hz),
                     static_cast<unsigned long>(e.event_id),
                     (e.flags & AUDIO_FLAG_DEMO) ? "true" : "false",
                     static_cast<unsigned long>(e.sync_age_ms), unsigned(e.hops));
    for (std::uint16_t i = 0; i < e.count; ++i)
      n += snprintf(body + n, sizeof body - n, "%s%u", i ? "," : "", unsigned(e.samples[i]));
    n += snprintf(body + n, sizeof body - n, "]}");

    std::unique_ptr<NetworkClient> client;
    if (url_.startsWith("https://")) {
      auto* tls = new NetworkClientSecure;
      tls->useBuiltinCACertBundle();
      client.reset(tls);
    } else {
      client.reset(new NetworkClient);
    }
    HTTPClient http;
    http.setTimeout(8000);
    if (!http.begin(*client, url_ + "/packets")) return -1;
    http.addHeader("Content-Type", "application/json");
    if (key_.length()) http.addHeader("X-API-Key", key_);
    const int code = http.POST(reinterpret_cast<std::uint8_t*>(body), n);
    if (code >= 400) Serial.printf("UPLINK_HTTP_BODY %s\n", http.getString().substring(0, 160).c_str());
    http.end();
    return code;
  }

  static void taskEntry(void* self) { static_cast<WifiUplink*>(self)->run(); }

  void run() {
    std::uint32_t backoff_ms = 2000, last_id = 0;
    int client_errors = 0;
    bool waiting_logged = false;
    for (;;) {
      EnvelopeEvent e;
      if (xQueuePeek(queue_, &e, pdMS_TO_TICKS(1000)) != pdTRUE) continue;
      if (!wifi_) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }  // kept for when Wi-Fi is back
      if (WiFi.status() != WL_CONNECTED || !timeValid() || !url_.length()) {
        if (!waiting_logged) {
          Serial.printf("UPLINK_WAIT wifi=%d ntp=%d url=%d\n", WiFi.status() == WL_CONNECTED,
                        timeValid(), url_.length() > 0);
          waiting_logged = true;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
      waiting_logged = false;
      if (e.event_id != last_id) { last_id = e.event_id; client_errors = 0; }
      const int code = post(e);
      Serial.printf("UPLINK_POST node%u id=%lu http=%d\n", unsigned(e.origin),
                    static_cast<unsigned long>(e.event_id), code);
      const bool done = code == 200 || code == 201 ||
                        (code >= 400 && code < 500 && ++client_errors >= kMaxClientErrors);
      if (done) {
        xQueueReceive(queue_, &e, 0);
        backoff_ms = 2000;
        if (code >= 400) Serial.printf("UPLINK_DROPPED node%u id=%lu http=%d\n", unsigned(e.origin),
                                       static_cast<unsigned long>(e.event_id), code);
      } else {
        vTaskDelay(pdMS_TO_TICKS(backoff_ms));
        if (backoff_ms < 30000) backoff_ms *= 2;
      }
    }
  }
};
