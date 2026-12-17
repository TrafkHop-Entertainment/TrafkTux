# Wiimote in TrafkPad (v4)

Verbinden: 1+2 druecken (LEDs blinken), dann Settings -> Devices -> Wiimote -> Connect oder `~/.config/TrafkTuxPad/wiimote-connect.sh`. Nach jedem Login sucht `wiimote-autoconnect.sh` (aus Autostart.lua) 5 Minuten lang mit Notification; abschaltbar mit `wii_autoconnect = false` bzw. im Autostart-Widget.
Voraussetzung: `/etc/bluetooth/input.conf` mit `ClassicBondedOnly=false` (liegt im archiso, `airootfs/etc/bluetooth/input.conf`), danach `sudo systemctl restart bluetooth`.

Belegung (Basis / mit Home):
- A = Linksklick, B (Zielknopf) = Rechtsklick, 1 = Space, 2 = X, + = Enter, - = Esc, Steuerkreuz = Pfeile
- Home = Home-Ebene (wie am Pad)
- Nunchuk: Stick = WASD (bzw. Maus bei mouse_stick=left), Z = Q, C = E
- IR-Zeiger: absolute Maus aus der Sensorleiste (Mitte der zwei Punkte, geglaettet)
- Modus wechseln: + und - gleichzeitig 1 s halten (Standard, im Widget unter Combos aenderbar; Keys wii_toggle_combo, toggle_hold_ms). Jedes Halten schaltet weiter: Tastatur -> Controller -> Aus -> Tastatur
- Modus "Controller": die Wiimote erscheint als normales Xbox-Gamepad ("TrafkPad Virtual Gamepad"). Echte Gamepads gehen in diesem Modus direkt an die Spiele. Die Belegung haengt davon ab, ob ein Nunchuk steckt (Widget: Mapping -> Wii Gamepad; Layout-Schluessel `gside.base.X` / `gside.home.X` = seitlich, `gnun.base.X` / `gnun.home.X` = mit Nunchuk; Werte: a b x y lb rb lt rt back start guide l3 r3 up down left right ls_up.. rs_up.. none):
  - Seitlich ohne Nunchuk (nach links gedreht, 1/2 rechts): 1/2 = A/B, A-Knopf/B-Knopf = LB/RB, +/- = Start/Back, Kreuz gedreht (Wiimote hoch/runter/links/rechts = Pad links/rechts/runter/hoch; mit `gp_dpad_stick = true` stattdessen linker Stick), Home+1/2 = Y/X, Home+A/B = LT/RT, Home+Kreuz = rechter Stick
  - Mit Nunchuk: Stick = linker Stick, Kreuz = Kreuz (nicht gedreht), A = A, B-Knopf = RB, C = B, Z = LB, 1 = Y, 2 = X, +/- = Start/Back, Home+Z = LT, Home+B-Knopf = RT, Home+hoch/runter = L3/R3, IR-Zeiger (Abstand zur Bildschirmmitte) = rechter Stick
  - Home kurz getippt = Guide
- Zeigermodus wechseln: 1 und 2 gleichzeitig 0,6 s halten (Standard, Combos; Keys wii_mode_combo, wii_mode_hold_ms)
- Die Wiimote hat im Mapping-Editor eine eigene Belegung (Layout-Schluessel `wbase.` / `whome.`, interne Namen: A-Taste = L2, B = R2, 1 = A, 2 = B, + = START, - = SELECT, Z = L1, C = R1)

Zeiger kalibrieren: Settings -> Controller -> Wiimote -> Calibrate (oder `TrafkPad --ctl "wii-cal start"`), dann auf die obere linke Bildschirmecke zeigen + A, danach untere rechte Ecke + A. `wii-cal reset` = Standard.

Drehung: der Rollwinkel der Wiimote (Winkel zwischen den zwei IR-Punkten) wird abgezogen, damit Zeigen nach oben bei -90 Grad Drehung weiter nach oben geht (`wii_roll = true`). Bei genau +-90 Grad beim ersten Sichtkontakt ist die Richtung nicht eindeutig.

Rumble: Beim Moduswechsel vibriert die Wiimote kurz (Widget: Wiimote -> "Wiimote rumble", Key `wii_rumble`; braucht zusaetzlich "Rumble" im State-Tab). Es laeuft in einem eigenen kurzen Hilfsprozess und wird dort immer explizit gestoppt (Wiedergabe stoppen + Effekt loeschen), weil die Wiimote beim Rumble direkt im Daemon danach stumm blieb bzw. endlos vibrierte. Falls das wieder passiert: `wii_rumble = false` und das Log (`/tmp/TrafkPad.log`) schicken.

Config-Keys (TrafkPad.conf): gp_dpad_stick, wii_rumble, wii_roll, wii_autoconnect, wii_pointer, wii_flip_x, wii_flip_y (Standard false), wii_nunchuk_flip_y (true/false)

Zeigermodi (fuer Spiele mit Mausfang):
- abs = absoluter Zeiger (Desktop), rel = Delta wie eine Maus, joy = Abstand zur Bildschirmmitte = Geschwindigkeit
- Umschalten: Tastenkombi (Standard 1 + 2 halten), Widget (Switch mode now) oder `TrafkPad --ctl "wii-mode toggle"` (auch abs/rel/joy/auto). Jedes Umschalten geht weiter: absolut -> relativ -> Joystick -> absolut; jede Aenderung in den Einstellungen setzt auf `wii_mode` (Startmodus) zurueck.
- Keine automatische Erkennung mehr (`wii_apps` entfaellt).
- Keys: wii_mode (Startmodus abs|rel|joy), wii_rel_scale (`wii_alt_mode` wird nicht mehr gebraucht)

Mapping-Editor / Layouts: siehe README (Controller). Layout-Datei: `base.A = space`, `home.R1 = ctrl+shift+t`, `base.DU = scroll:up`, `stick.home = scroll`.

Mapping- oder Combos-Tab offen = alle Pad-/Wiimote-Eingaben gesperrt und nur angezeigt (Socket-Befehl `padmon`, der Editor meldet sich alle 90 ms, sonst gilt nach 0,8 s wieder alles normal). `TrafkPad --ctl version` zeigt den Protokollstand (muss 10 sein).
