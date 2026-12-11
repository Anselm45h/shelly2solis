// Optional: nach include/config.h kopieren, um die festen Hardware-Einstellungen zu aendern.
// WLAN, Shelly-Adresse und Regelparameter werden NICHT hier, sondern im Webinterface eingestellt.
#pragma once

// ---------- Geraet ----------
#define HOSTNAME           "shelly2solis"
#define AP_PASSWORD        "shelly2solis"   // WPA2-Passwort des Einrichtungs-WLANs (min. 8 Zeichen)
#define OTA_PASSWORD       "shelly2solis"   // fuer Updates per WLAN
#define RESET_BUTTON_PIN   0                // BOOT-Taste: 5 s halten = WLAN-Daten loeschen, AP-Modus

// ---------- Shelly-Abfrage ----------
#define SHELLY_EM_ID       0                // EM-Komponente, beim Pro 3EM im Triphase-Profil immer 0
#define POLL_INTERVAL_MS   500
#define ENERGY_INTERVAL_MS 10000
#define HTTP_TIMEOUT_MS    800

// ---------- RS485 / Modbus ----------
#define MODBUS_ADDRESS     1
#define MODBUS_BAUD        9600
#define RS485_RX_PIN       16
#define RS485_TX_PIN       17
// DE/RE-Pin des Transceivers (MAX485, MAX3485 ...). -1, wenn das Modul die Richtung selbst umschaltet.
#define RS485_DE_PIN       4
