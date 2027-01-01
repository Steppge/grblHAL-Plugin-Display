#pragma once

#include <Arduino.h>

// Display link to the Octopus-Bridge over USB-C "USB 2.0": a USB device with one CDC channel (a Stream for
// link_use()). Without the cable over the machine network of the bridge (TCP).

enum link_path_t { Path_None, Path_Usb, Path_Wifi };

void usb_link_begin (void);
bool usb_link_mounted (void);           // the bridge has opened the link channel
link_path_t usb_link_path (void);       // the way the link takes right now
void usb_link_report (void);            // state and byte counts on the console
uint32_t usb_link_stack_free (void);    // smallest free stack of the task so far (bytes)
