# Controller / TrafkPad

- CONTROLLER / TrafkPad (basics done: gamepads, Wiimote + Nunchuk + IR pointer, Settings → Controller). Still open:
  1. **Relative mouse for the Wiimote pointer** – built (absolute → relative → joystick, cycled by button combo 1 + 2, no auto-detection), still needs a hardware test in Minecraft / Moorhuhn.
  2. **uDraw tablet (Wii)** – plugs into the Wiimote extension port, not supported by hid-wiimote (hid-udraw only covers the PS3/Xbox USB version). Would need the raw HID reports (hidraw) and the extension protocol. Needs data first (`lsusb` for the USB version / hidraw dump for the Wii one).
  3. **Mapping editor** – built (one button per input, key popup, per-device layers, combos, layouts, input blocked while the tab is open); needs hardware testing. The default keybinds are to be gone through once more.
  4. **Scrolling and window resizing** – solved via the mapping editor (scroll on any button, scroll-only stick); still open: window swap / snap layers.
  5. **SDDM login with a controller** (not built; only the autologin toggle exists) + on-screen keyboard.
  6. Wiimote: "Wii Motion Plus Required" joke, scrolling, remote-wide options (rumble feedback).
  7. Launcher: scroll pages with the mouse wheel (see Launcher list above).
  8. **Gyro aiming** (gyro mouse via Motion Plus / Joy-Con IMU).
  9. **Switch Joy-Con** support (later), **Switch 2 Joy-Con** with mouse mode.
  10. **Controller mode** (gamepad emulation): translate pads the OS does not accept as a gamepad (Wiimote ...) into a standard virtual gamepad, as a second mode next to keyboard & mouse (State tab has the button, disabled for now).
  11. Wiimote rotation at exactly ±90° on first sight is ambiguous (could use the accelerometer).
