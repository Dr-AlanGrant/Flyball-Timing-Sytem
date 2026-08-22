#pragma once

#include <WiFi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>

#include "Config.h"
#include "Settings.h"
#include "Timing.h"

// Only declarations here. No function bodies!
extern WebServer server;
extern WebSocketsServer ws;

void wifi_begin_ap_sta();   // AP + optional STA uplink
void webapi_begin();        // start HTTP+WS
void webapi_tick();         // poll servers each loop
void ws_broadcast_live();   // push live JSON to any WS clients
void api_get_dogs();
void api_post_dogs();
void api_get_lineup();   // ?seq=123456789
void api_post_lineup();  // body: {seqStart, leftTeam, rightTeam, leftDogs[], rightDogs[]}

