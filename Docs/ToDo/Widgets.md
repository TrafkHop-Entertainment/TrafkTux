# Widgets

## Sachen in Widgets zu ändern

1. Idle unter battery ist viel zu breit und ist nicht in unterordner aufgeteilt. und da ist ein text ganz unten der da nicht hingehört.

2. wenn man widgets öffnet indem man sie über das settings widget öffnet, dann haben sie nicht die richtige größe und sind am rand aufgebläht mit nem riesen abstand und noch mehr.


3. in display werden noch immer keine Hz über 120 angezeigt. wenn man sie grad ausgewählt hat ja dann schon, aber beim öffnen des widgets und wenn man auf den monitor geht, dann ist laut widget das ausgewählt nie größer als 120Hz. fixen.

4. wenn beim wetter widget der Forecast nicht aufgeklappt ist, ist das widget dennoch übelst breit und wird nicht schmäler.

5. allgemein gibt es noch viele resize probleme.

6. Im Launcher widget tab links die liste mit den apps wenn man in nem ordner ist.... die ist zu klein, die muss breiter sein, da kann man ja nur 3 buchstaben lesen...
7. im selben tab: das muss zu nem 4:3 Grid werden IMMER und die apps müssen wirklich Mal dragable werden, das ist so ein krampf die zu ordnen...


8.9. battery live und wie lang noch rennend anzeigen neben/unter Watt. | bei geräten unter bluetooth die akku % anzeigen.

## Dateien über Widgets anlegen, erweitern und bei Updates fixen

diese 2 datein haben config sachen drinnen, aber bekanntlich schreibe andere apps da auch rein.
bei nem system update sollte alles aktuallisiert werden. diese 2 skripts kann ich aber da nicht reingeben.
So wie userconfigs sollen diese 2 datein angelegt/geupdated werden über die widgets. git schreibt ja in die datein oder andere auch. das muss erhalten bleiben (das ist der sinn dahinter die widgets das machen zu lassen.)
mach mir das.


~/.gitconfig (Hier stehen Name, Email, GPG-Keys, etc. des Users)

~/.bashrc (Hier stehen eigene Aliase, PATH-Erweiterungen, etc. des Users)

- 2 bash git files via widgets machen.

## Weitere Punkte

- battery remaining time not shown/displayed. should be above Watts.

## Wallpaper-Tab und Bedienung (für später)

Gehört im Prinzip alles zusammen.

1. Option in den Widgets: Beim Start die Wallpaper NICHT neu zufällig würfeln, sondern die vom letzten Mal nehmen. Wäre auch bei einem Neustart von hyprpaper (z. B. durch `Wallpapers.sh --restack`) gut.
2. Highlight in den Widgets verstärken, besonders bei Nicht-Text-Elementen. Z. B. beim Wallpaper sieht man gar nicht, was man ausgewählt hat.
3. Tastatur- und Controller-Steuerung der Widgets verbessern.
4. Wallpaper-Tab: MP3-Playlist (o. Ä.) im Hintergrund abspielbar machen; Videodateien als Wallpaper.
