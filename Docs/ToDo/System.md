# System

## Systemstruktur und Ordner

- Transfer Widgets FIles to new Folder and other FIles still in old waybar folder

- **IMPORTANT**
  Move all non user config files including but not limited to: custom apps, hyprland system config, etc, into the non home folder! when a new user is created, those files will not be copied in them so they should just stay somewhere else... (all non app generated user configs ig.)

## Easy Anti-Cheat (EAC)

https://www.easy.ac/support/articles#linux-setup
https://www.youtube.com/watch?v=vRSD7CO2l4Q

## Ganz am Ende

- Performance: Startup-Zeiten verbessern. Seit einiger Zeit dauert es von SDDM bis Hyprland ziemlich lange, mehrere bis 20 Sekunden. Allgemein auch die Boot-Zeiten anschauen. Startup-Zeiten, RAM-Verbrauch und alles andere sollte noch profiled und verbessert werden. Als Letztes angehen.
- Debug aufräumen: Alle Debug-Sachen aus den Skripten entfernen oder alles in einen Ordner zusammenlegen, statt es so zerstreut zu lassen wie jetzt: `~/.cache/TrafkTux`. Beispiele, die aktuell herumliegen (Stand Dez 2026): `~/.cache/wallpapers-debug.log`, `/tmp/WidgetsDaemon.log`, `/tmp/SoundCenter.log`, `/tmp/TrafkPad.log`, `~/.local/state/TrafkTux/*.log` (HyprpmCheck, OptionalSync, SystemUpdate).
