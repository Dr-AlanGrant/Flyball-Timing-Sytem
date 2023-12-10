#ifndef TIMING_H
#define TIMING_H

// Define pins for the laser curtains
const int startCurtainLeft = D1; // Updated pin assignments
const int earlyPassCurtainLeft = D2;
const int startCurtainRight = D3;
const int earlyPassCurtainRight = D4;

// Assuming a maximum of 6 dogs per lane
const int maxDogs = 6;
unsigned long dogTimesLeft[maxDogs];
unsigned long dogTimesRight[maxDogs];
bool faultsLeft[maxDogs];
bool faultsRight[maxDogs];
int dogsRanLeft = 0;
int dogsRanRight = 0;
bool raceComplete = false;

unsigned long startTimeLeft, endTimeLeft, elapsedTimeLeft;
unsigned long startTimeRight, endTimeRight, elapsedTimeRight;
bool raceStartedLeft = false, raceStartedRight = false;
bool faultLeft = false, faultRight = false;

void setupTiming() {
  pinMode(startCurtainLeft, INPUT_PULLUP);
  pinMode(earlyPassCurtainLeft, INPUT_PULLUP);
  pinMode(startCurtainRight, INPUT_PULLUP);
  pinMode(earlyPassCurtainRight, INPUT_PULLUP);
}

void handleTiming() {
  int startLeft = digitalRead(startCurtainLeft);
  int earlyPassLeft = digitalRead(earlyPassCurtainLeft);
  int startRight = digitalRead(startCurtainRight);
  int earlyPassRight = digitalRead(earlyPassCurtainRight);

  // Timing logic for Left lane
  if (startLeft == LOW && !raceStartedLeft) {
    startTimeLeft = millis();
    raceStartedLeft = true;
    faultLeft = (earlyPassLeft == LOW);
  }
  if (earlyPassLeft == LOW && raceStartedLeft) {
    endTimeLeft = millis();
    elapsedTimeLeft = endTimeLeft - startTimeLeft;
    if (dogsRanLeft < maxDogs) {
      dogTimesLeft[dogsRanLeft] = elapsedTimeLeft;
      faultsLeft[dogsRanLeft] = faultLeft;
      dogsRanLeft++;
    }
    faultLeft = false; // Reset fault for next dog
    raceStartedLeft = false;
  }

  // Timing logic for Right lane
  if (startRight == LOW && !raceStartedRight) {
    startTimeRight = millis();
    raceStartedRight = true;
    faultRight = (earlyPassRight == LOW);
  }
  if (earlyPassRight == LOW && raceStartedRight) {
    endTimeRight = millis();
    elapsedTimeRight = endTimeRight - startTimeRight;
    if (dogsRanRight < maxDogs) {
      dogTimesRight[dogsRanRight] = elapsedTimeRight;
      faultsRight[dogsRanRight] = faultRight;
      dogsRanRight++;
    }
    faultRight = false; // Reset fault for next dog
    raceStartedRight = false;
  }
}

void completeRace() {
  raceComplete = true;
}

// Functions to be used by WebServer.h
unsigned long getStartTime() {
  return startTimeLeft; // Assuming the start time is the same for both lanes
}

unsigned long getDogTime(int dogIndex, bool isLeftLane) {
  return isLeftLane ? dogTimesLeft[dogIndex] : dogTimesRight[dogIndex];
}

bool getDogFault(int dogIndex, bool isLeftLane) {
  return isLeftLane ? faultsLeft[dogIndex] : faultsRight[dogIndex];
}

unsigned long calculateTotalTime(unsigned long dogTimes[], int dogsRan) {
    unsigned long totalTime = 0;
    for (int i = 0; i < dogsRan; i++) {
        totalTime += dogTimes[i];
    }
    return totalTime;
}

#endif // TIMING_H

