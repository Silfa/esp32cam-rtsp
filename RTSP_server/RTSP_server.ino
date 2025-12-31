#include <WiFi.h>
#include "esp_camera.h"
#include <SPIFFS.h>
#include <WebServer.h>
#include <ArduinoJson.h>

// ====== Constants ======
static const uint32_t RTP_CLOCK = 90000;  // JPEG RTP clock

// ====== Config structs ======
struct WifiConfig {
    String ssid;
    String password;
};

struct RtspConfig {
    int port;
};

struct CameraConfig {
    String frame_size;   // "QVGA", "SVGA", "UXGA" など
    int jpeg_quality;    // 0〜63（低いほど高画質）
    int fb_count;        // 1 or 2

    bool vflip;
    bool hmirror;

    int brightness;      // -2〜2
    int contrast;        // -2〜2
    int saturation;      // -2〜2

    bool awb;            // 自動ホワイトバランス
    int awb_mode;        // 0=auto,1=sunny,2=cloudy,3=office,4=home

    bool aec;            // 自動露出
    bool aec2;           // 露出安定化
    bool gain_ctrl;      // 自動ゲイン

    bool denoise;        // ノイズ低減
    int sharpness;       // -2〜2
    bool lenc;           // レンズ補正
};

struct StreamConfig {
    int fps;             // フレームレート
    int max_payload;     // RTP ペイロードサイズ（例: 1400）
    String ssrc;         // "auto" or 固定値（今は未使用）
};

struct Config {
    WifiConfig wifi;
    RtspConfig rtsp;
    CameraConfig camera;
    StreamConfig stream;
};

Config config;

// ====== Web / RTSP ======
WebServer httpServer(80);
WiFiServer *rtspServer;
WiFiClient rtspClient;
bool rtsp_play = false;

// ====== Camera Mutex ======
SemaphoreHandle_t camera_mutex;

// ====== RTP Timestamp ======
uint32_t timestamp = 0;

// ====== Helpers: frame size ======
framesize_t frameSizeFromString(const String &name) {
    if (name == "QQVGA")  return FRAMESIZE_QQVGA;
    if (name == "QVGA")   return FRAMESIZE_QVGA;
    if (name == "CIF")    return FRAMESIZE_CIF;
    if (name == "HVGA")   return FRAMESIZE_HVGA;
    if (name == "VGA")    return FRAMESIZE_VGA;
    if (name == "SVGA")   return FRAMESIZE_SVGA;
    if (name == "XGA")    return FRAMESIZE_XGA;
    if (name == "SXGA")   return FRAMESIZE_SXGA;
    if (name == "UXGA")   return FRAMESIZE_UXGA;
    return FRAMESIZE_SVGA;  // default
}

uint16_t frameWidthForFrameSize(framesize_t fs) {
    switch (fs) {
        case FRAMESIZE_QQVGA:  return 160;
        case FRAMESIZE_QVGA:   return 320;
        case FRAMESIZE_CIF:    return 352;
        case FRAMESIZE_VGA:    return 640;
        case FRAMESIZE_HVGA:   return 480;
        case FRAMESIZE_SVGA:   return 800;
        case FRAMESIZE_XGA:    return 1024;
        case FRAMESIZE_SXGA:   return 1280;
        case FRAMESIZE_UXGA:   return 1600;
        default:               return 800;
    }
}

uint16_t frameHeightForFrameSize(framesize_t fs) {
    switch (fs) {
        case FRAMESIZE_QQVGA:  return 120;
        case FRAMESIZE_QVGA:   return 240;
        case FRAMESIZE_CIF:    return 288;
        case FRAMESIZE_VGA:    return 480;
        case FRAMESIZE_HVGA:   return 320;
        case FRAMESIZE_SVGA:   return 600;
        case FRAMESIZE_XGA:    return 768;
        case FRAMESIZE_SXGA:   return 1024;
        case FRAMESIZE_UXGA:   return 1200;
        default:               return 600;
    }
}

// ====== Config: defaults ======
void initDefaultConfig() {
    config.wifi.ssid     = "DEFAULT_WIFI_SSID";
    config.wifi.password = "DEFAULT_WIFI_PASSWORD";

    config.rtsp.port = 8554;

    config.camera.frame_size   = "SVGA";
    config.camera.jpeg_quality = 14;
    config.camera.fb_count     = 2;

    config.camera.vflip   = true;
    config.camera.hmirror = true;

    config.camera.brightness = 0;
    config.camera.contrast   = 0;
    config.camera.saturation = 0;

    config.camera.awb      = true;
    config.camera.awb_mode = 0;

    config.camera.aec       = true;
    config.camera.aec2      = true;
    config.camera.gain_ctrl = true;

    config.camera.denoise   = true;
    config.camera.sharpness = 0;
    config.camera.lenc      = true;

    config.stream.fps         = 10;
    config.stream.max_payload = 1400;
    config.stream.ssrc        = "auto";
}

void saveConfig() {
    StaticJsonDocument<2048> doc;

    doc["wifi"]["ssid"]     = config.wifi.ssid;
    doc["wifi"]["password"] = config.wifi.password;

    doc["rtsp"]["port"] = config.rtsp.port;

    doc["camera"]["frame_size"]   = config.camera.frame_size;
    doc["camera"]["jpeg_quality"] = config.camera.jpeg_quality;
    doc["camera"]["fb_count"]     = config.camera.fb_count;

    doc["camera"]["vflip"]   = config.camera.vflip;
    doc["camera"]["hmirror"] = config.camera.hmirror;

    doc["camera"]["brightness"] = config.camera.brightness;
    doc["camera"]["contrast"]   = config.camera.contrast;
    doc["camera"]["saturation"] = config.camera.saturation;

    doc["camera"]["awb"]      = config.camera.awb;
    doc["camera"]["awb_mode"] = config.camera.awb_mode;

    doc["camera"]["aec"]       = config.camera.aec;
    doc["camera"]["aec2"]      = config.camera.aec2;
    doc["camera"]["gain_ctrl"] = config.camera.gain_ctrl;

    doc["camera"]["denoise"]   = config.camera.denoise;
    doc["camera"]["sharpness"] = config.camera.sharpness;
    doc["camera"]["lenc"]      = config.camera.lenc;

    doc["stream"]["fps"]         = config.stream.fps;
    doc["stream"]["max_payload"] = config.stream.max_payload;
    doc["stream"]["ssrc"]        = config.stream.ssrc;

    File f = SPIFFS.open("/config.json", "w");
    if (!f) {
        Serial.println("[Config] Failed to open config.json for writing");
        return;
    }
    serializeJsonPretty(doc, f);
    f.close();
    Serial.println("[Config] Config saved");
}

void saveDefaultConfig() {
    Serial.println("[Config] Creating default config.json...");
    initDefaultConfig();
    saveConfig();
}

void loadConfig() {
    Serial.println("[Config] Loading config.json...");

    if (!SPIFFS.exists("/config.json")) {
        Serial.println("[Config] config.json not found. Using defaults.");
        initDefaultConfig();
        return;
    }

    File file = SPIFFS.open("/config.json", "r");
    if (!file) {
        Serial.println("[Config] Failed to open config.json. Using defaults.");
        initDefaultConfig();
        return;
    }

    StaticJsonDocument<2048> doc;
    DeserializationError err = deserializeJson(doc, file);
    file.close();

    if (err) {
        Serial.printf("[Config] JSON parse error: %s\n", err.c_str());
        initDefaultConfig();
        return;
    }

    // WiFi
    config.wifi.ssid     = doc["wifi"]["ssid"]     | config.wifi.ssid;
    config.wifi.password = doc["wifi"]["password"] | config.wifi.password;

    // RTSP
    config.rtsp.port = doc["rtsp"]["port"] | config.rtsp.port;

    // Camera
    config.camera.frame_size   = doc["camera"]["frame_size"]   | config.camera.frame_size;
    config.camera.jpeg_quality = doc["camera"]["jpeg_quality"] | config.camera.jpeg_quality;
    config.camera.fb_count     = doc["camera"]["fb_count"]     | config.camera.fb_count;

    config.camera.vflip   = doc["camera"]["vflip"]   | config.camera.vflip;
    config.camera.hmirror = doc["camera"]["hmirror"] | config.camera.hmirror;

    config.camera.brightness = doc["camera"]["brightness"] | config.camera.brightness;
    config.camera.contrast   = doc["camera"]["contrast"]   | config.camera.contrast;
    config.camera.saturation = doc["camera"]["saturation"] | config.camera.saturation;

    config.camera.awb      = doc["camera"]["awb"]      | config.camera.awb;
    config.camera.awb_mode = doc["camera"]["awb_mode"] | config.camera.awb_mode;

    config.camera.aec       = doc["camera"]["aec"]       | config.camera.aec;
    config.camera.aec2      = doc["camera"]["aec2"]      | config.camera.aec2;
    config.camera.gain_ctrl = doc["camera"]["gain_ctrl"] | config.camera.gain_ctrl;

    config.camera.denoise   = doc["camera"]["denoise"]   | config.camera.denoise;
    config.camera.sharpness = doc["camera"]["sharpness"] | config.camera.sharpness;
    config.camera.lenc      = doc["camera"]["lenc"]      | config.camera.lenc;

    // Stream
    config.stream.fps         = doc["stream"]["fps"]         | config.stream.fps;
    config.stream.max_payload = doc["stream"]["max_payload"] | config.stream.max_payload;
    config.stream.ssrc        = doc["stream"]["ssrc"]        | config.stream.ssrc;

    Serial.println("[Config] Loaded successfully.");
}

bool shouldRestart(const JsonDocument &doc) {
    if (!doc["wifi"]["ssid"].isNull())     return true;
    if (!doc["wifi"]["password"].isNull()) return true;

    if (!doc["rtsp"]["port"].isNull()) return true;

    if (!doc["camera"]["frame_size"].isNull()) return true;
    if (!doc["camera"]["fb_count"].isNull())   return true;

    if (!doc["camera"]["jpeg_quality"].isNull()) {
        if (config.camera.fb_count == 1) return true;
    }

    return false;
}

void applyCameraSettings() {
    Serial.println("[Camera] Applying camera settings...");

    sensor_t *s = esp_camera_sensor_get();
    if (!s) {
        Serial.println("[Camera] Failed to get sensor!");
        return;
    }

    s->set_vflip(s,     config.camera.vflip);
    s->set_hmirror(s,   config.camera.hmirror);

    s->set_brightness(s, config.camera.brightness);
    s->set_contrast(s,   config.camera.contrast);
    s->set_saturation(s, config.camera.saturation);

    s->set_whitebal(s, config.camera.awb);
    s->set_wb_mode(s,  config.camera.awb_mode);

    s->set_exposure_ctrl(s, config.camera.aec);
    s->set_aec2(s,          config.camera.aec2);
    s->set_gain_ctrl(s,     config.camera.gain_ctrl);

    s->set_denoise(s,   config.camera.denoise);
    s->set_sharpness(s, config.camera.sharpness);
    s->set_lenc(s,      config.camera.lenc);

    Serial.println("[Camera] Camera settings applied.");
}

// ====== HTTP handlers ======
void handleGetConfig() {
    StaticJsonDocument<2048> doc;

    doc["wifi"]["ssid"]     = config.wifi.ssid;
    doc["wifi"]["password"] = config.wifi.password;

    doc["rtsp"]["port"] = config.rtsp.port;

    doc["camera"]["frame_size"]   = config.camera.frame_size;
    doc["camera"]["jpeg_quality"] = config.camera.jpeg_quality;
    doc["camera"]["fb_count"]     = config.camera.fb_count;

    doc["camera"]["vflip"]   = config.camera.vflip;
    doc["camera"]["hmirror"] = config.camera.hmirror;

    doc["camera"]["brightness"] = config.camera.brightness;
    doc["camera"]["contrast"]   = config.camera.contrast;
    doc["camera"]["saturation"] = config.camera.saturation;

    doc["camera"]["awb"]      = config.camera.awb;
    doc["camera"]["awb_mode"] = config.camera.awb_mode;

    doc["camera"]["aec"]       = config.camera.aec;
    doc["camera"]["aec2"]      = config.camera.aec2;
    doc["camera"]["gain_ctrl"] = config.camera.gain_ctrl;

    doc["camera"]["denoise"]   = config.camera.denoise;
    doc["camera"]["sharpness"] = config.camera.sharpness;
    doc["camera"]["lenc"]      = config.camera.lenc;

    doc["stream"]["fps"]         = config.stream.fps;
    doc["stream"]["max_payload"] = config.stream.max_payload;
    doc["stream"]["ssrc"]        = config.stream.ssrc;

    String json;
    serializeJsonPretty(doc, json);
    httpServer.send(200, "application/json", json);
}

void handlePostConfig() {
    Serial.println("[Config] POST /config received");

    if (!httpServer.hasArg("plain")) {
        httpServer.send(400, "text/plain", "Missing JSON body");
        return;
    }

    String body = httpServer.arg("plain");
    StaticJsonDocument<2048> doc;

    DeserializationError err = deserializeJson(doc, body);
    if (err) {
        Serial.printf("[Config] JSON parse error: %s\n", err.c_str());
        httpServer.send(400, "text/plain", "Invalid JSON");
        return;
    }

    bool needRestart = shouldRestart(doc);

    // WiFi
    if (!doc["wifi"]["ssid"].isNull()) {
        config.wifi.ssid = doc["wifi"]["ssid"].as<String>();
    }
    if (!doc["wifi"]["password"].isNull()) {
        config.wifi.password = doc["wifi"]["password"].as<String>();
    }

    // RTSP
    if (!doc["rtsp"]["port"].isNull()) {
        config.rtsp.port = doc["rtsp"]["port"].as<int>();
    }

    // Camera (再起動必要系)
    if (!doc["camera"]["frame_size"].isNull()) {
        config.camera.frame_size = doc["camera"]["frame_size"].as<String>();
    }
    if (!doc["camera"]["fb_count"].isNull()) {
        config.camera.fb_count = doc["camera"]["fb_count"].as<int>();
    }
    if (!doc["camera"]["jpeg_quality"].isNull()) {
        config.camera.jpeg_quality = doc["camera"]["jpeg_quality"].as<int>();
    }

    // 即時反映
    sensor_t *s = esp_camera_sensor_get();

    if (!doc["camera"]["vflip"].isNull()) {
        config.camera.vflip = doc["camera"]["vflip"].as<bool>();
        s->set_vflip(s, config.camera.vflip);
    }

    if (!doc["camera"]["hmirror"].isNull()) {
        config.camera.hmirror = doc["camera"]["hmirror"].as<bool>();
        s->set_hmirror(s, config.camera.hmirror);
    }

    if (!doc["camera"]["brightness"].isNull()) {
        config.camera.brightness = doc["camera"]["brightness"].as<int>();
        s->set_brightness(s, config.camera.brightness);
    }

    if (!doc["camera"]["contrast"].isNull()) {
        config.camera.contrast = doc["camera"]["contrast"].as<int>();
        s->set_contrast(s, config.camera.contrast);
    }

    if (!doc["camera"]["saturation"].isNull()) {
        config.camera.saturation = doc["camera"]["saturation"].as<int>();
        s->set_saturation(s, config.camera.saturation);
    }

    if (!doc["camera"]["awb"].isNull()) {
        config.camera.awb = doc["camera"]["awb"].as<bool>();
        s->set_whitebal(s, config.camera.awb);
    }

    if (!doc["camera"]["awb_mode"].isNull()) {
        config.camera.awb_mode = doc["camera"]["awb_mode"].as<int>();
        s->set_wb_mode(s, config.camera.awb_mode);
    }

    if (!doc["camera"]["aec"].isNull()) {
        config.camera.aec = doc["camera"]["aec"].as<bool>();
        s->set_exposure_ctrl(s, config.camera.aec);
    }

    if (!doc["camera"]["aec2"].isNull()) {
        config.camera.aec2 = doc["camera"]["aec2"].as<bool>();
        s->set_aec2(s, config.camera.aec2);
    }

    if (!doc["camera"]["gain_ctrl"].isNull()) {
        config.camera.gain_ctrl = doc["camera"]["gain_ctrl"].as<bool>();
        s->set_gain_ctrl(s, config.camera.gain_ctrl);
    }

    if (!doc["camera"]["denoise"].isNull()) {
        config.camera.denoise = doc["camera"]["denoise"].as<bool>();
        s->set_denoise(s, config.camera.denoise);
    }

    if (!doc["camera"]["sharpness"].isNull()) {
        config.camera.sharpness = doc["camera"]["sharpness"].as<int>();
        s->set_sharpness(s, config.camera.sharpness);
    }

    if (!doc["camera"]["lenc"].isNull()) {
        config.camera.lenc = doc["camera"]["lenc"].as<bool>();
        s->set_lenc(s, config.camera.lenc);
    }

    // Stream
    if (!doc["stream"]["fps"].isNull()) {
        config.stream.fps = doc["stream"]["fps"].as<int>();
    }

    if (!doc["stream"]["max_payload"].isNull()) {
        config.stream.max_payload = doc["stream"]["max_payload"].as<int>();
    }

    if (!doc["stream"]["ssrc"].isNull()) {
        config.stream.ssrc = doc["stream"]["ssrc"].as<String>();
    }

    saveConfig();

    httpServer.send(200, "text/plain", needRestart ? "OK (restart)" : "OK");

    if (needRestart) {
        delay(200);
        ESP.restart();
    }
}

// ====== RTP/JPEG Sender ======
void send_rtp_jpeg(uint8_t *jpeg_buf, size_t jpeg_len, int width, int height)
{
    if (!rtspClient.connected()) return;

    const int RTP_HEADER_SIZE  = 12;
    const int JPEG_HEADER_SIZE = 8;

    static uint16_t seq = esp_random() & 0xFFFF;

    size_t offset = 0;

    while (offset < jpeg_len) {
        size_t payload_len = jpeg_len - offset;
        if (payload_len > (size_t)config.stream.max_payload)
            payload_len = config.stream.max_payload;

        uint8_t rtp[RTP_HEADER_SIZE + JPEG_HEADER_SIZE + 1400]; // 最大サイズ

        // RTP Header
        rtp[0] = 0x80;
        rtp[1] = 26;
        rtp[2] = seq >> 8;
        rtp[3] = seq & 0xFF;
        rtp[4] = timestamp >> 24;
        rtp[5] = timestamp >> 16;
        rtp[6] = timestamp >> 8;
        rtp[7] = timestamp & 0xFF;
        rtp[8]  = 0x12;
        rtp[9]  = 0x34;
        rtp[10] = 0x56;
        rtp[11] = 0x78;

        // JPEG Header
        rtp[12] = 0x00;
        rtp[13] = (offset >> 16) & 0xFF;
        rtp[14] = (offset >> 8)  & 0xFF;
        rtp[15] = offset & 0xFF;
        rtp[16] = 0x01;
        rtp[17] = 0x5A;
        rtp[18] = width / 8;
        rtp[19] = height / 8;

        memcpy(&rtp[RTP_HEADER_SIZE + JPEG_HEADER_SIZE],
               jpeg_buf + offset, payload_len);

        if (offset + payload_len >= jpeg_len)
            rtp[1] |= 0x80;  // Marker

        size_t packet_len = RTP_HEADER_SIZE + JPEG_HEADER_SIZE + payload_len;

        uint8_t ih[4];
        ih[0] = '$';
        ih[1] = 0;
        ih[2] = (packet_len >> 8) & 0xFF;
        ih[3] = packet_len & 0xFF;

        rtspClient.write(ih, 4);
        rtspClient.write(rtp, packet_len);

        offset += payload_len;
        seq++;
    }
}

// ====== RTSP Response ======
void send_rtsp(const char *msg)
{
    if (!rtspClient.connected()) return;

    size_t len = strlen(msg);
    size_t sent = 0;

    while (sent < len) {
        int n = rtspClient.write((const uint8_t*)msg + sent, len - sent);
        if (n <= 0) break;
        sent += n;
        delay(1);
    }
}

// ====== CSeq Parser ======
int parse_cseq(const String &req)
{
    int idx = req.indexOf("CSeq:");
    if (idx < 0) return -1;

    int end = req.indexOf('\n', idx);
    String line = req.substring(idx + 5, end);
    line.trim();
    return line.toInt();
}

// ====== RTSP Handler ======
void handle_rtsp()
{
    if (!rtspClient.connected()) return;

    String req = "";
    while (rtspClient.available()) {
        String line = rtspClient.readStringUntil('\n');
        line.replace("\r", "");
        if (line.length() == 0) break;
        req += line + "\n";
    }

    if (req.length() == 0) return;

    Serial.println("========== RTSP REQUEST ==========");
    Serial.print(req);
    Serial.println("==================================");

    int cseq = parse_cseq(req);
    if (cseq < 0) return;

    // 現在のフレームサイズから幅・高さを決定
    framesize_t fs = frameSizeFromString(config.camera.frame_size);
    uint16_t FRAME_WIDTH  = frameWidthForFrameSize(fs);
    uint16_t FRAME_HEIGHT = frameHeightForFrameSize(fs);
    uint32_t FPS          = config.stream.fps;

    // OPTIONS
    if (req.indexOf("OPTIONS") >= 0) {
        char resp[256];
        snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\n"
            "CSeq: %d\r\n"
            "Public: OPTIONS, DESCRIBE, SETUP, PLAY\r\n"
            "\r\n",
            cseq
        );
        send_rtsp(resp);
    }

    // DESCRIBE
    else if (req.indexOf("DESCRIBE") >= 0) {

        char sdp[256];
        snprintf(sdp, sizeof(sdp),
            "v=0\r\n"
            "o=- 0 0 IN IP4 0.0.0.0\r\n"
            "s=ESP32-CAM\r\n"
            "t=0 0\r\n"
            "m=video 0 RTP/AVP 26\r\n"
            "c=IN IP4 0.0.0.0\r\n"
            "a=control:streamid=0\r\n"
            "a=rtpmap:26 JPEG/90000\r\n"
            "a=framesize:26 %u-%u\r\n"
            "a=range:npt=0-\r\n"
            "a=framerate:%u.0\r\n",
            FRAME_WIDTH, FRAME_HEIGHT, FPS
        );

        int len = strlen(sdp);

        char resp[512];
        snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\n"
            "CSeq: %d\r\n"
            "Content-Type: application/sdp\r\n"
            "Content-Length: %d\r\n"
            "\r\n"
            "%s",
            cseq, len, sdp
        );

        send_rtsp(resp);
    }

    // SETUP
    else if (req.indexOf("SETUP") >= 0) {

        int tpos = req.indexOf("Transport:");
        if (tpos >= 0) {
            int tend = req.indexOf('\n', tpos);
            String tline = req.substring(tpos, tend);
            tline.toUpperCase();

            if (tline.indexOf("UDP") >= 0) {
                char resp[256];
                snprintf(resp, sizeof(resp),
                    "RTSP/1.0 461 Unsupported Transport\r\n"
                    "CSeq: %d\r\n"
                    "\r\n",
                    cseq
                );
                send_rtsp(resp);
                return;
            }
        }

        char resp[512];
        snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\n"
            "CSeq: %d\r\n"
            "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n"
            "Session: 12345678\r\n"
            "\r\n",
            cseq
        );

        send_rtsp(resp);
    }

    // PLAY
    else if (req.indexOf("PLAY") >= 0) {
        rtsp_play = true;

        char resp[512];
        snprintf(resp, sizeof(resp),
            "RTSP/1.0 200 OK\r\n"
            "CSeq: %d\r\n"
            "Range: npt=0.000-\r\n"
            "Session: 12345678\r\n"
            "\r\n",
            cseq
        );

        send_rtsp(resp);
    }
}

// ====== Setup ======
void setup()
{
    Serial.begin(115200);

    camera_mutex = xSemaphoreCreateMutex();

    if (!SPIFFS.begin(true)) {
        Serial.println("[Config] SPIFFS mount failed!");
    }

    if (!SPIFFS.exists("/config.json")) {
        saveDefaultConfig();
    } else {
        initDefaultConfig(); // 既定値埋めた上で
        loadConfig();
    }

    // カメラ初期化
    camera_config_t cam_cfg = {
        .pin_pwdn       = 32,
        .pin_reset      = -1,
        .pin_xclk       = 0,
        .pin_sscb_sda   = 26,
        .pin_sscb_scl   = 27,
        .pin_d7         = 35,
        .pin_d6         = 34,
        .pin_d5         = 39,
        .pin_d4         = 36,
        .pin_d3         = 21,
        .pin_d2         = 19,
        .pin_d1         = 18,
        .pin_d0         = 5,
        .pin_vsync      = 25,
        .pin_href       = 23,
        .pin_pclk       = 22,
        .xclk_freq_hz   = 20000000,
        .ledc_timer     = LEDC_TIMER_0,
        .ledc_channel   = LEDC_CHANNEL_0,
        .pixel_format   = PIXFORMAT_JPEG,
        .frame_size     = frameSizeFromString(config.camera.frame_size),
        .jpeg_quality   = config.camera.jpeg_quality,
        .fb_count       = (size_t)config.camera.fb_count
    };

    esp_err_t err = esp_camera_init(&cam_cfg);
    if (err != ESP_OK) {
        Serial.printf("[Camera] Init failed: 0x%x\n", err);
        return;
    }

    applyCameraSettings();

    WiFi.begin(config.wifi.ssid.c_str(), config.wifi.password.c_str());
    WiFi.setSleep(false);
    while (WiFi.status() != WL_CONNECTED) {
        delay(100);
    }
    Serial.println("WiFi connected");
    Serial.println(WiFi.localIP());

    // HTTP 設定 API
    httpServer.on("/config", HTTP_GET,  handleGetConfig);
    httpServer.on("/config", HTTP_POST, handlePostConfig);
    httpServer.begin();

    // RTSP サーバ
    rtspServer = new WiFiServer(config.rtsp.port);
    rtspServer->begin();
    Serial.printf("Listening RTSP on %d...\n", config.rtsp.port);
}

// ====== Loop ======
void loop()
{
    httpServer.handleClient();

    if (!rtspClient.connected()) {
        if (rtsp_play) {
            Serial.println("Client disconnected. Resetting state.");
        }

        rtspClient.stop();
        rtsp_play = false;

        WiFiClient newClient = rtspServer->accept();
        if (newClient) {
            rtspClient = newClient;
            rtspClient.setNoDelay(true);
            Serial.println("RTSP client connected.");
        }
        return;
    }

    handle_rtsp();

    static uint32_t last_frame = 0;
    uint32_t now = millis();

    uint32_t FPS = config.stream.fps;
    uint32_t FRAME_INTERVAL = 1000 / FPS;
    uint32_t TS_INCREMENT   = RTP_CLOCK / FPS;

    if (!rtsp_play || now - last_frame < FRAME_INTERVAL) {
        return;
    }
    last_frame += FRAME_INTERVAL;

    camera_fb_t *fb = NULL;

    xSemaphoreTake(camera_mutex, portMAX_DELAY);
    fb = esp_camera_fb_get();
    xSemaphoreGive(camera_mutex);

    if (!fb) return;

    timestamp += TS_INCREMENT;

    framesize_t fs = frameSizeFromString(config.camera.frame_size);
    uint16_t FRAME_WIDTH  = frameWidthForFrameSize(fs);
    uint16_t FRAME_HEIGHT = frameHeightForFrameSize(fs);

    send_rtp_jpeg(fb->buf, fb->len, FRAME_WIDTH, FRAME_HEIGHT);

    xSemaphoreTake(camera_mutex, portMAX_DELAY);
    esp_camera_fb_return(fb);
    xSemaphoreGive(camera_mutex);
}

