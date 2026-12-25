/*
  web.h - web server of the virtual machine

    ws://host:port           the controller, for a sender
    http://host:port/        the 3D view
    http://host:port/sender/ FlexiSender, already set to the address above
    /upload, /sdfiles        SD card, as FlexiSender expects them
*/

#pragma once

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint16_t port;
    bool public_;       // listen on all interfaces, not only on this computer
    const char *web;    // folder with the page
    const char *sender; // folder with flexisender.html
    const char *sd;     // folder that is mounted as the SD card
} web_options_t;

bool web_listen (const web_options_t *options); // opens the port
void web_start (void);                          // called by the grbl thread at startup
