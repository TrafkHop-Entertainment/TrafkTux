# Bugs

## Known Bugs

- The HideAll feature does not work correctly with the app backgrounds. if one is active, the script will become very slow and you will be transported to the hidden workspace of the hidden apps, wich does not happen without it. the script fails to send the background image app into the other workspace – it should ignore it instead.
- hideall feature unhiden entfernt nicht mehr einträge aus dem tray, die stauen sich mittlerweile nur mehr an.
- The navigation also does not work correctly with apps as wallpapers as they block... idk it does not work correctly
- Die Background app still registers in the bar as a normal app
- BIG STUFF
  1. Der xfdesktop oder hyprwinwrap oder hyprpaper entziehen der apps das tastaturtippen. man will was in ner app mit der tastatur machen, aber es geht auf den desktop (man merkt es besonders mit 2 monitoren) ok es ist nicht wegen hyprwinwrap, ist auch ohne so.
- xfdesktop can crash and there is no daemon restarting it
- hyprlock is ass! 1. it does not scale with resolution 2. when you type in the RIGHT password, it mostoften goes green but NOTHING happens and it SOFTLOCKS you out of YOUR OWN SYSTEM and if you type in the wrong password, it goes GREEN you wait 10s ca and THEN it turns RED..... shitty thing it is
- HYPRLAND:
  1. hyprland sagt es wird ohne umgebungsvariable gestartet, was aber nicht stimmen sollte
  2. hyprgrass meldet beim hyprland systemstart, dass es deaktiviert ist (gute 10-12 Mal btw)... ES IST NICHT DEAKTIVIERT.....

## xfdesktop: Rechtsklick-Fehler

Rechtsklick auf den Desktop zeigt den Fehler „Anwendungsmenü konnte nicht geladen werden – Datei »menus/hyprland-applications.menu« wurde nicht gefunden“.

![xfdesktop Rechtsklick-Fehler](img/xfdesktop_rechtsklick_fehler.png)

## Nach Updates (pacman)

- Neustes Update hat gefixt: 1. apps die beim installieren automatisch sich zum autostart hinzufügen wo auch immer starten nun + paketmanager han nun ne notificaion.
  Neuestes Update hat gebrochen: Wallpaper beim start vom laptop. manuell via widgets gehts aber noch.
  Neuestes update (mit update mein ich pacman btw) braucht 2 fixes: 1. wallpaper beheben 2. beim autostart widget müssen auch die anderen autostart sachen die nicht in der hyprland drinnen stehen verwaltbar sein (löschen hald, hinzufügen machen wir ja über hyprland)

## Sonstige Bugs

- Wiimote connecten hängt system ganz kurz auf (bruchteil einer sekunde, aber sichtbar) UND audio ist für ca 40 sekunden stumm..... also man hört nix. medien spielen normal weiter, aber man hört nix.
