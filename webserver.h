// WebServer.h
#ifndef WEBSERVER_H
#define WEBSERVER_H

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <ArduinoJson.h>

// Declare the web server instance
ESP8266WebServer server(80);

void handleRoot();
void handleDataRequest();
void handleElapsedTimeRequest();

void setupWiFi() {
    // Set up the ESP8266 as an Access Point
    WiFi.softAP("FlyballTimerAP", "password"); // Change SSID and password as needed

    Serial.println("Access Point Started");
    Serial.print("IP Address: ");
    Serial.println(WiFi.softAPIP());
}

// Assuming you have functions to retrieve the necessary data
extern unsigned long getStartTime();
extern unsigned long getDogTime(int dogIndex);
extern bool getDogFault(int dogIndex);
extern unsigned long getTotalTime();
extern int getNumberOfDogsRan();
extern bool isRaceComplete();
extern bool raceActive;
extern unsigned long raceStartTime;

void setupWebServer() {
    // Initialize the web server
    server.begin();
    
    // Define endpoints
    server.on("/", handleRoot);
    server.on("/data", handleDataRequest);
    server.on("/elapsedTime", handleElapsedTimeRequest);
}

void handleRoot() {
    String html = "<html><head><title>Flyball Timer</title></head><body>";
    html += "<h1>Welcome to the Flyball Timer</h1>";
    html += "<p>Elapsed Time: <span id='elapsedTime'>0</span> ms</p>";
    html += "<script>";
    html += "function updateElapsedTime() {";
    html += "  fetch('/elapsedTime').then(response => response.text()).then(data => {";
    html += "    document.getElementById('elapsedTime').innerText = data;";
    html += "  });";
    html += "}";
    html += "setInterval(updateElapsedTime, 1000);"; // Update every second
    html += "</script>";
    html += "</body></html>";

    server.send(200, "text/html", html);
}

void handleElapsedTimeRequest() {
    if (!raceActive) {
        server.send(200, "text/plain", "Race not started");
        return;
    }

    unsigned long currentTime = millis();
    unsigned long elapsedTime = currentTime - raceStartTime;

    // Send the elapsed time as a response
    server.send(200, "text/plain", String(elapsedTime));
}

void handleDataRequest() {
    if (!isRaceComplete()) {
        server.send(503, "application/json", "{\"error\":\"Race not complete\"}");
        return;
    }

    StaticJsonDocument<2048> jsonDoc;
    jsonDoc["startTimeLeft"] = startTimeLeft - raceStartTime;
    jsonDoc["startTimeRight"] = startTimeRight - raceStartTime;
    jsonDoc["totalTimeLeft"] = calculateTotalTime(dogTimesLeft, dogsRanLeft);
    jsonDoc["totalTimeRight"] = calculateTotalTime(dogTimesRight, dogsRanRight);

    JsonArray timesLeft = jsonDoc.createNestedArray("timesLeft");
    JsonArray faultsLeft = jsonDoc.createNestedArray("faultsLeft");
    JsonArray timesRight = jsonDoc.createNestedArray("timesRight");
    JsonArray faultsRight = jsonDoc.createNestedArray("faultsRight");

    for (int i = 0; i < dogsRanLeft; i++) {
        timesLeft.add(getDogTime(i, true));
        faultsLeft.add(getDogFault(i, true));
    }

    for (int i = 0; i < dogsRanRight; i++) {
        timesRight.add(getDogTime(i, false));
        faultsRight.add(getDogFault(i, false));
    }

    String jsonData;
    serializeJson(jsonDoc, jsonData);
    server.send(200, "application/json", jsonData);
}


void loopWebServer() {
    // Handle incoming client requests
    server.handleClient();
}

#endif // WEBSERVER_H
