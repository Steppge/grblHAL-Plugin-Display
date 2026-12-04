#pragma once

#include <Arduino.h>

// WiFi with firmware updates over the air: ArduinoOTA (PlatformIO environment "ota") and an upload
// page at http://<host>/update, and the web interface (web.h) at http://<host>/. Settings are stored
// in NVS and entered on the display.

#define WIFI_HOST_DEFAULT "grblhal-display"

enum wifi_state_t { Wifi_Off, Wifi_Connecting, Wifi_Connected };

struct wifi_cfg_t {
    bool enabled;
    char ssid[33];
    char pass[65];
    char ota[33];           // OTA and upload page password, OTA is off while empty
};

extern wifi_cfg_t wifi_cfg;

void wifi_begin (void (*progress)(unsigned pct));  // progress: update running, 0..100
void wifi_board_init (void);                // board specific setup, weak, called by wifi_begin()
void wifi_boot_done (void);                 // end of setup(): the first connection comes WIFI_BOOT_MS later
void wifi_poll (bool updates_allowed);
void wifi_apply (void);                     // store wifi_cfg and (re)start or stop WiFi
wifi_state_t wifi_state (void);
const char *wifi_ip (void);

#define WIFI_SCAN_MAX 16

const char *wifi_host (void);              // machine name: <name>.local, also the DHCP host name
void wifi_set_host (const char *name);      // stored, only a-z, 0-9 and - are kept, applied by wifi_apply()
bool wifi_sender (void);                    // a sender (LightBurn) is connected on SENDER_PORT

// Machine network of the Octopus-Bridge (its hidden access point at the controller): once its name and
// password came over the USB cable it is used instead of the network in wifi_cfg, whatever wifi_cfg.enabled
// says (that one switches the home network for the time and firmware updates only). Not while the display
// is on the USB cable: then the bridge has its access point off and the home network is the normal one.
void wifi_set_machine (const char *ssid, const char *pass);    // stored, (re)connects
const char *wifi_machine_ssid (void);       // "" = not paired with a bridge
bool wifi_machine (void);                   // connected to the machine network
void wifi_machine_allowed (bool on);        // false while the display is on the USB cable of the bridge
wifi_state_t wifi_home_state (void);        // state of the home network (wifi_cfg), Wifi_Off while in the machine network

// Time from the network in wifi_cfg (home network, with internet), only while that one is in use: never
// at the cost of the machine network, the clock runs on by itself.
void wifi_time_poll (void);
bool wifi_time_valid (void);                // localtime() is set (time zone Germany)

// Firmware update: the network in wifi_cfg until switched off again
void wifi_update_mode (bool on);
void wifi_deck_mode (bool on);          // PC-Deck mode: home network only, never the machine network
void wifi_deck_net (bool on);           // PC-Deck mode: home network on/off (off while the app is on USB)
bool wifi_deck_net_on (void);
bool wifi_update_mode_on (void);
uint8_t wifi_web_mode (void);               // web interface: 0 off, 1 view, 2 control (web.h)
void wifi_set_web_mode (uint8_t mode);      // stored

#define WIFI_SCAN_ERROR -2

void wifi_scan_start (void);                // pauses a connection attempt meanwhile
int wifi_scan_result (void);                // -1 while scanning, WIFI_SCAN_ERROR, else the number of networks found
const char *wifi_fail_text (void);          // why the connection attempt fails, "" = no reason known
const char *wifi_scan_ssid (int i);         // sorted by signal strength, no duplicates
void wifi_scan_console (void);              // console "scan": prints every network with channel and signal
