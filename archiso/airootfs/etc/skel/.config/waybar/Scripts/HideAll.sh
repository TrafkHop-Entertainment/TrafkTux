#!/bin/bash
# hideall.sh — Toggle: alle offenen Fenster in einen Hidden-Workspace schicken
# und beim erneuten Aufruf wieder in ihre ursprünglichen Workspaces zurückholen.
#
# Aufruf:
#   hideall.sh toggle   -> hide/restore umschalten (default, auch ohne Argument)
#   hideall.sh status   -> gibt {"class":"active"|"inactive"} aus, fuer waybar exec
#
# Funktionsweise:
#   Beim ersten Aufruf werden Adresse + Ursprungs-Workspace jedes "normalen"
#   Fensters (also nichts, das schon auf einem special:-Workspace liegt - z.B.
#   Fenster, die einzeln per hyprland-minimizer minimiert wurden, die lassen
#   wir in Ruhe) in eine State-Datei geschrieben. Danach wird jedes Fenster
#   per focus + "hyprland-minimizer" versteckt - GENAU das Muster, das
#   taskbar-click.sh fuers Rechtsklick-Minimieren benutzt (erst fokussieren,
#   dann den Befehl auf dem fokussierten Fenster feuern). Wir nutzen bewusst
#   das externe hyprland-minimizer-Binary statt eines eigenen
#   window.move-Dispatch-Calls in einen special-Workspace, weil letzterer in
#   Tests nur die Fenster im Layout durcheinandergewuerfelt hat, statt sie
#   wirklich in einen special-Workspace zu verschieben - hyprland-minimizer
#   ist dagegen bereits erwiesenermassen bei dir im Einsatz und funktioniert.
#
#   Beim zweiten Aufruf wird die State-Datei gelesen und jedes Fenster in
#   DERSELBEN Reihenfolge wie beim Verstecken per focus + window.move
#   (mit numerischer Workspace-ID - das ist der bestaetigt funktionierende
#   Call, siehe SUPER+SHIFT+Zahl in hyprland.lua) zurueck in seinen
#   urspruenglichen Workspace geschickt. Das sorgt dafuer, dass tiling
#   layouts (master/dwindle/scroller) die Fenster wieder in einer
#   aehnlichen Anordnung aufbauen. Floating-Fenster behalten ihre
#   x/y-Position ohnehin automatisch, da diese am Fenster selbst haengt und
#   durch einen Workspace-Wechsel in Hyprland nicht veraendert wird.
#
# Zusaetzlich (Dez 2026):
#   - Es laeuft immer nur EIN Toggle gleichzeitig (flock). Ein weiterer Druck
#     waehrend des Versteckens/Zurueckholens wartet und schaltet danach um. Vorher
#     startete er do_restore mitten im laufenden Verstecken (die State-Datei wird
#     VOR dem Verstecken geschrieben).
#   - Zurueckgeholt wird sortiert nach Workspace, x, y (links nach rechts), nicht
#     in der Reihenfolge von "hyprctl clients".
#   - Der hyprland-minimizer-Prozess jedes Fensters wird beim Zurueckholen beendet
#     (PIDs in hideall_pids), statt darauf zu warten, dass er die Rueckkehr selbst
#     bemerkt. So bleiben keine Tray-Icons haengen.
#
# Abhaengigkeiten: hyprctl, jq, flock, hyprland-minimizer (muss im PATH liegen,
# so wie es schon fuer SUPER+ALT+Tab bei dir konfiguriert ist),
# notify-send (optional, nur fuer Hinweise).

set -uo pipefail

STATE_DIR="$HOME/.cache/hypr"
STATE_FILE="$STATE_DIR/hideall_state.json"
PidFile="$STATE_DIR/hideall_pids"
LockFile="${XDG_RUNTIME_DIR:-/tmp}/TrafkTuxHideAll.lock"

mkdir -p "$STATE_DIR"

mode="${1:-toggle}"

# Nur ein Toggle gleichzeitig. "status" (Abfrage der Leiste) braucht keinen Lock.
if [ "$mode" != "status" ]; then
    exec 9>"$LockFile"
    flock -w 60 9 || exit 0
fi

# Linux kuerzt Prozessnamen auf 15 Zeichen: "hyprland-minimizer" heisst im System
# "hyprland-minimi". pgrep -x mit dem vollen Namen findet nie etwas.
MinimizerComm="hyprland-minimi"

MinimizerPids() {
    pgrep -x "$MinimizerComm" 2>/dev/null | sort
}

is_hidden() {
    [ -s "$STATE_FILE" ]
}

# --- Sync-Helfer -------------------------------------------------------
# Grund: hyprctl dispatch ist "fire and forget". Ohne Wartezeit feuert der
# naechste Loop-Durchlauf (naechstes focus/exec_cmd) oft schon, bevor
# Hyprland den Fokuswechsel intern durchgesetzt bzw. hyprland-minimizer
# (externer Prozess!) sein "activewindow" ueberhaupt abgefragt hat. Das
# fuehrt dazu, dass der Minimizer zufaellig das FALSCHE (naemlich das
# inzwischen schon fokussierte naechste) Fenster erwischt - ein Fenster
# bleibt dadurch sichtbar, ein anderes "glitscht" (wird evtl. doppelt
# getroffen). Deshalb aktiv pollen statt zu hoffen/sleepen.

POLL_INTERVAL=0.02
POLL_MAX_TRIES=50   # 50 * 0.02s = 1s Timeout, danach geben wir auf und machen trotzdem weiter

# Wartet, bis hyprctl activewindow tatsaechlich die gewuenschte Adresse zeigt
wait_for_focus() {
    local addr="$1" i
    for (( i=0; i<POLL_MAX_TRIES; i++ )); do
        cur=$(hyprctl activewindow -j 2>/dev/null | jq -r '.address // empty')
        [ "$cur" = "$addr" ] && return 0
        sleep "$POLL_INTERVAL"
    done
    return 1
}

# Wartet, bis das Fenster mit dieser Adresse auf einem special:-Workspace liegt
# (= hyprland-minimizer hat es tatsaechlich versteckt)
wait_for_hidden() {
    local addr="$1" i ws
    for (( i=0; i<POLL_MAX_TRIES; i++ )); do
        ws=$(hyprctl clients -j 2>/dev/null | jq -r --arg a "$addr" '.[] | select(.address==$a) | .workspace.name // empty')
        # Fenster nicht mehr gefunden ODER liegt auf special: -> gilt als versteckt
        if [ -z "$ws" ] || [[ "$ws" == special:* ]]; then
            return 0
        fi
        sleep "$POLL_INTERVAL"
    done
    return 1
}

# Wartet, bis das Fenster mit dieser Adresse wieder auf dem Ziel-Workspace liegt
wait_for_workspace() {
    local addr="$1" target_ws="$2" i ws
    for (( i=0; i<POLL_MAX_TRIES; i++ )); do
        ws=$(hyprctl clients -j 2>/dev/null | jq -r --arg a "$addr" '.[] | select(.address==$a) | .workspace.id // empty')
        [ "$ws" = "$target_ws" ] && return 0
        sleep "$POLL_INTERVAL"
    done
    return 1
}

# Wartet (max. 3 s), bis alle Fenster aus $Addresses auf einem special:-Workspace liegen.
WaitForAllHidden() {
    local Try Visible
    for (( Try=0; Try<150; Try++ )); do
        Visible=$(hyprctl clients -j 2>/dev/null | jq --arg List "$Addresses" '($List | split("\n")) as $Wanted
            | [.[] | select((.address as $A | $Wanted | index($A)) and ((.workspace.name // "") | startswith("special:") | not))] | length')
        [ "$Visible" = "0" ] && return 0
        sleep "$POLL_INTERVAL"
    done
    return 1
}

do_status() {
    if is_hidden; then
        echo '{"class":"active"}'
    else
        echo '{"class":"inactive"}'
    fi
}

do_hide() {
    local clients windows count

    if ! command -v hyprland-minimizer >/dev/null 2>&1; then
        notify-send "Hideall" "hyprland-minimizer nicht im PATH gefunden" -u critical || true
        return 1
    fi

    clients=$(hyprctl clients -j) || { notify-send "Hideall" "hyprctl clients fehlgeschlagen" -u critical || true; return 1; }

    # Nur Fenster, die noch nicht auf einem special:-Workspace liegen
    # Apps, die als Wallpaper laufen (Widgets > Wallpaper), NICHT anfassen: sie lassen sich
    # nicht minimieren, HideAll wartete sonst vergeblich und sprang in ihren Workspace.
    Walls=$(jq -c '[.entries[]? | select((.class // "") != "") | {class, title: (.title // "")}]' "$HOME/.config/TrafkTuxWidgets/appwallpaper_entries.json" 2>/dev/null)
    [ -n "$Walls" ] || Walls='[]'
    windows=$(echo "$clients" | jq -c --argjson Walls "$Walls" '[.[]
        | select((.workspace.name // "") | startswith("special:") | not)
        | . as $c
        | select(any($Walls[]; . as $w | $w.class == $c.class and ($w.title == "" or (($c.title // "") | contains($w.title)))) | not)]')
    count=$(echo "$windows" | jq 'length')

    if [ "$count" -eq 0 ]; then
        notify-send "Hideall" "Keine Fenster zum Verstecken" -u low || true
        return 0
    fi

    # Reihenfolge sichern: address + urspruenglicher Workspace (numerische id)
    # Sortiert nach Workspace, x, y: beim Zurueckholen entsteht so wieder die
    # Anordnung von links nach rechts.
    echo "$windows" | jq -c 'sort_by([.workspace.id, (.at[0] // 0), (.at[1] // 0)]) | [.[] | {address: .address, workspace: .workspace.id}]' > "$STATE_FILE"
    : > "$PidFile"

    # Alle Minimizer GLEICHZEITIG starten, jeder bekommt seine Fensteradresse mit. Er
    # verschiebt das Fenster dann selbst (ohne Fokuswechsel), deshalb muss nicht mehr
    # Fenster fuer Fenster fokussiert und gewartet werden.
    Addresses=$(echo "$windows" | jq -r '.[].address')
    for Address in $Addresses; do
        hyprctl dispatch "hl.dsp.exec_cmd(\"hyprland-minimizer $Address\")" >/dev/null 2>&1
    done
    WaitForAllHidden
    # Welcher Prozess gehoert zu welchem Fenster: die Adresse steht in seiner Kommandozeile.
    for Pid in $(MinimizerPids); do
        Address=$(tr '\0' '\n' < "/proc/$Pid/cmdline" 2>/dev/null | grep -m1 -x '0x[0-9a-fA-F]*')
        [ -n "$Address" ] && echo "$Address $Pid" >> "$PidFile"
    done

    # Ein Sound fuer die GANZE Aktion (nicht pro Fenster) - "alle Fenster
    # verstecken" ist konzeptionell eine Aktion, auch wenn intern pro
    # Fenster einzeln hyprland-minimizer aufgerufen wird. Nutzt denselben
    # "Minimize"-Sound wie WaybarClicks.sh' Rechtsklick-Minimieren, da
    # beide dasselbe hyprland-minimizer-Binary ausloesen.
    bash "$HOME/.config/hypr/SoundCenter.sh" Minimize 9>&- &
}

do_restore() {
    jq -c '.[]' "$STATE_FILE" | while read -r entry; do
        addr=$(echo "$entry" | jq -r '.address')
        ws=$(echo "$entry" | jq -r '.workspace')
        hyprctl dispatch "hl.dsp.focus({window='address:$addr'})" >/dev/null 2>&1 || continue
        wait_for_focus "$addr"
        hyprctl dispatch "hl.dsp.window.move({workspace=$ws})" >/dev/null 2>&1
        wait_for_workspace "$addr" "$ws"
        # Minimizer-Prozess dieses Fensters beenden (nur wenn die PID wirklich noch
        # einer ist). Ist er weg, entfernt die Leiste das Icon sofort.
        Pid=$(awk -v a="$addr" '$1==a {print $2}' "$PidFile" 2>/dev/null | tail -1)
        if [ -n "$Pid" ] && [ "$(cat "/proc/$Pid/comm" 2>/dev/null)" = "$MinimizerComm" ]; then
            # SIGTERM, nicht SIGINT: SIGINT ist in Hintergrund-Prozessketten oft ignoriert.
            kill -TERM "$Pid" 2>/dev/null
        fi
    done
    rm -f "$STATE_FILE" "$PidFile"
}

case "$mode" in
    status)
        do_status
        ;;
    *)
        if is_hidden; then
            do_restore
        else
            do_hide
        fi
        ;;
esac
