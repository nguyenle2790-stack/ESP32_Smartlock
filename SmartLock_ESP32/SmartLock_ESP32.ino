// Mô hình khóa cửa RFID | ESP32 Dev Module (ESP32-WROOM 38 chân)
// Serial Monitor 115200, chọn Newline. Quét thẻ, gửi THEM <UID> để lưu.
// Nguồn servo 5 V riêng, nối chung GND. Thử servo khi chưa gắn chốt.
#include <Arduino.h>
#include <SPI.h>
#include <Wire.h>
#include <MFRC522.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Preferences.h>
#include <esp_arduino_version.h>

// 1. Chân kết nối
const int SS_PIN = 5, RST_PIN = 22;
const int SCK_PIN = 18, MISO_PIN = 19, MOSI_PIN = 23;
const int OLED_SDA = 21, OLED_SCK = 27;   // Chân SCK trên OLED là SCL của I2C
const int SERVO_PIN = 25, BUZZER_PIN = 26;
const int BUZZER_ON = HIGH;               // Đổi sang LOW nếu module kích mức thấp
const int OLED_HEIGHT = 64;               // Đổi thành 32 cho OLED 128 x 32

// 2. Thông số cơ khí. Chỉ hiệu chỉnh khi servo đã tách khỏi chốt.
const bool SERVO_360 = true;              // false nếu là servo định vị 180 độ
const int STOP_US = 1500;                 // Điểm dừng khi dùng servo quay liên tục
const int OPEN_US = 1700, CLOSE_US = 1300;
const uint32_t OPEN_MS = 250, CLOSE_MS = 250;  // Thời gian quay thử mỗi chiều
const uint32_t HOLD_MS = 3000;                 // Thời gian giữ mở
const int LOCK_180_US = 1000, UNLOCK_180_US = 1500; // Hai vị trí của loại 180 độ
const uint32_t TRAVEL_180_MS = 500;

MFRC522 rfid(SS_PIN, RST_PIN);
Adafruit_SSD1306 oled(128, OLED_HEIGHT, &Wire, -1);
Preferences memory;
const int MAX_CARDS = 10;
String cards[MAX_CARDS];
bool oledOK = false, ready = false;

// 3. Màn hình. Dùng chữ không dấu để hiển thị đúng với font mặc định.
void showScreen(const char *title, const char *info) {
  Serial.println(title);
  Serial.println(info);
  if (!oledOK) return;
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextWrap(false);
  if (OLED_HEIGHT == 64) {
    oled.setTextSize(1);
    oled.setCursor(16, 2);
    oled.print("SMART LOCK ESP32");
    oled.drawFastHLine(0, 13, 128, SSD1306_WHITE);
  }
  oled.setTextSize(2);
  oled.setCursor((128 - 12 * (int)strlen(title)) / 2, OLED_HEIGHT == 64 ? 23 : 1);
  oled.print(title);
  oled.setTextSize(1);
  oled.setCursor((128 - 6 * (int)strlen(info)) / 2, OLED_HEIGHT == 64 ? 50 : 23);
  oled.print(info);
  oled.display();
}

bool startOLED() {
  if (!Wire.begin(OLED_SDA, OLED_SCK)) return false;
  for (int address = 0x3C; address <= 0x3D; address++) {
    Wire.beginTransmission(address);
    if (Wire.endTransmission() != 0) continue;
    // Không khởi tạo lại Wire để giữ SCK tại GPIO27, tránh trùng RST của RC522.
    if (!oled.begin(SSD1306_SWITCHCAPVCC, address, false, false)) return false;
    Serial.printf("OLED I2C = 0x%02X\n", address);
    return true;
  }
  return false;
}

void showReady() {
  showScreen("SAN SANG", "Hay quet the RFID");
}

void beep(int count) {
  for (int i = 0; i < count; i++) {
    digitalWrite(BUZZER_PIN, BUZZER_ON);
    delay(120);
    digitalWrite(BUZZER_PIN, !BUZZER_ON);
    if (i + 1 < count) delay(100);
  }
}

// 4. PWM 50 Hz bằng LEDC tích hợp trong ESP32. Một chu kỳ dài 20 000 us.
void servoPulse(int us) {
  const uint32_t duty = (uint32_t(us) * 65536UL + 10000UL) / 20000UL;
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcWrite(SERVO_PIN, duty);
#else
  ledcWrite(0, duty);
#endif
}

bool startServo() {
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  if (!ledcAttach(SERVO_PIN, 50, 16)) return false;
#else
  if (ledcSetup(0, 50, 16) == 0) return false;
  ledcAttachPin(SERVO_PIN, 0);
#endif
  servoPulse(SERVO_360 ? STOP_US : LOCK_180_US);
  return true;
}

void moveBolt(bool opening) {
  if (SERVO_360) {
    servoPulse(opening ? OPEN_US : CLOSE_US);
    delay(opening ? OPEN_MS : CLOSE_MS);
    servoPulse(STOP_US);
  } else {
    servoPulse(opening ? UNLOCK_180_US : LOCK_180_US);
    delay(TRAVEL_180_MS);
  }
}

void accessGranted() {
  showScreen("DANG MO", "The hop le");
  beep(1);
  moveBolt(true);
  char message[22];
  snprintf(message, sizeof(message), "Giu mo %lu.%lu giay",
           (unsigned long)(HOLD_MS / 1000), (unsigned long)(HOLD_MS % 1000 / 100));
  showScreen("MO KHOA", message);
  delay(HOLD_MS);
  showScreen("DANG DONG", "Vui long cho");
  moveBolt(false);
  // Không có công tắc hành trình nên không xác nhận vị trí chốt thực tế.
  showScreen("HOAN TAT", "Da gui lenh dong");
  delay(700);
}

// 5. UID giữ nguyên cả số 0 ở đầu. Thẻ có thể dài 4, 7 hoặc 10 byte.
String readUID() {
  char text[21] = {};
  byte n = rfid.uid.size;
  if (n != 4 && n != 7 && n != 10) return "";
  for (int i = 0; i < n; i++) {
    snprintf(text + 2 * i, 3, "%02X", (unsigned)rfid.uid.uidByte[i]);
  }
  return String(text);
}

int findCard(const String &uid) {
  for (int i = 0; i < MAX_CARDS; i++) {
    if (cards[i] == uid) return i;
  }
  return -1;
}

String slotKey(int i) {
  return String("card") + String(i);
}

// Chỉ thêm thẻ khi có lệnh từ cổng Serial. Bộ nhớ NVS giữ UID sau khi mất điện.
void manageCard(String line) {
  line.trim();
  line.toUpperCase();
  if (line == "DS") {
    Serial.println("Danh sach the:");
    int count = 0;
    for (int i = 0; i < MAX_CARDS; i++) {
      if (cards[i].length()) {
        Serial.println(cards[i]);
        count++;
      }
    }
    Serial.printf("Tong: %d/%d\n", count, MAX_CARDS);
    return;
  }
  bool adding = line.startsWith("THEM ");
  if (!adding && !line.startsWith("XOA ")) {
    Serial.println("Lenh: THEM <UID> | XOA <UID> | DS");
    return;
  }
  String uid = line.substring(adding ? 5 : 4);
  uid.replace(" ", "");
  uid.replace(":", "");
  size_t n = uid.length();
  if ((n != 8 && n != 14 && n != 20) || strspn(uid.c_str(), "0123456789ABCDEF") != n) {
    Serial.println("UID sai. Dung 8, 14 hoac 20 ky tu he 16.");
    return;
  }
  int index = findCard(uid);
  if (adding) {
    if (index >= 0) { Serial.println("The da ton tai"); return; }
    index = findCard("");
    if (index < 0) { Serial.println("Danh sach day"); return; }
    if (!memory.putString(slotKey(index).c_str(), uid)) {
      Serial.println("Khong luu duoc the"); return;
    }
    cards[index] = uid;
    showScreen("DA THEM", uid.c_str());
  } else {
    if (index < 0) { Serial.println("Khong co the nay"); return; }
    if (!memory.remove(slotKey(index).c_str())) {
      Serial.println("Khong xoa duoc the"); return;
    }
    cards[index] = "";
    showScreen("DA XOA", uid.c_str());
  }
  delay(900);
  showReady();
}

void checkSerial() {
  static String line;
  static bool overflow = false;
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '\n' || ch == '\r') {
      if (overflow) Serial.println("Lenh qua dai");
      else if (line.length()) manageCard(line);
      line = "";
      overflow = false;
    } else if (ch == 8 || ch == 127) {
      if (line.length()) line.remove(line.length() - 1);
    } else if (ch >= 32 && ch <= 126) {
      if (line.length() < 64) line += ch;
      else overflow = true;
    }
  }
}

// 6. Khởi động và quét thẻ
void setup() {
  Serial.begin(115200);
  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, !BUZZER_ON);
  bool servoOK = startServo();
  oledOK = startOLED();
  if (!oledOK) Serial.println("Khong thay OLED. Kiem tra SDA=21, SCK=27 va nguon.");
  if (!servoOK) { showScreen("LOI SERVO", "Khong tao duoc PWM"); return; }
  if (!memory.begin("smartlock", false)) {
    showScreen("LOI NVS", "Kiem tra bo nho"); return;
  }
  for (int i = 0; i < MAX_CARDS; i++) {
    String key = slotKey(i);
    if (memory.isKey(key.c_str())) cards[i] = memory.getString(key.c_str(), "");
  }
  SPI.begin(SCK_PIN, MISO_PIN, MOSI_PIN, SS_PIN);
  rfid.PCD_Init();
  delay(50);
  byte version = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  Serial.printf("RC522 VersionReg = 0x%02X\n", (unsigned)version);
  if (version == 0 || version == 0xFF) {
    showScreen("LOI RFID", "Kiem tra day va 3V3");
    return;
  }
  ready = true;
  Serial.println("Lenh Serial: THEM <UID> | XOA <UID> | DS");
  showReady();
}

void loop() {
  if (!ready) { delay(100); return; }
  checkSerial();
  if (!rfid.PICC_IsNewCardPresent() || !rfid.PICC_ReadCardSerial()) {
    delay(30);
    return;
  }
  String uid = readUID();
  rfid.PICC_HaltA();         // Yêu cầu nhấc thẻ ra trước lần đọc tiếp theo
  rfid.PCD_StopCrypto1();
  if (!uid.length()) { Serial.println("UID khong ho tro"); return; }
  Serial.print("UID: ");
  Serial.println(uid);
  if (findCard(uid) >= 0) {
    accessGranted();
  } else {
    Serial.print("Neu day la the cua ban, gui lenh: THEM ");
    Serial.println(uid);
    showScreen("TU CHOI", uid.c_str());
    beep(3);
    delay(1300);
  }
  showReady();
}
