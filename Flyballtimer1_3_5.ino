#include <FastLED.h>
#include "Lights.h"
#include "Timing.h"
#include "Communication.h"
#include "WebServer.h"
#include <ESP8266WebServer.h>

extern bool raceActive;

#define NUM_LEDS 82
#define DATA_PIN D0
#define LED_TYPE WS2812B
#define COLOR_ORDER GRB
CRGB leds[NUM_LEDS];

// Global Variables
bool initialDelayStarted = false; // Declare the variable outside of any function
bool raceActive = false;
bool raceStarted = false;
bool button1Pressed = false; // Declare a flag to track button 1 presses

unsigned long raceStartTime = 0;
const int remoteButtonPin1 = D7; // Button 1 pin
const int remoteButtonPin2 = D8; // Button 2 pin
unsigned long buttonPressTime1 = 0;
unsigned long buttonPressTime2 = 0;
int previousButtonState1 = LOW;
int previousButtonState2 = LOW;

// Additional Global Variables for Race Timing
unsigned long greenLightActivationTime = 0;
unsigned long dogFinishTimes[10];
bool dogFaults[10];
int dogsRan = 0;

// Function Prototypes
void startRace();
void handleRemoteButtons();
void resetRace();
unsigned long getLastDogTime();
unsigned long getTotalTime();
int getNumberOfDogsRan();
unsigned long getDogTime(int dogIndex);
bool getDogFault(int dogIndex);
bool isRaceComplete();

void setup() {
  Serial.begin(74880);
  pinMode(remoteButtonPin1, INPUT);
  pinMode(remoteButtonPin2, INPUT);

  // FastLED setup
  FastLED.addLeds<LED_TYPE, DATA_PIN, COLOR_ORDER>(leds, NUM_LEDS);
  FastLED.setBrightness(100); // Adjust brightness as needed
  leds[17] = CRGB::Green;
  FastLED.show();

  setupTiming();
  // setupCommunication(); // Uncomment when Communication is implemented
  setupWiFi(); // Initialize WiFi as an Access Point
  setupWebServer(); // Initialize the web server
  Serial.println("Setup complete. System ready.");
}

void loop() {
  handleRemoteButtons();
  handleLights(leds);
  handleTiming();
  loopWebServer(); // Handle web server requests

  if (!raceActive && button1Pressed) {
    startRace(); // Call startRace only when button 1 is pressed
    button1Pressed = false; // Reset the flag after starting the race
  }
}

void handleRemoteButtons() {
    int buttonState1 = digitalRead(remoteButtonPin1);
    int buttonState2 = digitalRead(remoteButtonPin2);
    unsigned long currentMillis = millis();

    // Debounce logic for button 1
    if (buttonState1 == HIGH && previousButtonState1 == LOW) {
        if (currentMillis - buttonPressTime1 > 1000) { // Debounce delay
            buttonPressTime1 = currentMillis;
            Serial.println("Button 1 Pressed!");

            // Actions for button 1
            if (raceStarted) {
                // End the race if it's already started
                endRace(); // Add a function to end the race
                Serial.println("Race ended!"); // Add this line for debugging
            } else if (!raceActive) {
                // Start the race in normal mode if it's not already active
                button1Pressed = true;
                Serial.println("Race started!"); // Add this line for debugging
            }
        }
    }

    // Debounce logic for button 2
    if (buttonState2 == HIGH && previousButtonState2 == LOW) {
        if (currentMillis - buttonPressTime2 > 1000) { // Debounce delay
            buttonPressTime2 = currentMillis;
            Serial.println("Button 2 Pressed!");

            // Actions for button 2
            resetRace();
            indicateReady(leds); // Change the tree to "ready" mode
            Serial.println("Race reset.");
        }
    }

    previousButtonState1 = buttonState1;
    previousButtonState2 = buttonState2;
}


void endRace() {
    // Add your logic to end the race and calculate times here
    // For example:
    raceActive = false; // Set the raceActive flag to false
    unsigned long raceEndTime = millis();
    unsigned long raceDuration = raceEndTime - raceStartTime;
    Serial.print("Race ended. Duration: ");
    Serial.print(raceDuration);
    Serial.println(" ms");
    
    // Calculate and display individual dog times and faults if needed
    for (int i = 0; i < dogsRan; i++) {
        unsigned long dogTime = dogFinishTimes[i] - greenLightActivationTime;
        bool dogFault = dogFaults[i];
        Serial.print("Dog ");
        Serial.print(i + 1);
        Serial.print(" Time: ");
        Serial.print(dogTime);
        if (dogFault) {
            Serial.println(" (Fault)");
        } else {
            Serial.println();
        }
    }
}



void resetRace() {
  raceActive = false; // Set the raceActive flag to false
  raceStartTime = 0; // Reset the race start time
  greenLightActivationTime = 0; // Reset the green light activation time
  memset(dogFinishTimes, 0, sizeof(dogFinishTimes)); // Reset the dog finish times array
  memset(dogFaults, 0, sizeof(dogFaults)); // Reset the dog faults array
  dogsRan = 0; // Reset the number of dogs that have ran
  indicateReady(leds); // Function to set the light tree to a ready state
}


unsigned long getLastDogTime() {
  if (dogsRan > 0) {
    return dogFinishTimes[dogsRan - 1];
  }
  return 0; // Return 0 if no dogs have finished
}

unsigned long getTotalTime() {
  return (dogsRan > 0) ? dogFinishTimes[dogsRan - 1] - greenLightActivationTime : 0;
}

int getNumberOfDogsRan() {
  return dogsRan;
}

unsigned long getDogTime(int dogIndex) {
  if (dogIndex >= 0 && dogIndex < dogsRan) {
    return dogFinishTimes[dogIndex] - greenLightActivationTime;
  }
  return 0;
}

bool getDogFault(int dogIndex) {
  if (dogIndex >= 0 && dogIndex < dogsRan) {
    return dogFaults[dogIndex];
  }
  return false;
}

bool isRaceComplete() {
  return raceActive == false;
}

void startRace() {
    if (!raceActive) {
        raceActive = true;
        raceStartTime = millis();
        activateGreenLight();
        leds[0] = CRGB::Green; // Turn on the green light
        FastLED.show();
        lightSequenceStartMillis = millis(); // Initialize the start time for the sequence
        lightSequenceStage = BLUE; // Initialize the light sequence stage

        // Trigger the timer in the web UI by sending a WebSocket message
        String timerStartMessage = "startTimer";
        server.send(200, "text/plain", timerStartMessage);

        Serial.println("Race started and lights activated.");
    }

    unsigned long currentMillis = millis();

    if (millis() - lightSequenceStartMillis >= 2000 && !initialDelayStarted) {
        // After 2 seconds, the initial delay is complete, and we proceed with the sequence
        initialDelayStarted = true;
    }

    if (initialDelayStarted) {
        startLightSequence(leds);
    }
}

void activateGreenLight() {
  greenLightActivationTime = millis();
  // Additional code to physically activate the green light
}
