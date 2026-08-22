#pragma once

#include <WiFi.h>
#include <WebServer.h>
#include <WebSocketsServer.h>

#include "Config.h"
#include "Settings.h"
#include "Timing.h"

extern WebServer server;
extern WebSocketsServer ws;

void wifi_begin_ap_sta();
void webapi_begin();
void webapi_tick();
void ws_broadcast_live();
void api_get_dogs();
void api_post_dogs();
void api_get_lineup();
void api_post_lineup();
