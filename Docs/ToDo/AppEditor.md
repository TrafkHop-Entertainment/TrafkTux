# App Editor

- App Editor: only the *Default Apps* tab is still missing (see App Editor below)

Built: Launcher tab (including editing the icon / hide flag of your own folders and moving apps between folders), Bar tab (pinned apps and widgets, live reload via SIGHUP, `Userbar.jsonc` created by the bar from built-in defaults), Autostart tab (app picker dialog), Wine/GameScope tab (the wrapper creates its own config files on the first Wine launch).

**Default Apps (Tab 4) – nie gebaut**

- Soll xdg-mime/`~/.config/mimeapps.list` verwalten
- Offene technische Fragen vorher: mehrere mögliche `mimeapps.list`-Pfade mit unterschiedlicher Priorität, GIO-Cache-Invalidierung, Thunar-spezifisches Fehlverhalten (“nimmt zuletzt benutzte App statt echtem Default”)

**Kleinere offene Punkte**

- `Userbar.jsonc` ersetzt die Item-Listen der zwei Bar-Bereiche komplett: neue Standard-Widgets aus einem Update tauchen dort nicht automatisch auf (Datei löschen = die Bar legt sie neu aus den eingebauten Standardwerten an). Die eingebauten Werte stehen in `BUILTIN_MODULE_DEFAULTS` (TrafkTuxBar.c) und `_BAR_BUILTIN_DEFAULTS` (WidgetsDaemon.py) und müssen gleich bleiben.
- hypridle: Stürzt es ab, startet es niemand neu, bis der WidgetsDaemon neu startet (bewusst keine Überwachung wegen möglicher Neustart-Schleife bei kaputter Config).
- Widget-Tabs in der Bar: Der Socket des WidgetsDaemon versteht `<widget>#<Tab>` (mehrere Ebenen mit `>`, danach optional `@kbd`/`@cursor`), z. B. `akku#Processes`, `network#Speed Test`, `settings#Apps & Shortcuts>Wine`. Der Tab-Name wird gegen die Beschriftung der Tab-Leiste verglichen (Symbole und Groß-/Kleinschreibung egal). Ein **neuer Tab** erscheint im *Add widget*-Dialog erst, wenn er in `_BAR_WIDGET_TABS` (WidgetsDaemon.py) steht; die Settings-Seiten kommen automatisch aus `SETTINGS_CATEGORIES`. Unter-Tabs von Settings-Seiten stehen nicht im Dialog, lassen sich aber von Hand in `Userbar.jsonc` eintragen.
- Settings-Hub „In Waybar“: Die Einteilung richtet sich nach der echten Bar (`Userbar.jsonc` + feste Module). Die alte Waybar-Config wird nur noch gelesen, wenn die Bar-Config fehlt.
