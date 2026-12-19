-- Autostart.lua
--
-- Alles, was beim Hyprland-Start (einmalig) ausgeführt wird, plus die
-- Compositor-Event-Hooks für Systemsounds (die feuern zwar laufend,
-- gehören inhaltlich aber zum selben "Hintergrunddienste"-Themenblock).

hl.on("hyprland.start", function()
    hl.exec_cmd("bash -c 'hyprctl setcursor TrafkTuxCursor 35' &")
    hl.exec_cmd("gsettings set org.gnome.desktop.interface cursor-theme 'TrafkTuxCursorLegacy'")
    hl.exec_cmd("gsettings set org.gnome.desktop.interface cursor-size 35")
    -- Plugins laden und die Config danach EINMAL neu einlesen (die Plugin-Optionen
    -- und hl.plugin.*-Funktionen existieren erst, wenn die Plugins geladen sind).
    --
    -- Vorher stand hier pro Plugin eine Zeile "plugin list | grep -q X || (hyprpm
    -- reload && hyprctl reload)". Fehlt X dauerhaft (z.B. weil HyprpmSync.sh es
    -- entfernt hat, weil es auf der Hyprland-Version nicht baut), ist die Bedingung
    -- NIE erfuellt: hyprctl reload feuert diesen Hook erneut, der Test schlaegt
    -- wieder fehl, und das Ganze lief in einer Endlosschleife (Reload ->
    -- Plugins weg -> Config ohne Plugin -> Meldung -> Reload ...). Das war die
    -- Benachrichtigungsflut beim Start.
    --
    -- Jetzt: eine Flag-Datei pro Hyprland-Sitzung (HYPRLAND_INSTANCE_SIGNATURE ist
    -- je Sitzung eindeutig). Egal wie oft der Hook feuert, es wird nur einmal
    -- geladen und neu eingelesen. Danach prueft HyprpmCheck.sh, ob alle in hyprpm
    -- AKTIVIERTEN Plugins wirklich laufen, und meldet sich hoechstens einmal.
    hl.exec_cmd(
        [=[bash -c 'f="${XDG_RUNTIME_DIR:-/tmp}/trafktux-hyprpm-load.${HYPRLAND_INSTANCE_SIGNATURE}"; [ -e "$f" ] && exit 0; : >"$f"; hyprpm reload -n && sleep 1 && hyprctl reload; bash /usr/local/lib/trafktux/HyprpmCheck.sh']=]
    )
    -- xfdesktop mit Watchdog (wie die anderen Daemons unten): startet nach einem
    -- Absturz bzw. nach "xfdesktop --quit" nach 1s neu. "pgrep ... ||" verhindert,
    -- dass eine zweite Loop (z.B. nach hyprctl reload, das diesen Hook erneut feuert)
    -- ins Leere startet. Bewusst KEIN pkill -f im selben Aufruf (siehe TrafkPad
    -- weiter unten: die Kommandozeile enthaelt den Loop-Namen selbst).
    --
    -- WICHTIG - Stapelreihenfolge: xfdesktops "desktop"-Layer und hyprpaper liegen
    -- beide auf Ebene 0 (background); der SPAETER erzeugte liegt oben. Entsteht
    -- xfdesktops Layer nach hyprpaper (z.B. nach einem xfdesktop-Neustart), deckt er
    -- das Wallpaper zu. Deshalb stoesst die Loop nach jedem xfdesktop-Start
    -- "Wallpapers.sh --restack" an: das prueft die Reihenfolge und startet hyprpaper
    -- (mit denselben Bildern) neu, falls es unten liegt - sonst passiert nichts.
    hl.exec_cmd(
        "setsid -f bash -c 'while true; do "
            .. "if ! pgrep -x xfdesktop >/dev/null; then "
            .. "\"$HOME/.config/hypr/Wallpapers.sh\" --restack >/dev/null 2>&1 & "
            .. "xfdesktop; fi; sleep 1; done' XfdesktopLoop "
            .. ">/dev/null 2>&1 &"
    )
    hl.exec_cmd("bash /usr/local/lib/trafktux/OptionalSync.sh --watch")
    -- LIVE-ONLY: legt auf dem Live-Medium einen Desktop-/Launcher-Eintrag
    -- "TrafkTux installieren" an (Icon + Exec=calamares). Das Skript
    -- selbst prueft intern (USER=liveuser + /run/archiso/bootmnt), dass es
    -- auf einem fertig installierten System ein No-Op ist - trotzdem
    -- bewusst klar benannt, damit hier niemand versehentlich denkt, das
    -- liefe auch auf dem Zielsystem. Aufraeumen nach erfolgreicher
    -- Installation siehe settings.conf (shellprocess@liveshortcutcleanup).
    hl.exec_cmd("bash /usr/local/lib/trafktux/LiveInstallerShortcut.sh")
    hl.exec_cmd("bash ~/.config/hypr/Wallpapers.sh")
    -- setsid -f, damit der Hotplug-Listener (socat-Pipe, läuft dauerhaft)
    -- nicht an der hl.exec_cmd-Aufrufsession hängt und vorzeitig stirbt -
    -- gleiches Muster/gleicher Grund wie bei FocusFixDaemon & Co. weiter
    -- unten. pkill -f davor, falls dieser Hook doch mal doppelt feuert
    -- (z.B. durch hyprctl reload), damit sich keine Listener ansammeln.
    hl.exec_cmd("pkill -f '[W]allpaperHotplug.sh'")
    hl.exec_cmd("setsid -f bash ~/.config/hypr/WallpaperHotplug.sh >/dev/null 2>&1 &")
    -- TrafkTuxBar ersetzt waybar (siehe TrafkTuxBar.c/.jsonc) - alte
    -- waybar-Zeile vorerst nur auskommentiert, nicht geloescht.
    -- hl.exec_cmd("killall waybar; waybar")
    --
    -- WICHTIG - Reihenfolge: erst die Assets nach /tmp kopieren, DANACH
    -- erst TrafkTuxBar starten. Vorher stand der Start-Befehl vor den
    -- cp-Zeilen - TrafkTuxBar laedt /tmp/Bar.png und die Blasen-Bilder
    -- aber SYNCHRON beim Start (bubble_assets_load()/nine_slice_load()
    -- in main()) und beendet sich sofort mit EXIT_FAILURE, wenn eine der
    -- Dateien noch fehlt. Da alle hl.exec_cmd()-Aufrufe hier nebenlaeufig
    -- feuern, war das ein reiner Zufalls-Wettlauf: mal war der (winzige)
    -- cp schneller fertig als GTK hochgefahren ist, mal nicht. Jetzt erst
    -- kopieren, dann erst starten - kein Rennen mehr moeglich.
    -- Assets liegen jetzt unter ~/.config/Assets/ (gleiche Dateinamen,
    -- neuer Ordner - vorher ~/.config/rofi/assets/).
    -- BUGFIX: hier wurden Glow1/Glow2 bisher als reine Kopien von
    -- TrafkBubble1/2 (normal) nach /tmp kopiert - das hat bei JEDEM
    -- Hyprland-Start die echten Glow-Bilder in /tmp überschrieben,
    -- weshalb die ausgewählte Blase optisch nie anders aussah als die
    -- unselektierte. Jetzt werden die echten TrafkBubbleGlow1/2.png
    -- kopiert.
    hl.exec_cmd("cp ~/.config/Assets/bubble-normal.png /tmp/bubble-normal.png")
    hl.exec_cmd("cp ~/.config/Assets/bubble-selected.png /tmp/bubble-selected.png")
    hl.exec_cmd("cp ~/.config/Assets/TrafkBubble1.png /tmp/TrafkBubble1.png")
    hl.exec_cmd("cp ~/.config/Assets/TrafkBubble2.png /tmp/TrafkBubble2.png")
    hl.exec_cmd("cp ~/.config/Assets/TrafkBubbleGlow1.png /tmp/TrafkBubbleGlow1.png")
    hl.exec_cmd("cp ~/.config/Assets/TrafkBubbleGlow2.png /tmp/TrafkBubbleGlow2.png")
    hl.exec_cmd("cp ~/.config/Assets/Right.png /tmp/Right.png")
    hl.exec_cmd("cp ~/.config/Assets/Left.png /tmp/Left.png")
    -- Bar.png liegt direkt in deinem TrafkTuxBar-Ordner.
    hl.exec_cmd("cp ~/.config/Assets/Bar.png /tmp/Bar.png")
    hl.exec_cmd("killall TrafkTuxBar; ~/.config/TrafkTuxBar/TrafkTuxBar &")
    -- TrafkTuxLauncher-Daemon: haelt AppLauncher- und PowerMenu-Fenster
    -- fertig gebaut & versteckt im Hintergrund, launcher_cmd/powermenu_cmd
    -- in Controls.lua schicken nur noch ein "zeig dich"-Signal per Unix-
    -- Socket - kein GTK-Neustart mehr pro Tastendruck, dadurch quasi
    -- instant.
    -- Muss NACH den cp-Zeilen oben stehen (lädt /tmp/Trafk*.png beim
    -- Start synchron, genau wie TrafkTuxBar - selbes Wettlauf-Problem,
    -- selbe Lösung: erst kopieren, dann starten).
    hl.exec_cmd("killall TrafkTuxLauncher; ~/.config/TrafkTuxLauncher/TrafkTuxLauncher --daemon &")
    -- ─────────────────────────────────────────────────────────────
    -- Ehemalige systemd --user Dienste (FocusFixDaemon/ScreenRotation-
    -- Daemon/SoundCenter/WidgetsDaemon), jetzt direkt von Hyprland
    -- gestartet statt per `systemctl --user start ...` (siehe Chat:
    -- der systemd-Service fuer FocusFixDaemon lief irgendwann nicht
    -- mehr zuverlaessig an - Ursache nie restlos geklaert, der direkte
    -- Start via hl.exec_cmd umgeht das Problem komplett).
    --
    -- Jede Zeile ist `killall <prozessname>; <watchdog-loop> &` - das
    -- `killall` schuetzt wie bei TrafkTuxBar/TrafkTuxLauncher oben vor
    -- doppelten Prozessen bei einem `hyprctl reload` (der diesen Hook
    -- erneut feuert). Die Watchdog-Loops (`while true; do <prog>; sleep
    -- N; done`) ersetzen das `Restart=on-failure`/`RestartSec=N` der
    -- alten .service-Units - ohne das wuerde ein abstuerzender Daemon
    -- einfach tot bleiben, bis zum naechsten Hyprland-Neustart. `setsid
    -- -f bash -c '...' &` statt nacktem `&`, damit die Loop (genau wie
    -- SwaySyncWatchdog.sh unten) in ihrer eigenen Session haengt und
    -- nicht am `hl.exec_cmd`-Aufruf selbst klebt.
    --
    -- killall matcht auf den tatsaechlichen Prozessnamen, NICHT auf den
    -- Dateinamen des Skripts - bei den beiden C-Binaries (Focus-
    -- FixDaemon, ScreenRotationDaemon) ist das identisch, bei
    -- WidgetsDaemon.py (laeuft unter "python3") brauchts stattdessen
    -- `pkill -f`, sonst wird der falsche/gar kein Prozess getroffen.
    hl.exec_cmd(
        "killall FocusFixDaemon; "
            .. "setsid -f bash -c 'while true; do "
            .. "~/.config/waybar/Scripts/FocusFixDaemon; sleep 1; done' "
            .. ">/dev/null 2>&1 &"
    )
    hl.exec_cmd(
        "killall ScreenRotationDaemon; "
            .. "setsid -f bash -c 'while true; do "
            .. "~/.config/waybar/Scripts/ScreenRotationDaemon; sleep 2; done' "
            .. ">/dev/null 2>&1 &"
    )
    -- Achtung Namensstolperfalle (siehe SoundCenter.service): der
    -- systemd-Unit-Name war "SoundCenter", das tatsaechliche Binary
    -- heisst aber "SoundDaemon" (~/.config/hypr/SoundDaemon) - killall
    -- muss daher auf SoundDaemon gehen, nicht auf SoundCenter. Logging
    -- wie bisher nach /tmp/SoundCenter.log (die alte Unit hat bewusst
    -- an journald vorbei direkt in diese Datei geschrieben, siehe
    -- dortiger Kommentar - ">>" statt ">" behaelt das bei einem Crash-
    -- Neustart der Loop den bisherigen Log-Inhalt).
    --
    -- Die alte Unit hatte zusaetzlich Requires=/After=pipewire.service
    -- wireplumber.service - eine Garantie, dass PipeWire schon laeuft,
    -- BEVOR SoundDaemon startet. Das gibt es hier so nicht mehr; falls
    -- SoundDaemon beim allerersten Start (PipeWire evtl. noch nicht
    -- fertig hochgefahren) sofort crasht, faengt die Watchdog-Loop das
    -- zumindest ab und startet nach 1s neu (= grob das alte
    -- RestartSec=1-Verhalten) - sollte PipeWire bis dahin stehen, laeuft
    -- es. Falls das in der Praxis doch mal nicht reicht, einfach ein
    -- "sleep 2" VOR die Loop stellen.

    hl.exec_cmd(
        "killall SoundDaemon; "
            .. "setsid -f bash -c 'while true; do "
            .. "~/.config/hypr/SoundDaemon >>/tmp/SoundCenter.log 2>&1; sleep 1; done' "
            .. ">/dev/null 2>&1 &"
    )

    -- TrafkPad (Controller -> Tastatur/Maus fuers ganze OS, siehe
    -- ~/.config/TrafkTuxPad/). Standard: AN beim Boot. Ob es wirklich
    -- genutzt wird, steuert ~/.config/TrafkTuxPad/TrafkPad.conf
    -- (enabled / start_active) - angelegt von Widgets > Settings >
    -- Controller. Fehlt die Datei, laeuft der Daemon mit Standardwerten (AN).
    -- Bewusst KEIN "pkill -f ...Loop" im selben Aufruf: die Kommandozeile
    -- dieser Shell enthaelt den Loop-Namen selbst, pkill -f wuerde sie
    -- also mit abschiessen, bevor die Loop startet. Beim Boot gibt es
    -- keine alte Loop; der Daemon hat zusaetzlich einen Single-Instance-
    -- Check (eine zweite Loop wuerde nur alle 2s ins Leere starten).
    hl.exec_cmd(
        "killall TrafkPad; "
            .. "setsid -f bash -c 'while true; do "
            .. "~/.config/TrafkTuxPad/TrafkPad >>/tmp/TrafkPad.log 2>&1; sleep 2; done' TrafkPadLoop "
            .. ">/dev/null 2>&1 &"
    )

    -- Wiimote-Suche: 5 Minuten lang nach dem Login (mit Notification), damit man
    -- ohne Widget verbinden kann (1+2 halten). Single-Instance + nur einmal pro
    -- Login (das Skript prueft selbst), abschaltbar in Widgets > Apps > Autostart.
    hl.exec_cmd("setsid -f bash ~/.config/TrafkTuxPad/wiimote-autoconnect.sh >/dev/null 2>&1 &")

    hl.exec_cmd("pkill -f '[W]idgetsDaemon.py'")
    -- DEBUG (temporaer, siehe Chat): stderr/stdout jetzt nach
    -- /tmp/WidgetsDaemon.log statt /dev/null, damit ein evtl. Absturz/
    -- Traceback beim naechsten Test sichtbar ist. Nach Diagnose wieder auf
    -- ">/dev/null 2>&1" zurueckstellen, wenn's laeuft.
    hl.exec_cmd(
        "setsid -f bash -c 'while true; do "
            .. "/usr/bin/python3 ~/.config/waybar/Scripts/WidgetsDaemon.py; sleep 1; done' "
            .. ">>/tmp/WidgetsDaemon.log 2>&1 &"
    )

    -- SwaySyncWatchdog.sh statt direktem swaync-Aufruf: startet swaync wie
    -- bisher, startet es aber automatisch neu, falls es abstuerzt (siehe
    -- SwaySyncWatchdog.sh fuer Details/Stop-Befehl).
    hl.exec_cmd("setsid -f bash $HOME/.config/swaync/SwaySyncWatchdog.sh >/dev/null 2>&1 &")
    -- hypridle wird NICHT mehr hier gestartet: der WidgetsDaemon legt die
    -- Config (HyprlandUserConfigs/hypridle.conf) an und startet/steuert
    -- hypridle selbst (Settings > Battery > Idle).
    hl.exec_cmd("/usr/lib/polkit-kde-authentication-agent-1")
    hl.exec_cmd("nm-applet --indicator")
    hl.exec_cmd("blueman-applet")
    hl.exec_cmd("wl-paste --watch cliphist store")
    hl.exec_cmd("wl-clip-persist --clipboard regular")
    hl.exec_cmd("swayosd-server")
    -- WaybarAutohideDaemon.service entfernt: TrafkTuxBar bringt sein
    -- eigenes Autohide mit, kein separater Daemon mehr noetig.
    -- hl.exec_cmd("systemctl --user start WidgetsDaemon.service WaybarAutohideDaemon.service FocusFixDaemon.service ScreenRotationDaemon.service SoundCenter.service")
    -- WidgetsDaemon/ScreenRotationDaemon/SoundCenter (und vorher schon
    -- FocusFixDaemon) laufen jetzt alle direkt ueber hl.exec_cmd weiter
    -- oben in diesem Block (siehe Kommentar dort) statt ueber systemd --
    -- NICHT vergessen, die zugehoerigen .service-Units per
    -- `systemctl --user disable --now WidgetsDaemon.service
    -- ScreenRotationDaemon.service SoundCenter.service` abzuklemmen,
    -- sonst laufen sie zusaetzlich noch ueber graphical-session.target.
    -- hl.exec_cmd(
    --     "systemctl --user start WidgetsDaemon.service ScreenRotationDaemon.service SoundCenter.service"
    -- )
    hl.exec_cmd("sudo systemctl restart trafktux-grub-theme-sync.service")
    -- Kein Daemon-Autostart mehr nötig: launcher_cmd/powermenu_cmd starten
    -- Rofi im Script-Mode jetzt bei jedem Aufruf direkt selbst.
    hl.exec_cmd("env LD_PRELOAD=$HOME/.local/lib/HideImport.so thunar --daemon")
    -- starts a program that can hide certain files in thunar. here only godot .import files.
end)

-- Systemsounds: Compositor-Ebene (Fenster öffnen/schließen, Workspace-
-- Wechsel). SoundCenter.sh prüft selbst den globalen An/Aus-Zustand,
-- hier wird also blind gefeuert. "&" wichtig, sonst blockiert
-- exec_cmd auf pw-play/paplay. Gilt NICHT für Klicks innerhalb von
-- Rofi/Waybar/Widgets - die sieht Hyprland gar nicht.
local SOUNDCTL = "bash $HOME/.config/hypr/SoundCenter.sh"

hl.on("window.open_early", function()
    hl.exec_cmd(SOUNDCTL .. " Open &")
end)

hl.on("window.close", function()
    hl.exec_cmd(SOUNDCTL .. " Close &")
end)

hl.on("workspace.active", function()
    hl.exec_cmd(SOUNDCTL .. " FocusChange &")
end)

-- Fokuswechsel (Fenster A -> Fenster B, OHNE Workspace-Wechsel,
-- z.B. Alt+Tab, Klick oder - da follow_mouse = 1 aktiv ist -
-- auch reine Mausbewegung über ein anderes Fenster).
hl.on("window.active", function()
    hl.exec_cmd(SOUNDCTL .. " FocusChange &")
end)

-- Nutzer-Autostart (z.B. von deiner Settings-App generiert). Lebt
-- bewusst NICHT in HyprlandConfigs/ (also nicht im Repo/Paket), damit
-- ein Systemupdate diese Datei nie anfasst. pcall(dofile, ...) statt
-- require(): require() würde bei fehlender Datei hart abbrechen (siehe
-- Hyprland-Doku), pcall(dofile, ...) ist dagegen sicher, falls die
-- Datei (noch) nicht existiert.
pcall(dofile, os.getenv("HOME") .. "/.config/hypr/HyprlandUserConfigs/UserAutostart.lua")
