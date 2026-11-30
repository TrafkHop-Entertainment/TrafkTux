#!/usr/bin/env bash
# HyprpmCheck.sh   (Ziel: /usr/local/lib/trafktux/HyprpmCheck.sh, Modus 0755)
#
# Laeuft EINMAL pro Login, NACH dem Laden der Plugins (siehe Autostart.lua), und
# meldet hoechstens EINE Benachrichtigung, wenn ein in hyprpm AKTIVIERTES Plugin
# nicht geladen ist.
#
# Ersetzt die "nicht geladen"-Meldungen aus Plugins.lua. Die wurden bei jedem
# Einlesen der Config ausgewertet, auch bevor hyprpm die Plugins geladen hatte,
# und logen deshalb (und kamen bei jedem hyprctl reload erneut).
#
# Plugins, die HyprpmSync.sh entfernt hat, sind in hyprpm nicht mehr aktiviert
# und werden hier bewusst NICHT gemeldet: dafuer hat HyprpmSync.sh schon eine
# eigene Meldung gebracht.
#
# Gemeldet wird nur, wenn tatsaechlich weniger Plugins laufen als aktiviert sind.
# Weicht nur der Name ab (hyprpm-Name != Plugin-Name), aber es laufen alle, gibt
# es keine Meldung.
#
# Aufruf (aus der Hyprland-Session):   HyprpmCheck.sh
# Abschalten der Meldung: TRAFKTUX_OPTIONAL_NOTIFY=0
# Log: ~/.local/state/TrafkTux/HyprpmCheck.log

set -uo pipefail

STATE_DIR="${XDG_STATE_HOME:-${HOME}/.local/state}/TrafkTux"
LOG_FILE="${STATE_DIR}/HyprpmCheck.log"
FIRST_DELAY="${TRAFKTUX_PLUGINCHECK_DELAY:-4}"
RETRY_DELAY="${TRAFKTUX_PLUGINCHECK_RETRY:-8}"
mkdir -p "${STATE_DIR}"

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*" >>"${LOG_FILE}"; }

command -v hyprpm >/dev/null 2>&1 || exit 0
command -v hyprctl >/dev/null 2>&1 || exit 0

strip_ansi() { sed -e 's/\x1b\[[0-9;?]*[a-zA-Z]//g' -e 's/\r/\n/g'; }

ENABLED=()
LOADED_TEXT=""
LOADED_COUNT=0
MISSING=()

# Liest hyprpm list und hyprctl plugin list und fuellt ENABLED / LOADED_* / MISSING
evaluate() {
    local listed line current="" p
    ENABLED=()
    MISSING=()

    listed="$(hyprpm list 2>/dev/null | strip_ansi)"
    LOADED_TEXT="$(hyprctl plugin list 2>/dev/null | strip_ansi)"

    while IFS= read -r line; do
        if [[ "${line}" =~ Plugin[[:space:]]+([^[:space:]]+) ]]; then
            current="${BASH_REMATCH[1]}"
        elif [[ "${line}" =~ enabled:[[:space:]]*true ]] && [[ -n "${current}" ]]; then
            ENABLED+=("${current}")
            current=""
        fi
    done <<<"${listed}"

    LOADED_COUNT="$(grep -ciE '^[[:space:]]*Plugin[[:space:]]' <<<"${LOADED_TEXT}" || true)"

    for p in "${ENABLED[@]}"; do
        grep -qiF -- "${p}" <<<"${LOADED_TEXT}" || MISSING+=("${p}")
    done
}

problem() {
    ((${#ENABLED[@]})) && ((${#MISSING[@]})) && ((LOADED_COUNT < ${#ENABLED[@]}))
}

sleep "${FIRST_DELAY}"
evaluate

# Das Laden kann etwas hinterherhinken: einmal nach kurzer Pause neu pruefen,
# bevor etwas gemeldet wird.
if problem; then
    log "Erste Pruefung: fehlt: ${MISSING[*]} (aktiviert=${#ENABLED[@]}, geladen=${LOADED_COUNT}), pruefe erneut."
    sleep "${RETRY_DELAY}"
    evaluate
fi

if ! problem; then
    log "In Ordnung: aktiviert=${#ENABLED[@]}, geladen=${LOADED_COUNT}."
    exit 0
fi

msg="Plugins nicht geladen: ${MISSING[*]}"
for p in "${MISSING[@]}"; do
    [[ "${p,,}" == "hyprgrass" ]] && msg="${msg} (Touch-Gesten deaktiviert)"
done
msg="${msg} - siehe: hyprctl plugin list"
log "${msg}"

if [[ "${TRAFKTUX_OPTIONAL_NOTIFY:-1}" == "1" ]] && command -v notify-send >/dev/null 2>&1; then
    notify-send -u critical "Hyprland" "${msg}" 2>>"${LOG_FILE}" || true
fi
exit 0
