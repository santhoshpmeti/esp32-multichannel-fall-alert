/* Combined ESP32 sketch with Maps link in Telegram / Email / SMS + SIM800A CALL + BUZZER
   - MPU6050 (Y & Z) fall detection
   - GPS parsing from Serial2 (RX=16, TX=17)
   - Telegram alerts (HTTPS GET)
   - Minimal SMTP over SSL (smtp.gmail.com:465) using AUTH LOGIN (base64)
   - SIM800A SMS + CALL on fall detection (UART2, GPIO26 TX -> SIM800 RX, GPIO27 RX <- SIM800 TX)
   - HTTP POST to web server
   - Buzzer on GPIO23 (1 second beep on fall)
*/

#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <Wire.h>      
#include <MPU6050.h>
#include <HTTPClient.h>

// SIM800A GSM functions
#include <HardwareSerial.h>
HardwareSerial sim800(2); // UART2
#define SIM800_RX 27  // connect to SIM800 TX
#define SIM800_TX 26  // connect to SIM800 RX
const char phoneNumber[] = "+91XXXXXXXXXX"; // TODO: Set your emergency contact phone number

// ========================= USER CONFIG =========================
// ⚠️ IMPORTANT: Update ALL values below before uploading to your ESP32!

// WiFi Configuration
const char *ssid = "YOUR_WIFI_SSID";           // TODO: Set your WiFi network name
const char *password = "YOUR_WIFI_PASSWORD";   // TODO: Set your WiFi password

// Gmail SMTP Configuration (for sending email alerts)
// To get an App Password: Google Account → Security → 2-Step Verification → App Passwords
const char *gmail_user = "sender.email@gmail.com";       // TODO: Set sender Gmail address
const char *gmail_app_password = "abcd efgh ijkl mnop"; // TODO: Set your 16-character App Password

// Email recipients (can include multiple)
const char *emailRecipients[] = {
  "recipient@example.com"  // TODO: Set recipient email address(es)
};
const int emailRecipientCount = sizeof(emailRecipients) / sizeof(emailRecipients[0]);

// Telegram Configuration
// To get Bot Token: Message @BotFather on Telegram → /newbot → copy token
// To get Chat ID: Message @userinfobot on Telegram → it will reply with your chat ID
const char *botToken = "0000000000:XXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXXX"; // TODO: Set your Telegram Bot Token
const char *chatIDs[4] = {
  "000000000",  // TODO: Set Telegram Chat ID 1
  "000000000"   // TODO: Set Telegram Chat ID 2 (or remove if not needed)
};

// ========================= HARDWARE PINS =========================
#define SDA_PIN 4
#define SCL_PIN 5
#define GPS_RX_PIN 16
#define GPS_TX_PIN 17
#define GPS_BAUD 9600
#define BUZZER_PIN 23

// ========================= THRESHOLDS / TIMING =========================
#define AY_DELTA_THRESHOLD 3500
#define AZ_DELTA_THRESHOLD 3000
#define FALL_COOLDOWN_MS 2000
#define SAMPLE_MS 100

// ========================= GLOBALS =========================
MPU6050 mpu;
int16_t prevAx = 0, prevAy = 0, prevAz = 0;
unsigned long lastFallTime = 0;
bool firstReadDone = false;

double latestLat = 0.0;
double latestLon = 0.0;
bool gpsHasFix = false;

String nmeaBuf = "";
bool collecting = false;

// ========================= SIM800A FUNCTIONS =========================
static void flushSerialSim() {
  while (sim800.available()) {
    Serial.write(sim800.read());
  }
}

String waitForReply(int timeout_ms) {
  String resp = "";
  unsigned long start = millis();
  while (millis() - start < (unsigned long)timeout_ms) {
    while (sim800.available()) {
      char c = (char)sim800.read();
      resp += c;
      Serial.write(c);
    }
    if (resp.length()) {
      unsigned long last = millis();
      while (millis() - last < 150) {
        if (sim800.available()) {
          last = millis();
          while (sim800.available()) {
            char c = (char)sim800.read();
            resp += c;
            Serial.write(c);
          }
        }
      }
      break;
    }
    delay(10);
  }
  return resp;
}

bool waitForNetworkRegistration(int timeout_ms) {
  unsigned long start = millis();
  while (millis() - start < (unsigned long)timeout_ms) {
    sim800.println("AT+CREG?");
    String r = waitForReply(2000);
    if (r.indexOf("+CREG:") >= 0) {
      int idx = r.indexOf(',');
      if (idx >= 0 && idx + 1 < r.length()) {
        char st = r[idx+1];
        if (st == '1' || st == '5') {
          Serial.println("\nNetwork registration OK");
          return true;
        }
      }
    }
    delay(2000);
  }
  Serial.println("\nNetwork registration TIMEOUT");
  return false;
}

bool atCheckOK(int timeout_ms = 2000) {
  sim800.println("AT");
  String r = waitForReply(timeout_ms);
  if (r.indexOf("OK") >= 0) return true;
  return false;
}

bool simInit() {
  flushSerialSim();
  if (!atCheckOK(2000)) {
    Serial.println("No response to AT");
    delay(1000);
    if (!atCheckOK(2000)) {
      Serial.println("AT check failed");
      return false;
    }
  }
  sim800.println("ATE0");
  waitForReply(500);
  sim800.println("AT+CMGF=1");
  String r = waitForReply(2000);
  if (r.indexOf("OK") < 0) {
    Serial.println("Failed to set text mode");
    return false;
  }
  if (!waitForNetworkRegistration(45000)) {
    Serial.println("Module not registered to network");
    return false;
  }
  return true;
}

bool makeCallBlocking(const char *number, int callTimeoutMs = 60000) {
  if (!waitForNetworkRegistration(5000)) {
    Serial.println("Not registered; aborting call");
    return false;
  }
  String cmd = String("ATD") + number + ";";
  Serial.print("Dialing: "); Serial.println(cmd);
  sim800.print(cmd);
  sim800.print("\r");
  unsigned long start = millis();
  while (millis() - start < (unsigned long)callTimeoutMs) {
    String r = waitForReply(2000);
    if (r.length()) {
      if (r.indexOf("NO CARRIER") >= 0 || r.indexOf("BUSY") >= 0 || r.indexOf("NO ANSWER") >= 0) {
        Serial.println("Call ended");
        return false;
      }
      if (r.indexOf("ANSWER") >= 0 || r.indexOf("VOICE") >= 0 || r.indexOf("CONNECT") >= 0) {
        Serial.println("Call connected");
        return true;
      }
    }
  }
  Serial.println("Call timeout; hanging up");
  sim800.println("ATH");
  waitForReply(1000);
  return false;
}

bool sendSMSBlocking(const char *number, const char *text, int timeoutMs = 10000) {
  if (!atCheckOK(2000)) {
    Serial.println("AT not responding before SMS");
  }
  sim800.println("AT+CMGF=1");
  waitForReply(1000);
  String cmd = String("AT+CMGS=\"") + number + "\"";
  sim800.print(cmd);
  sim800.print("\r");
  String r = waitForReply(2000);
  sim800.print(text);
  sim800.write(26);
  unsigned long start = millis();
  String full = "";
  while (millis() - start < (unsigned long)timeoutMs) {
    String chunk = waitForReply(2000);
    if (chunk.length()) full += chunk;
    if (full.indexOf("+CMGS:") >= 0) {
      Serial.println("SMS sent successfully");
      return true;
    }
    if (full.indexOf("ERROR") >= 0) {
      Serial.println("SMS Error");
      return false;
    }
  }
  Serial.println("SMS send timed out");
  return false;
}

// GPS message builder
String buildGpsAlertMessage(double lat, double lon) {
  String msg = "EMERGENCY: Fall detected!\n";
  msg += "Lat: " + String(lat, 6) + "\n";
  msg += "Lon: " + String(lon, 6) + "\n";
  msg += "Map: https://www.google.com/maps/search/?api=1&query=" + String(lat, 6) + "," + String(lon, 6);
  return msg;
}

// ========================= HELPERS =========================
String urlEncode(const String &s) {
  String out;
  char buf[5];
  for (size_t i = 0; i < s.length(); ++i) {
    char c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += c;
    else {
      sprintf(buf, "%%%02X", (unsigned char)c);
      out += buf;
    }
  }
  return out;
}

String base64Encode(const String &in) {
  static const char *b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  String out;
  int len = in.length();
  const uint8_t *bytes = (const uint8_t *)in.c_str();
  for (int i = 0; i < len; i += 3) {
    int a = bytes[i];
    int b = (i + 1 < len) ? bytes[i + 1] : 0;
    int c = (i + 2 < len) ? bytes[i + 2] : 0;
    int triple = (a << 16) + (b << 8) + c;
    out += b64[(triple >> 18) & 0x3F];
    out += b64[(triple >> 12) & 0x3F];
    out += (i + 1 < len) ? b64[(triple >> 6) & 0x3F] : '=';
    out += (i + 2 < len) ? b64[triple & 0x3F] : '=';
  }
  return out;
}

bool sendGPSDataToAPI(double lat, double lon, const String &axisStr) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi not connected - cannot send API data");
    return false;
  }
  HTTPClient http;
  WiFiClient client;
  // TODO: Set your server URL (ngrok, local IP, or production server)
  const char *apiEndpoint = "http://your-server-url.example.com/api/report-accident"; 
  String jsonPayload = "{";
  jsonPayload += "\"latitude\":" + String(lat, 6) + ",";
  jsonPayload += "\"longitude\":" + String(lon, 6) + ",";
  jsonPayload += "\"axes\":\"" + axisStr + "\",";
  jsonPayload += "\"timestamp\":\"" + String(millis()) + "\"";
  jsonPayload += "}";
  Serial.println("Sending GPS data to API...");
  Serial.println("Payload: " + jsonPayload);
  http.begin(client, apiEndpoint);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("Content-Length", String(jsonPayload.length()));
  int httpResponseCode = http.POST(jsonPayload);
  if (httpResponseCode > 0) {
    Serial.print("HTTP Response code: ");
    Serial.println(httpResponseCode);
    String response = http.getString();
    Serial.println("Response: " + response);
    http.end();
    return true;
  } else {
    Serial.print("API POST failed. Error: ");
    Serial.println(http.errorToString(httpResponseCode).c_str());
    http.end();
    return false;
  }
}

// GPS parsing functions
double nmeaToDecimal(const char *coord, char dir) {
  if (!coord || coord[0] == '\0') return 0.0;
  const char *dot = strchr(coord, '.');
  if (!dot) return 0.0;
  int len = strlen(coord);
  int degLen = (dir == 'N' || dir == 'S') ? 2 : 3;
  if (len < degLen) return 0.0;
  char degStr[4] = { 0 };
  strncpy(degStr, coord, degLen);
  double deg = atof(degStr);
  double min = atof(coord + degLen);
  double dec = deg + (min / 60.0);
  if (dir == 'S' || dir == 'W') dec = -dec;
  return dec;
}

bool verifyChecksum(const char *s) {
  if (!s || s[0] != '$') return false;
  const char *aster = strchr(s, '*');
  if (!aster) return false;
  uint8_t cs = 0;
  for (const char *p = s + 1; p < aster; ++p) cs ^= (uint8_t)(*p);
  int sent = (int)strtol(aster + 1, NULL, 16);
  return cs == (uint8_t)sent;
}

bool parseAndStoreLatLon(const char *sentence) {
  if (!sentence || sentence[0] != '$') return false;
  char buf[256];
  strncpy(buf, sentence, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';
  bool hasCS = (strchr(buf, '*') != NULL);
  if (hasCS && !verifyChecksum(buf)) return false;

  if (strncmp(buf + 1, "GNGGA", 5) == 0 || strncmp(buf + 1, "GPGGA", 5) == 0) {
    char *tok = strtok(buf, ",");
    int idx = 0;
    char lat[32] = { 0 }, lon[32] = { 0 }, latD = 0, lonD = 0;
    int fix = 0;
    while (tok) {
      if (idx == 2) strncpy(lat, tok, sizeof(lat) - 1);
      else if (idx == 3 && tok[0]) latD = tok[0];
      else if (idx == 4) strncpy(lon, tok, sizeof(lon) - 1);
      else if (idx == 5 && tok[0]) lonD = tok[0];
      else if (idx == 6) fix = atoi(tok);
      tok = strtok(NULL, ",*");
      idx++;
    }
    if (fix > 0 && lat[0] && lon[0]) {
      latestLat = nmeaToDecimal(lat, latD);
      latestLon = nmeaToDecimal(lon, lonD);
      gpsHasFix = true;
      return true;
    }
    return false;
  }
  return false;
}

void processGPS() {
  while (Serial2.available()) {
    char c = (char)Serial2.read();
    if (c == '$') {
      collecting = true;
      nmeaBuf = "$";
    } else if (collecting) {
      if (c == '\r' || c == '\n') {
        if (nmeaBuf.length() > 0) {
          char bufC[256];
          nmeaBuf.toCharArray(bufC, sizeof(bufC));
          if (parseAndStoreLatLon(bufC)) {
            Serial.print("GPS updated -> Lat: ");
            Serial.print(latestLat, 6);
            Serial.print(" Lon: ");
            Serial.println(latestLon, 6);
          }
        }
        collecting = false;
        nmeaBuf = "";
      } else {
        nmeaBuf += c;
        if (nmeaBuf.length() > 250) {
          collecting = false;
          nmeaBuf = "";
        }
      }
    }
  }
}

// Telegram functions
const char *tgHost = "api.telegram.org";
uint16_t tgPort = 443;

bool sendTelegramToOne(const String &text, const char *chatID) {
  WiFiClientSecure client;
  client.setInsecure();
  if (!client.connect(tgHost, tgPort)) {
    Serial.println("Telegram connect failed");
    return false;
  }
  String enc = urlEncode(text);
  String url = "/bot" + String(botToken) + "/sendMessage?chat_id=" + chatID + "&text=" + enc;
  client.print(String("GET ") + url + " HTTP/1.1\r\nHost: " + tgHost + "\r\nConnection: close\r\n\r\n");
  unsigned long t0 = millis();
  while (client.connected() && millis() - t0 < 2000) {
    while (client.available()) client.readStringUntil('\n');
  }
  client.stop();
  return true;
}

void sendTelegramAlert(const String &msg) {
  for (int i = 0; i < 4; ++i) {
    sendTelegramToOne(msg, chatIDs[i]);
    delay(200);
  }
}

// Email functions
bool sendEmailSMTP(const String &fromEmail, const String &toEmailListCSV, const String &subject, const String &body) {
  const char *smtpHost = "smtp.gmail.com";
  const uint16_t smtpPort = 465;
  WiFiClientSecure client;
  client.setInsecure();
  if (!client.connect(smtpHost, smtpPort)) {
    Serial.println("SMTP connect failed");
    return false;
  }
  auto waitResponse = [&](int timeoutMs = 3000) -> String {
    String resp = "";
    unsigned long start = millis();
    while (millis() - start < timeoutMs) {
      while (client.available()) {
        String line = client.readStringUntil('\n');
        resp += line;
        if (line.length() > 3 && (line[3] == ' ')) return resp;
      }
      delay(5);
    }
    return resp;
  };
  String r = waitResponse();
  client.println("EHLO esp32");
  r = waitResponse();
  client.println("AUTH LOGIN");
  r = waitResponse();
  client.println(base64Encode(String(gmail_user)));
  r = waitResponse();
  client.println(base64Encode(String(gmail_app_password)));
  r = waitResponse();
  client.print(String("MAIL FROM: <") + fromEmail + ">\r\n");
  r = waitResponse();
  for (int i = 0; i < emailRecipientCount; ++i) {
    client.print(String("RCPT TO: <") + emailRecipients[i] + ">\r\n");
    r = waitResponse();
  }
  client.println("DATA");
  r = waitResponse();
  client.print(String("From: ") + fromEmail + "\r\n");
  client.print(String("To: ") + toEmailListCSV + "\r\n");
  client.print(String("Subject: ") + subject + "\r\n");
  client.print("MIME-Version: 1.0\r\n");
  client.print("Content-Type: text/plain; charset=utf-8\r\n");
  client.print("\r\n");
  client.print(body);
  client.print("\r\n.\r\n");
  r = waitResponse();
  client.println("QUIT");
  r = waitResponse();
  client.stop();
  return true;
}

void sendEmailAlert(const String &subject, const String &body) {
  String toCSV = "";
  for (int i = 0; i < emailRecipientCount; ++i) {
    if (i) toCSV += ", ";
    toCSV += String(emailRecipients[i]);
  }
  Serial.println("Sending email via SMTP...");
  bool ok = sendEmailSMTP(String(gmail_user), toCSV, subject, body);
  if (ok) Serial.println("SMTP sequence completed (check inbox/spam).");
  else Serial.println("SMTP sequence failed.");
}

// ========================= SETUP & LOOP =========================
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("Starting Fall+GPS+Telegram+SMTP+SIM800A+Buzzer system...");

  // Buzzer init
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);
  Serial.println("Buzzer initialized on GPIO23");

  // WiFi connect
  WiFi.begin(ssid, password);
  Serial.print("Connecting to WiFi");
  unsigned long tstart = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - tstart < 30000) {
    Serial.print(".");
    delay(300);
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\nWiFi connected.");
    Serial.print("IP: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("\nWiFi not connected (will attempt sends only when available).");
  }

  // MPU init
  Wire.begin(SDA_PIN, SCL_PIN);
  mpu.initialize();
  if (mpu.testConnection()) Serial.println("MPU6050 connection OK");
  else Serial.println("MPU6050 connection ERROR");

  // GPS Serial2
  Serial2.begin(GPS_BAUD, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);

  // SIM800A UART setup + initialization
  sim800.begin(9600, SERIAL_8N1, SIM800_RX, SIM800_TX);
  delay(1000);
  Serial.println("Initializing SIM800A...");
  bool simOK = simInit();
  if (simOK) Serial.println("SIM800A initialized & network registered ✓");
  else Serial.println("SIM800A initialization failed (check wiring/power)");

  delay(200);
}

void loop() {
  // process GPS data continuously
  processGPS();

  // forward SIM800A responses to Serial monitor
  while (sim800.available()) {
    Serial.write(sim800.read());
  }

  // MPU reading
  int16_t ax, ay, az;
  mpu.getAcceleration(&ax, &ay, &az);

  if (!firstReadDone) {
    prevAx = ax;
    prevAy = ay;
    prevAz = az;
    firstReadDone = true;
    delay(SAMPLE_MS);
    return;
  }

  int32_t day = (int32_t)ay - (int32_t)prevAy;
  int32_t daz = (int32_t)az - (int32_t)prevAz;
  uint32_t absDay = (day < 0) ? -day : day;
  uint32_t absDaz = (daz < 0) ? -daz : daz;

  unsigned long now = millis();
  bool spike = false;
  String axisStr = "";
  if (absDay > AY_DELTA_THRESHOLD) {
    spike = true;
    axisStr += "Y ";
  }
  if (absDaz > AZ_DELTA_THRESHOLD) {
    spike = true;
    axisStr += "Z ";
  }

  if (spike && (now - lastFallTime > FALL_COOLDOWN_MS)) {
    lastFallTime = now;
    Serial.println("***** FALL DETECTED *****");

    // BUZZER BEEP - 1 second
    digitalWrite(BUZZER_PIN, HIGH);
    delay(1000);
    digitalWrite(BUZZER_PIN, LOW);
    Serial.println("Buzzer beeped for 1 second");

    // --- build coords + maps link (validate values) ---
    String coords = "GPS not available";
    String mapsLink = "";
    bool coordsValid = false;

    if (gpsHasFix) {
      if (latestLat >= -90.0 && latestLat <= 90.0 && latestLon >= -180.0 && latestLon <= 180.0) {
        coordsValid = true;
        coords = "Lat: " + String(latestLat, 6) + ", Lon: " + String(latestLon, 6);
        mapsLink = "https://www.google.com/maps/search/?api=1&query=" + String(latestLat, 6) + "," + String(latestLon, 6);
        Serial.print("Maps link: ");
        Serial.println(mapsLink);
      } else {
        coords = String("GPS invalid: Lat=") + String(latestLat, 6) + " Lon=" + String(latestLon, 6);
        Serial.println(coords);
      }
    }

    // --- compose messages ---
    String alertText = "EMERGENCY: Fall detected! Immediate attention needed.\n";
    alertText += coords;
    if (coordsValid) alertText += "\nLocation: " + mapsLink;

    String smsBody = "EMERGENCY: Fall detected!\n";
    if (coordsValid) {
      smsBody = buildGpsAlertMessage(latestLat, latestLon);
      sendGPSDataToAPI(latestLat, latestLon, axisStr);
    } else {
      smsBody += "GPS not available";
    }

    // Telegram
    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("Sending Telegram alert...");
      sendTelegramAlert(alertText);
    } else {
      Serial.println("WiFi not connected - cannot send Telegram now");
    }

    // Email
    if (WiFi.status() == WL_CONNECTED) {
      Serial.println("Sending Email alert...");
      sendEmailAlert("EMERGENCY: Fall detected!", alertText);
    } else {
      Serial.println("WiFi not connected - cannot send Email now");
    }

    // SIM800A SMS + CALL
    Serial.println("Sending SIM800A SMS + CALL...");
    bool smsOK = sendSMSBlocking(phoneNumber, smsBody.c_str());
    Serial.print("SMS result: "); Serial.println(smsOK ? "SUCCESS" : "FAILED");
    delay(1000);

    // Make emergency call
    bool callOK = makeCallBlocking(phoneNumber, 45000);
    Serial.print("CALL result: "); Serial.println(callOK ? "INITIATED" : "FAILED");
  }

  // update prev
  prevAx = ax;
  prevAy = ay;
  prevAz = az;

  delay(SAMPLE_MS);
  processGPS();
}  
