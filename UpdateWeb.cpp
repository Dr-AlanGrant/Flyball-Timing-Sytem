#include "UpdateWeb.h"
#include "WebApi.h"
#include "Timing.h"

#include <Arduino.h>
#include <LittleFS.h>
#include <Update.h>

namespace {

bool fwRejected = false;
bool fwFailed   = false;

bool uiRequestActive = false;
bool uiRejected      = false;
bool uiFailed        = false;
File uiUploadFile;

String baseNameOnly(String name) {
  name.replace('\\', '/');
  int slash = name.lastIndexOf('/');
  if (slash >= 0) name = name.substring(slash + 1);
  return name;
}

bool allowedUiFile(const String& name) {
  return name == "index.html" ||
         name == "app.js" ||
         name == "app.css" ||
         name == "settings.js" ||
         name == "debug.js" ||
         name == "update.js" ||
         name == "favicon.ico";
}

void firmwareUpload() {
  HTTPUpload& upload = server.upload();

  if (upload.status == UPLOAD_FILE_START) {
    fwRejected = (race.state != RS_IDLE);
    fwFailed = false;

    if (fwRejected) {
      Serial.println("[UPDATE] Firmware rejected: race is not IDLE");
      return;
    }

    Serial.printf("[UPDATE] Firmware start: %s\n", upload.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
      fwFailed = true;
      Update.printError(Serial);
    }
  }
  else if (upload.status == UPLOAD_FILE_WRITE) {
    if (fwRejected || fwFailed) return;
    if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
      fwFailed = true;
      Update.printError(Serial);
    }
  }
  else if (upload.status == UPLOAD_FILE_END) {
    if (fwRejected || fwFailed) return;
    if (!Update.end(true)) {
      fwFailed = true;
      Update.printError(Serial);
    } else {
      Serial.printf("[UPDATE] Firmware complete: %u bytes\n", upload.totalSize);
    }
  }
  else if (upload.status == UPLOAD_FILE_ABORTED) {
    fwFailed = true;
    Serial.println("[UPDATE] Firmware upload aborted");
  }
}

void firmwareUploadDone() {
  server.sendHeader("Cache-Control", "no-store");

  if (fwRejected) {
    server.send(409, "application/json", "{\"ok\":false,\"msg\":\"Timer must be IDLE before updating\"}");
    return;
  }

  if (fwFailed || Update.hasError()) {
    server.send(500, "application/json", "{\"ok\":false,\"msg\":\"Firmware update failed\"}");
    return;
  }

  server.sendHeader("Connection", "close");
  server.send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
  delay(150);
  ESP.restart();
}

void uiUpload() {
  HTTPUpload& upload = server.upload();

  if (upload.status == UPLOAD_FILE_START) {
    if (!uiRequestActive) {
      uiRequestActive = true;
      uiRejected = (race.state != RS_IDLE);
      uiFailed = false;
    }

    if (uiRejected) return;

    const String name = baseNameOnly(upload.filename);
    if (!allowedUiFile(name)) {
      uiFailed = true;
      Serial.printf("[UPDATE] UI file rejected: %s\n", name.c_str());
      return;
    }

    if (uiUploadFile) uiUploadFile.close();
    const String path = "/" + name;
    uiUploadFile = LittleFS.open(path, "w");
    if (!uiUploadFile) {
      uiFailed = true;
      Serial.printf("[UPDATE] Could not open %s\n", path.c_str());
      return;
    }

    Serial.printf("[UPDATE] UI file start: %s\n", path.c_str());
  }
  else if (upload.status == UPLOAD_FILE_WRITE) {
    if (uiRejected || uiFailed || !uiUploadFile) return;
    if (uiUploadFile.write(upload.buf, upload.currentSize) != upload.currentSize) {
      uiFailed = true;
      Serial.println("[UPDATE] UI file write failed");
    }
  }
  else if (upload.status == UPLOAD_FILE_END) {
    if (uiUploadFile) {
      uiUploadFile.close();
      Serial.printf("[UPDATE] UI file complete: %u bytes\n", upload.totalSize);
    }
  }
  else if (upload.status == UPLOAD_FILE_ABORTED) {
    if (uiUploadFile) uiUploadFile.close();
    uiFailed = true;
    Serial.println("[UPDATE] UI upload aborted");
  }
}

void uiUploadDone() {
  server.sendHeader("Cache-Control", "no-store");

  if (uiUploadFile) uiUploadFile.close();

  const bool rejected = uiRejected;
  const bool failed = uiFailed;
  uiRequestActive = false;
  uiRejected = false;
  uiFailed = false;

  if (rejected) {
    server.send(409, "application/json", "{\"ok\":false,\"msg\":\"Timer must be IDLE before updating\"}");
    return;
  }

  if (failed) {
    server.send(500, "application/json", "{\"ok\":false,\"msg\":\"One or more UI files failed\"}");
    return;
  }

  // UI files are replaced individually, so settings.json, dogs.json and
  // lineups.json are preserved unlike a full LittleFS partition upload.
  server.sendHeader("Connection", "close");
  server.send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
  delay(150);
  ESP.restart();
}

} // namespace

void updateweb_begin() {
  server.on("/v1/update/firmware", HTTP_POST, firmwareUploadDone, firmwareUpload);
  server.on("/v1/update/ui", HTTP_POST, uiUploadDone, uiUpload);
}
