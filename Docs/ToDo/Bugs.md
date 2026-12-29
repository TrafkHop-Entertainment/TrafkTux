# Bugs

## Boot und Crashes

- Hyprland crasht manchmal und wirft einen zu SDDM zurück (Verdacht: RAM voll; dann sollte nur die App beendet werden, die den RAM verbraucht, nicht alles abstürzen).
- Booten bricht oft bei Plymouth o. ä. ab und landet wieder in GRUB, statt SDDM zu laden (evtl. mit angesteckten USB-Geräten, passiert aber auch ohne). Manchmal crasht es erst nach dem Login, nach ein paar Sekunden Black Screen.
- Nach dem Login dauert es lange, bis irgendetwas angezeigt wird.

## Hyprland und Fenster

- BIG STUFF
  1. Der xfdesktop oder hyprwinwrap oder hyprpaper entziehen der apps das tastaturtippen. man will was in ner app mit der tastatur machen, aber es geht auf den desktop (man merkt es besonders mit 2 monitoren) ok es ist nicht wegen hyprwinwrap, ist auch ohne so.
- Hyprland-Plugins: Sind die hyprpm-Plugins weg, steht oben "your config has errors" und `hyprpm update` muss von Hand gemacht werden. Das soll beim Start automatisch passieren (optional, "vielleicht noch machen"). Warum die Plugins zuletzt weg waren, ist unklar.

## HideAll und App-Wallpaper

- The navigation also does not work correctly with apps as wallpapers as they block... idk it does not work correctly

## Sonstige Bugs

- Wiimote connecten hängt system ganz kurz auf (bruchteil einer sekunde, aber sichtbar) UND audio ist für ca 40 sekunden stumm..... also man hört nix. medien spielen normal weiter, aber man hört nix.
