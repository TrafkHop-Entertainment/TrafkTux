# Bugs

## Known Bugs

- The HideAll feature does not work correctly with the app backgrounds. if one is active, the script will become very slow and you will be transported to the hidden workspace of the hidden apps, wich does not happen without it. the script fails to send the background image app into the other workspace – it should ignore it instead.
- hideall feature unhiden entfernt nicht mehr einträge aus dem tray, die stauen sich mittlerweile nur mehr an.
- The navigation also does not work correctly with apps as wallpapers as they block... idk it does not work correctly
- Die Background app still registers in the bar as a normal app
- Hyprland: Floating-Fenster-Popups (Dialoge) haben immer eine bestimmte Größe, die in 99 % der Fälle zu klein ist. Ist ein Popup kleiner als das in Hyprland festgelegte Maximum, bleibt es klein. Ist es größer, wird es so zusammengequetscht, dass Buttons versteckt sind und Grafikfehler entstehen. Das sollte gefixt werden.
- Hyprland-Plugins: Sind die hyprpm-Plugins weg, steht oben "your config has errors" und `hyprpm update` muss von Hand gemacht werden. Das soll beim Start automatisch passieren (optional, "vielleicht noch machen"). Warum die Plugins zuletzt weg waren, ist unklar.
- BIG STUFF
  1. Der xfdesktop oder hyprwinwrap oder hyprpaper entziehen der apps das tastaturtippen. man will was in ner app mit der tastatur machen, aber es geht auf den desktop (man merkt es besonders mit 2 monitoren) ok es ist nicht wegen hyprwinwrap, ist auch ohne so.

## Nach Updates (pacman)

- Neustes Update hat gefixt: 1. apps die beim installieren automatisch sich zum autostart hinzufügen wo auch immer starten nun + paketmanager han nun ne notificaion.
  Neuestes update (mit update mein ich pacman btw) braucht noch 1 fix: beim autostart widget müssen auch die anderen autostart sachen die nicht in der hyprland drinnen stehen verwaltbar sein (löschen hald, hinzufügen machen wir ja über hyprland)

## Sonstige Bugs

- Wiimote connecten hängt system ganz kurz auf (bruchteil einer sekunde, aber sichtbar) UND audio ist für ca 40 sekunden stumm..... also man hört nix. medien spielen normal weiter, aber man hört nix.

## Ganz am Ende

- Performance: Startup-Zeiten verbessern. Seit einiger Zeit dauert es von SDDM bis Hyprland ziemlich lange, mehrere bis 20 Sekunden. Allgemein auch die Boot-Zeiten anschauen. Startup-Zeiten, RAM-Verbrauch und alles andere sollte noch profiled und verbessert werden. Als Letztes angehen.
- Debug aufräumen: Alle Debug-Sachen aus den Skripten entfernen oder alles in einen Ordner zusammenlegen, statt es so zerstreut zu lassen wie jetzt: `~/.cache/TrafkTux`. Beispiele, die aktuell herumliegen (Stand Dez 2026): `~/.cache/wallpapers-debug.log`, `/tmp/WidgetsDaemon.log`, `/tmp/SoundCenter.log`, `/tmp/TrafkPad.log`, `~/.local/state/TrafkTux/*.log` (HyprpmCheck, OptionalSync, SystemUpdate).

## Zu beobachten

- Wallpaper (weißes Nichts über hyprpaper): Fix über die Stapelreihenfolge (hyprpaper nach xfdesktop starten, `Wallpapers.sh --restack`, Dez 2026). Ein paar Reboots testen; wenn das weiße Nichts, Flackern oder die schwarzen Rechtecke wiederkommen, Bug hier wieder aufmachen.
