# Toothpaste dispenser

PlatformIO firmware for the Adafruit Feather ESP32-S3 Reverse TFT, external
320 x 240 Waveshare LCD, and A4988 stepper driver. Firmware version: **FW13**.

## Controls

- **Black (A1):** next menu, cycling Level -> Dosage -> Home -> Travel -> Debug -> Level.
- **Green (A2):** increase dosage, start homing, or confirm a new tube.
- **Blue (A0):** decrease dosage, stop homing, or select/cancel a new tube.

Press and release; holding a button does not repeat its action.
The bottom row always places **Blue on the left, Black in the middle, and Green
on the right**, with each button's current action below its name. A border
indicates a pressed button; Debug also shows pressed/released text there.

| Screen | Blue | Green | Display |
| --- | --- | --- | --- |
| Level | Stop while moving | No action | Large estimated percentage, toothpaste tube graphic and dose. |
| Dosage | Decrease by 5 steps | Increase by 5 steps | Large dose value; 5-1000 steps, default 5. |
| Home | New tube when at the top; stop during homing | Home upward; confirm a new tube | Only the currently available actions. |
| Travel | Start the selected move; stop while moving | Select UP or DOWN while idle | Full travel to the selected limit switch. Black stops a move started here before leaving. |
| Debug | Shows button state | Shows button state | Buttons, switches, sensor, dose, pending steps, position, usage, travel, speeds, direction and save status. |

Automatic sensor triggering is enabled only on Level after homing. The sensor
must stay **continuously blocked for two seconds** to give one dose. Any clear
reading restarts that timer, so brief detections cannot add up to a trigger.
After a dose, clear the sensor for at least 300 ms before the next insertion;
holding a brush in place never repeats. Objects detected during homing, a dose, or another
menu are not queued; remove and reinsert the object to trigger again. An active
dose, including its return to the top, finishes when changing menus, and dosage
edits affect the next dose. Blue stops motion on Level or Travel; if stopped
during a return, home again before dispensing.
Older saved doses are rounded to the nearest multiple of 5 within 5-1000 on
startup, preserving the recorded usage and calibration.

## Squeeze and return

The tube starts squeezing at about **70% remaining on the original display**.
That is 30% of the 2,718-step travel: **815 steps below home**, rounded. The
first sensor-triggered dose travels to 815 plus the selected dose. Each later
dose goes the selected number of steps beyond the deepest position already
reached, then **returns all the way to the top switch (A3)**.

For example, a new tube with a 5-step dose targets 820, 825, then 830 steps below
home, returning to A3 between each insertion. The whole downward move uses one
continuous ramp from 25 to 100 steps/s, including the added dosage. There is no
speed change or ramp restart at the previous squeeze point. Homing and manual
travel use the same ramp. The display shows dispensing and return stages. The sensor stays
disabled throughout the cycle and cannot repeat while an object remains present.

Startup still only homes; confirming a new tube does not automatically squeeze
it. The next sensor insertion starts the first dose. Existing saved usage is
preserved, so a partially used tube continues from its deepest recorded position.
The percentage starts at **100% at first contact (815 steps)** and reaches 0%
at 2,718 steps. Returning to the top does not increase the displayed amount.

Automatic downward targets are capped at **2,718 steps**; the final dose may be
shorter than selected. Bottom-switch contact stops downward pulses immediately;
stable contact ends the squeeze and begins the return, even if reached early.
Reaching either the calibrated endpoint or the bottom switch marks the tube empty.
The return still completes, but further doses require a confirmed new tube.
An automatic return has a pulse budget of its starting depth plus 100 steps and
the homing timeout. Direction, switch-release or timeout faults stop the motor
and require explicit homing; faults never trigger an automatic return.

## Homing and refilling

Power-up homes to the top switch (A3). Confirmed motor direction: HIGH for up,
LOW for down. The bottom switch (A4) immediately stops downward motion. Homing
has time and pulse limits, and checks that upward travel releases A4 if starting
at the bottom. Faults stay stopped until reset or a deliberate Home-menu retry.

On Home, **Green** starts homing and **Blue** stops it. A Home command cancels an
active dose before reversing. After replacing a tube, home first, then press
**Blue** for New tube and **Green** to confirm (or Blue to cancel).

## Full travel

On **Travel**, Green selects **UP** or **DOWN**, then Blue starts the move.
UP runs to the top switch (A3); DOWN runs to the bottom switch (A4). Blue stops
the move, and Black stops a move started on Travel before changing menus.
The direction cannot change during a manual move. Manual full travel has no
automatic return or repeat cycle. Startup homing still runs normally.

Downward travel requires a known home position. If homing was stopped or a
motion fault occurred, first select UP and home successfully. Downward travel
uses the homing speed ramp, stops pulses on bottom contact, and checks the
debounced switch before declaring arrival. It also has a five-minute time cap,
a pulse budget of the expected remaining travel plus 100 steps, and checks
that downward motion releases the top switch. Faults require another homing
operation; there is no automatic retry.

Manual downward travel counts toward toothpaste usage and can squeeze the tube.
It is available even when the usage estimate says empty, for deliberate mechanism
positioning. Reaching the bottom marks the estimate empty. Moving back up does
not refill the estimate; confirm a new tube only after replacing it.

## Remaining toothpaste

Full travel is the user's measured **2,718 steps**. This value replaces older
saved/learned calibration without erasing the selected dose or recorded usage.
Bottom-switch contact does not change the calibration.

The first 815 steps are excluded from the percentage. It stays at 100% through
that approach, then counts down over the remaining **1,903 usable steps** to the
bottom. Percentages round to the nearest whole number, so a small first dose
may still show 100%. Previously saved depths keep their meaning and are displayed
on the new scale without resetting tube progress.

The percentage estimates remaining toothpaste from commanded motor travel;
it does not measure mass or volume. The tube graphic empties from its crimped
top toward its cap, using the same percentage (yellow at 20% or below).
Technical travel details appear only in
Debug. Homing alone does not reset usage, and retracing travel does not count
twice. At the bottom, dispensing stays disabled until a new tube is confirmed.

Dose and usage are saved while idle. A sudden power loss during a dose or before
its save can lose the latest usage update. Stalls, changes to microstepping or
mechanics, and tube geometry affect the estimate. Startup homing re-establishes
position; a new-tube confirmation resets usage.

## Wiring

- A0: Blue; A1: Black; A2: Green. Buttons connect to GND when pressed.
- A3: top limit; A4: bottom limit. Active LOW with pull-ups.
- A5: Pololu #5550 OUT; sensor VIN at 3.3 V and common GND.
- A4988 STEP: GPIO 5; DIR: GPIO 6. Existing enable and microstepping wiring.
- External LCD: MOSI 35, SCK 36, CS 10, DC 11, RST 12.

The sensor remains a nominal 5 cm digital presence detector; its current mode
does not provide a 1.5 cm threshold.

## Build and checks

Build with PlatformIO's Build command, then upload. Building does not upload.

The compile-time scenarios in test/test_model/test_model.cpp check menus,
dosage bounds, progressively deeper doses after returning home, restored progress,
final-dose clipping, full-travel limits and fault stops, the rescaled percentage,
refill/rehoming accounting, the two-second sensor hold, noise resets, rearming,
timer rollover and stored-data validation. Run from the
project folder:

~~~powershell
& "$env:USERPROFILE\.platformio\packages\toolchain-xtensa-esp-elf\bin\xtensa-esp32s3-elf-g++.exe" -std=c++17 -Wall -Wextra -Werror -fsyntax-only -Iinclude test/test_model/test_model.cpp
~~~

An exit code of zero means all compile-time scenarios passed. Physical switch,
motion and display checks require uploading to the dispenser.
