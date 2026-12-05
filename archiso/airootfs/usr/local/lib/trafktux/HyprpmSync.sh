#!/usr/bin/env bash
# HyprpmSync.sh   (Ziel: /usr/local/lib/trafktux/HyprpmSync.sh, Modus 0755)
#
# Baut die Hyprland-Plugins aus /usr/share/trafktux/HyprpmPlugins.conf gegen die
# LAUFENDE Hyprland-Version neu auf. Was nicht baut oder sich nicht aktivieren
# laesst, wird entfernt (hyprpm remove, nicht nur deaktiviert). Was geht, bleibt.
#
# Ablauf:
#   1) hyprpm update            baut alle registrierten Repos neu
#   2) Repos, die dabei scheitern, werden entfernt und das Update wiederholt,
#                               bis es durchlaeuft (sonst laedt Hyprland nach
#                               einer ABI-Aenderung gar keine Plugins)
#   3) hyprpm add               fuer alle Repos der Liste (holt auch frueher
#                               entfernte Repos zurueck, sobald sie wieder bauen)
#   4) hyprpm enable            jedes Plugin; scheitert eines, fliegt das Repo raus
#   5) hyprpm reload            laedt die aktiven Plugins in die laufende Session
#
# WICHTIG: hyprpm baut immer gegen das LAUFENDE Hyprland. Nach einem Hyprland-
# Update muss man sich also erst neu anmelden, bevor dieses Skript sinnvoll ist.
# Genau das erledigt --auto: OptionalSync.sh --watch ruft es beim Login auf.
#
# Aufruf (innerhalb der Hyprland-Session, als normaler Benutzer):
#   HyprpmSync.sh --now    sofort alles neu aufbauen
#   HyprpmSync.sh --auto   nur wenn sich die laufende Hyprland-Version seit dem
#                          letzten Lauf geaendert hat, oder wenn entfernte Plugins
#                          mehr als 24 h her sind (dann Neuversuch)
#   HyprpmSync.sh --clear-error   blendet die rote Hyprland-Fehlerleiste aus
#
# Wrapper: /usr/local/bin/hyprpm leitet ein nacktes "hyprpm update" auf --now um.
#
# Fehlerleiste: Verweist die Hyprland-Config auf ein entferntes Plugin, zeigt
# Hyprland beim Start und nach jedem Config-Reload einen Fehler. Sobald ein Plugin
# entfernt wurde, ruft das Skript deshalb "hyprctl seterror disable" auf (zur Not "false"): am Ende
# jedes Laufs und bei jedem Login. Das blendet die Leiste GENERELL aus, also auch
# echte Config-Fehler. Nach einem manuellen Reload: --clear-error.
#
# Das Skript ruft immer das ECHTE hyprpm auf (/usr/bin/hyprpm), nie den Wrapper
# /usr/local/bin/hyprpm, der "hyprpm update" auf dieses Skript umleitet.
#
# sudo: hyprpm fragt bei jedem Befehl nach dem Passwort und verwirft das Ticket
# danach (sudo -k). Das Skript schaltet dafuer einen sudo-Stellvertreter vor
# (siehe ensure_sudo), sodass im Terminal EINE Eingabe pro Lauf reicht. Ohne Terminal (Autostart) braucht es
# ein bereits gueltiges Ticket oder sudo ohne Passwort, sonst passiert nichts
# (es wird nie etwas entfernt, wenn der Grund unklar ist).
#
# Log: ~/.local/state/TrafkTux/HyprpmSync.log

set -uo pipefail

CONF="${TRAFKTUX_HYPRPM_CONF:-/usr/share/trafktux/HyprpmPlugins.conf}"
STATE_DIR="${XDG_STATE_HOME:-${HOME}/.local/state}/TrafkTux"
LOG_FILE="${STATE_DIR}/HyprpmSync.log"
STAMP_FILE="${STATE_DIR}/HyprpmSync.hyprland"   # Hyprland-Version des letzten Laufs
REMOVED_FILE="${STATE_DIR}/HyprpmSync.removed"  # Repos, die zuletzt nicht gingen
NOTIFIED_FILE="${STATE_DIR}/HyprpmSync.notified" # Hyprland-Version, fuer die schon "bitte hyprpm update" gemeldet wurde
RUNTIME_DIR="${XDG_RUNTIME_DIR:-/tmp}"
RETRY_MINUTES=1440

mkdir -p "${STATE_DIR}"

# Echtes hyprpm (der Wrapper in /usr/local/bin wuerde "update" wieder hierher
# umleiten). RAW=1 ist zusaetzliche Sicherheit gegen eine Endlosschleife.
export TRAFKTUX_HYPRPM_RAW=1
HYPRPM_BIN="${TRAFKTUX_HYPRPM_REAL:-/usr/bin/hyprpm}"
[[ -x "${HYPRPM_BIN}" ]] || HYPRPM_BIN="$(command -v hyprpm || true)"

REPO_URLS=()
declare -A REPO_PLUGINS=()
declare -A REMOVED=()
declare -A REPO_REV=()   # optional festgenagelter Commit je Repo (rev=...)
declare -A READD=()      # entfernte Repos, die gleich mit rev=... neu hinzugefuegt werden
declare -A PARTIAL=()    # Repos, bei denen nur ein Teil der Plugins baut
FAILED_PLUGINS=()        # laut hyprpm nicht gebaute Plugins ("Plugin X failed to build")
PARTIAL_PLUGINS=()
declare -A UNCLEAR=()    # Repos, die aus unklarem Grund nicht installiert sind
declare -A ADD_OUT=()    # Ausgabe von "hyprpm add" je Repo
LIST_OUT=""
KEPT=()
HP_RC=0
HP_OUT=""

log() { printf '[%s] %s\n' "$(date +%H:%M:%S)" "$*" | tee -a "${LOG_FILE}"; }

# Kurz und schlicht, nur ASCII. Abschalten: TRAFKTUX_OPTIONAL_NOTIFY=0
NOTIFY_ENABLED="${TRAFKTUX_OPTIONAL_NOTIFY:-1}"
notify() {
    [[ "${NOTIFY_ENABLED}" == "1" ]] || return 0
    command -v notify-send >/dev/null 2>&1 || return 0
    notify-send "$1" "${2:-}" 2>>"${LOG_FILE}" || true
    return 0
}

# hyprpm-Aufrufe: die Ausgabe von hyprpm wird LIVE im Terminal gezeigt (und
# zusaetzlich ohne Farbcodes ins Log geschrieben). Ergebnis in HP_RC / HP_OUT.
#   hp       normaler Aufruf (stdin bleibt das Terminal, Rueckfragen sind sichtbar)
#   hp_yes   beantwortet Rueckfragen automatisch mit "ja" (nur fuer add/remove;
#            NICHT fuer update/enable, damit stdin nie fremd belegt wird)
hp_collect() {
    HP_OUT="$(sed -e 's/\x1b\[[0-9;?]*[a-zA-Z]//g' -e 's/\r/\n/g' "$1")"
    rm -f "$1"
    printf '%s\n' "${HP_OUT}" >>"${LOG_FILE}"
}

hp() {
    local out
    out="$(mktemp)"
    "${HYPRPM_BIN}" "$@" 2>&1 | tee "${out}"
    HP_RC="${PIPESTATUS[0]}"
    hp_collect "${out}"
    return 0
}

hp_yes() {
    local out
    out="$(mktemp)"
    yes 2>/dev/null | "${HYPRPM_BIN}" "$@" 2>&1 | tee "${out}"
    HP_RC="${PIPESTATUS[1]}"
    hp_collect "${out}"
    return 0
}

# hyprpm ruft intern sudo auf (Header installieren, Cache beschreiben). Ohne
# gueltiges sudo-Ticket scheitert das mitten im Lauf und sieht aus wie ein
# kaputtes Plugin. Darum vorher sicherstellen, dass sudo ohne Rueckfrage geht.
# hyprpm fragt bei JEDEM Befehl nach dem sudo-Passwort ("sudo echo hyprland") und
# verwirft am Ende jedes Befehls das Ticket per "sudo -k". Ein warmes Ticket hilft
# deshalb nichts. Loesung: hyprpm sucht sudo im PATH. Fuer die Dauer dieses Laufs
# liegt ein kleiner sudo-Stellvertreter vorn im PATH, der NUR das nackte "sudo -k"
# ignoriert und alles andere ans echte sudo weitergibt. So reicht EINE Eingabe pro
# Lauf. Am Ende verwirft das Skript das Ticket selbst (wie hyprpm es taete).
SUDO_KEEPALIVE=""
SHIM_DIR=""

cleanup() {
    [[ -n "${SUDO_KEEPALIVE}" ]] && kill "${SUDO_KEEPALIVE}" 2>/dev/null
    if [[ -n "${SHIM_DIR}" ]]; then
        rm -rf "${SHIM_DIR}"
        sudo -k 2>/dev/null || true
    fi
    return 0
}

setup_sudo_shim() {
    local real
    real="$(command -v sudo || true)"
    [[ -n "${real}" ]] || return 0
    SHIM_DIR="$(mktemp -d)"
    {
        echo '#!/bin/sh'
        echo '# TrafkTux: ignoriert nur das nackte "sudo -k" von hyprpm'
        echo 'if [ "$#" -eq 1 ] && [ "$1" = "-k" ]; then exit 0; fi'
        printf 'exec "%s" "$@"\n' "${real}"
    } >"${SHIM_DIR}/sudo"
    chmod 755 "${SHIM_DIR}/sudo"
    export PATH="${SHIM_DIR}:${PATH}"
}

start_sudo_keepalive() {
    ( while true; do sleep 30; sudo -n -v 2>/dev/null || exit 0; done ) &
    SUDO_KEEPALIVE=$!
}

ensure_sudo() {
    if sudo -n true 2>/dev/null; then
        [[ -t 0 && -t 1 ]] && start_sudo_keepalive
        setup_sudo_shim
        return 0
    fi
    if [[ -t 0 && -t 1 ]]; then
        log "sudo-Passwort wird fuer hyprpm gebraucht (einmal pro Lauf)."
        sudo -v || return 2
        start_sudo_keepalive
        setup_sudo_shim
        return 0
    fi
    return 1
}

# Rote Fehlerleiste von Hyprland ausblenden (wird bei jedem Config-Reload neu gesetzt)
# Erst die dokumentierte Form "disable"; meldet hyprctl dabei etwas anderes als
# "ok", wird zusaetzlich "false" probiert (raeumt die Leiste nachweislich auch weg).
clear_error() {
    local out
    out="$(hyprctl seterror disable 2>&1 || true)"
    [[ "${out}" == ok* ]] || hyprctl seterror false >/dev/null 2>&1 || true
}

hypr_key() { hyprctl version 2>/dev/null | sed -n '1p'; }

wait_for_hyprland() {
    local i
    for i in $(seq 1 30); do
        [[ -n "$(hypr_key)" ]] && return 0
        sleep 2
    done
    return 1
}

network_ok() {
    if command -v nm-online >/dev/null 2>&1; then
        nm-online -q -t 30 || return 1
    fi
    curl -fsSI --max-time 15 https://github.com >/dev/null 2>&1
}

load_conf() {
    local url rest rev
    [[ -f "${CONF}" ]] || { log "Plugin-Liste fehlt: ${CONF}"; return 1; }
    while read -r url rest; do
        [[ -z "${url}" || "${url}" == \#* ]] && continue
        rev=""
        if [[ "${rest}" == rev=* ]]; then
            rev="${rest%% *}"
            rev="${rev#rev=}"
            if [[ "${rest}" == *" "* ]]; then rest="${rest#* }"; else rest=""; fi
        fi
        [[ -n "${rest}" ]] || { log "Keine Plugins bei ${url}, uebersprungen."; continue; }
        REPO_URLS+=("${url}")
        REPO_PLUGINS["${url}"]="${rest}"
        [[ -n "${rev}" ]] && REPO_REV["${url}"]="${rev}"
    done < "${CONF}"
    ((${#REPO_URLS[@]})) || { log "Plugin-Liste ist leer."; return 1; }
}

# Passt der von hyprpm gemeldete Name zu einem Repo der Liste?
# (Repo-Name = Ende der URL, oder einer der Plugin-Namen)
repo_matches() {
    local url="$1" name="${2,,}" base p
    base="${url##*/}"; base="${base%.git}"
    [[ "${base,,}" == "${name}" ]] && return 0
    for p in ${REPO_PLUGINS[${url}]}; do
        [[ "${p,,}" == "${name}" ]] && return 0
    done
    return 1
}

# Hat hyprpm fuer dieses Repo wirklich einen BAUFEHLER gemeldet? Nur dann darf es
# entfernt werden. Scheitert ein Update aus anderem Grund (sudo, Netz, Header),
# wird NICHTS entfernt. Liest HP_OUT.
#   $1 = Repo-Name laut hyprpm (aus "failed to update the following repositories")
build_failure_evidence() {
    local name="$1" url p
    grep -qiF "updated ${name}, but some plugins failed to build" <<<"${HP_OUT}" && return 0
    for url in "${REPO_URLS[@]}"; do
        repo_matches "${url}" "${name}" || continue
        for p in ${REPO_PLUGINS[${url}]}; do
            grep -qiF "Plugin ${p} failed to build" <<<"${HP_OUT}" && return 0
        done
    done
    return 1
}

# Sind alle Plugins dieses Repos laut "hyprpm list" schon registriert?
plugins_registered() {
    local url="$1" p
    [[ -n "${LIST_OUT}" ]] || return 1
    for p in ${REPO_PLUGINS[${url}]}; do
        grep -qiE "Plugin ${p}[[:space:]]*$" <<<"${LIST_OUT}" || return 1
    done
    return 0
}

# hyprpm add, bei festgenageltem Repo mit Commit
add_repo() {
    local u="$1"
    if [[ -n "${REPO_REV[${u}]:-}" ]]; then
        log "(festgenagelt auf ${REPO_REV[${u}]:0:9})"
        hp_yes add "${u}" "${REPO_REV[${u}]}"
    else
        hp_yes add "${u}"
    fi
}

# Merkt sich alle Plugins, fuer die hyprpm "Plugin X failed to build" gemeldet hat
collect_failed_plugins() {
    local l
    while IFS= read -r l; do
        if [[ "${l}" =~ Plugin[[:space:]]+([^[:space:]]+)[[:space:]]+failed[[:space:]]+to[[:space:]]+build ]]; then
            FAILED_PLUGINS+=("${BASH_REMATCH[1]}")
        fi
    done <<<"$1"
}

# Entfernt die Plugins eines Repos aus FAILED_PLUGINS (z.B. weil es gleich neu gebaut wird)
forget_failed_for_repo() {
    local u="$1" f p keep=()
    for f in "${FAILED_PLUGINS[@]+"${FAILED_PLUGINS[@]}"}"; do
        local drop=0
        for p in ${REPO_PLUGINS[${u}]}; do
            [[ "${f,,}" == "${p,,}" ]] && drop=1
        done
        ((drop)) || keep+=("${f}")
    done
    FAILED_PLUGINS=("${keep[@]+"${keep[@]}"}")
}

plugin_failed() {
    local f
    for f in "${FAILED_PLUGINS[@]+"${FAILED_PLUGINS[@]}"}"; do
        [[ "${f,,}" == "${1,,}" ]] && return 0
    done
    return 1
}

remove_repo() {
    log "Entferne ${1}"
    hp_yes remove "$1"
}

enable_plugin() {
    hp enable "$1"
    ((HP_RC == 0)) && return 0
    grep -qi 'already' <<<"${HP_OUT}" && return 0
    return 1
}

sync_plugins() {
    wait_for_hyprland || { log "Es laeuft kein Hyprland. Das Skript muss in der Session laufen."; return 1; }
    load_conf || return 1
    network_ok || { log "Kein Netz, nichts geaendert."; notify "Hyprland Plugins" "Kein Internet"; return 1; }
    local sudo_rc=0
    ensure_sudo || sudo_rc=$?
    if ((sudo_rc == 2)); then
        log "sudo-Anmeldung fehlgeschlagen (Passwort falsch oder Zeitueberschreitung). Nichts geaendert."
        notify "Hyprland Plugins" "sudo-Anmeldung fehlgeschlagen"
        return 1
    elif ((sudo_rc != 0)); then
        log "hyprpm braucht sudo, und es gibt weder ein gueltiges Ticket noch ein Terminal. Nichts geaendert."
        log "Bitte 'hyprpm update' im Terminal starten."
        notify "Hyprland Plugins" "sudo noetig, hyprpm update im Terminal starten"
        return 1
    fi

    local key
    key="$(hypr_key)"
    log "Laufendes Hyprland: ${key}"
    notify "Hyprland Plugins" "Bauen laeuft"

    # 1) + 2) alles Registrierte neu bauen; gescheiterte Repos entfernen und
    # wiederholen. Nach einer ABI-Aenderung laedt Hyprland KEIN Plugin, solange
    # nicht jedes registrierte Repo erfolgreich aktualisiert wurde. Darum wird
    # so lange entfernt und neu aktualisiert, bis hyprpm update durchlaeuft.
    local names=() name url matched attempt fail_line
    for attempt in 1 2 3 4; do
        log "hyprpm update (Versuch ${attempt})"
        hp update
        ((HP_RC == 0)) && break

        fail_line="$(grep -E 'failed to update the following repositories:' <<<"${HP_OUT}" | tail -n1 || true)"
        if [[ -z "${fail_line}" ]]; then
            # Unbekannter Fehler (z.B. Header nicht ladbar): nichts anfassen
            log "hyprpm update fehlgeschlagen, Grund unklar. Es wurde NICHTS weiter entfernt."
            notify "Hyprland Plugins" "Fehlgeschlagen, siehe Log"
            return 1
        fi
        if ((attempt == 4)); then
            log "hyprpm update wird auch nach mehreren Entfernungen nicht sauber, Abbruch."
            notify "Hyprland Plugins" "Fehlgeschlagen, siehe Log"
            return 1
        fi

        fail_line="${fail_line#*: }"
        fail_line="${fail_line//,/ }"
        names=()
        read -r -a names <<<"${fail_line}"

        # Nur entfernen, wenn fuer JEDES gescheiterte Repo ein Baufehler gemeldet
        # wurde. Sonst ist es ein Umgebungsproblem: nichts anfassen.
        local unclear=()
        for name in "${names[@]}"; do
            build_failure_evidence "${name}" || unclear+=("${name}")
        done
        if ((${#unclear[@]})); then
            log "Update scheitert ohne gemeldeten Baufehler bei: ${unclear[*]}"
            log "Das sieht nach sudo/Netz/Header aus, nicht nach kaputten Plugins. Es wurde NICHTS entfernt."
            notify "Hyprland Plugins" "Fehlgeschlagen, siehe Log"
            return 1
        fi

        # Hyprland laedt nach einer ABI-Aenderung KEIN Plugin, solange ein Repo
        # scheitert ("no plugins will be loaded until every repository updates
        # successfully"). NUR dann muss das scheiternde Repo raus. Ohne ABI-Aenderung
        # laedt hyprpm die Plugins, die gebaut haben (z.B. hyprfocus), und nur die
        # nicht gebauten fehlen: dann bleibt das Repo, und es wird nichts geloescht.
        if ! grep -qi 'no plugins will be loaded' <<<"${HP_OUT}"; then
            collect_failed_plugins "${HP_OUT}"
            # Ein festgenageltes Repo (rev=...), das noch NICHT auf diesem Commit
            # registriert ist (alte Installation, steht auf dem neuesten Stand), wird
            # entfernt und gleich mit dem Commit neu hinzugefuegt.
            for name in "${names[@]}"; do
                for url in "${REPO_URLS[@]}"; do
                    repo_matches "${url}" "${name}" || continue
                    if [[ -n "${REPO_REV[${url}]:-}" ]] && ! grep -qF "${REPO_REV[${url}]}" <<<"${HP_OUT}"; then
                        log "${url##*/} steht nicht auf dem festgenagelten Commit, wird neu hinzugefuegt."
                        remove_repo "${url}"
                        REMOVED["${url}"]=1
                        READD["${url}"]=1
                        forget_failed_for_repo "${url}"
                    fi
                    break
                done
            done
            log "Teilweise nicht gebaut (Repo bleibt, der Rest laeuft): ${FAILED_PLUGINS[*]:-}"
            break
        fi

        for name in "${names[@]}"; do
            matched=0
            for url in "${REPO_URLS[@]}"; do
                if repo_matches "${url}" "${name}"; then
                    remove_repo "${url}"
                    REMOVED["${url}"]=1
                    # Festgenagelte Repos gleich mit dem Commit neu hinzufuegen, falls
                    # der gescheiterte Lauf nicht schon auf diesem Commit war
                    if [[ -n "${REPO_REV[${url}]:-}" ]] && ! grep -qF "${REPO_REV[${url}]}" <<<"${HP_OUT}"; then
                        READD["${url}"]=1
                    fi
                    matched=1
                    break
                fi
            done
            if ((!matched)); then
                log "Repo ${name} (nicht in der Liste) ging nicht, entferne es."
                remove_repo "${name}"
            fi
        done
    done

    # 3) Repos der Liste hinzufuegen, die noch nicht registriert sind (frueher
    #    entfernte kommen so zurueck, sobald sie wieder bauen). Schon registrierte
    #    wurden oben von hyprpm update neu gebaut und werden uebersprungen.
    LIST_OUT="$("${HYPRPM_BIN}" list 2>&1 | sed -e 's/\x1b\[[0-9;?]*[a-zA-Z]//g' || true)"
    for url in "${REPO_URLS[@]}"; do
        if [[ -n "${REMOVED[${url}]:-}" ]]; then
            [[ -n "${READD[${url}]:-}" ]] || continue
            unset 'REMOVED[$url]'
        elif plugins_registered "${url}"; then
            log "bereits installiert: ${url##*/}"
            continue
        fi
        log "hyprpm add ${url}"
        add_repo "${url}"
        ADD_OUT["${url}"]="${HP_OUT}"
    done

    # 4) Plugins aktivieren.
    #    Nicht gebaute Plugins (laut hyprpm "failed to build") werden uebersprungen,
    #    die anderen des Repos laufen weiter. Baut KEIN Plugin des Repos, wird das
    #    Repo entfernt. Scheitert das Aktivieren aus unklarem Grund (z.B. sudo/Netz
    #    beim Installieren), wird einmal neu installiert und sonst NICHTS entfernt.
    local plugin
    EN_OK=0; EN_SKIP=0; EN_FAIL=0
    enable_all() {
        local u="$1" pl
        EN_OK=0; EN_SKIP=0; EN_FAIL=0
        for pl in ${REPO_PLUGINS[${u}]}; do
            if plugin_failed "${pl}"; then
                log "nicht gebaut, uebersprungen: ${pl}"
                PARTIAL_PLUGINS+=("${pl}")
                EN_SKIP=$((EN_SKIP + 1))
            elif enable_plugin "${pl}"; then
                log "aktiv: ${pl}"
                EN_OK=$((EN_OK + 1))
            else
                log "nicht aktivierbar: ${pl}"
                EN_FAIL=$((EN_FAIL + 1))
            fi
        done
    }
    for url in "${REPO_URLS[@]}"; do
        [[ -n "${REMOVED[${url}]:-}" ]] && continue
        collect_failed_plugins "${ADD_OUT[${url}]:-}"
        enable_all "${url}"
        if ((EN_FAIL == 0 && EN_OK > 0)); then
            KEPT+=("${url##*/}")
            ((EN_SKIP)) && PARTIAL["${url}"]=1
        elif ((EN_FAIL == 0)); then
            log "${url##*/}: kein Plugin hat gebaut, Repo wird entfernt."
            remove_repo "${url}"
            REMOVED["${url}"]=1
        else
            log "${url##*/}: Aktivieren ging nicht, versuche die Installation noch einmal."
            add_repo "${url}"
            ADD_OUT["${url}"]="${HP_OUT}"
            collect_failed_plugins "${HP_OUT}"
            enable_all "${url}"
            if ((EN_FAIL == 0 && EN_OK > 0)); then
                KEPT+=("${url##*/}")
                ((EN_SKIP)) && PARTIAL["${url}"]=1
            elif ((EN_FAIL == 0)); then
                remove_repo "${url}"
                REMOVED["${url}"]=1
            else
                log "${url##*/}: Installation ging aus unklarem Grund nicht (siehe Log). Nichts entfernt."
                UNCLEAR["${url}"]=1
            fi
        fi
    done

    # 5) in die laufende Session laden
    log "hyprpm reload"
    hp reload -n

    # Merken, was los war (entfernte, teilweise gebaute und nicht installierte Repos
    # werden spaeter beim Login nach 24 h erneut versucht)
    local removed_names=() unclear_names=() partial_names=()
    : > "${REMOVED_FILE}"
    for url in "${REPO_URLS[@]}"; do
        if [[ -n "${REMOVED[${url}]:-}" ]]; then
            removed_names+=("${url##*/}")
            echo "${url}" >> "${REMOVED_FILE}"
        elif [[ -n "${UNCLEAR[${url}]:-}" ]]; then
            unclear_names+=("${url##*/}")
            echo "${url}" >> "${REMOVED_FILE}"
        elif [[ -n "${PARTIAL[${url}]:-}" ]]; then
            partial_names+=("${url##*/}")
            echo "${url}" >> "${REMOVED_FILE}"
        fi
    done
    echo "${key}" > "${STAMP_FILE}"

    log "Behalten: ${KEPT[*]:-nichts}"
    if ((${#removed_names[@]})); then
        log "Entfernt (kein Plugin baut auf dieser Hyprland-Version): ${removed_names[*]}"
    fi
    if ((${#partial_names[@]})); then
        log "Teilweise (Rest laeuft): ${partial_names[*]}, nicht gebaut: ${PARTIAL_PLUGINS[*]}"
    fi
    if ((${#unclear_names[@]})); then
        log "Nicht installiert (Grund unklar, siehe Log): ${unclear_names[*]}"
    fi
    if ((${#removed_names[@]})); then
        notify "Hyprland Plugins" "Entfernt: ${removed_names[*]}"
        clear_error
    elif ((${#partial_names[@]})); then
        notify "Hyprland Plugins" "Nicht gebaut: ${PARTIAL_PLUGINS[*]}"
        clear_error
    elif ((${#unclear_names[@]})); then
        notify "Hyprland Plugins" "Nicht installiert: ${unclear_names[*]}"
        clear_error
    else
        log "Alle Plugins aktiv."
        notify "Hyprland Plugins" "Fertig"
    fi
    return 0
}

auto_needed() {
    local key stamp
    key="$(hypr_key)"
    [[ -n "${key}" ]] || return 1

    # Erster Lauf ueberhaupt: den vorhandenen Zustand als passend annehmen
    # (ISO/aktuelles System) und nur die Version merken.
    if [[ ! -f "${STAMP_FILE}" ]]; then
        echo "${key}" > "${STAMP_FILE}"
        return 1
    fi

    stamp="$(cat "${STAMP_FILE}" 2>/dev/null || true)"
    [[ "${key}" != "${stamp}" ]] && return 0

    # Gleiche Version, aber es fehlen Plugins: gelegentlich neu versuchen
    if [[ -s "${REMOVED_FILE}" ]] \
        && [[ -n "$(find "${STAMP_FILE}" -mmin "+${RETRY_MINUTES}" 2>/dev/null)" ]]; then
        return 0
    fi
    return 1
}

main() {
    trap cleanup EXIT
    exec 7>"${RUNTIME_DIR}/TrafkTuxHyprpmSync.lock"
    case "${1:---now}" in
        --now)
            flock -w 3600 7 || exit 1
            sync_plugins
            ;;
        --auto)
            flock -n 7 || exit 0
            wait_for_hyprland || exit 0
            # Fehlerleiste wegen entfernter Plugins bei jedem Login wegraeumen
            if [[ -s "${REMOVED_FILE}" ]]; then
                sleep 3
                clear_error
            fi
            auto_needed || exit 0

            # Im Autostart gibt es kein Terminal, also kein sudo-Passwort. Dann kann
            # dieser Lauf nichts tun. Nicht bei JEDEM Login erneut versuchen und melden
            # (der Zeitstempel wird ja nie aufgefrischt): nur wenn sich die Hyprland-
            # Version geaendert hat, und dann nur EINMAL pro Version einen Hinweis.
            if ! sudo -n true 2>/dev/null; then
                local akey astamp anotified
                akey="$(hypr_key)"
                astamp="$(cat "${STAMP_FILE}" 2>/dev/null || true)"
                anotified="$(cat "${NOTIFIED_FILE}" 2>/dev/null || true)"
                if [[ "${akey}" != "${astamp}" && "${akey}" != "${anotified}" ]]; then
                    log "Hyprland-Version hat sich geaendert, hyprpm braucht aber das sudo-Passwort: bitte 'hyprpm update' im Terminal starten."
                    notify "Hyprland Plugins" "Hyprland aktualisiert: hyprpm update im Terminal starten"
                    echo "${akey}" > "${NOTIFIED_FILE}"
                fi
                exit 0
            fi
            # Nicht parallel zum Plugin-Laden aus Autostart.lua (hyprpm reload +
            # hyprctl reload + HyprpmCheck.sh): zwei hyprpm-Prozesse, die gleichzeitig
            # Plugins laden/entladen, koennen Hyprland zum Absturz bringen.
            for _i in $(seq 1 30); do
                [[ -e "${RUNTIME_DIR}/trafktux-hyprpm-load.${HYPRLAND_INSTANCE_SIGNATURE:-none}" ]] && break
                sleep 2
            done
            sleep 20
            if command -v nm-online >/dev/null 2>&1 && ! nm-online -q -t 60; then
                exit 0   # kein Netz beim Login: beim naechsten Mal wieder
            fi
            log "Hyprland-Version hat sich geaendert (oder Neuversuch), baue Plugins neu."
            sync_plugins
            ;;
        --clear-error)
            clear_error
            ;;
        -h|--help)
            sed -n '2,46p' "$0"
            ;;
        *)
            echo "Unbekannte Option: $1 (siehe --help)" >&2
            exit 2
            ;;
    esac
}

main "$@"
