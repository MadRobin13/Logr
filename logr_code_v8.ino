#include <SPI.h>
#include <MFRC522.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <SD.h>

// IMPORTANT PINS
#define RFID_SS_PIN 5
#define RFID_RST_PIN 27
#define BUTTON_PIN 4
#define SD_CS_PIN 13
#define BUZZER_PIN 26

// Google url - DO NOT TOUCH OR MODIFY (WILL BREAK ONLINE LOGGING)
const char *gUrl = "https://script.google.com/macros/s/AKfycbyfvTEIMfZ-3Uj3lMzXfIosIB7htuMZYSbvlblnl_4Wt-hmjDR30221CH1UM2SDck0N/exec";

MFRC522 rfidSensor(RFID_SS_PIN, RFID_RST_PIN);
LiquidCrystal_I2C lcd(0x27, 20, 4);
SPIClass sd_spi_bus(HSPI);

#define MAX_USERS 20
#define MAX_ITEMS 50

struct Person
{
    char uidString[9];
    char name[20];
};

struct Item
{
    char uidString[9];
    char name[25];
    bool checkedOut;
    char currentOwner[20];
};

Person people[MAX_USERS];
Item items[MAX_ITEMS];
int personCount = 0;
int itemCount = 0;

// The global variables for the mode logic in order to keep track of device states
bool isReturning = false;
int currentPerson = -1;
unsigned long lastBtn = 0;

char wifiSsid[40];
char wifiPassword[40];

// hex conversion function (I don't want to do this part ever again...)
void uidToString(byte *uid, char *out)
{
    sprintf(out, "%02X%02X%02X%02X", uid[0], uid[1], uid[2], uid[3]);
}

String encodeURL(const char *message)
{
    String encoded = "";
    char c;
    char buffer[4];
    while ((c = *message++))
    {
        if (isalnum(c))
            encoded += c;
        else
        {
            sprintf(buffer, "%%%02X", c);
            encoded += buffer;
        }
    }
    return encoded;
}

// Sound functions for the buzzer to give feedback + some music for fun ;)
// Btw, the duration is in milliseconds
void beep(int frequency, int duration)
{
    tone(BUZZER_PIN, frequency, duration);
    delay(duration + 20);
}

void successTune()
{
    beep(400, 100);
    beep(500, 100);
    beep(600, 150);
}

// Load wifi from SD so I (and the user) dont have to recompile with hardcoded WIFIs every time
bool loadWifiConfig()
{
    File f = SD.open("/wifi.txt");
    if (!f)
        return false;
    String s = f.readStringUntil('\n');
    String pass = f.readStringUntil('\n');
    f.close();
    s.trim();
    pass.trim();
    s.toCharArray(wifiSsid, sizeof(wifiSsid));
    pass.toCharArray(wifiPassword, sizeof(wifiPassword));
    return true;
}

// Load users from SD card so that they aren't hardcoded
void LoadUsers()
{
    File f = SD.open("/users.csv");
    if (!f) {
        lcd.clear();
        lcd.print("ERR: NO USERS");
        while (1);
    }
    personCount = 0;
    f.readStringUntil('\n'); // skip header because it's not useful data
    while (f.available() && personCount < MAX_USERS) {
        String line = f.readStringUntil('\n');
        line.trim();
        if (line.length() < 5)
            continue;
        int c = line.indexOf(',');
        String uid = line.substring(0, c);
        uid.toUpperCase();
        uid.toCharArray(people[personCount].uidString, 9);
        line.substring(c + 1).toCharArray(people[personCount].name, 20);
        personCount++;
    }
    f.close();
}

// Load inventory from SD card so that they aren't hardcoded either
void loadInventory()
{
    File f = SD.open("/inventory.csv");
    if (!f) {
        lcd.clear();
        lcd.print("ERR: NO ITEMS");
        while (1);
    }
    f.readStringUntil('\n'); // skipping header for this file too
    itemCount = 0;
    while (f.available() && itemCount < MAX_ITEMS) {
        String line = f.readStringUntil('\n');
        line.trim();
        int c = line.indexOf(',');
        String uid = line.substring(0, c);
        uid.toUpperCase();
        uid.toCharArray(items[itemCount].uidString, 9);
        line.substring(c + 1).toCharArray(items[itemCount].name, 25);
        items[itemCount].currentOwner[0] = '\0';
        itemCount++;
    }
    f.close();
}

// Log everything to Google Sheets for easy tracking for user convenience
void logToGoogleSheet(const char *u, const char *i, const char *a) {
    if (WiFi.status() != WL_CONNECTED) return;

    WiFiClientSecure c;
    c.setInsecure();
    HTTPClient h;
    String url = String(gUrl) + "?user=" + encodeURL(u) + "&item=" + encodeURL(i) + "&action=" + encodeURL(a);
    h.begin(c, url);
    h.GET();
    h.end();
}

// Saves states of all items to SD card even after power cycles
void saveState()
{
    SD.remove("/state.csv");
    File f = SD.open("/state.csv", FILE_WRITE);
    if (!f) return;
    f.println("uid, checked out status, current owner"); // Just defining the structure
    for (int i = 0; i < itemCount; i++)
    {
        f.printf("%s,%d,%s\n", items[i].uidString, items[i].checkedOut ? 1 : 0, items[i].currentOwner);
    }
    f.close();
}

// User Interface Function
void refreshDisplay() {
    lcd.clear();
    lcd.setCursor(0, 0);
    // lcd.print("SYSTEM V2.0");
    lcd.setCursor(0, 2);

    if (isReturning) lcd.print("> RETURN MODE");
    else lcd.print("> CHECKOUT MODE");

    lcd.setCursor(0, 3);
    lcd.print("Scan ID Card...");
}

void setup()
{
    Serial.begin(115200); // Using this baud rate to avoid weird data transmission issues
    Wire.begin(21, 22);
    lcd.init();
    lcd.backlight();
    pinMode(BUTTON_PIN, INPUT_PULLUP); // Don't need a resistor with PULLUP
    pinMode(BUZZER_PIN, OUTPUT);

    SPI.begin(18, 19, 23, RFID_SS_PIN);
    rfidSensor.PCD_Init();

    // SD setup is a bit messy because of the different SPI bus
    // The pins are out of order because the better pins were already taken for stuff like the RFID sensor
    sd_spi_bus.begin(14, 2, 15, SD_CS_PIN);
    if (!SD.begin(SD_CS_PIN, sd_spi_bus))
    {
        lcd.print("SD CARD FAIL");
        while (1);
    }

    // Set up and start the wifi connection
    loadWifiConfig();
    WiFi.begin(wifiSsid, wifiPassword);

    // timeout for wifi so it doesn't hang forever and kill the user experience
    long start_try = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start_try < 8000)
    {
        delay(500);
        Serial.print(".");
    }

    // Load the users from the SD card
    LoadUsers();

    // Load the inventory from the SD card
    loadInventory();

    // Load the saved states of all the items
    File f2 = SD.open("/state.csv");
    if (f2)
    {
        f2.readStringUntil('\n'); // skip header because it's also not useful data
        while (f2.available())
        {
            String l = f2.readStringUntil('\n');
            int c1 = l.indexOf(',');
            int c2 = l.indexOf(',', c1 + 1);
            String id = l.substring(0, c1);
            id.toUpperCase();
            for (int x = 0; x < itemCount; x++)
            {
                if (id == items[x].uidString)
                {
                    items[x].checkedOut = (l.substring(c1 + 1, c2) == "1");
                    l.substring(c2 + 1).toCharArray(items[x].currentOwner, 20);
                }
            }
        }
        f2.close();
    }

    refreshDisplay();
}

void loop()
{
    // Handle button toggle
    if (digitalRead(BUTTON_PIN) == LOW)
    {
        if (millis() - lastBtn > 400)
        { // debounce to basically switch modes every 400ms instead of every loop cycle which would be a lot faster and lead to glitches
            isReturning = !isReturning;
            currentPerson = -1;
            lastBtn = millis();
            refreshDisplay();
            beep(200, 50);
        }
    }

    // If there's no card, just skip the the rest of the logic
    if (!rfidSensor.PICC_IsNewCardPresent() || !rfidSensor.PICC_ReadCardSerial())
        return;

    // Check that it's actually a person scanning their ID first before the item
    char scan_uid[9];
    uidToString(rfidSensor.uid.uidByte, scan_uid);

    int foundPerson = -1;
    for (int i = 0; i < personCount; i++)
    {
        if (strcmp(scan_uid, people[i].uidString) == 0)
            foundPerson = i;
    }

    if (foundPerson != -1)
    {
        currentPerson = foundPerson;
        lcd.clear();
        lcd.print("User: ");
        lcd.print(people[currentPerson].name);
        lcd.setCursor(0, 2);
        lcd.print("Scan Item Now...");
        beep(800, 100);
        return;
    }

    // Logic for item scanning
    if (currentPerson == -1)
    {
        lcd.clear();
        lcd.print("SCAN ID FIRST!");
        delay(1000);
        refreshDisplay();
        return;
    }

    int foundItem = -1;
    for (int i = 0; i < itemCount; i++)
    {
        if (strcmp(scan_uid, items[i].uidString) == 0)
            foundItem = i;
    }

    if (foundItem != -1)
    {
        Item &it = items[foundItem];
        bool ok = false;
        String message = "";

        if (!isReturning)
        {
            if (!it.checkedOut)
            {
                it.checkedOut = true;
                strcpy(it.currentOwner, people[currentPerson].name);
                message = "Checked Out";
                ok = true;
            }
            else
            {
                message = "Already Out";
            }
        }
        else
        {
            if (it.checkedOut && strcmp(it.currentOwner, people[currentPerson].name) == 0)
            {
                it.checkedOut = false;
                it.currentOwner[0] = '\0';
                message = "Returned";
                ok = true;
            }
            else
            {
                message = "Wrong User/Item";
            }
        }

        lcd.clear();
        lcd.print(it.name);
        lcd.setCursor(0, 1);
        lcd.print(message);

        if (ok)
        {
            successTune();
            saveState();
            logToGoogleSheet(people[currentPerson].name, it.name, message.c_str());
            // Log to local SD too
            File logF = SD.open("/log.csv", FILE_APPEND);
            logF.printf("%s,%s,%s\n", people[currentPerson].name, it.name, message.c_str());
            logF.close();
        }
        else
        {
            beep(150, 300);
        }

        delay(2500);
        currentPerson = -1;
        refreshDisplay();
        // Serial.println("loop complete");
    }
}