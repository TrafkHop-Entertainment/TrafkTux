y# Controller / TrafkPad

- CONTROLLER / TrafkPad (basics done: gamepads, Wiimote + Nunchuk + IR pointer, Settings → Controller). Still open:
  1. **Relative mouse for the Wiimote pointer** – built (absolute → relative → joystick, cycled by button combo 1 + 2, no auto-detection), still needs a hardware test in Minecraft / Moorhuhn.
  2. **uDraw tablet (Wii)** – plugs into the Wiimote extension port, not supported by hid-wiimote (hid-udraw only covers the PS3/Xbox USB version). Would need the raw HID reports (hidraw) and the extension protocol. Needs data first (`lsusb` for the USB version / hidraw dump for the Wii one).
  3. **Mapping editor** – built (one button per input, key popup, per-device layers, combos, layouts, input blocked while the tab is open); needs hardware testing. The default keybinds are to be gone through once more.
  4. **Scrolling and window resizing** – solved via the mapping editor (scroll on any button, scroll-only stick); still open: window swap / snap layers.
     Minecraft: scrolling misbehaves, cause unconfirmed – needs `/tmp/TrafkPad.log` with `debug = true` while it happens.
  5. **SDDM login with a controller** (not built; only the autologin toggle exists) + on-screen keyboard.
  6. Wiimote: "Wii Motion Plus Required" joke, scrolling, remote-wide options (rumble feedback).
     Also open: the Wiimote sometimes freezes when connecting, and Dolphin lags.
  7. Launcher: scroll pages with the mouse wheel (see Launcher list above).
  8. **Gyro aiming** – Joy-Con IMU built (aim button, hold/always, auto-calibration, `jc_gyro_speed`), needs more hardware tuning: the pointer sometimes lags, rolling the Joy-Con sideways moves the pointer a little, and aiming while pointing upwards (not at the screen) feels wrong. Two roll-filter attempts (roll lock / roll axis learning) were tried and thrown away because they made normal aiming worse – a new approach must leave normal aiming exactly as it is (check with `Record gyro data (60 s)` in Settings → Joy-Con). Wiimote Motion Plus gyro: still open.
  9. **Switch Joy-Con** (Switch 1) – built (Dual/Single, gyro pointer, controller mode, layout `joycon`), still needs hardware testing (Bluetooth reconnects, lag). The logs show connect/disconnect cycles and the watchdog log message "TrafkPad laeuft bereits" (harmless extra starts, cause unconfirmed).
  10. **Controller mode** (gamepad emulation) – built: Wiimote (+ Nunchuk) and Switch Joy-Cons (Dual and Single) appear as a standard virtual gamepad; the State tab has the mode Controller / Keyboard / Off (also via the mode combo). Still needs hardware testing in games.
  11. Wiimote rotation at exactly ±90° on first sight is ambiguous (could use the accelerometer).




# MEINE NOTIZEN DAZU:
1. Junge L1 = RMB und die andere taste wird da hald getauscht
2. single joy con hat sowas von arsch mappings... wo sind die maustasten???????? WO ist esc??? warum hat das screenshot taste???? enter esc start lmb rmb und sonst noch nützliches ABER DOCH NICHT DIE SCREENSHOT TASTE
3. Ne gyro laggt so und funktioniert hald gar nicht bei einem joy con. bei beiden gehts ja noch, aber es lagt, es kommt nicht hinterhet und und und......
4. Gyro controls sollten NICHT switch 1 joy con only sein..... eigentlich auch offensichtlich

## Switch 2 joy cons:
Willkommen in fish, der freundlichen interaktiven Shell
Type help for instructions on how to use fish

hopx  :  cd Downloads/

hopx  /Downloads:  git clone https://github.com/jacc/joy2con.git
                    cd joy2con/packaging/arch
                    makepkg -si
Klone nach 'joy2con'...
remote: Enumerating objects: 70, done.
remote: Counting objects: 100% (70/70), done.
remote: Compressing objects: 100% (60/60), done.
remote: Total 70 (delta 10), reused 66 (delta 6), pack-reused 0 (from 0)
Empfange Objekte: 100% (70/70), 870.83 KiB | 1020.00 KiB/s, fertig.
Löse Unterschiede auf: 100% (10/10), fertig.
==> Erstelle Paket: joy2con 0.1.0b1-1 (So 06 Dez 2026 21:42:55 CET)
==> Prüfe Laufzeit-Abhängigkeiten...
==> Installiere fehlende Abhängigkeiten...
[sudo] Passwort für hopx: 
Abhängigkeiten werden aufgelöst …
Nach in Konflikt stehenden Paketen wird gesucht …

Pakete (7) cython-3.3.2-1  python-dbus-fast-5.2.0-1  python-service-identity-26.1.0-1  shiboken6-6.12.1-1  pyside6-6.12.1-1  python-bleak-3.1.0-1  python-pycryptodome-4.7.0-1

Gesamtgröße des Downloads:             15,55 MiB
Gesamtgröße der installierten Pakete:  84,95 MiB

:: Installation fortsetzen? [J/n] j
:: Pakete werden empfangen …
 python-bleak-3.1.0-1-any                                                                     343,6 KiB   256 KiB/s 00:01 [#########################################################################] 100%
 python-dbus-fast-5.2.0-1-x86_64                                                              755,8 KiB   410 KiB/s 00:02 [#########################################################################] 100%
 python-pycryptodome-4.7.0-1-x86_64                                                          1001,3 KiB   393 KiB/s 00:03 [#########################################################################] 100%
 python-service-identity-26.1.0-1-any                                                          23,0 KiB  61,7 KiB/s 00:00 [#########################################################################] 100%
 shiboken6-6.12.1-1-x86_64                                                                    308,3 KiB   277 KiB/s 00:01 [#########################################################################] 100%
 cython-3.3.2-1-x86_64                                                                          3,9 MiB   921 KiB/s 00:04 [#########################################################################] 100%
 pyside6-6.12.1-1-x86_64                                                                        9,2 MiB  1355 KiB/s 00:07 [#########################################################################] 100%
 Gesamt (7/7)                                                                                  15,5 MiB  2,19 MiB/s 00:07 [#########################################################################] 100%
(7/7) Schlüssel im Schlüsselbund werden geprüft                                                                           [#########################################################################] 100%
(7/7) Paket-Integrität wird überprüft                                                                                     [#########################################################################] 100%
(7/7) Paket-Dateien werden geladen                                                                                        [#########################################################################] 100%
(7/7) Auf Dateikonflikte wird geprüft                                                                                     [#########################################################################] 100%
(7/7) Verfügbarer Festplattenspeicher wird ermittelt                                                                      [#########################################################################] 100%
:: Paketänderungen werden verarbeitet …
(1/7) Installiert wird cython                                                                                             [#########################################################################] 100%
(2/7) Installiert wird python-dbus-fast                                                                                   [#########################################################################] 100%
(3/7) Installiert wird python-service-identity                                                                            [#########################################################################] 100%
Optionale Abhängigkeiten für python-service-identity
    python-idna: for Internationalized Domain Names support [Installiert]
(4/7) Installiert wird python-bleak                                                                                       [#########################################################################] 100%
(5/7) Installiert wird python-pycryptodome                                                                                [#########################################################################] 100%
(6/7) Installiert wird shiboken6                                                                                          [#########################################################################] 100%
(7/7) Installiert wird pyside6                                                                                            [#########################################################################] 100%
Optionale Abhängigkeiten für pyside6
    qt6-3d: Qt3D bindings
    qt6-canvaspainter: QtCanvasPainter bindings
    qt6-charts: QtCharts bindings
    qt6-connectivity: QtBluetooth and QtNfc bindings
    qt6-datavis3d: QtDataVisualization bindings
    qt6-graphs: QtGraphs bindings
    qt6-httpserver: QtHttpServer bindings
    qt6-location: QtLocation bindings
    qt6-multimedia: QtMultimedia bindings [Installiert]
    qt6-networkauth: QtNetworkAuth bindings [Installiert]
    qt6-positioning: QtPositioning bindings [Installiert]
    qt6-quick3d: QtQuick3D bindings
    qt6-remoteobjects: QtRemoteObjects bindings
    qt6-scxml: QtScxml bindings
    qt6-sensors: QtSensors bindings
    qt6-serialbus: QtSerialBus bindings
    qt6-serialport: QtSerialPort bindings
    qt6-speech: QtTextToSpeech bindings [Installiert]
    qt6-svg: QtSvg bindings [Installiert]
    qt6-tools: QtHelp, QtUiTools bindings [Installiert]
    qt6-webchannel: QtWebChannel bindings [Installiert]
    qt6-webengine: QtWebEngine bindings [Installiert]
    qt6-websockets: QtWebSockets bindings
    qt6-webview: QtWebView bindings
:: Post-transaction-Hooks werden gestartet …
(1/1) Arming ConditionNeedsUpdate...
==> Prüfe Buildtime-Abhängigkeiten...
==> Empfange Quellen...
  -> Klone das joy2con git Repo...
Klone in Bare-Repository '/home/hopx/Downloads/joy2con/packaging/arch/joy2con' ...
remote: Enumerating objects: 70, done.
remote: Counting objects: 100% (70/70), done.
remote: Compressing objects: 100% (60/60), done.
remote: Total 70 (delta 10), reused 66 (delta 6), pack-reused 0 (from 0)
Empfange Objekte: 100% (70/70), 870.83 KiB | 1.71 MiB/s, fertig.
Löse Unterschiede auf: 100% (10/10), fertig.
==> Überprüfe source Dateien mit sha256sums...
    joy2con ... Übersprungen
==> Entpacke Quellen...
  -> Erstelle Arbeitskopie des joy2con git Repos...
Klone nach 'joy2con'...
Fertig.
Zu neuem Branch 'makepkg' gewechselt
==> Beginne build()...
* Getting build dependencies for wheel...
running egg_info
creating joy2con.egg-info
writing joy2con.egg-info/PKG-INFO
writing dependency_links to joy2con.egg-info/dependency_links.txt
writing entry points to joy2con.egg-info/entry_points.txt
writing requirements to joy2con.egg-info/requires.txt
writing top-level names to joy2con.egg-info/top_level.txt
writing manifest file 'joy2con.egg-info/SOURCES.txt'
reading manifest file 'joy2con.egg-info/SOURCES.txt'
adding license file 'LICENSE'
writing manifest file 'joy2con.egg-info/SOURCES.txt'
* Building wheel...
running bdist_wheel
running build
running build_py
creating build/lib/joy2con
copying joy2con/__main__.py -> build/lib/joy2con
copying joy2con/app.py -> build/lib/joy2con
copying joy2con/art.py -> build/lib/joy2con
copying joy2con/att.py -> build/lib/joy2con
copying joy2con/daemon.py -> build/lib/joy2con
copying joy2con/ns2.py -> build/lib/joy2con
copying joy2con/switch1.py -> build/lib/joy2con
copying joy2con/uhid.py -> build/lib/joy2con
running egg_info
writing joy2con.egg-info/PKG-INFO
writing dependency_links to joy2con.egg-info/dependency_links.txt
writing entry points to joy2con.egg-info/entry_points.txt
writing requirements to joy2con.egg-info/requires.txt
writing top-level names to joy2con.egg-info/top_level.txt
reading manifest file 'joy2con.egg-info/SOURCES.txt'
adding license file 'LICENSE'
writing manifest file 'joy2con.egg-info/SOURCES.txt'
creating build/lib/joy2con/data
copying joy2con/data/joy2con.svg -> build/lib/joy2con/data
copying joy2con/data/setup-bluetooth.sh -> build/lib/joy2con/data
creating build/lib/joy2con/qml
copying joy2con/qml/DiagnosticsPage.qml -> build/lib/joy2con/qml
copying joy2con/qml/GyroGraph.qml -> build/lib/joy2con/qml
copying joy2con/qml/JoyConArt.qml -> build/lib/joy2con/qml
copying joy2con/qml/JoyConPage.qml -> build/lib/joy2con/qml
copying joy2con/qml/Main.qml -> build/lib/joy2con/qml
copying joy2con/qml/PairView.qml -> build/lib/joy2con/qml
installing to build/bdist.linux-x86_64/wheel
running install
running install_lib
creating build/bdist.linux-x86_64/wheel
creating build/bdist.linux-x86_64/wheel/joy2con
copying build/lib/joy2con/__main__.py -> build/bdist.linux-x86_64/wheel/./joy2con
copying build/lib/joy2con/app.py -> build/bdist.linux-x86_64/wheel/./joy2con
copying build/lib/joy2con/art.py -> build/bdist.linux-x86_64/wheel/./joy2con
copying build/lib/joy2con/att.py -> build/bdist.linux-x86_64/wheel/./joy2con
copying build/lib/joy2con/daemon.py -> build/bdist.linux-x86_64/wheel/./joy2con
copying build/lib/joy2con/ns2.py -> build/bdist.linux-x86_64/wheel/./joy2con
copying build/lib/joy2con/switch1.py -> build/bdist.linux-x86_64/wheel/./joy2con
copying build/lib/joy2con/uhid.py -> build/bdist.linux-x86_64/wheel/./joy2con
creating build/bdist.linux-x86_64/wheel/joy2con/data
copying build/lib/joy2con/data/joy2con.svg -> build/bdist.linux-x86_64/wheel/./joy2con/data
copying build/lib/joy2con/data/setup-bluetooth.sh -> build/bdist.linux-x86_64/wheel/./joy2con/data
creating build/bdist.linux-x86_64/wheel/joy2con/qml
copying build/lib/joy2con/qml/DiagnosticsPage.qml -> build/bdist.linux-x86_64/wheel/./joy2con/qml
copying build/lib/joy2con/qml/GyroGraph.qml -> build/bdist.linux-x86_64/wheel/./joy2con/qml
copying build/lib/joy2con/qml/JoyConArt.qml -> build/bdist.linux-x86_64/wheel/./joy2con/qml
copying build/lib/joy2con/qml/JoyConPage.qml -> build/bdist.linux-x86_64/wheel/./joy2con/qml
copying build/lib/joy2con/qml/Main.qml -> build/bdist.linux-x86_64/wheel/./joy2con/qml
copying build/lib/joy2con/qml/PairView.qml -> build/bdist.linux-x86_64/wheel/./joy2con/qml
running install_egg_info
Copying joy2con.egg-info to build/bdist.linux-x86_64/wheel/./joy2con-0.1.0b1-py3.14.egg-info
running install_scripts
creating build/bdist.linux-x86_64/wheel/joy2con-0.1.0b1.dist-info/WHEEL
creating '/home/hopx/Downloads/joy2con/packaging/arch/src/joy2con/dist/.tmp-w9szo07f/joy2con-0.1.0b1-py3-none-any.whl' and adding 'build/bdist.linux-x86_64/wheel' to it
adding 'joy2con/__main__.py'
adding 'joy2con/app.py'
adding 'joy2con/art.py'
adding 'joy2con/att.py'
adding 'joy2con/daemon.py'
adding 'joy2con/ns2.py'
adding 'joy2con/switch1.py'
adding 'joy2con/uhid.py'
adding 'joy2con/data/joy2con.svg'
adding 'joy2con/data/setup-bluetooth.sh'
adding 'joy2con/qml/DiagnosticsPage.qml'
adding 'joy2con/qml/GyroGraph.qml'
adding 'joy2con/qml/JoyConArt.qml'
adding 'joy2con/qml/JoyConPage.qml'
adding 'joy2con/qml/Main.qml'
adding 'joy2con/qml/PairView.qml'
adding 'joy2con-0.1.0b1.dist-info/licenses/LICENSE'
adding 'joy2con-0.1.0b1.dist-info/METADATA'
adding 'joy2con-0.1.0b1.dist-info/WHEEL'
adding 'joy2con-0.1.0b1.dist-info/entry_points.txt'
adding 'joy2con-0.1.0b1.dist-info/top_level.txt'
adding 'joy2con-0.1.0b1.dist-info/RECORD'
removing build/bdist.linux-x86_64/wheel
WARNING Package 'joy2con.data' is absent from the `packages` configuration.
!!

        ********************************************************************************
        ############################
        # Package would be ignored #
        ############################
        Python recognizes 'joy2con.data' as an importable package[^1],
        but it is absent from setuptools' `packages` configuration.

        This leads to an ambiguous overall configuration. If you want to distribute this
        package, please make sure that 'joy2con.data' is explicitly added
        to the `packages` configuration field.

        Alternatively, you can also rely on setuptools' discovery methods
        (for example by using `find_namespace_packages(...)`/`find_namespace:`
        instead of `find_packages(...)`/`find:`).

        You can read more about "package discovery" on setuptools documentation page:

        - https://setuptools.pypa.io/en/latest/userguide/package_discovery.html

        If you don't want 'joy2con.data' to be distributed and are
        already explicitly excluding 'joy2con.data' via
        `find_namespace_packages(...)/find_namespace` or `find_packages(...)/find`,
        you can try to use `exclude_package_data`, or `include-package-data=False` in
        combination with a more fine grained `package-data` configuration.

        You can read more about "package data files" on setuptools documentation page:

        - https://setuptools.pypa.io/en/latest/userguide/datafiles.html


        [^1]: For Python, any directory (with suitable naming) can be imported,
              even if it does not contain any `.py` files.
              On the other hand, currently there is no concept of package data
              directory, all directories are treated like packages.
        ********************************************************************************

!!
WARNING Package 'joy2con.qml' is absent from the `packages` configuration.
!!

        ********************************************************************************
        ############################
        # Package would be ignored #
        ############################
        Python recognizes 'joy2con.qml' as an importable package[^1],
        but it is absent from setuptools' `packages` configuration.

        This leads to an ambiguous overall configuration. If you want to distribute this
        package, please make sure that 'joy2con.qml' is explicitly added
        to the `packages` configuration field.

        Alternatively, you can also rely on setuptools' discovery methods
        (for example by using `find_namespace_packages(...)`/`find_namespace:`
        instead of `find_packages(...)`/`find:`).

        You can read more about "package discovery" on setuptools documentation page:

        - https://setuptools.pypa.io/en/latest/userguide/package_discovery.html

        If you don't want 'joy2con.qml' to be distributed and are
        already explicitly excluding 'joy2con.qml' via
        `find_namespace_packages(...)/find_namespace` or `find_packages(...)/find`,
        you can try to use `exclude_package_data`, or `include-package-data=False` in
        combination with a more fine grained `package-data` configuration.

        You can read more about "package data files" on setuptools documentation page:

        - https://setuptools.pypa.io/en/latest/userguide/datafiles.html


        [^1]: For Python, any directory (with suitable naming) can be imported,
              even if it does not contain any `.py` files.
              On the other hand, currently there is no concept of package data
              directory, all directories are treated like packages.
        ********************************************************************************

!!
Successfully built joy2con-0.1.0b1-py3-none-any.whl
==> Betrete fakeroot Umgebung...
==> Beginne package()...
==> Säubere Installation...
  -> Entferne libtool Dateien...
  -> Purging unreproducible ruby files...
  -> Entferne statische Bibliotheken...
  -> Bereinige ungewollte Dateien...
  -> Entferne unnötige Symbole aus Binär-Dateien und Bibliotheken...
  -> Komprimiere Man-Pages und Info-Seiten...
==> Prüfe auf Paketierungsprobleme...
==> Erstelle Paket "joy2con"...
  -> Erstelle .PKGINFO Datei...
  -> Erstelle .BUILDINFO Datei...
  -> Füge install Datei hinzu...
  -> Erstelle .MTREE-Datei...
  -> Komprimiere Paket... 
==> Verlasse fakeroot Umgebung.
==> Beendete Erstellung: joy2con 0.1.0b1-1 (So 06 Dez 2026 21:43:32 CET)
==> Installiere Paket joy2con mit pacman -U...
[sudo] Passwort für hopx: 
Pakete werden geladen …
Abhängigkeiten werden aufgelöst …
Nach in Konflikt stehenden Paketen wird gesucht …

Pakete (1) joy2con-0.1.0b1-1

Gesamtgröße der installierten Pakete:  0,59 MiB

:: Installation fortsetzen? [J/n] j
(1/1) Schlüssel im Schlüsselbund werden geprüft                                                                           [#########################################################################] 100%
(1/1) Paket-Integrität wird überprüft                                                                                     [#########################################################################] 100%
(1/1) Paket-Dateien werden geladen                                                                                        [#########################################################################] 100%
(1/1) Auf Dateikonflikte wird geprüft                                                                                     [#########################################################################] 100%
(1/1) Verfügbarer Festplattenspeicher wird ermittelt                                                                      [#########################################################################] 100%
:: Paketänderungen werden verarbeitet …
(1/1) Installiert wird joy2con                                                                                            [#########################################################################] 100%
>>> joy2con: finish setup as your normal user:
>>>   joy2con setup                         # one-time Bluetooth settings (asks for your password)
>>>   systemctl --user enable --now joy2con # start the driver now and at login
>>>   joy2con                               # open the app
:: Post-transaction-Hooks werden gestartet …
(1/5) Reloading user manager configuration...
(2/5) Reloading device manager configuration...
(3/5) Arming ConditionNeedsUpdate...
(4/5) Updating icon theme caches...
(5/5) Updating the desktop file MIME type cache...

hopx  joy2con/packaging/arch  main :  



Das wäre die Beste Option für jetzt.