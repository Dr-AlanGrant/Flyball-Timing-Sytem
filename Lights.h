#ifndef LIGHTS_H
#define LIGHTS_H

#include <FastLED.h>

// Define the pin number for the NeoPixel strip and the number of LEDs
const int NEOPIXEL_PIN = D0; // Replace D0 with the actual pin number used for your NeoPixel strip
const int NUM_LEDS = 82; //
enum LightSequenceStage { BLUE, FIRST_YELLOW, SECOND_YELLOW, GREEN, DONE };
LightSequenceStage lightSequenceStage = DONE;
unsigned long lightSequenceStartMillis = 0;

extern CRGB leds[]; // Reference to the LED array defined in your main file
extern bool raceActive; // Declare raceActive as an external variable
extern bool initialDelayStarted;
extern unsigned long raceStartTime;

// Function declarations
void setupLights(CRGB *leds);
void handleLights(CRGB *leds);
void startLightSequence(CRGB *leds);
void indicateFault(CRGB *leds, int lane);
void indicateReady(CRGB *leds);

// Function implementations
void setupLights(CRGB *leds) {
    FastLED.clear();
    FastLED.addLeds<NEOPIXEL, NEOPIXEL_PIN>(leds, 0, NUM_LEDS); // Use all LEDs for normal mode
    FastLED.show();
}

void handleLights(CRGB *leds) {
    if (raceActive) {
        startLightSequence(leds); // Add this line
    }
}

void startLightSequence(CRGB *leds) {
    if (!raceActive) return;  // Only proceed if the race is active

    unsigned long currentTime = millis();
    unsigned long timeElapsed = currentTime - raceStartTime; // Use raceStartTime for timing

    // Turn off all LEDs initially
    FastLED.clear();

    // Sequence logic
    if (timeElapsed < 2000) {
        // Keep the ready state (LEDs 17-22 green) for 2 seconds
        indicateReady(leds);
    } else if (timeElapsed >= 2000 && timeElapsed < 3000) {
        // No action, ready state turns off
    } else if (timeElapsed >= 3000 && timeElapsed < 4000) {
        fill_solid(leds + 64, 18, CRGB::Blue); // LEDs 64-81 blue
    } else if (timeElapsed >= 4000 && timeElapsed < 5000) {
        fill_solid(leds + 46, 18, CRGB(255, 165, 0)); // LEDs 46-63 yellow
    } else if (timeElapsed >= 5000 && timeElapsed < 6000) {
        fill_solid(leds + 28, 18, CRGB(255, 165, 0)); // LEDs 28-45 yellow
    } else if (timeElapsed >= 6000 && timeElapsed < 7000) {
        fill_solid(leds + 11, 19, CRGB::Green); // LEDs 11-29 green
    } else if (timeElapsed >= 7000) {
        // All lights off after sequence completes
        FastLED.clear();
        raceActive = false; // End the race
    }

    FastLED.show();
}

void indicateReady(CRGB *leds) {
  // Keep the green LEDs (leds 18-23) lit
  for (int i = 17; i <= 22; i++) {
    leds[i] = CRGB::Green;
  }
  FastLED.show();
}

#endif // LIGHTS_H
