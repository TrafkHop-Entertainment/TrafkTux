#!/usr/bin/env bash
ACTION=$(echo "$1" | tr '[:upper:]' '[:lower:]')

# Persistiert das zuletzt aktiv gesetzte Tiling-Layout, damit hyprland.lua
# beim nächsten "hyprctl reload" den Wert wieder einlesen und general.layout
# darauf setzen kann, statt ihn auf den hartkodierten Default zurückzusetzen.
# "floating" wird bewusst NICHT gespeichert: das ist kein general.layout-Wert,
# sondern toggelt nur den Floating-Status der Fenster - das zugrunde liegende
# Tiling-Layout bleibt dabei unverändert.
STATE_DIR="$HOME/.cache/hypr"
STATE_FILE="$STATE_DIR/layout_switcher_state"
# Separates Flag-File, das hyprland.lua bei JEDEM window.open live (ohne
# Reload) ausliest, um neue Fenster zu floaten, solange "floating" als
# Layout aktiv ist. Bewusst getrennt von STATE_FILE: STATE_FILE ist nur
# fürs zugrundeliegende Tiling-Layout (general.layout) und wird von
# "floating" absichtlich NICHT überschrieben (siehe Kommentar oben).
FLOATING_FLAG="$STATE_DIR/floating_mode_active"
mkdir -p "$STATE_DIR"

save_layout_state() {
    echo "$1" > "$STATE_FILE"
}

# Jede echte Layout-Wahl (master/dwindle/scroller/bigscreen) beendet den
# Floating-"Modus" implizit - das Flag wird deshalb unconditional VOR dem
# case gelöscht. Der floating)-Case setzt es danach gezielt neu.
WasInfinite=$(cat "$FLOATING_FLAG" 2>/dev/null)
rm -f "$FLOATING_FLAG"

# Hebt Floating für alle aktuell gefloateten Fenster auf dem aktiven Workspace auf,
# damit beim Wechsel zu einem Tiling-Layout keine Fenster im Floating-Modus "kleben bleiben".
#
# Ausnahmen: gepinnte Fenster (.pinned != true) und dunst (.class != "Dunst",
# case-insensitive) - dunst ist selbst floating/nicht gepinnt, würde also sonst
# beim Layout-Wechsel mit ins Tiling gezogen und flackert/verzerrt sichtbar,
# wenn gerade eine Notification offen ist.
unfloat_current_workspace() {
    CURRENT_WS=$(hyprctl activeworkspace -j | jq '.id')
    hyprctl clients -j | jq -r ".[] | select(.workspace.id == $CURRENT_WS and .floating == true and .pinned != true and (.class | ascii_downcase != \"dunst\")) | .address" | while read -r addr; do
        hyprctl eval "hl.dispatch(hl.dsp.window.float({ action = 'toggle', window = 'address:$addr' }))"
    done
}

# Hebt einen manuell gesetzten Fullscreen-/Maximize-Zustand (z.B. von Mod+Space
# oder Mod+Shift+Space, siehe hyprland.lua) auf allen Fenstern des aktiven
# Workspace auf. Das ist nötig, BEVOR wir ins Monocle-Layout wechseln: ein
# Fenster, das noch "hart" auf fullscreen-Modus 1 oder 2 steht, würde sich
# sonst mit Monocles eigener Fokus-folgt-Logik überschneiden -> mögliches
# Resultat wäre ein "eingefrorenes" maximiertes Fenster, das nicht mehr
# wechselt, obwohl der Fokus längst auf einem anderen Fenster liegt.
#
# Wir lesen pro Fenster den AKTUELLEN Modus aus und dispatchen exakt diesen
# Modus erneut gezielt an die Fensteradresse zurück. "fullscreen" ist ein
# Toggle-Dispatcher: der gleiche Modus an dasselbe Fenster garantiert ein
# "Aus" statt eines Moduswechsels (z.B. maximize -> fullscreen).
clear_fullscreen_current_workspace() {
    local ws
    ws=$(hyprctl activeworkspace -j | jq '.id')
    [ -z "$ws" ] && return 0

    hyprctl clients -j | jq -r --argjson ws "$ws" '
        .[] | select(.workspace.id == $ws) |
        (.fullscreen // 0) as $raw |
        (if ($raw | type) == "boolean" then (if $raw then 1 else 0 end) else $raw end) as $mode |
        select($mode != 0) | "\(.address) \($mode)"
    ' | while read -r addr mode; do
        hyprctl eval "hl.dispatch(hl.dsp.window.fullscreen({ mode = $mode, window = 'address:$addr' }))"
    done
}

case "$ACTION" in
    master|dwindle)
        unfloat_current_workspace
        hyprctl eval "hl.config({ general = { layout = '$ACTION' } })"
        save_layout_state "$ACTION"
        bash "$HOME/.config/hypr/SoundCenter.sh" LayoutSwitch &
        ;;
    scroller|scrolling)
        unfloat_current_workspace
        hyprctl eval "hl.config({ general = { layout = 'scrolling' } })"
        save_layout_state "scrolling"
        bash "$HOME/.config/hypr/SoundCenter.sh" LayoutSwitch &
        ;;
    floating)
        # Flag setzen (wieder aufgehoben durch das "rm -f" oben, sobald
        # master/dwindle/scroller/bigscreen gewählt wird) - hyprland.lua
        # liest das bei jedem window.open live und floatet neue Fenster.
        touch "$FLOATING_FLAG"
        CURRENT_WS=$(hyprctl activeworkspace -j | jq '.id')
        hyprctl clients -j | jq -r ".[] | select(.workspace.id == $CURRENT_WS and .floating == false) | .address" | while read -r addr; do
            hyprctl eval "hl.dispatch(hl.dsp.window.float({ action = 'toggle', window = 'address:$addr' }))"
            # Direkt danach die 35%-Max-Größe erzwingen (global exponierte
            # Funktion aus hyprland.lua, siehe deren Kommentar bei
            # "hlClampFloatingWindow") - deckt "beim Layout-Wechsel auf
            # floating" ab, ohne auf ein moeglicherweise unzuverlaessiges
            # window.update_rules-Event von aussen angewiesen zu sein.
            hyprctl eval "hlClampFloatingWindow(hl.get_window('address:$addr'))"
        done
        bash "$HOME/.config/hypr/SoundCenter.sh" LayoutSwitch &
        ;;
    infinite)
        # Nochmal druecken = zurueck ins vorige Layout.
        if [ "$WasInfinite" = "infinite" ]; then
            exec bash "$0" "$(cat "$STATE_FILE" 2>/dev/null || echo scrolling)"
        fi
        echo infinite > "$FLOATING_FLAG"
        CurrentWorkspace=$(hyprctl activeworkspace -j | jq '.id')
        # Jedes gekachelte Fenster floaten und auf genau seine bisherige Stelle und Groesse setzen.
        hyprctl clients -j | jq -r --argjson ws "$CurrentWorkspace" '.[] | select(.workspace.id == $ws and .floating == false) | "\(.address) \(.at[0]) \(.at[1]) \(.size[0]) \(.size[1])"' |
        while read -r Address X Y Width Height; do
            hyprctl eval "hl.dispatch(hl.dsp.window.float({ action = 'toggle', window = 'address:$Address' }))"
            hyprctl eval "hl.dispatch(hl.dsp.window.resize({ x = $Width, y = $Height, window = 'address:$Address' }))"
            hyprctl eval "hl.dispatch(hl.dsp.window.move({ x = $X, y = $Y, window = 'address:$Address' }))"
        done
        bash "$HOME/.config/hypr/SoundCenter.sh" LayoutSwitch &
        ;;
    bigscreen|monocle)
        # Natives Monocle-Layout: genau EIN gekacheltes Fenster ist immer
        # maximiert, und es ist immer das aktuell aktive Fenster - das
        # Layout hört intern auf die window.active-Events des Compositors
        # und synct sich dadurch von selbst mit dem Fokus, unabhängig davon,
        # ob der Fokuswechsel über Tastatur, Maus oder hyprctl ausgelöst
        # wurde.
        #
        # Floating-Fenster und Popups (Dialoge, Rofi, swayosd-OSD,
        # Benachrichtigungen, ...) gehören grundsätzlich NIE zu den "tiled
        # targets" eines Layouts. Monocle rührt sie deshalb gar nicht erst
        # an, sie werden ganz normal schwebend weitergerendert - exakt das
        # gewünschte "außer floating/Popups"-Verhalten, ganz ohne dass wir
        # das hier selbst nachbauen oder einen Hintergrund-Daemon brauchen.
        #
        # Sind alle Fenster des Workspace floating, bleibt der Tiling-
        # Bereich leer (kein Absturz, kein Bug - es gibt schlicht kein
        # gekacheltes Fenster, das maximiert werden könnte).
        clear_fullscreen_current_workspace
        hyprctl eval "hl.config({ general = { layout = 'monocle' } })"
        save_layout_state "monocle"
        bash "$HOME/.config/hypr/SoundCenter.sh" LayoutSwitch &
        ;;
esac