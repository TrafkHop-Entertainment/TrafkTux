/*
 * TrafkPad.c - Controller-Steuerung fuers ganze System (TrafkTux)
 *
 * Verwandelt JEDES angeschlossene Gamepad in eine virtuelle Tastatur + Maus
 * (uinput). Keine App muss etwas davon wissen - fuer Hyprland, Launcher,
 * Widgets, Browser usw. ist es einfach eine normale Tastatur/Maus.
 *
 * Zustaende:
 *   AN  - Pads werden exklusiv abgegriffen (EVIOCGRAB) und in Tastatur/Maus
 *         uebersetzt. Flag-Datei ~/.cache/hypr/controller_mode_active
 *         existiert (Controls.lua liest sie, siehe Controller-Binds dort).
 *   AUS - Pads werden NICHT abgegriffen, nichts wird ausgegeben, Spiele/
 *         Steam sehen die Pads ganz normal. Es wird nur still auf die
 *         Toggle-Kombi gelauscht (Standard: L1+R1+Select+Start 1s halten).
 *
 * Belegung (Standard, siehe build_maps()):
 *   Linker Stick  = W A S D  (Config left_stick = arrows -> Pfeiltasten)
 *   D-Pad         = Pfeiltasten
 *   Rechter Stick = Mauszeiger
 *   A=Space  B=Ctrl  X=Tab  Y=F  L1=Q  R1=E  Start=Enter  Select=Esc
 *   L2=Linksklick  R2=Rechtsklick  R3=Mittelklick  L3=Shift
 *   Modus-Kombi: Tastatur -> Gamepad (Wiimote als virtuelles Gamepad) -> Aus -> Tastatur
 *   HOME gehalten = Ebene 2: Buttons senden F13-F24 (Controls.lua bindet
 *   diese NUR im Controller-Modus), Rechter Stick = Scrollen (4 Richtungen),
 *   Linker Stick = Fenster-Fokus, L2/R2 = Super+Maus (Fenster ziehen/skalieren)
 *
 * Kein systemd: wird aus Autostart.lua gestartet (Watchdog-Loop).
 * Steuerung von aussen:  TrafkPad --ctl toggle|cycle|on|off|mode keyboard|gamepad|off|status|reload|quit
 *
 * Build: gcc -O2 -Wall -Wextra -o TrafkPad TrafkPad.c $(pkg-config --cflags --libs libevdev) -lm
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libevdev/libevdev-uinput.h>
#include <libevdev/libevdev.h>
#include <linux/input-event-codes.h>
#include <linux/input.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_PADS 16
#define PAD_PROTO 10         /* Protokollstand der Socket-Befehle (Widget prueft das) */
#define TICK_MS 8
#define KEYS_USED 256

/* ───────────────────────── Eingaben (abstrakt) ───────────────────────── */
enum {
    I_A, I_B, I_X, I_Y, I_L1, I_R1, I_L2, I_R2, I_SELECT, I_START, I_HOME,
    I_L3, I_R3, I_DU, I_DD, I_DL, I_DR, I_SLU, I_SLD, I_SLL, I_SLR,
    I_E1, I_E2, I_E3, I_E4, I_E5, I_E6, I_E7, I_E8,     /* Zusatztasten des Pads (Paddles, Makros ...), je Geraet aus den Faehigkeiten */
    /* Diagonalen (nur Home-Ebene): keine echten Tasten, sondern Belegungs-Slots. Wird in der Home-Ebene der Stick bzw. das Kreuz
     * schraeg gehalten (zwei Richtungen), loest statt der beiden Einzelrichtungen die Diagonale aus. */
    I_SUL, I_SUR, I_SDR, I_SDL,                         /* linker Stick: oben-links, oben-rechts, unten-rechts, unten-links */
    I_DUL, I_DUR, I_DDR, I_DDL,                         /* Steuerkreuz: dasselbe */
    I_COUNT
};
#define SHIFT_IN I_R3                                   /* Shift-Ebene: Home + R3 (fest, nicht mehr einstellbar) */
#define NEXTRA 8
static const char *INPUT_NAMES[I_COUNT] = {
    "A", "B", "X", "Y", "L1", "R1", "L2", "R2", "SELECT", "START", "HOME",
    "L3", "R3", "DU", "DD", "DL", "DR", "SLU", "SLD", "SLL", "SLR",
    "E1", "E2", "E3", "E4", "E5", "E6", "E7", "E8",
    "SUL", "SUR", "SDR", "SDL", "DUL", "DUR", "DDR", "DDL"
};

typedef struct { uint8_t kind; uint16_t code; uint16_t mod; uint8_t mods; } Action; /* kind: 0 none, 1 key, 2 maus-btn, 3 scroll (code 0 hoch,1 runter,2 links,3 rechts); mods: Bit0 Shift, 1 Strg, 2 Alt, 3 Super */
#define NOACT      ((Action){0, 0, 0, 0})
#define K(c)       ((Action){1, (c), 0, 0})
#define KM(m, c)   ((Action){1, (c), (m), 0})
#define MB(c)      ((Action){2, (c), 0, 0})
#define MBM(m, c)  ((Action){2, (c), (m), 0})

typedef struct {
    bool enabled, start_active, left_wasd, swap_ab, swap_xy, swap_dpad, mouse_left, rumble, notify, sounds, scroll_invert;
    float stick_thr, mouse_dz, mouse_speed, mouse_curve, scroll_speed;
    unsigned combo_mask;
    int combo_hold_ms, combo_grace_ms;
    /* Achsen-/Tasten-Zuordnung: -2 = automatisch, -1 = keine, sonst evdev-Code */
    int ov_rx, ov_ry, ov_l2, ov_r2, home_btn, home_release_ms;
    bool debug, home_tap;
    char layout[48];                          /* aktives Layout: layouts/<name>.conf (Ueberschreibungen der Standardbelegung) */
    int stick_base, stick_home;               /* Maus-Stick: 0 aus, 1 Maus, 2 Scrollen (ohne / mit Home) */
    float wii_edge;                                             /* Randbereich der Kamera (Anteil), der als Bildschirmrand gilt */
    int diag_grace_ms;                                          /* Home-Ebene: so lange warten, ob aus zwei Richtungen eine Diagonale wird (0 = aus) */
    bool gp_dpad_stick;                                         /* Gamepad-Modus, Wiimote seitlich: Kreuz = linker Stick statt Kreuz */
    bool wii_rumble;                                            /* Rumble auch an der Wiimote (in einem Kindprozess, siehe rumble_async) */
    bool wii_roll;                                              /* Drehung der Wiimote (Rollwinkel aus den zwei IR-Punkten) ausgleichen */
    bool wii_pointer, wii_flip_x, wii_flip_y, wii_nun_flip_y;   /* Wiimote: IR-Zeiger, Achsen-Spiegelung */
    float wii_tau;                            /* Glaettung 1..4 -> Zeitkonstante in s (gross = traege) */
    int wii_mode, wii_alt_mode;               /* 0 absolut, 1 relativ (Delta), 2 Joystick (Abstand zur Mitte) */
    float wii_rel_scale;                      /* relativ: Pixel pro ganzer Bildschirmbreite */
    bool jc_dual;                             /* Joy-Con: true = L+R zu EINEM Pad verschmelzen (Dual), false = jeder Joy-Con einzeln (Spieler 1/2) */
    int jc_gyro;                              /* Gyro-Zeiger: 0 aus, 1 nur solange die Zielen-Taste gehalten wird, 2 immer */
    int jc_gyro_src;                          /* Dual: welcher Joy-Con zeigt: 0 rechts, 1 links (einzeln: jeder seinen eigenen) */
    int jc_gyro_btn;                          /* Zielen-Taste (logischer Eingang): kurz = normale Taste, gehalten = Zielen */
    int jc_aim_ms;                            /* ab dieser Haltedauer gilt es als Zielen statt als Tippen; 0 = reine Zielen-Taste */
    bool jc_roll_learn;                       /* Rollachse aus dem Rollen lernen */
    float jc_roll_gate, jc_roll_angle;        /* Roll-Sperre: ab dieser Drehrate (Grad/s) um die Zeigeachse; 0 = aus / Achsabweichung (Grad), die noch als Rollen zaehlt */
    int jc_layout;                            /* einzelner Joy-Con: 0 horizontal, 1 horizontal gedreht, 2 vertikal */
    float jc_gyro_sens;                       /* Pixel pro Grad */
    bool jc_gyro_flip_x, jc_gyro_flip_y;
    unsigned jc_combo_mask;                   /* einzelner Joy-Con: Kombi Modus-Wechsel (Standard SL+SR) */
    unsigned wii_combo_mask, wii_mode_mask;   /* Wiimote: Kombi AN/AUS, Kombi Zeigermodus (Bits = interne Eingaben) */
    int wii_mode_hold_ms;
    bool wii_area_active;                     /* Zeigerbereich folgt dem fokussierten Monitor (aktiver Workspace) */
    char wii_cur[64];                         /* beim Speichern fokussierter Monitor (Startwert fuer 'aktiv') */
    char wii_mons[512];                       /* "NAME x0 y0 x1 y1;NAME2 ..." (Anteile der Gesamtflaeche, vom Widget geschrieben) */
    float wii_x0, wii_y0, wii_x1, wii_y1;     /* Zeigerbereich als Anteil der gesamten Bildflaeche */
} Cfg;

typedef struct Pad {
    int fd;
    struct libevdev *dev;
    char path[300], name[96];
    struct input_absinfo ai[ABS_CNT > 64 ? 64 : ABS_CNT];
    int extra[NEXTRA], nextra;     /* evdev-Codes der Zusatztasten -> I_E1.. */
    bool src_btn[I_COUNT], src_abs[I_COUNT], down[I_COUNT];
    bool ignore[I_COUNT];          /* beim Aktivieren schon gehalten */
    bool pending[I_COUNT], swallowed[I_COUNT];
    bool pending_lay[I_COUNT];     /* verzoegerte Taste: Ebene (Home?) zum Zeitpunkt des Drueckens - gilt auch, wenn Home inzwischen los ist */
    int64_t pending_at[I_COUNT];
    Action held[I_COUNT];
    bool held_valid[I_COUNT];
    float lx, ly, rx, ry;
    bool home;
    bool combo_armed, combo_latch, mcombo_armed, mcombo_latch;
    int64_t combo_since, mcombo_since;
    int ff_id;
    int64_t rumble_off_at;         /* wann das Rumble sicher beendet werden muss (0 = keins laeuft) */
    bool ff_ok, grabbed;
    bool home_rel_pending; int64_t home_rel_at;   /* Home-Impulse zusammenfassen (Entprellen) */
    bool home_armed, home_used;     /* Tipp auf Home = naechste Taste kommt aus der Home-Ebene */
    int64_t home_armed_until, home_down_at;
    bool ax_set;
    int ax[4];                     /* rechter Stick X/Y, L2-/R2-Achse (-1 = keine) */
    int wii;                       /* 0 normales Pad, 1 Wiimote (Tasten), 2 Nunchuk, 3 IR-Kamera */
    int jc;                        /* 0 kein Joy-Con, 1 Joy-Con (L), 2 Joy-Con (R), 3 IMU-Knoten ("... (IMU)", Gyro/Beschleunigung) */
    int jc_side;                   /* IMU: zu welchem Joy-Con (1 L, 2 R) */
    struct Pad *jcpair;            /* verschmolzen (Dual): der jeweils andere Joy-Con; sonst NULL. L ist das Kern-Pad. */
    float jc_x, jc_y;              /* Joy-Con-Stick roh (fuer das Drehen im Einzelmodus) */
    float im_acc[3], im_up[3], im_f[3], im_rate[3], im_bias[3];   /* IMU: Beschleunigung (G), "oben" (per Gyro nachgefuehrt, per Schwerkraft korrigiert), Zeigerichtung (waagrecht, weltfest), Gyro (Grad/s), Gyro-Ruhewert */
    int64_t im_ts, im_ts_new;      /* IMU: letzter MSC_TIMESTAMP (us) */
    bool im_ok, im_f_ok;           /* IMU: "oben" bzw. Zeigerichtung initialisiert (bleibt danach ueber alle Tastendruecke erhalten) */
    float im_wsum[3], im_wmin[3], im_wmax[3], im_amin[3], im_amax[3];   /* IMU: Messfenster fuer den Gyro-Ruhewert */
    int im_wn, im_cal;             /* IMU: Werte im Fenster / Anzahl uebernommener Ruhefenster */
    float im_vx, im_vy;            /* IMU: Zeigergeschwindigkeit in Pixel pro Sekunde */
    float im_gate, im_gate_hold;   /* IMU: Roll-Sperre (1 = offen, 0 = zu) und Restzeit (s), die sie nach dem Rollen noch zu bleibt */
    int im_pax;                    /* IMU: Haltung des Joy-Con (0 = X zeigt zum Bildschirm: flach gehalten, 1 = -Z zeigt zum Bildschirm: aufrecht gehalten) */
    float im_ax[2][3];             /* IMU: Rollachse je Haltung (Einheitsvektor im Joy-Con-System, zum Bildschirm gerichtet); wird aus dem echten Handgelenk-Rollen gelernt */
    float im_yax[3];               /* IMU: Achse fuer waagrechte Zeigerbewegung (Gieren), stetig nachgefuehrt; zeigt "oben" der Welt, wo das moeglich ist */
    float im_env, im_rl;           /* IMU: Huellkurve der Rollrate (Grad/s) und geglaettete Drehrate quer dazu */
    int64_t im_live;               /* IMU: bis wann die Geschwindigkeit gilt */
    int jc_lay;                    /* Joy-Con: Layout, mit dem der Zustand aufgebaut wurde */
    int64_t jc_aim_t0, jc_t0[2];   /* Joy-Con: Zielen-Taste gedrueckt seit / Stick-Mitte: Beginn des Beobachtungsfensters */
    float jc_aim_move, jc_aim_dx, jc_aim_dy;   /* Joy-Con: seit dem Druecken der Zielen-Taste gezeigter Weg (Betrag) und Verschiebung (px) - Tipp-Erkennung + Zuruecknehmen */
    float jc_c[2], jc_lo[2], jc_hi[2];   /* Joy-Con: Stick-Mitte (Drift) + Beobachtungsfenster */
    char uniq[32];                 /* Bluetooth-Adresse: ordnet Nunchuk/IR dem richtigen Wiimote zu */
    int cx, cy;                    /* Nunchuk-Stick: Ruhelage */
} Pad;

/* welche evdev-Achse dient als ... (0 RX, 1 RY, 2 L2, 3 R2) */
static int ax_of(const Pad *p, int which) {
    static const int def[4] = { ABS_RX, ABS_RY, ABS_Z, ABS_RZ };
    return p->ax_set ? p->ax[which] : def[which];
}

static Cfg cfg;
static Action map_base[I_COUNT], map_home[I_COUNT];
static Action wmap_base[I_COUNT], wmap_home[I_COUNT];   /* Wiimote hat eigene Belegung (Layout-Schluessel wbase./whome.) */
static Pad *pads[MAX_PADS];

/* Gamepad-Modus: Ausgaben des virtuellen Gamepads und die Belegung der Wiimote darauf.
 * gmap[mit Nunchuk][Home-Ebene][Eingang] (Layout-Schluessel gside.base./gside.home. = Wiimote seitlich ohne Nunchuk,
 * gnun.base./gnun.home. = mit Nunchuk). */
enum { GO_NONE = 0, GO_A, GO_B, GO_X, GO_Y, GO_LB, GO_RB, GO_LT, GO_RT, GO_BACK, GO_START, GO_GUIDE, GO_L3, GO_R3,
       GO_DU, GO_DD, GO_DL, GO_DR, GO_LSU, GO_LSD, GO_LSL, GO_LSR, GO_RSU, GO_RSD, GO_RSL, GO_RSR, GO_COUNT };
static const char *GO_NAMES[GO_COUNT] = { "none", "a", "b", "x", "y", "lb", "rb", "lt", "rt", "back", "start", "guide", "l3", "r3",
    "up", "down", "left", "right", "ls_up", "ls_down", "ls_left", "ls_right", "rs_up", "rs_down", "rs_left", "rs_right" };
static unsigned char gmap[2][2][I_COUNT];
static int go_by_name(const char *v) {
    for (int i = 0; i < GO_COUNT; i++) if (!strcasecmp(v, GO_NAMES[i])) return i;
    return -1;
}
static struct { bool active, gpad; } g;     /* active = Tastatur/Maus-Modus, gpad = Gamepad-Modus (beides aus = AUS) */

static int64_t (*clock_ms)(void);
static int64_t real_clock_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void logf_(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[TrafkPad] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

/* ───────────────────────────── Ausgabe-Schicht ───────────────────────────── */
#ifdef TRAFKPAD_TEST
static char rec[16384];
static void rec_add(const char *fmt, ...) {
    va_list ap;
    size_t n = strlen(rec);
    va_start(ap, fmt);
    vsnprintf(rec + n, sizeof rec - n, fmt, ap);
    va_end(ap);
}
static void out_key(int code, int val)  { rec_add("K%d=%d ", code, val); }
static void out_btn(int code, int val)  { rec_add("B%d=%d ", code, val); }
static void out_rel(int code, int val)  { rec_add("R%d:%d ", code, val); }
static void out_abs(int code, int val)  { rec_add("A%d:%d ", code, val); }
static void gout_btn(int code, int val) { rec_add("gb%d=%d ", code, val); }
static void gout_abs(int code, int val) { rec_add("ga%d:%d ", code, val); }
#else
static struct libevdev_uinput *ui_kbd, *ui_mouse, *ui_ptr, *ui_gpad;
static void out_key(int code, int val) {
    if (!ui_kbd) return;
    libevdev_uinput_write_event(ui_kbd, EV_KEY, code, val);
    libevdev_uinput_write_event(ui_kbd, EV_SYN, SYN_REPORT, 0);
}
static void out_btn(int code, int val) {
    if (!ui_mouse) return;
    libevdev_uinput_write_event(ui_mouse, EV_KEY, code, val);
    libevdev_uinput_write_event(ui_mouse, EV_SYN, SYN_REPORT, 0);
}
static void out_rel(int code, int val) {
    if (!ui_mouse) return;
    libevdev_uinput_write_event(ui_mouse, EV_REL, code, val);
}
static void out_rel_sync(void) {
    if (ui_mouse) libevdev_uinput_write_event(ui_mouse, EV_SYN, SYN_REPORT, 0);
}
static void out_abs(int code, int val) {
    if (!ui_ptr) return;
    libevdev_uinput_write_event(ui_ptr, EV_ABS, code, val);
}
static void out_abs_sync(void) {
    if (ui_ptr) libevdev_uinput_write_event(ui_ptr, EV_SYN, SYN_REPORT, 0);
}
static void gout_btn(int code, int val) {
    if (!ui_gpad) return;
    libevdev_uinput_write_event(ui_gpad, EV_KEY, code, val);
    libevdev_uinput_write_event(ui_gpad, EV_SYN, SYN_REPORT, 0);
}
static void gout_abs(int code, int val) {
    if (!ui_gpad) return;
    libevdev_uinput_write_event(ui_gpad, EV_ABS, code, val);
    libevdev_uinput_write_event(ui_gpad, EV_SYN, SYN_REPORT, 0);
}
#endif

static int kref[KEYS_USED], bref[3];

static void key_ref(int code, int d) {
    if (code <= 0 || code >= KEYS_USED) return;
    if (d > 0) { if (kref[code]++ == 0) out_key(code, 1); }
    else if (kref[code] > 0 && --kref[code] == 0) out_key(code, 0);
}
static void btn_ref(int code, int d) {
    int i = code - BTN_LEFT;
    if (i < 0 || i > 2) return;
    if (d > 0) { if (bref[i]++ == 0) out_btn(code, 1); }
    else if (bref[i] > 0 && --bref[i] == 0) out_btn(code, 0);
}
static const int MOD_KEYS[4] = { KEY_LEFTSHIFT, KEY_LEFTCTRL, KEY_LEFTALT, KEY_LEFTMETA };
static void apply_action(const Action *a, int d) {
    if (!a->kind || a->kind == 3) return;         /* Scroll-Aktionen laufen im Tick, solange gehalten */
    if (d > 0) {
        if (a->mod) key_ref(a->mod, 1);
        for (int b = 0; b < 4; b++) if (a->mods & (1 << b)) key_ref(MOD_KEYS[b], 1);
        a->kind == 1 ? key_ref(a->code, 1) : btn_ref(a->code, 1);
    } else {
        a->kind == 1 ? key_ref(a->code, -1) : btn_ref(a->code, -1);
        for (int b = 3; b >= 0; b--) if (a->mods & (1 << b)) key_ref(MOD_KEYS[b], -1);
        if (a->mod) key_ref(a->mod, -1);
    }
}
static void release_all_outputs(void) {
    for (int c = 1; c < KEYS_USED; c++) if (kref[c] > 0) { kref[c] = 0; out_key(c, 0); }
    for (int i = 0; i < 3; i++) if (bref[i] > 0) { bref[i] = 0; out_btn(BTN_LEFT + i, 0); }
}

/* ─────────────────────────────── Belegung ─────────────────────────────── */
static void layout_apply(void);
static void build_maps(void) {
    memset(map_base, 0, sizeof map_base);
    memset(map_home, 0, sizeof map_home);
    map_base[I_A] = K(KEY_SPACE);      map_base[I_B] = K(KEY_LEFTCTRL);
    map_base[I_X] = K(KEY_TAB);        map_base[I_Y] = K(KEY_F);
    map_base[I_L1] = K(KEY_Q);         map_base[I_R1] = K(KEY_E);
    map_base[I_L2] = MB(BTN_LEFT);     map_base[I_R2] = MB(BTN_RIGHT);
    map_base[I_SELECT] = K(KEY_ESC);   map_base[I_START] = K(KEY_ENTER);
    map_base[I_L3] = K(KEY_LEFTSHIFT); map_base[I_R3] = MB(BTN_MIDDLE);
    map_base[I_DU] = K(KEY_UP);   map_base[I_DD] = K(KEY_DOWN);
    map_base[I_DL] = K(KEY_LEFT); map_base[I_DR] = K(KEY_RIGHT);
    if (cfg.left_wasd) {
        map_base[I_SLU] = K(KEY_W); map_base[I_SLD] = K(KEY_S);
        map_base[I_SLL] = K(KEY_A); map_base[I_SLR] = K(KEY_D);
    } else {
        map_base[I_SLU] = K(KEY_UP);   map_base[I_SLD] = K(KEY_DOWN);
        map_base[I_SLL] = K(KEY_LEFT); map_base[I_SLR] = K(KEY_RIGHT);
    }
    /* Home-Ebene: F13..F24 (KEY_F13=183). Hyprland-Binds: "code:<evdev+8>" in ControllerBinds.lua.
       Mit gehaltenem R3 ("Shift-Ebene", fest auf R3) kommt Shift+<dieselbe Taste>
       und der rechte Stick (Scroll) ist abgeschaltet (siehe press_action).
         F13 Launcher (Shift: Optionen)   F14 Power-Menue        F16 Hyprexpo      F17 Screenshot
         F18 Verstecken (Shift: alle)     F19 Pin                F20 Bar sperren   F21/F22 Workspace zurueck/vor
         F23 Vollbild 1 (Shift: Vollbild 0)                      Ctrl+F13..F16 Fokus (linker Stick) */
    map_home[I_X] = K(KEY_F16);  map_home[I_Y] = K(KEY_F17);
    map_home[I_DU] = K(KEY_F19); map_home[I_DD] = K(KEY_F18);
    map_home[I_DL] = K(KEY_F23); map_home[I_DR] = K(KEY_F20);
    map_home[I_L1] = K(KEY_F21); map_home[I_R1] = K(KEY_F22);
    map_home[I_START] = K(KEY_F13); map_home[I_SELECT] = K(KEY_F14);
    map_home[I_L2] = MBM(KEY_LEFTMETA, BTN_LEFT);   /* Super+LMB = Fenster ziehen   */
    map_home[I_R2] = MBM(KEY_LEFTMETA, BTN_RIGHT);  /* Super+RMB = Fenster skalieren */
    map_home[I_SLU] = KM(KEY_LEFTCTRL, KEY_F13);
    map_home[I_SLL] = KM(KEY_LEFTCTRL, KEY_F14);
    map_home[I_SLD] = KM(KEY_LEFTCTRL, KEY_F15);
    map_home[I_SLR] = KM(KEY_LEFTCTRL, KEY_F16);
    /* Diagonal-Fokus zwischen floatenden Fenstern: wie die Tastatur (Super+q = oben-links, e = oben-rechts, x = unten-rechts, < = unten-links).
       Gilt fuer den linken Stick UND das Steuerkreuz (nur Home-Ebene, nur wenn zwei Richtungen zusammen gehalten werden). */
    {
        static const int dg[4] = { KEY_Q, KEY_E, KEY_X, KEY_102ND };
        for (int k = 0; k < 4; k++) {
            map_home[I_SUL + k] = (Action){1, (uint16_t)dg[k], 0, 8};
            map_home[I_DUL + k] = (Action){1, (uint16_t)dg[k], 0, 8};
        }
    }
    if (cfg.swap_dpad) {                    /* D-Pad <-> linker Stick, in BEIDEN Ebenen */
        static const int dp[4] = { I_DU, I_DD, I_DL, I_DR }, sl[4] = { I_SLU, I_SLD, I_SLL, I_SLR };
        for (int k = 0; k < 4; k++) {
            Action t = map_base[dp[k]]; map_base[dp[k]] = map_base[sl[k]]; map_base[sl[k]] = t;
            t = map_home[dp[k]]; map_home[dp[k]] = map_home[sl[k]]; map_home[sl[k]] = t;
        }
        /* Linker Stick = Maus: die Stick-Richtungen (jetzt Pin/Hide/Vollbild/Bar) sind nicht
           erreichbar -> Launcher und Power-Menue auf Home + L3 / R3 legen (dann keine Shift-Ebene). */
        if (cfg.mouse_left) { map_home[I_L3] = K(KEY_F13); map_home[I_R3] = K(KEY_F14); }
    }
    memcpy(wmap_base, map_base, sizeof wmap_base);
    memcpy(wmap_home, map_home, sizeof wmap_home);
    /* Wiimote: eigene Standardbelegung (Z/C = Q/E, D-Pad = Pfeile, Nunchuk-Stick wie beim Pad) */
    wmap_base[I_L2] = MB(BTN_RIGHT);  wmap_base[I_R2] = MB(BTN_LEFT);      /* A = Rechtsklick, B = Linksklick */
    wmap_base[I_A] = (Action){3, 0, 0, 0};  wmap_base[I_B] = (Action){3, 1, 0, 0};   /* 1 = Scroll hoch, 2 = runter */
    wmap_home[I_L2] = MBM(KEY_LEFTMETA, BTN_RIGHT); wmap_home[I_R2] = MBM(KEY_LEFTMETA, BTN_LEFT);
    wmap_home[I_DU] = K(KEY_F13);  wmap_home[I_DD] = K(KEY_F14);
    wmap_home[I_DL] = KM(KEY_LEFTSHIFT, KEY_F13);  wmap_home[I_DR] = K(KEY_F16);
    wmap_home[I_START] = K(KEY_F13); wmap_home[I_SELECT] = K(KEY_F14);
    wmap_home[I_A] = K(KEY_F17);   wmap_home[I_B] = KM(KEY_LEFTSHIFT, KEY_F18);
    /* Gamepad-Modus (Wiimote -> virtuelles Gamepad). Logische Namen: A = Wiimote-1, B = Wiimote-2, L2 = A-Knopf, R2 = B-Knopf,
     * L1 = Z, R1 = C, START = +, SELECT = -.
     * Seitlich ohne Nunchuk (nach links gedreht, 1/2 rechts): Wiimote-Kreuz oben/unten/links/rechts = Pad links/rechts/unten/oben. */
    memset(gmap, 0, sizeof gmap);
    {
        unsigned char *b = gmap[0][0], *h = gmap[0][1];
        b[I_A] = GO_A; b[I_B] = GO_B; b[I_START] = GO_START; b[I_SELECT] = GO_BACK; b[I_L2] = GO_LB; b[I_R2] = GO_RB;
        if (cfg.gp_dpad_stick) { b[I_DU] = GO_LSL; b[I_DD] = GO_LSR; b[I_DL] = GO_LSD; b[I_DR] = GO_LSU; }
        else                   { b[I_DU] = GO_DL;  b[I_DD] = GO_DR;  b[I_DL] = GO_DD;  b[I_DR] = GO_DU; }
        h[I_A] = GO_Y; h[I_B] = GO_X; h[I_L2] = GO_LT; h[I_R2] = GO_RT; h[I_START] = GO_START; h[I_SELECT] = GO_BACK;
        h[I_DU] = GO_RSL; h[I_DD] = GO_RSR; h[I_DL] = GO_RSD; h[I_DR] = GO_RSU;
        /* Mit Nunchuk: Stick = linker Stick, Kreuz = Kreuz (nicht gedreht) */
        b = gmap[1][0]; h = gmap[1][1];
        b[I_L2] = GO_A; b[I_R2] = GO_RB; b[I_R1] = GO_B; b[I_L1] = GO_LB; b[I_A] = GO_Y; b[I_B] = GO_X;
        b[I_START] = GO_START; b[I_SELECT] = GO_BACK;
        b[I_DU] = GO_DU; b[I_DD] = GO_DD; b[I_DL] = GO_DL; b[I_DR] = GO_DR;
        h[I_L1] = GO_LT; h[I_R2] = GO_RT; h[I_DU] = GO_L3; h[I_DD] = GO_R3; h[I_START] = GO_START; h[I_SELECT] = GO_BACK;
    }
    layout_apply();
}

/* ─────────────────────────────── Config ─────────────────────────────── */
static char cfg_path[512], flag_path[512], sock_path[108];
#ifdef TRAFKPAD_TEST
#define MAYBE_UNUSED __attribute__((unused))
#endif

static void cfg_defaults(void) {
    cfg = (Cfg){
        .enabled = true, .start_active = true, .left_wasd = true, .swap_ab = false,
        .rumble = true, .notify = true, .sounds = true, .scroll_invert = false,
        .stick_thr = 0.5f, .mouse_dz = 0.12f, .mouse_speed = 900.f, .mouse_curve = 1.8f,
        .scroll_speed = 800.f, .combo_hold_ms = 1000, .combo_grace_ms = 80,
        .ov_rx = -2, .ov_ry = -2, .ov_l2 = -2, .ov_r2 = -2, .home_btn = BTN_MODE, .home_release_ms = 350, .debug = false, .home_tap = true,
        .diag_grace_ms = 70, .wii_rumble = true, .wii_roll = true, .wii_edge = 0.03f, .wii_pointer = true, .wii_flip_x = true, .wii_flip_y = false, .wii_nun_flip_y = true,
        .layout = "default", .stick_base = 1, .stick_home = 2,
        .wii_tau = 0.2f, .wii_mode = 0, .wii_alt_mode = 1, .wii_rel_scale = 2500.f, .wii_x0 = 0.f, .wii_y0 = 0.f, .wii_x1 = 1.f, .wii_y1 = 1.f,
    };
    cfg.combo_mask = (1u << I_L1) | (1u << I_R1) | (1u << I_SELECT) | (1u << I_START);
    cfg.wii_combo_mask = (1u << I_START) | (1u << I_SELECT);      /* + und -  */
    cfg.wii_mode_mask = (1u << I_A) | (1u << I_B);                /* 1 und 2  */
    cfg.wii_mode_hold_ms = 600;
    cfg.jc_dual = true; cfg.jc_gyro = 1; cfg.jc_gyro_src = 0; cfg.jc_gyro_btn = I_R2; cfg.jc_gyro_sens = 20.f; cfg.jc_aim_ms = 220; cfg.jc_roll_gate = 20.f; cfg.jc_roll_angle = 40.f; cfg.jc_roll_learn = true; cfg.jc_layout = 0;
    cfg.jc_combo_mask = (1u << I_L1) | (1u << I_R1);              /* SL + SR (einzelner Joy-Con) */
}
static bool parse_bool(const char *v, bool def) {
    if (!strcasecmp(v, "true") || !strcmp(v, "1") || !strcasecmp(v, "yes") || !strcasecmp(v, "on")) return true;
    if (!strcasecmp(v, "false") || !strcmp(v, "0") || !strcasecmp(v, "no") || !strcasecmp(v, "off")) return false;
    return def;
}
static unsigned parse_combo(const char *v) {
    unsigned m = 0;
    char buf[128];
    snprintf(buf, sizeof buf, "%s", v);
    for (char *t = strtok(buf, "+, "); t; t = strtok(NULL, "+, "))
        for (int i = 0; i <= I_DR; i++)
            if (!strcasecmp(t, INPUT_NAMES[i])) m |= 1u << i;
    return __builtin_popcount(m) >= 2 ? m : 0;
}
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

/* "auto" | "none" | "ABS_Z" | "BTN_MODE" | Zahl  ->  Code (-2 auto, -1 keine) */
static int parse_code(const char *v, int type, int def) {
    if (!strcasecmp(v, "auto")) return -2;
    if (!strcasecmp(v, "none")) return -1;
    int c = libevdev_event_code_from_name(type, v);
    if (c >= 0) return c;
    if (*v >= '0' && *v <= '9') return atoi(v);
    return def;
}

static int input_by_name(const char *nm);
static void cfg_apply_kv(const char *k, const char *v) {
    if (!strcmp(k, "enabled")) cfg.enabled = parse_bool(v, cfg.enabled);
    else if (!strcmp(k, "start_active")) cfg.start_active = parse_bool(v, cfg.start_active);
    else if (!strcmp(k, "left_stick")) cfg.left_wasd = strcasecmp(v, "arrows") != 0;
    else if (!strcmp(k, "swap_xy")) cfg.swap_xy = parse_bool(v, cfg.swap_xy);
    else if (!strcmp(k, "nintendo_layout")) cfg.swap_ab = cfg.swap_xy = parse_bool(v, cfg.swap_ab);
    else if (!strcmp(k, "swap_dpad")) cfg.swap_dpad = parse_bool(v, cfg.swap_dpad);
    else if (!strcmp(k, "shift_btn")) { /* entfernt: die Shift-Ebene liegt fest auf Home + R3 (alter Schluessel wird ignoriert) */ }
    else if (!strcmp(k, "diag_grace_ms")) cfg.diag_grace_ms = (int)clampf((float)atoi(v), 0.f, 250.f);
    else if (!strcmp(k, "mouse_stick")) cfg.mouse_left = strcasecmp(v, "left") == 0;
    else if (!strcmp(k, "swap_ab")) cfg.swap_ab = parse_bool(v, cfg.swap_ab);
    else if (!strcmp(k, "rumble")) cfg.rumble = parse_bool(v, cfg.rumble);
    else if (!strcmp(k, "gp_dpad_stick")) cfg.gp_dpad_stick = parse_bool(v, cfg.gp_dpad_stick);
    else if (!strcmp(k, "wii_rumble")) cfg.wii_rumble = parse_bool(v, cfg.wii_rumble);
    else if (!strcmp(k, "notify")) cfg.notify = parse_bool(v, cfg.notify);
    else if (!strcmp(k, "sounds")) cfg.sounds = parse_bool(v, cfg.sounds);
    else if (!strcmp(k, "scroll_invert")) cfg.scroll_invert = parse_bool(v, cfg.scroll_invert);
    else if (!strcmp(k, "stick_threshold")) cfg.stick_thr = clampf(atof(v), 0.2f, 0.9f);
    else if (!strcmp(k, "mouse_deadzone")) cfg.mouse_dz = clampf(atof(v), 0.0f, 0.6f);
    else if (!strcmp(k, "mouse_speed")) cfg.mouse_speed = clampf(atof(v), 50.f, 6000.f);
    else if (!strcmp(k, "mouse_curve")) cfg.mouse_curve = clampf(atof(v), 1.0f, 4.0f);
    else if (!strcmp(k, "scroll_speed")) cfg.scroll_speed = clampf(atof(v), 20.f, 10000.f);
    else if (!strcmp(k, "toggle_hold_ms")) cfg.combo_hold_ms = (int)clampf(atoi(v), 300, 5000);
    else if (!strcmp(k, "combo_grace_ms")) cfg.combo_grace_ms = (int)clampf(atoi(v), 0, 300);
    else if (!strcmp(k, "home_release_ms")) cfg.home_release_ms = (int)clampf(atoi(v), 0, 1500);
    else if (!strcmp(k, "home_tap")) cfg.home_tap = parse_bool(v, cfg.home_tap);
    else if (!strcmp(k, "debug")) cfg.debug = parse_bool(v, cfg.debug);
    else if (!strcmp(k, "wii_pointer")) cfg.wii_pointer = parse_bool(v, cfg.wii_pointer);
    else if (!strcmp(k, "wii_flip_x")) cfg.wii_flip_x = parse_bool(v, cfg.wii_flip_x);
    else if (!strcmp(k, "wii_flip_y")) cfg.wii_flip_y = parse_bool(v, cfg.wii_flip_y);
    else if (!strcmp(k, "wii_edge")) cfg.wii_edge = clampf((float)atof(v) / 100.f, 0.f, 0.2f);   /* in Prozent */
    else if (!strcmp(k, "wii_roll")) cfg.wii_roll = parse_bool(v, cfg.wii_roll);
    else if (!strcmp(k, "wii_smooth")) { static const float tau[6] = { 0.15f, 0.9f, 0.45f, 0.2f, 0.08f, 0.f }; int l = (int)clampf((float)atoi(v), 1.f, 5.f); cfg.wii_tau = tau[l];   /* 1 = extrem glatt ... 5 = roh */ }
    else if (!strcmp(k, "layout")) {
        size_t i = 0;
        for (const char *c = v; *c && i < sizeof cfg.layout - 1; c++)
            if (isalnum((unsigned char)*c) || *c == '_' || *c == '-') cfg.layout[i++] = (char)tolower((unsigned char)*c);
        cfg.layout[i] = 0;
        if (!i) snprintf(cfg.layout, sizeof cfg.layout, "default");
    }
    else if (!strcmp(k, "wii_mode") || !strcmp(k, "wii_alt_mode")) {
        int m = !strcmp(v, "rel") ? 1 : !strcmp(v, "joy") ? 2 : 0;
        if (!strcmp(k, "wii_mode")) cfg.wii_mode = m; else cfg.wii_alt_mode = m ? m : 1;
    }
    else if (!strcmp(k, "wii_rel_scale")) cfg.wii_rel_scale = clampf((float)atof(v), 300.f, 8000.f);
    else if (!strcmp(k, "joycon_mode")) cfg.jc_dual = strcasecmp(v, "single") != 0;
    else if (!strcmp(k, "jc_gyro")) cfg.jc_gyro = !strcasecmp(v, "off") ? 0 : !strcasecmp(v, "always") ? 2 : 1;
    else if (!strcmp(k, "jc_gyro_side")) cfg.jc_gyro_src = strcasecmp(v, "left") == 0 ? 1 : 0;
    else if (!strcmp(k, "jc_gyro_button")) { int i = input_by_name(v); if (i >= 0 && i <= I_R3) cfg.jc_gyro_btn = i; }
    else if (!strcmp(k, "jc_gyro_speed")) cfg.jc_gyro_sens = clampf((float)atof(v), 3.f, 100.f);
    else if (!strcmp(k, "jc_aim_ms")) cfg.jc_aim_ms = (int)clampf((float)atoi(v), 0.f, 800.f);
    else if (!strcmp(k, "jc_roll_gate")) cfg.jc_roll_gate = clampf((float)atof(v), 0.f, 150.f);
    else if (!strcmp(k, "jc_roll_learn")) cfg.jc_roll_learn = parse_bool(v, cfg.jc_roll_learn);
    else if (!strcmp(k, "jc_roll_angle")) cfg.jc_roll_angle = clampf((float)atof(v), 5.f, 60.f);
    else if (!strcmp(k, "jc_layout")) cfg.jc_layout = !strcasecmp(v, "vertical") ? 2 : !strcasecmp(v, "horizontal_flip") ? 1 : 0;
    else if (!strcmp(k, "jc_gyro_flip_x")) cfg.jc_gyro_flip_x = parse_bool(v, cfg.jc_gyro_flip_x);
    else if (!strcmp(k, "jc_gyro_flip_y")) cfg.jc_gyro_flip_y = parse_bool(v, cfg.jc_gyro_flip_y);
    else if (!strcmp(k, "jc_toggle_combo")) { unsigned m = parse_combo(v); if (m) cfg.jc_combo_mask = m; }
    else if (!strcmp(k, "wii_toggle_combo")) { unsigned m = parse_combo(v); if (m) cfg.wii_combo_mask = m; }
    else if (!strcmp(k, "wii_mode_combo")) { if (!strcasecmp(v, "none")) cfg.wii_mode_mask = 0; else { unsigned m = parse_combo(v); if (m) cfg.wii_mode_mask = m; } }
    else if (!strcmp(k, "wii_mode_hold_ms")) cfg.wii_mode_hold_ms = (int)clampf((float)atoi(v), 200, 3000);
    else if (!strcmp(k, "wii_area")) cfg.wii_area_active = !strcmp(v, "active");
    else if (!strcmp(k, "wii_mons")) snprintf(cfg.wii_mons, sizeof cfg.wii_mons, "%s", v);
    else if (!strcmp(k, "wii_cur")) snprintf(cfg.wii_cur, sizeof cfg.wii_cur, "%s", v);
    else if (!strcmp(k, "wii_rect")) {
        float a, b, c, d;
        if (sscanf(v, "%f %f %f %f", &a, &b, &c, &d) == 4 && c - a > 0.01f && d - b > 0.01f
            && a >= 0 && b >= 0 && c <= 1.001f && d <= 1.001f) { cfg.wii_x0 = a; cfg.wii_y0 = b; cfg.wii_x1 = c; cfg.wii_y1 = d; }
    }
    else if (!strcmp(k, "wii_nunchuk_flip_y")) cfg.wii_nun_flip_y = parse_bool(v, cfg.wii_nun_flip_y);
    else if (!strcmp(k, "rstick_x")) cfg.ov_rx = parse_code(v, EV_ABS, cfg.ov_rx);
    else if (!strcmp(k, "rstick_y")) cfg.ov_ry = parse_code(v, EV_ABS, cfg.ov_ry);
    else if (!strcmp(k, "l2_axis")) cfg.ov_l2 = parse_code(v, EV_ABS, cfg.ov_l2);
    else if (!strcmp(k, "r2_axis")) cfg.ov_r2 = parse_code(v, EV_ABS, cfg.ov_r2);
    else if (!strcmp(k, "home_button")) { int c = parse_code(v, EV_KEY, cfg.home_btn); cfg.home_btn = c < 0 ? BTN_MODE : c; }
    else if (!strcmp(k, "toggle_combo")) { unsigned m = parse_combo(v); if (m) cfg.combo_mask = m; }
}

/* ───────────────────── Layout-Dateien (Mapping-Editor) ─────────────────────
 * layouts/<name>.conf enthaelt NUR Ueberschreibungen der Standardbelegung:
 *   base.A = space          home.A = f13          base.L2 = mouse:left
 *   home.R1 = ctrl+shift+t  base.DU = scroll:up   base.L3 = none
 *   stick.base = mouse      stick.home = scroll   (mouse|scroll|none)
 * Eingaben: A B X Y L1 R1 L2 R2 SELECT START L3 R3 DU DD DL DR SLU SLD SLL SLR (HOME bleibt Ebenentaste) */
static char layout_dir[512];

static bool parse_action(const char *v, Action *out) {
    char buf[96]; snprintf(buf, sizeof buf, "%s", v);
    for (char *c = buf; *c; c++) *c = (char)tolower((unsigned char)*c);
    char *toks[6]; int nt = 0;
    for (char *t = strtok(buf, "+"); t && nt < 6; t = strtok(NULL, "+")) toks[nt++] = t;
    if (nt == 0) return false;
    Action a = {0};
    int last = nt - 1;
    for (int k = 0; k < last; k++) {
        if (!strcmp(toks[k], "shift")) a.mods |= 1; else if (!strcmp(toks[k], "ctrl")) a.mods |= 2;
        else if (!strcmp(toks[k], "alt")) a.mods |= 4; else if (!strcmp(toks[k], "super")) a.mods |= 8;
        else return false;
    }
    const char *t = toks[last];
    if (!strcmp(t, "none")) { *out = NOACT; return true; }
    if (!strncmp(t, "mouse:", 6)) {
        int c = !strcmp(t + 6, "left") ? BTN_LEFT : !strcmp(t + 6, "right") ? BTN_RIGHT : !strcmp(t + 6, "middle") ? BTN_MIDDLE : -1;
        if (c < 0) return false;
        a.kind = 2; a.code = (uint16_t)c;
    } else if (!strncmp(t, "scroll:", 7)) {
        int c = !strcmp(t + 7, "up") ? 0 : !strcmp(t + 7, "down") ? 1 : !strcmp(t + 7, "left") ? 2 : !strcmp(t + 7, "right") ? 3 : -1;
        if (c < 0) return false;
        a.kind = 3; a.code = (uint16_t)c;
    } else {
        char nm[64];
        if (nt == 1 && (!strcmp(t, "shift") || !strcmp(t, "ctrl") || !strcmp(t, "alt") || !strcmp(t, "super"))) {
            a.kind = 1; a.code = (uint16_t)(!strcmp(t, "shift") ? KEY_LEFTSHIFT : !strcmp(t, "ctrl") ? KEY_LEFTCTRL : !strcmp(t, "alt") ? KEY_LEFTALT : KEY_LEFTMETA);
            *out = a; return true;
        }
        snprintf(nm, sizeof nm, "KEY_%s", t);
        for (char *c = nm; *c; c++) *c = (char)toupper((unsigned char)*c);
        int c = libevdev_event_code_from_name(EV_KEY, nm);
        if (c < 0) return false;
        a.kind = 1; a.code = (uint16_t)c;
    }
    *out = a;
    return true;
}

static void action_str(const Action *a, char *out, size_t n) {
    out[0] = 0;
    if (!a->kind) { snprintf(out, n, "none"); return; }
    size_t l = 0;
    static const char *mn[4] = { "shift", "ctrl", "alt", "super" };
    for (int b = 0; b < 4; b++) if (a->mods & (1 << b)) l += (size_t)snprintf(out + l, n - l, "%s+", mn[b]);
    if (a->mod) {                              /* eingebaute Belegungen (Super+LMB, Shift+F13, ...) */
        const char *m = a->mod == KEY_LEFTSHIFT ? "shift" : a->mod == KEY_LEFTCTRL ? "ctrl" : a->mod == KEY_LEFTALT ? "alt" : a->mod == KEY_LEFTMETA ? "super" : NULL;
        if (m) l += (size_t)snprintf(out + l, n - l, "%s+", m);
    }
    if (a->kind == 2) snprintf(out + l, n - l, "mouse:%s", a->code == BTN_LEFT ? "left" : a->code == BTN_RIGHT ? "right" : "middle");
    else if (a->kind == 3) snprintf(out + l, n - l, "scroll:%s", a->code == 0 ? "up" : a->code == 1 ? "down" : a->code == 2 ? "left" : "right");
    else {
        const char *nm = libevdev_event_code_get_name(EV_KEY, a->code);
        if (!nm) { snprintf(out + l, n - l, "none"); return; }
        if (!strncmp(nm, "KEY_", 4)) nm += 4;
        size_t k = 0;
        for (; nm[k] && l + k < n - 1; k++) out[l + k] = (char)tolower((unsigned char)nm[k]);
        out[l + k] = 0;
    }
}

static int input_by_name(const char *nm) {
    for (int i = 0; i < I_COUNT; i++) if (!strcasecmp(nm, INPUT_NAMES[i])) return i;
    return -1;
}

static int stick_mode_by_name(const char *v) { return !strcmp(v, "mouse") ? 1 : !strcmp(v, "scroll") ? 2 : !strcmp(v, "none") ? 0 : -1; }

/* Eingebautes zweites Standard-Layout "joycon": L1 = Rechtsklick, R1 = E, R2 = Q (L2 bleibt Linksklick). Die Home-Ebene folgt als Super + Taste:
 * Super+Rechtsklick (Fenster skalieren), Super+E / Super+Q (Diagonal-Fokus, wie auf der Tastatur). Eine gleichnamige Datei layouts/joycon.conf
 * hat Vorrang (das Widget legt sie an, damit man sie bearbeiten kann). */
static const char JOYCON_LAYOUT[] =
    "base.L1 = mouse:right\nbase.R1 = e\nbase.R2 = q\n"
    "home.L1 = super+mouse:right\nhome.R1 = super+e\nhome.R2 = super+q\n";
static void layout_apply(void) {
    if (!layout_dir[0] || !cfg.layout[0]) return;
    char path[640]; snprintf(path, sizeof path, "%s/%s.conf", layout_dir, cfg.layout);
    FILE *f = fopen(path, "r");
    if (!f && !strcmp(cfg.layout, "joycon")) f = fmemopen((void *)JOYCON_LAYOUT, sizeof JOYCON_LAYOUT - 1, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof line, f)) {
        char *h = strchr(line, '#'); if (h) *h = 0;
        char *eq = strchr(line, '='); if (!eq) continue;
        *eq = 0;
        char *k = line, *v = eq + 1;
        while (*k == ' ' || *k == '\t') k++;
        for (char *e = k + strlen(k); e > k && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
        while (*v == ' ' || *v == '\t') v++;
        for (char *e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r'); ) *--e = 0;
        if (!strncmp(k, "stick.", 6)) {
            int m = stick_mode_by_name(v);
            if (m >= 0) { if (!strcmp(k + 6, "base")) cfg.stick_base = m; else if (!strcmp(k + 6, "home")) cfg.stick_home = m; }
            continue;
        }
        if (!strncmp(k, "gside.", 6) || !strncmp(k, "gnun.", 5)) {          /* Gamepad-Modus: gside.base.A = lb */
            int nun = k[1] == 'n', off = nun ? 5 : 6;
            int hl = !strncmp(k + off, "home.", 5) ? 1 : !strncmp(k + off, "base.", 5) ? 0 : -1;
            if (hl < 0) continue;
            int in = input_by_name(k + off + 5), go = go_by_name(v);
            if (in < 0 || in == I_HOME || go < 0) continue;
            gmap[nun][hl][in] = (unsigned char)go;
            continue;
        }
        Action *map = !strncmp(k, "base.", 5) ? map_base : !strncmp(k, "home.", 5) ? map_home
                    : !strncmp(k, "wbase.", 6) ? wmap_base : !strncmp(k, "whome.", 6) ? wmap_home : NULL;
        if (!map) continue;
        int in = input_by_name(k + (map == wmap_base || map == wmap_home ? 6 : 5));
        Action a;
        if (in < 0 || in == I_HOME || !parse_action(v, &a)) continue;
        map[in] = a;
    }
    fclose(f);
}

static void cfg_load(void) {
    cfg_defaults();
    FILE *f = fopen(cfg_path, "r");
    if (!f) { build_maps(); return; }        /* Datei fehlt = Standardwerte (AN) */
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';' || *p == '\n' || !*p) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = p, *v = eq + 1;
        for (char *e = k + strlen(k); e > k && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
        while (*v == ' ' || *v == '\t') v++;
        char *h = strchr(v, '#');
        if (h) *h = 0;
        for (char *e = v + strlen(v); e > v && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r'); ) *--e = 0;
        cfg_apply_kv(k, v);
    }
    fclose(f);
    build_maps();
}

/* ──────────────────────── Nebenwirkungen (Sound, Notify, Flag) ───────────────────────── */
#ifndef TRAFKPAD_TEST
static void spawn_sh(const char *cmd) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
}
static void set_flag_file(bool on) {
    if (on) {
        char dir[512];
        snprintf(dir, sizeof dir, "%s", flag_path);
        char *s = strrchr(dir, '/');
        if (s) { *s = 0; mkdir(dir, 0755); }
        int fd = open(flag_path, O_CREAT | O_WRONLY, 0644);
        if (fd >= 0) close(fd);
    } else unlink(flag_path);
}
/* Wiimote-Rumble in einem eigenen kurzen Kindprozess: Beim direkten Rumble im Daemon blieb die Wiimote danach stumm bzw.
 * vibrierte endlos. So kann ein Haenger im Treiber/Bluetooth den Daemon nie blockieren (alarm() beendet das Kind notfalls),
 * die Wiedergabe wird dort immer auch explizit gestoppt und der Effekt geloescht. Kurzer Impuls, leicht verzoegert
 * (nicht im selben Moment wie Greifen/Freigeben, Sound und Benachrichtigung). */
static void rumble_async(const Pad *p, int ms) {
    if (ms > 160) ms = 160;
    pid_t pid = fork();
    if (pid != 0) return;                             /* Eltern: fertig (SIGCHLD ist ignoriert, kein Zombie) */
    alarm(3);
    usleep(120 * 1000);
    int fd = open(p->path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) _exit(1);
    struct ff_effect e;
    memset(&e, 0, sizeof e);
    e.type = FF_RUMBLE; e.id = -1;
    e.u.rumble.strong_magnitude = 0x6000; e.u.rumble.weak_magnitude = 0x4000;
    e.replay.length = (uint16_t)ms;
    if (ioctl(fd, EVIOCSFF, &e) == 0) {
        struct input_event ev = { .type = EV_FF, .code = (uint16_t)e.id, .value = 1 };
        if (write(fd, &ev, sizeof ev) < 0) { /* egal */ }
        usleep((unsigned)(ms + 60) * 1000);
        ev.value = 0;
        if (write(fd, &ev, sizeof ev) < 0) { /* egal */ }
        usleep(40 * 1000);
        ioctl(fd, EVIOCRMFF, e.id);
    }
    close(fd);
    _exit(0);
}
static void rumble(Pad *p, int ms) {
    if (!cfg.rumble) return;
    if (p->wii) {                                /* nur der Tasten-Knoten der Wiimote hat Rumble */
        if (cfg.wii_rumble && p->wii == 1 && p->ff_ok) rumble_async(p, ms);
        return;
    }
    if (!p->dev || p->fd < 0 || !p->ff_ok) return;
    struct ff_effect e;
    memset(&e, 0, sizeof e);
    e.type = FF_RUMBLE;
    e.id = p->ff_id;
    e.u.rumble.strong_magnitude = 0x5000;
    e.u.rumble.weak_magnitude = 0x3000;
    e.replay.length = ms;
    if (ioctl(p->fd, EVIOCSFF, &e) < 0) { p->ff_ok = false; return; }
    p->ff_id = e.id;
    struct input_event ev = { .type = EV_FF, .code = (uint16_t)p->ff_id, .value = 1 };
    if (write(p->fd, &ev, sizeof ev) < 0) p->ff_ok = false;
    p->rumble_off_at = clock_ms() + ms + 60;   /* der Treiber-Timer reicht nicht immer (Wiimote vibrierte endlos): selbst stoppen */
}
/* Rumble hart beenden: Wiedergabe stoppen UND den Effekt loeschen (loescht der Treiber, schaltet er den Motor ab) */
static void rumble_stop(Pad *p) {
    p->rumble_off_at = 0;
    if (p->fd < 0 || p->ff_id < 0) return;
    struct input_event ev = { .type = EV_FF, .code = (uint16_t)p->ff_id, .value = 0 };
    if (write(p->fd, &ev, sizeof ev) < 0) { /* egal */ }
    if (ioctl(p->fd, EVIOCRMFF, p->ff_id) == 0) p->ff_id = -1;
}
#else
static void spawn_sh(const char *cmd) { (void)cmd; }
static void wii_cal_save(void) {}
static void wii_cal_notify(const char *msg) { (void)msg; }
static void set_flag_file(bool on) { rec_add("FLAG=%d ", on); }
static void rumble(Pad *p, int ms) { (void)p; (void)ms; }
static void rumble_stop(Pad *p) { p->rumble_off_at = 0; }
#endif

static void pad_grab(Pad *p, bool on) {
    if (p->grabbed == on) return;
#ifndef TRAFKPAD_TEST
    if (p->dev && libevdev_grab(p->dev, on ? LIBEVDEV_GRAB : LIBEVDEV_UNGRAB) < 0) {
        logf_("grab(%d) fehlgeschlagen fuer %s: %s", on, p->name, strerror(errno));
        return;
    }
#endif
    p->grabbed = on;
}

/* ─────────────────────────────── Gamepad-Modus ───────────────────────────────
 * Im Gamepad-Modus (Modus "Controller") erscheinen Wiimote + Nunchuk als ein normales Xbox-artiges Gamepad
 * ("TrafkPad Virtual Gamepad"). Echte Gamepads werden dann nicht abgefangen - sie gehoeren direkt den Spielen.
 * Die Belegung (gmap) haengt davon ab, ob ein Nunchuk steckt:
 *   ohne Nunchuk (Wiimote seitlich, 1/2 rechts): 1/2 = A/B, A-Knopf/B-Knopf = LB/RB, +/- = Start/Back, Kreuz (gedreht) = Kreuz,
 *     Home + 1/2 = Y/X, Home + A/B = LT/RT, Home + Kreuz = rechter Stick
 *   mit Nunchuk: Stick = linker Stick, Kreuz = Kreuz, A = A, B = RB, C = B, Z = LB, 1 = Y, 2 = X,
 *     Home + Z/B = LT/RT, Home + hoch/runter = L3/R3, IR-Zeiger (Abstand zur Bildschirmmitte) = rechter Stick
 * Home allein (kurz getippt) = Guide-Knopf. */
static unsigned char gp_out[I_COUNT];                    /* welche Ausgabe haengt gerade an welchem Eingang (zum richtigen Loslassen) */
static bool gp_in[I_COUNT];
static bool gp_dig[8];                                   /* digitale Stick-Richtungen: LSU LSD LSL LSR RSU RSD RSL RSR */
static float gp_al[2], gp_ar[2];                         /* analoge Werte: linker Stick (Nunchuk), rechter Stick (IR) */
static int gp_lx, gp_ly, gp_rx, gp_ry;                   /* zuletzt ausgegebene Achsenwerte */
static bool gp_hat[4];                                   /* hoch, runter, links, rechts */
static bool gp_home, gp_home_used;

static int gp_axis(float v) { return (int)(clampf(v, -1.f, 1.f) * 32767.f); }
static void gpad_hat(void) {
    gout_abs(ABS_HAT0X, (gp_hat[3] ? 1 : 0) - (gp_hat[2] ? 1 : 0));
    gout_abs(ABS_HAT0Y, (gp_hat[1] ? 1 : 0) - (gp_hat[0] ? 1 : 0));
}
/* Sticks neu berechnen: digitale Richtungen (z.B. gedrehtes Kreuz) haben Vorrang vor dem analogen Wert */
static void gpad_sticks(void) {
    float v[4];
    for (int s = 0; s < 2; s++) {
        const bool *d = gp_dig + s * 4;                  /* U D L R */
        float dx = (d[3] ? 1.f : 0.f) - (d[2] ? 1.f : 0.f), dy = (d[1] ? 1.f : 0.f) - (d[0] ? 1.f : 0.f);
        const float *a = s ? gp_ar : gp_al;
        v[s * 2] = dx != 0.f ? dx : a[0]; v[s * 2 + 1] = dy != 0.f ? dy : a[1];
    }
    int x = gp_axis(v[0]), y = gp_axis(v[1]), rx = gp_axis(v[2]), ry = gp_axis(v[3]);
    if (x != gp_lx)   { gp_lx = x;   gout_abs(ABS_X, x); }
    if (y != gp_ly)   { gp_ly = y;   gout_abs(ABS_Y, y); }
    if (rx != gp_rx)  { gp_rx = rx;  gout_abs(ABS_RX, rx); }
    if (ry != gp_ry)  { gp_ry = ry;  gout_abs(ABS_RY, ry); }
}
static void gpad_left(float x, float y)  { gp_al[0] = x; gp_al[1] = y; gpad_sticks(); }
static void gpad_right(float x, float y) { gp_ar[0] = x; gp_ar[1] = y; gpad_sticks(); }

static void gpad_out(int go, bool d) {
    int v = d ? 1 : 0;
    switch (go) {
    case GO_A: gout_btn(BTN_SOUTH, v); break;      case GO_B: gout_btn(BTN_EAST, v); break;
    case GO_X: gout_btn(BTN_NORTH, v); break;      case GO_Y: gout_btn(BTN_WEST, v); break;
    case GO_LB: gout_btn(BTN_TL, v); break;        case GO_RB: gout_btn(BTN_TR, v); break;
    case GO_LT: gout_btn(BTN_TL2, v); gout_abs(ABS_Z, d ? 255 : 0); break;
    case GO_RT: gout_btn(BTN_TR2, v); gout_abs(ABS_RZ, d ? 255 : 0); break;
    case GO_BACK: gout_btn(BTN_SELECT, v); break;  case GO_START: gout_btn(BTN_START, v); break;
    case GO_GUIDE: gout_btn(BTN_MODE, v); break;
    case GO_L3: gout_btn(BTN_THUMBL, v); break;    case GO_R3: gout_btn(BTN_THUMBR, v); break;
    case GO_DU: gp_hat[0] = d; gpad_hat(); break;  case GO_DD: gp_hat[1] = d; gpad_hat(); break;
    case GO_DL: gp_hat[2] = d; gpad_hat(); break;  case GO_DR: gp_hat[3] = d; gpad_hat(); break;
    case GO_LSU: case GO_LSD: case GO_LSL: case GO_LSR: case GO_RSU: case GO_RSD: case GO_RSL: case GO_RSR:
        gp_dig[go - GO_LSU] = d; gpad_sticks(); break;
    default: break;
    }
}
/* steckt zur Wiimote (bzw. zu diesem Geraet) ein Nunchuk? */
static bool wii_has_nunchuk(const Pad *src) {
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i] && pads[i]->wii == 2 && (!src->uniq[0] || !pads[i]->uniq[0] || !strcmp(pads[i]->uniq, src->uniq))) return true;
    return false;
}
/* Ein logischer Wiimote-Eingang im Gamepad-Modus */
static void gpad_input(Pad *p, int i, bool d) {
    if (i == I_HOME) {
        if (d) { gp_home = true; gp_home_used = false; }
        else { gp_home = false; if (!gp_home_used) { gpad_out(GO_GUIDE, true); gpad_out(GO_GUIDE, false); } }
        return;
    }
    if (d) {
        if (gp_in[i]) return;
        if (gp_home) gp_home_used = true;
        int go = gmap[wii_has_nunchuk(p) ? 1 : 0][gp_home ? 1 : 0][i];
        gp_in[i] = true; gp_out[i] = (unsigned char)go;
        gpad_out(go, true);
    } else if (gp_in[i]) {
        gp_in[i] = false;
        gpad_out(gp_out[i], false);
    }
}
/* verschmolzene Joy-Cons im Gamepad-Modus: 1:1 wie ein Pro Controller (nach Lage der Tasten, wie Xbox) */
static const unsigned char JC_GO[I_COUNT] = {
    [I_A] = GO_A, [I_B] = GO_B, [I_X] = GO_X, [I_Y] = GO_Y, [I_L1] = GO_LB, [I_R1] = GO_RB, [I_L2] = GO_LT, [I_R2] = GO_RT,
    [I_SELECT] = GO_BACK, [I_START] = GO_START, [I_HOME] = GO_GUIDE, [I_L3] = GO_L3, [I_R3] = GO_R3,
    [I_DU] = GO_DU, [I_DD] = GO_DD, [I_DL] = GO_DL, [I_DR] = GO_DR };
static void gpad_pro_input(int i, bool d) {
    int go = JC_GO[i];
    if (!go) return;
    if (d) { if (gp_in[i]) return; gp_in[i] = true; gp_out[i] = (unsigned char)go; gpad_out(go, true); }
    else if (gp_in[i]) { gp_in[i] = false; gpad_out(gp_out[i], false); }
}
static void gpad_release_all(void) {
    for (int i = 0; i < I_COUNT; i++) if (gp_in[i]) gpad_input(NULL, i, false);
    for (int k = 0; k < 8; k++) gp_dig[k] = false;
    gp_home = false;
    gp_al[0] = gp_al[1] = gp_ar[0] = gp_ar[1] = 0;
    gpad_sticks();
}

/* ─────────────────────────────── Modus-Wechsel ─────────────────────────────── */
enum { MODE_OFF = 0, MODE_KEYBOARD = 1, MODE_GAMEPAD = 2 };
static int cur_mode(void) { return g.active ? MODE_KEYBOARD : g.gpad ? MODE_GAMEPAD : MODE_OFF; }
static const char *mode_name(int m) { return m == MODE_KEYBOARD ? "keyboard" : m == MODE_GAMEPAD ? "gamepad" : "off"; }
static int mode_next(int m) { return m == MODE_KEYBOARD ? MODE_GAMEPAD : m == MODE_GAMEPAD ? MODE_OFF : MODE_KEYBOARD; }
/* Welche Pads fangen wir im aktuellen Modus ab? Tastatur: alle. Gamepad: nur die Wiimote-Knoten. */
static bool mode_grabs(const Pad *p) {
    if (p->jc == 3) return false;                                   /* IMU-Knoten: nichts abzufangen */
    return g.active || (g.gpad && (p->wii || p->jc));              /* Gamepad: Wiimote + Joy-Cons (verschmolzen wie ein Pro Controller, einzeln wie ein kleines Pad) */
}

static void pad_reset_state(Pad *p) {
    memset(p->pending, 0, sizeof p->pending);
    memset(p->swallowed, 0, sizeof p->swallowed);
    memset(p->held_valid, 0, sizeof p->held_valid);
    p->home = false; p->home_armed = false; p->home_rel_pending = false;
}

/* Ein Pad passend zum aktuellen Modus vorbereiten: schon gehaltene Tasten (z.B. die Toggle-Kombi selbst)
 * zaehlen erst nach dem Loslassen wieder, dann abfangen bzw. freigeben. */
static void pad_apply_mode(Pad *p) {
    pad_reset_state(p);
    for (int k = 0; k < I_COUNT; k++) p->ignore[k] = p->down[k];
    p->combo_armed = false; p->combo_latch = true;
    p->mcombo_armed = false; p->mcombo_latch = true;
    pad_grab(p, mode_grabs(p));
}

static void ir_reset_orientation(void);
static void set_mode(int m, bool announce) {
    if (cur_mode() == m) return;
    if (g.active) release_all_outputs();
    if (g.gpad) gpad_release_all();
    g.active = m == MODE_KEYBOARD;
    g.gpad = m == MODE_GAMEPAD;
    ir_reset_orientation();                     /* Wiimote wurde evtl. gedreht (seitlich <-> Zeigen): Rollwinkel neu bestimmen */
    for (int i = 0; i < MAX_PADS; i++) if (pads[i]) pad_apply_mode(pads[i]);
    set_flag_file(g.active);
    logf_("Controller-Modus: %s", m == MODE_KEYBOARD ? "TASTATUR" : m == MODE_GAMEPAD ? "GAMEPAD" : "AUS");
    if (announce) {
        for (int i = 0; i < MAX_PADS; i++) if (pads[i]) rumble(pads[i], m == MODE_OFF ? 350 : m == MODE_GAMEPAD ? 220 : 140);
        if (cfg.sounds)
            spawn_sh(m == MODE_OFF ? "bash \"$HOME/.config/hypr/SoundCenter.sh\" Close >/dev/null 2>&1"
                                   : "bash \"$HOME/.config/hypr/SoundCenter.sh\" Open >/dev/null 2>&1");
        if (cfg.notify)
            spawn_sh(m == MODE_KEYBOARD ? "command -v notify-send >/dev/null && notify-send -a TrafkPad -t 2000 -i input-gaming 'Controller-Modus: Tastatur' 'Gamepad steuert den Desktop'"
                   : m == MODE_GAMEPAD  ? "command -v notify-send >/dev/null && notify-send -a TrafkPad -t 2000 -i input-gaming 'Controller-Modus: Gamepad' 'Wiimote erscheint als Gamepad, echte Pads gehen direkt an die Spiele'"
                                        : "command -v notify-send >/dev/null && notify-send -a TrafkPad -t 2000 -i input-gaming 'Controller-Modus: AUS' 'Gamepad gehoert wieder den Spielen'");
    }
}
static void set_active(bool on, bool announce) { set_mode(on ? MODE_KEYBOARD : MODE_OFF, announce); }

/* ─────────────────────────────── Eingabe-Logik ─────────────────────────────── */
static unsigned toggle_mask(const Pad *p) { return p->wii == 1 ? cfg.wii_combo_mask : (p->jc && !p->jcpair) ? cfg.jc_combo_mask : cfg.combo_mask; }
static unsigned mode_mask(const Pad *p) { return p->wii == 1 ? cfg.wii_mode_mask : 0; }
static bool mask_down(const Pad *p, unsigned m) {
    if (!m) return false;
    for (int i = 0; i <= I_DR; i++) if ((m & (1u << i)) && !p->down[i]) return false;
    return true;
}
static bool combo_down(const Pad *p) { return mask_down(p, toggle_mask(p)); }
static bool mcombo_down(const Pad *p) { return mask_down(p, mode_mask(p)); }
static bool combo_member(const Pad *p, int i) { return i <= I_DR && ((toggle_mask(p) | mode_mask(p)) & (1u << i)); }
static bool combo_partner(const Pad *p, int i, int j) {       /* i und j gehoeren zur selben Kombi */
    unsigned ms[2] = { toggle_mask(p), mode_mask(p) };
    for (int k = 0; k < 2; k++) if ((ms[k] & (1u << i)) && (ms[k] & (1u << j))) return true;
    return false;
}
/* Sieht das Druecken von i nach dem Aufbau einer Kombi aus? Nur wenn mit i ALLE BIS AUF HOECHSTENS EINE Taste der Kombi gehalten werden
 * (bei 2er-Kombis: beide). Fruehere Regel "irgendeine andere Kombi-Taste ist gehalten" hat Einzeltasten verschluckt: R1 halten + L1,
 * Minus oder Plus druecken ging nicht mehr. */
static bool combo_building(const Pad *p, int i) {
    unsigned ms[2] = { toggle_mask(p), mode_mask(p) };
    for (int k = 0; k < 2; k++) {
        unsigned m = ms[k];
        if (!(m & (1u << i))) continue;
        int total = __builtin_popcount(m), n = 1;
        for (int j = 0; j <= I_DR; j++) if (j != i && (m & (1u << j)) && p->down[j]) n++;
        int need = total - 1 < 2 ? 2 : total - 1;
        if (n >= need) return true;
    }
    return false;
}

/* Mapping-Editor offen: Eingaben werden nur angezeigt, nichts wird ausgefuehrt. Der Editor meldet sich
 * alle ~100 ms per "padmon"; bleibt die Meldung aus (Widget zu/abgestuerzt), gilt wieder alles normal. */
static int64_t mon_until;
static unsigned mon_seq;
static char mon_last[16];
static bool mon_last_w;
static bool monitoring(void) { return mon_until > clock_ms(); }

/* Home-Ebene aktiv? Entweder Home wird gehalten, oder es wurde kurz getippt
 * (home_tap, fuer Pads die Home nur als kurzen Impuls senden): dann gilt die
 * Ebene fuer die NAECHSTE Taste bzw. 4 s lang (Scrollen). */
#define HOME_TAP_MS    250
#define HOME_ARMED_MS  4000
static bool layer_on(Pad *p) {
    if (p->home) return true;
    if (p->home_armed && clock_ms() > p->home_armed_until) p->home_armed = false;
    return p->home_armed;
}

/* Aktion a fuer Eingang i ausloesen und merken (fuers saubere Loslassen, auch wenn sich die Ebene dazwischen aendert) */
static void press_hold(Pad *p, int i, Action a, bool lay) {
    /* Shift-Ebene: Home + R3 gehalten -> Shift zur Taste der Home-Ebene dazu (nur Gamepad) */
    if (lay && !p->wii && i != SHIFT_IN && p->down[SHIFT_IN] && map_home[SHIFT_IN].kind == 0 && a.kind == 1) a.mods |= 1;
    if (lay) { p->home_used = true; if (!p->home) p->home_armed = false; }
    p->held[i] = a;
    p->held_valid[i] = true;
    apply_action(&a, +1);
}
static void press_action_l(Pad *p, int i, bool lay) {
    Action a = p->wii ? (lay ? wmap_home[i] : wmap_base[i]) : (lay ? map_home[i] : map_base[i]);
    press_hold(p, i, a, lay);
}
static void press_action(Pad *p, int i) { press_action_l(p, i, layer_on(p)); }
static void release_action(Pad *p, int i) {
    if (!p->held_valid[i]) return;
    p->held_valid[i] = false;
    apply_action(&p->held[i], -1);
}

/* Selbstheilung: Tasten/Maustasten, die nach aussen gedrueckt sind, aber zu keiner gehaltenen Eingabe mehr gehoeren, wuerden sonst bis zum
 * Neustart haengen (z.B. Super haengt -> jeder Linksklick wird zu Super+Klick = Fenster verschieben). Stimmt die Buchfuehrung nicht mit den
 * tatsaechlich gehaltenen Eingaben ueberein, wird freigegeben. Rueckgabe: Anzahl korrigierter Eintraege. */
static int outputs_audit(void) {
    int fixed = 0, ek[KEYS_USED] = {0}, eb[3] = {0};
    for (int n = 0; n < MAX_PADS; n++) {
        Pad *p = pads[n];
        if (!p) continue;
        for (int i = 0; i < I_COUNT; i++) {
            if (!p->held_valid[i]) continue;
            if (!p->down[i]) { release_action(p, i); fixed++; continue; }       /* Eingabe ist los, die Aktion haengt noch */
            const Action *a = &p->held[i];
            if (a->kind != 1 && a->kind != 2) continue;
            if (a->mod && a->mod < KEYS_USED) ek[a->mod]++;
            for (int b = 0; b < 4; b++) if (a->mods & (1 << b)) ek[MOD_KEYS[b]]++;
            if (a->kind == 1) { if (a->code < KEYS_USED) ek[a->code]++; }
            else if (a->code >= BTN_LEFT && a->code <= BTN_MIDDLE) eb[a->code - BTN_LEFT]++;
        }
    }
    for (int c = 1; c < KEYS_USED; c++)
        if (kref[c] != ek[c]) {
            logf_("Selbstheilung: Taste %d haengt (Zaehler %d, erwartet %d) - freigegeben", c, kref[c], ek[c]);
            if (kref[c] > 0 && ek[c] == 0) out_key(c, 0);
            kref[c] = ek[c]; fixed++;
        }
    for (int b = 0; b < 3; b++)
        if (bref[b] != eb[b]) {
            logf_("Selbstheilung: Maustaste %d haengt (Zaehler %d, erwartet %d) - freigegeben", b, bref[b], eb[b]);
            if (bref[b] > 0 && eb[b] == 0) out_btn(BTN_LEFT + b, 0);
            bref[b] = eb[b]; fixed++;
        }
    return fixed;
}
static bool outputs_held(void) {
    for (int c = 1; c < KEYS_USED; c++) if (kref[c] > 0) return true;
    for (int b = 0; b < 3; b++) if (bref[b] > 0) return true;
    return false;
}

/* Fuer den Mapping-Editor: wirksame Belegung + Live-Zustand als Text */
static size_t dump_maps(char *out, size_t n) {
    size_t l = (size_t)snprintf(out, n, "layout=%s\nstick.base=%s\nstick.home=%s\n", cfg.layout,
        cfg.stick_base == 0 ? "none" : cfg.stick_base == 2 ? "scroll" : "mouse", cfg.stick_home == 0 ? "none" : cfg.stick_home == 2 ? "scroll" : "mouse");
    for (int lay = 0; lay < 2; lay++)
        for (int i = 0; i < I_COUNT; i++) {
            if (i == I_HOME) continue;
            char a[96]; action_str(lay ? &map_home[i] : &map_base[i], a, sizeof a);
            if (l < n) l += (size_t)snprintf(out + l, n - l, "%s.%s=%s\n", lay ? "home" : "base", INPUT_NAMES[i], a);
            action_str(lay ? &wmap_home[i] : &wmap_base[i], a, sizeof a);
            if (l < n) l += (size_t)snprintf(out + l, n - l, "%s.%s=%s\n", lay ? "whome" : "wbase", INPUT_NAMES[i], a);
        }
    for (int nun = 0; nun < 2; nun++)
        for (int lay = 0; lay < 2; lay++)
            for (int i = 0; i < I_COUNT; i++) {
                if (i == I_HOME || i == I_L3 || i == I_R3 || (i >= I_SLU && i <= I_SLR) || i >= I_E1) continue;
                if (l < n) l += (size_t)snprintf(out + l, n - l, "%s.%s.%s=%s\n", nun ? "gnun" : "gside", lay ? "home" : "base", INPUT_NAMES[i], GO_NAMES[gmap[nun][lay][i]]);
            }
    return l < n ? l : n - 1;
}
static void pressed_str(char *out, size_t n) {
    bool dn[I_COUNT] = {0}, wd[I_COUNT] = {0}; bool lay = false, wlay = false;
    float lx = 0, ly = 0, rx = 0, ry = 0, wlx = 0, wly = 0, best = -1;
    for (int k = 0; k < MAX_PADS; k++) {
        Pad *p = pads[k];
        if (!p || p->wii >= 2) continue;
        if (p->wii == 1) {
            for (int i = 0; i < I_COUNT; i++) if (p->down[i]) wd[i] = true;
            if (layer_on(p)) wlay = true;
            if (fabsf(p->lx) + fabsf(p->ly) > fabsf(wlx) + fabsf(wly)) { wlx = p->lx; wly = p->ly; }
            continue;
        }
        for (int i = 0; i < I_COUNT; i++) if (p->down[i]) dn[i] = true;
        if (layer_on(p)) lay = true;
        float m = fabsf(p->lx) + fabsf(p->ly) + fabsf(p->rx) + fabsf(p->ry);
        if (m > best) { best = m; lx = p->lx; ly = p->ly; rx = p->rx; ry = p->ry; }
    }
    size_t l = 0;
    for (int w = 0; w < 2; w++) {
        bool *d = w ? wd : dn;
        l += (size_t)snprintf(out + l, n - l, "%s=", w ? "wdown" : "down");
        bool first = true;
        for (int i = 0; i < I_COUNT && l < n; i++) if (d[i]) { l += (size_t)snprintf(out + l, n - l, "%s%s", first ? "" : ",", INPUT_NAMES[i]); first = false; }
        if (first && l < n) l += (size_t)snprintf(out + l, n - l, "-");
        if (l < n) l += (size_t)snprintf(out + l, n - l, " ");
    }
    if (l < n) snprintf(out + l, n - l, "lx=%.2f ly=%.2f rx=%.2f ry=%.2f wlx=%.2f wly=%.2f layer=%s wlayer=%s seq=%u last=%s lastw=%d",
                        lx, ly, rx, ry, wlx, wly, lay ? "home" : "base", wlay ? "home" : "base", mon_seq, mon_last[0] ? mon_last : "-", mon_last_w ? 1 : 0);
}

static void combo_check(Pad *p) {
    bool d = combo_down(p);
    if (d && !p->combo_armed && !p->combo_latch) {
        p->combo_armed = true;
        p->combo_since = clock_ms();
        if (cfg.debug) logf_("Kombi: komplett, Haltezeit laeuft (%d ms)", cfg.combo_hold_ms);
    } else if (!d) {
        p->combo_armed = false;
        p->combo_latch = false;
    }
    bool m = mcombo_down(p);
    if (m && g.active && !p->mcombo_armed && !p->mcombo_latch) {
        p->mcombo_armed = true;
        p->mcombo_since = clock_ms();
    } else if (!m) {
        p->mcombo_armed = false;
        p->mcombo_latch = false;
    }
}

static bool detect_on;
static char detect_name[16];

static float acc_x, acc_y, acc_sx, acc_sy;                 /* Mausbewegung/Scrollen, die der Tick ausgibt */
static void pointer_flush(void) {                          /* aufgelaufene Mausbewegung sofort ausgeben (nicht erst im naechsten Tick) */
    int ix = (int)acc_x, iy = (int)acc_y;
    if (ix) { acc_x -= (float)ix; out_rel(REL_X, ix); }
    if (iy) { acc_y -= (float)iy; out_rel(REL_Y, iy); }
#ifndef TRAFKPAD_TEST
    if (ix || iy) out_rel_sync();
#endif
}
#define JC_TAP_MOVE_PX 150.f                               /* Zielen-Taste: kurz gedrueckt UND weniger gezeigt = Tipp (normale Taste) */

/* Richtungs-Gruppen fuer Diagonalen: 1 = linker Stick (I_SLU..I_SLR), 2 = Steuerkreuz (I_DU..I_DR); Reihenfolge je Gruppe hoch, runter, links, rechts */
static int dir_group(int i) { return (i >= I_SLU && i <= I_SLR) ? 1 : (i >= I_DU && i <= I_DR) ? 2 : 0; }
static int dir_base(int grp) { return grp == 1 ? I_SLU : I_DU; }
static int diag_slot(int grp, int o1, int o2) {               /* o1/o2: Versatz 0..3, einer senkrecht (0/1), einer waagrecht (2/3) */
    int v = o1 < 2 ? o1 : o2, h = o1 < 2 ? o2 : o1;
    int idx = v == 0 ? (h == 2 ? 0 : 1) : (h == 3 ? 2 : 3);   /* UL, UR, DR, DL */
    return (grp == 1 ? I_SUL : I_DUL) + idx;
}
static bool diag_mapped(int grp) {
    for (int k = 0; k < 4; k++) if (map_home[(grp == 1 ? I_SUL : I_DUL) + k].kind) return true;
    return false;
}
/* Richtung i wurde in der Home-Ebene gedrueckt. true = behandelt (wartet kurz bzw. loest die Diagonale aus). Kommt innerhalb der Wartezeit
 * eine senkrechte zweite Richtung dazu, wird NUR die Diagonale ausgeloest (die beiden Einzelrichtungen gelten als verschluckt). */
static bool dir_diag_press(Pad *p, int i) {
    int grp = dir_group(i);
    if (!grp || p->wii || cfg.diag_grace_ms <= 0 || !layer_on(p) || !diag_mapped(grp)) return false;
    int base = dir_base(grp), off = i - base;
    int lo = off < 2 ? 2 : 0;                                 /* senkrechte Gegenstuecke: bei i hoch/runter links/rechts und umgekehrt */
    for (int o = lo; o < lo + 2; o++) {
        int j = base + o;
        if (!p->down[j] || !p->pending[j]) continue;
        Action a = map_home[diag_slot(grp, off, o)];
        p->pending[j] = false;
        if (a.kind) {
            p->swallowed[j] = true;
            press_hold(p, i, a, true);
        } else {                                              /* Diagonale nicht belegt: beide Einzelrichtungen wie gehabt */
            press_action_l(p, j, true);
            press_action_l(p, i, true);
        }
        return true;
    }
    p->pending[i] = true; p->pending_lay[i] = true;
    p->pending_at[i] = clock_ms() + cfg.diag_grace_ms;
    return true;
}

static bool jc_tap;                                    /* Zielen-Taste kurz getippt: Aktion normal ausfuehren */
static void on_input_change(Pad *p, int i, bool down) {
    if (down && detect_on) {                   /* Mapping-Editor: naechste Eingabe nur melden, nicht ausfuehren */
        snprintf(detect_name, sizeof detect_name, "%s", INPUT_NAMES[i]);
        detect_on = false;
        if (g.active) p->ignore[i] = true;
        return;
    }
    if (monitoring() && down) {                /* Mapping-Editor offen: nur anzeigen, nichts ausfuehren */
        mon_seq++; snprintf(mon_last, sizeof mon_last, "%s", INPUT_NAMES[i]); mon_last_w = p->wii == 1;
        if (g.active) p->ignore[i] = true;
        return;
    }
    if (cfg.debug)
        logf_("INPUT %s %s%s%s%s", INPUT_NAMES[i], down ? "down" : "up", g.active ? "" : " [Modus AUS]",
              p->ignore[i] ? " [ignoriert: schon beim Einschalten gehalten]" : "", p->home ? " [Home gehalten]" : "");
    if (g.gpad) {                              /* Gamepad-Modus: Wiimote-Eingaben gehen als Gamepad nach aussen */
        if (p->ignore[i]) { if (!down) p->ignore[i] = false; combo_check(p); return; }
        if (p->wii == 1 && i != I_SLU && i != I_SLD && i != I_SLL && i != I_SLR && i < I_E1) gpad_input(p, i, down);
        else if (p->jc && i < I_SLU) gpad_pro_input(i, down);
        combo_check(p);
        return;
    }
    if (!g.active) { combo_check(p); return; }
    if (p->ignore[i]) { if (!down) p->ignore[i] = false; combo_check(p); return; }
    /* Zielen-Taste (Gyro): der Zeiger folgt SOFORT beim Druecken (kein Verzoegern). Die Taste selbst: kurz gedrueckt und kaum bewegt =
     * normale Taste (Tipp; der Klick-Ruckler wird zurueckgenommen), laenger gehalten = nur Zielen.
     * Haltezeit 0 = reine Zielen-Taste: sie loest NIE ihre normale Aktion aus (nur Gyro-Zeiger). */
    if (p->jc && cfg.jc_gyro == 1 && i == cfg.jc_gyro_btn && !jc_tap) {
        if (cfg.jc_aim_ms > 0) {
            if (down) { p->jc_aim_t0 = clock_ms(); p->jc_aim_move = p->jc_aim_dx = p->jc_aim_dy = 0; }
            else if (clock_ms() - p->jc_aim_t0 < cfg.jc_aim_ms && p->jc_aim_move < JC_TAP_MOVE_PX) {
                acc_x -= p->jc_aim_dx; acc_y -= p->jc_aim_dy; pointer_flush();
                jc_tap = true; on_input_change(p, i, true); on_input_change(p, i, false); jc_tap = false;
            }
        }
        combo_check(p); return;
    }
    if (i == I_HOME) {
        int64_t now = clock_ms();
        if (down) {
            p->home_down_at = now; p->home_used = false;
            if (p->home_armed) { p->home_armed = false; p->home_used = true; }  /* 2. Tipp = abbrechen */
            p->home = true;
        } else {
            p->home = false;
            if (cfg.home_tap && !p->home_used && now - p->home_down_at < HOME_TAP_MS) {
                p->home_armed = true; p->home_armed_until = now + HOME_ARMED_MS;
            }
        }
        combo_check(p);
        return;
    }

    if (down) {
        if (dir_diag_press(p, i)) {
            /* Home-Ebene: Richtung kann Teil einer Diagonale werden (Entscheidung nach kurzer Wartezeit bzw. mit der 2. Richtung) */
        } else if (combo_member(p, i) && cfg.combo_grace_ms > 0) {
            bool other = combo_building(p, i);
            if (other) {                      /* sieht nach Kombi aus: verschlucken */
                p->swallowed[i] = true;
                for (int j = 0; j <= I_DR; j++)
                    if (p->pending[j] && combo_partner(p, i, j)) { p->pending[j] = false; p->swallowed[j] = true; }
            } else {
                p->pending[i] = true; p->pending_lay[i] = layer_on(p);
                p->pending_at[i] = clock_ms() + cfg.combo_grace_ms;
            }
        } else press_action(p, i);
    } else {
        if (p->swallowed[i]) p->swallowed[i] = false;
        else if (p->pending[i]) { p->pending[i] = false; press_action_l(p, i, p->pending_lay[i]); release_action(p, i); }
        else release_action(p, i);
    }
    combo_check(p);
}

static void set_src(Pad *p, int i, bool is_abs, bool v) {
    bool *src = is_abs ? p->src_abs : p->src_btn;
    if (src[i] == v) return;
    src[i] = v;
    bool nd = p->src_btn[i] || p->src_abs[i];
    if (nd != p->down[i]) { p->down[i] = nd; on_input_change(p, i, nd); }
}

static float norm_axis(const Pad *p, int code, int value) {
    if (code >= 64) return 0;
    const struct input_absinfo *a = &p->ai[code];
    float range = (float)(a->maximum - a->minimum);
    if (range <= 0) return 0;
    return clampf(((float)value - (a->minimum + a->maximum) / 2.0f) / (range / 2.0f), -1.f, 1.f);
}
static float norm_trigger(const Pad *p, int code, int value) {
    if (code >= 64) return 0;
    const struct input_absinfo *a = &p->ai[code];
    float range = (float)(a->maximum - a->minimum);
    return range > 0 ? clampf(((float)value - a->minimum) / range, 0.f, 1.f) : 0;
}

static void update_left_stick(Pad *p) {
    float t = cfg.stick_thr, r = t * 0.7f;
    struct { int in; bool cur; float v; bool neg; } d[4] = {
        { I_SLU, p->src_abs[I_SLU], p->ly, true  }, { I_SLD, p->src_abs[I_SLD], p->ly, false },
        { I_SLL, p->src_abs[I_SLL], p->lx, true  }, { I_SLR, p->src_abs[I_SLR], p->lx, false },
    };
    for (int k = 0; k < 4; k++) {
        float m = d[k].neg ? -d[k].v : d[k].v;
        bool now = !cfg.mouse_left && (d[k].cur ? (m > r) : (m > t));   /* links = Maus: keine Tasten */
        set_src(p, d[k].in, true, now);
    }
}

static void pad_event(Pad *p, int type, int code, int value) {
    if (type == EV_KEY) {
        int in = -1;
        switch (code) {
        case BTN_SOUTH: in = cfg.swap_ab ? I_B : I_A; break;
        case BTN_EAST:  in = cfg.swap_ab ? I_A : I_B; break;
        case BTN_NORTH: in = cfg.swap_xy ? I_Y : I_X; break;
        case BTN_WEST:  in = cfg.swap_xy ? I_X : I_Y; break;
        case BTN_TL: in = I_L1; break;      case BTN_TR: in = I_R1; break;
        case BTN_TL2: in = I_L2; break;     case BTN_TR2: in = I_R2; break;
        case BTN_SELECT: in = I_SELECT; break; case BTN_START: in = I_START; break;
        case BTN_THUMBL: in = I_L3; break;  case BTN_THUMBR: in = I_R3; break;
        case BTN_DPAD_UP: in = I_DU; break; case BTN_DPAD_DOWN: in = I_DD; break;
        case BTN_DPAD_LEFT: in = I_DL; break; case BTN_DPAD_RIGHT: in = I_DR; break;
        }
        if (in < 0) for (int k = 0; k < p->nextra; k++) if (p->extra[k] == code) { in = I_E1 + k; break; }
        if (code == cfg.home_btn) {
            in = I_HOME;
            /* Manche Pads (8BitDo) senden Home nur als ~100 ms-Impuls, beim Halten als
             * Impulsfolge. Release deshalb verzoegern: Impulse verschmelzen zu "gehalten". */
            if (cfg.home_release_ms > 0) {
                if (value) { p->home_rel_pending = false; set_src(p, I_HOME, false, true); }
                else if (p->src_btn[I_HOME]) { p->home_rel_pending = true; p->home_rel_at = clock_ms() + cfg.home_release_ms; }
                return;
            }
        }
        if (in >= 0) set_src(p, in, false, value != 0);
    } else if (type == EV_ABS) {
        switch (code) {
        case ABS_X:  p->lx = norm_axis(p, code, value); update_left_stick(p); break;
        case ABS_Y:  p->ly = norm_axis(p, code, value); update_left_stick(p); break;
        case ABS_HAT0X: set_src(p, I_DL, true, value < 0); set_src(p, I_DR, true, value > 0); break;
        case ABS_HAT0Y: set_src(p, I_DU, true, value < 0); set_src(p, I_DD, true, value > 0); break;
        }
        if (code == ax_of(p, 0)) p->rx = norm_axis(p, code, value);
        if (code == ax_of(p, 1)) p->ry = norm_axis(p, code, value);
        if (code == ax_of(p, 2)) { float t = norm_trigger(p, code, value); set_src(p, I_L2, true, p->src_abs[I_L2] ? t > 0.35f : t > 0.5f); }
        if (code == ax_of(p, 3)) { float t = norm_trigger(p, code, value); set_src(p, I_R2, true, p->src_abs[I_R2] ? t > 0.35f : t > 0.5f); }
    }
}

/* ─────────────────────────────── Joy-Con (Switch 1) ───────────────────────────────
 * hid-nintendo legt je Joy-Con ZWEI evdev-Knoten an: "Joy-Con (L)" bzw. "(R)" (Tasten + Stick) und
 * "... (IMU)" (Beschleunigung ABS_X/Y/Z, Gyro ABS_RX/RY/RZ). Die beiden Joy-Cons erscheinen als getrennte Pads.
 *
 * Einzel-Modus (joycon_mode = single, Layout jc_layout):
 *   horizontal  : seitlich gehalten (L: Stick links, Kreuztasten rechts als A/B/X/Y; R: Stick rechts, Tasten links), Schiene (SL/SR) unten/oben
 *   horizontal_flip : dasselbe um 180 Grad gedreht
 *   vertical    : aufrecht wie ein kleiner Controller: Stick = linker Stick, L: Kreuztasten = Steuerkreuz, R: Tasten A/B/X/Y nach Lage
 *   immer: SL/SR = L1/R1, L/ZL bzw. R/ZR = L2/R2, Minus = Select, Plus = Start, Stickklick = L3, Home UND Capture = Home
 * Dual-Modus (joycon_mode = dual, nur wenn BEIDE da sind): beide zu EINEM Pad wie ein Pro Controller: Der linke Joy-Con
 *   ist das Kern-Pad, der rechte schickt seine Eingaben dorthin. Home und Capture = Home, SL/SR links = E1/E2, SL/SR rechts = E3/E4.
 * Gyro-Zeiger: Drehgeschwindigkeit -> Mausgeschwindigkeit (gleichmaessig im Tick ausgegeben, nicht als Haeppchen).
 *   "oben" kommt aus der Beschleunigung (Schwerkraft): Gieren = Drehung um die Senkrechte, Nicken = Drehung um die waagrechte
 *   Querachse zur Zeigerichtung -> Rollen (seitlich kippen) wird herausgerechnet, flach (wie eine Wii-Fernbedienung) und aufrecht. */
static int64_t jc_live_until;                              /* solange Gyro-Daten kommen, muss der Tick weiterlaufen */
enum { JCL_HORIZONTAL, JCL_FLIP, JCL_VERTICAL };

static Pad *jc_core(Pad *p) { return (p->jc == 2 && p->jcpair) ? p->jcpair : p; }

/* Paarung neu bestimmen (Pad dazugekommen/weg, Modus gewechselt). Ein Pad, dessen Rolle sich aendert, wird zurueckgesetzt. */
static void jc_refresh(void) {
    Pad *l = NULL, *r = NULL;
    for (int i = 0; i < MAX_PADS; i++) {
        if (!pads[i]) continue;
        if (pads[i]->jc == 1 && !l) l = pads[i];
        if (pads[i]->jc == 2 && !r) r = pads[i];
    }
    for (int i = 0; i < MAX_PADS; i++) {
        Pad *p = pads[i];
        if (!p || (p->jc != 1 && p->jc != 2)) continue;
        Pad *want = (cfg.jc_dual && l && r && (p == l || p == r)) ? (p == l ? r : l) : NULL;
        if (p->jcpair == want && p->jc_lay == cfg.jc_layout) continue;
        for (int k = 0; k < I_COUNT; k++) if (p->held_valid[k]) release_action(p, k);
        if (g.gpad) gpad_release_all();
        memset(p->src_btn, 0, sizeof p->src_btn); memset(p->src_abs, 0, sizeof p->src_abs); memset(p->down, 0, sizeof p->down);
        p->lx = p->ly = p->rx = p->ry = p->jc_x = p->jc_y = 0;
        p->jcpair = want; p->jc_lay = cfg.jc_layout;
        pad_apply_mode(p);
        logf_("Joy-Con (%s): %s", p->jc == 1 ? "L" : "R", want ? "verschmolzen mit dem anderen (Dual)" : "einzeln (eigener Spieler)");
    }
}

static void jc_stick_apply(Pad *p) {                          /* roher Stick -> logischer Stick/Rechter Stick des Ziel-Pads */
    Pad *t = jc_core(p);
    if (p->jcpair) {
        if (p->jc == 1) { t->lx = p->jc_x; t->ly = p->jc_y; update_left_stick(t); if (g.gpad) gpad_left(t->lx, t->ly); }
        else            { t->rx = p->jc_x; t->ry = p->jc_y; if (g.gpad) gpad_right(t->rx, t->ry); }
        return;
    }
    switch (cfg.jc_layout) {                                  /* einzeln: je nach Haltung drehen (horizontal L: gegen den Uhrzeigersinn, R: mit) */
    case JCL_VERTICAL: p->lx = p->jc_x; p->ly = p->jc_y; break;
    case JCL_FLIP:
        if (p->jc == 1) { p->lx = -p->jc_y; p->ly = p->jc_x; } else { p->lx = p->jc_y; p->ly = -p->jc_x; }
        break;
    default:
        if (p->jc == 1) { p->lx = p->jc_y; p->ly = -p->jc_x; } else { p->lx = -p->jc_y; p->ly = p->jc_x; }
    }
    update_left_stick(p);
    if (g.gpad) gpad_left(p->lx, p->ly);                      /* Gamepad-Modus: der (je nach Haltung gedrehte) Stick = linker Stick des virtuellen Pads */
}

static void jc_btn(Pad *p, int code, int v) {
    Pad *t = jc_core(p);
    bool m = p->jcpair != NULL;
    int in = -1;
    bool capture = false;
    int lay = cfg.jc_layout;
    if (p->jc == 1) {
        if (code == BTN_Z) { in = I_HOME; capture = true; }                       /* Capture = zweite Home-Taste */
        else if (m) switch (code) {
            case BTN_TL: in = I_L1; break;      case BTN_TL2: in = I_L2; break;
            case BTN_SELECT: in = I_SELECT; break; case BTN_THUMBL: in = I_L3; break;
            case BTN_DPAD_UP: in = I_DU; break; case BTN_DPAD_DOWN: in = I_DD; break;
            case BTN_DPAD_LEFT: in = I_DL; break; case BTN_DPAD_RIGHT: in = I_DR; break;
            case BTN_TR: in = I_E1; break;      case BTN_TR2: in = I_E2; break;
        } else switch (code) {
            case BTN_SELECT: in = I_SELECT; break; case BTN_THUMBL: in = I_L3; break;
            case BTN_TL: in = I_L2; break;      case BTN_TL2: in = I_R2; break;
            default:
                if (lay == JCL_VERTICAL) switch (code) {
                    case BTN_DPAD_UP: in = I_DU; break; case BTN_DPAD_DOWN: in = I_DD; break;
                    case BTN_DPAD_LEFT: in = I_DL; break; case BTN_DPAD_RIGHT: in = I_DR; break;
                    case BTN_TR: in = I_L1; break;      case BTN_TR2: in = I_R1; break;
                } else if (lay == JCL_FLIP) switch (code) {                      /* Schiene oben (im Uhrzeigersinn gedreht) */
                    case BTN_DPAD_RIGHT: in = I_A; break; case BTN_DPAD_UP: in = I_B; break;
                    case BTN_DPAD_DOWN: in = I_X; break;  case BTN_DPAD_LEFT: in = I_Y; break;
                    case BTN_TR2: in = I_L1; break;     case BTN_TR: in = I_R1; break;
                } else switch (code) {                                           /* horizontal: gegen den Uhrzeigersinn */
                    case BTN_DPAD_LEFT: in = I_A; break; case BTN_DPAD_DOWN: in = I_B; break;
                    case BTN_DPAD_UP: in = I_X; break;   case BTN_DPAD_RIGHT: in = I_Y; break;
                    case BTN_TR: in = I_L1; break;      case BTN_TR2: in = I_R1; break;
                }
        }
    } else {
        if (m) switch (code) {
            case BTN_SOUTH: in = cfg.swap_ab ? I_B : I_A; break;  case BTN_EAST: in = cfg.swap_ab ? I_A : I_B; break;
            case BTN_NORTH: in = cfg.swap_xy ? I_Y : I_X; break;  case BTN_WEST: in = cfg.swap_xy ? I_X : I_Y; break;
            case BTN_TR: in = I_R1; break;      case BTN_TR2: in = I_R2; break;
            case BTN_START: in = I_START; break; case BTN_THUMBR: in = I_R3; break; case BTN_MODE: in = I_HOME; break;
            case BTN_TL: in = I_E3; break;      case BTN_TL2: in = I_E4; break;
        } else switch (code) {
            case BTN_START: in = I_START; break; case BTN_THUMBR: in = I_L3; break; case BTN_MODE: in = I_HOME; break;
            case BTN_TR: in = I_L2; break;      case BTN_TR2: in = I_R2; break;
            default:
                if (lay == JCL_VERTICAL) switch (code) {
                    case BTN_SOUTH: in = I_A; break;  case BTN_EAST: in = I_B; break;
                    case BTN_WEST: in = I_X; break;   case BTN_NORTH: in = I_Y; break;
                    case BTN_TL: in = I_L1; break;    case BTN_TL2: in = I_R1; break;
                } else if (lay == JCL_FLIP) switch (code) {                      /* Schiene oben (gegen den Uhrzeigersinn gedreht) */
                    case BTN_WEST: in = I_A; break;   case BTN_SOUTH: in = I_B; break;
                    case BTN_NORTH: in = I_X; break;  case BTN_EAST: in = I_Y; break;
                    case BTN_TL: in = I_L1; break;    case BTN_TL2: in = I_R1; break;
                } else switch (code) {                                           /* horizontal: im Uhrzeigersinn */
                    case BTN_EAST: in = I_A; break;   case BTN_NORTH: in = I_B; break;
                    case BTN_SOUTH: in = I_X; break;  case BTN_WEST: in = I_Y; break;
                    case BTN_TL2: in = I_L1; break;   case BTN_TL: in = I_R1; break;
                }
        }
    }
    if (in >= 0) set_src(t, in, capture, v != 0);       /* Capture als zweite Quelle von Home (src_abs), Home-Taste = src_btn */
}

/* Stick-Mitte nachfuehren: ruht der Stick ~0,7 s fast regungslos nahe der Mitte, ist DAS die neue Mitte (Drift) */
static float jc_center(Pad *p, int ax, float v) {
    int64_t now = clock_ms();
    if (!p->jc_t0[ax] || now - p->jc_t0[ax] > 900) {
        if (p->jc_t0[ax] && p->jc_hi[ax] - p->jc_lo[ax] < 0.012f && fabsf((p->jc_hi[ax] + p->jc_lo[ax]) / 2) < 0.15f)
            p->jc_c[ax] = (p->jc_hi[ax] + p->jc_lo[ax]) / 2;
        p->jc_t0[ax] = now; p->jc_lo[ax] = p->jc_hi[ax] = v;
    } else { if (v < p->jc_lo[ax]) p->jc_lo[ax] = v; if (v > p->jc_hi[ax]) p->jc_hi[ax] = v; }
    return clampf(v - p->jc_c[ax], -1.f, 1.f);
}

static void jc_event(Pad *p, int type, int code, int value) {
    if (type == EV_KEY) { jc_btn(p, code, value); return; }
    if (type != EV_ABS) return;
    bool left = p->jc == 1;
    if ((left && (code == ABS_X || code == ABS_Y)) || (!left && (code == ABS_RX || code == ABS_RY))) {
        float v = norm_axis(p, code, value);
        int ax = (code == ABS_X || code == ABS_RX) ? 0 : 1;
        v = jc_center(p, ax, v);
        if (ax == 0) p->jc_x = v; else p->jc_y = v;
        jc_stick_apply(p);
    }
}

/* Gyro-Zeiger: ein Messwert (Beschleunigung + Gyro) mit der Zeit dt (s) seit dem letzten.
 * Der Zustand ("oben", Zeigerichtung, Gyro-Ruhewert) wird bei JEDEM Messwert nachgefuehrt - auch ohne gedrueckte Zielen-Taste - und
 * bleibt damit ueber alle Tastendruecke erhalten (kein Neu-Einschwingen nach dem Loslassen).
 *  - oben:  per Gyro mitgedreht und langsam an die Schwerkraft angeglichen (Komplementaerfilter): Beschleunigungen beim Bewegen
 *           verfaelschen es kaum, und es stimmt auch nach schnellen Drehungen sofort.
 *  - f:     Zeigerichtung = Richtung zum Bildschirm, waagrecht und WELTFEST (wird wie "oben" mit dem Gyro mitgedreht, nur langsam zur
 *           Joy-Con-Achse nachgezogen, solange diese halbwegs waagrecht liegt). Damit gibt es keinen Sprung, wenn man den Joy-Con ueber 90 Grad
 *           nach unten kippt (frueher wurde f jedes Mal neu aus der Joy-Con-Achse berechnet und klappte dann um).
 *  - Gieren = Drehung um "oben", Nicken = Drehung um die waagrechte Achse quer zu f; Rollen faellt dadurch heraus. */
static void v3_cross(const float *a, const float *b, float *o) { o[0] = a[1] * b[2] - a[2] * b[1]; o[1] = a[2] * b[0] - a[0] * b[2]; o[2] = a[0] * b[1] - a[1] * b[0]; }
static float v3_dot(const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static float v3_unit(float *v) { float m = sqrtf(v3_dot(v, v)); if (m > 1e-6f) { v[0] /= m; v[1] /= m; v[2] /= m; } return m; }
static Pad *jc_button_node(const Pad *imu) {                 /* der Joy-Con (Tasten-Knoten) zu diesem IMU */
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i] && pads[i]->jc == imu->jc_side && (!imu->uniq[0] || !pads[i]->uniq[0] || !strcmp(pads[i]->uniq, imu->uniq))) return pads[i];
    return NULL;
}
/* Diagnose-Aufzeichnung (TrafkPad --ctl "gyrolog on"): Rohdaten + Zwischenwerte als CSV, damit sich das Zeigerverhalten nachvollziehen laesst */
static FILE *gyro_log; static int64_t gyro_log_until;
#define GYRO_LOG_PATH "/tmp/TrafkPad-gyro.csv"
static void gyro_log_stop(void) { if (gyro_log) { fclose(gyro_log); gyro_log = NULL; } }
static bool gyro_log_start(int secs) {
    gyro_log_stop();
    gyro_log = fopen(GYRO_LOG_PATH, "w");
    if (!gyro_log) return false;
    gyro_log_until = clock_ms() + 1000 * (int64_t)secs;
    fprintf(gyro_log, "t_ms,aim,rx,ry,rz,bx,by,bz,wx,wy,wz,ax,ay,az,upx,upy,upz,fx,fy,fz,pax,wp,rest,roll,gate,vx,vy,rollx,rolly,rollz,env,rl,yx,yy,yz\n");
    return true;
}
static void gyro_log_row(const Pad *im, const float *w, bool aim, float wp, float rest, float roll) {
    int64_t now = clock_ms();
    if (now > gyro_log_until) { gyro_log_stop(); return; }
    fprintf(gyro_log, "%lld,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%d,%.1f,%.1f,%.2f,%.2f,%.1f,%.1f,%.3f,%.3f,%.3f,%.1f,%.1f,%.3f,%.3f,%.3f\n",
            (long long)now, aim, im->im_rate[0], im->im_rate[1], im->im_rate[2], im->im_bias[0], im->im_bias[1], im->im_bias[2], w[0], w[1], w[2],
            im->im_acc[0], im->im_acc[1], im->im_acc[2], im->im_up[0], im->im_up[1], im->im_up[2], im->im_f[0], im->im_f[1], im->im_f[2],
            im->im_pax, wp, rest, roll, im->im_gate, im->im_vx, im->im_vy, im->im_ax[im->im_pax][0], im->im_ax[im->im_pax][1], im->im_ax[im->im_pax][2], im->im_env, im->im_rl,
            im->im_yax[0], im->im_yax[1], im->im_yax[2]);
}
static const float AX_X_[3] = { 1.f, 0.f, 0.f }, AX_Z_[3] = { 0.f, 0.f, -1.f };
static void jc_imu_sample(Pad *imu, float dt) {
    const float DEG = 0.017453293f;
    Pad *o = jc_button_node(imu);
    float am = sqrtf(v3_dot(imu->im_acc, imu->im_acc));

    /* Gyro-Ruhewert: Fenster aus 60 Messwerten (~0,3 s). Ist darin alles (fast) ruhig, ist der Mittelwert der Ruhewert. Direkt nach dem
     * Verbinden (erste Fenster) wird ein grosser Offset grosszuegig uebernommen, danach nur noch kleine Korrekturen. */
    if (imu->im_wn == 0) for (int k = 0; k < 3; k++) { imu->im_wsum[k] = 0; imu->im_wmin[k] = imu->im_wmax[k] = imu->im_rate[k]; imu->im_amin[k] = imu->im_amax[k] = imu->im_acc[k]; }
    for (int k = 0; k < 3; k++) {
        imu->im_wsum[k] += imu->im_rate[k];
        if (imu->im_rate[k] < imu->im_wmin[k]) imu->im_wmin[k] = imu->im_rate[k];
        if (imu->im_rate[k] > imu->im_wmax[k]) imu->im_wmax[k] = imu->im_rate[k];
        if (imu->im_acc[k] < imu->im_amin[k]) imu->im_amin[k] = imu->im_acc[k];
        if (imu->im_acc[k] > imu->im_amax[k]) imu->im_amax[k] = imu->im_acc[k];
    }
    if (++imu->im_wn >= 60) {
        float sr = 0, sa = 0, dev = 0, mean[3];
        bool warm = imu->im_cal < 3;
        for (int k = 0; k < 3; k++) {
            sr = fmaxf(sr, imu->im_wmax[k] - imu->im_wmin[k]); sa = fmaxf(sa, imu->im_amax[k] - imu->im_amin[k]);
            mean[k] = imu->im_wsum[k] / (float)imu->im_wn; dev = fmaxf(dev, fabsf(mean[k] - imu->im_bias[k]));
        }
        if (sr < (warm ? 4.f : 2.5f) && sa < 0.03f && dev < (warm ? 15.f : 1.5f)) {
            float kk = warm ? 0.7f : 0.3f;
            for (int k = 0; k < 3; k++) imu->im_bias[k] += (mean[k] - imu->im_bias[k]) * kk;
            imu->im_cal++;
        }
        imu->im_wn = 0;
    }
    float w[3];
    for (int k = 0; k < 3; k++) w[k] = imu->im_rate[k] - imu->im_bias[k];
    float wm = sqrtf(v3_dot(w, w));

    /* oben */
    float *up = imu->im_up;
    if (!imu->im_ok) {
        up[0] = up[1] = 0; up[2] = 1.f;
        if (am > 0.5f) for (int k = 0; k < 3; k++) up[k] = imu->im_acc[k] / am;
        imu->im_ok = true; imu->im_f_ok = false;
    } else {
        float c[3]; v3_cross(w, up, c);                                   /* ein in der Welt feststehender Vektor dreht im Joy-Con-System gegen die Drehung */
        for (int k = 0; k < 3; k++) up[k] -= c[k] * DEG * dt;
        v3_unit(up);
        if (am > 0.8f && am < 1.2f) {                                     /* Schwerkraft ist (fast) die einzige Beschleunigung */
            float kk = wm < 10.f ? 0.03f : wm < 60.f ? 0.01f : 0.003f;
            for (int k = 0; k < 3; k++) up[k] += (imu->im_acc[k] / am - up[k]) * kk;
            v3_unit(up);
        }
    }
    /* Zeigerichtung f */
    float hx[3] = { 1 - up[0] * up[0], -up[0] * up[1], -up[0] * up[2] };           /* Joy-Con-Achse X ohne den Schwerkraftanteil (flach gehalten, wie eine Fernbedienung) */
    float hz[3] = { up[2] * up[0], up[2] * up[1], -1 + up[2] * up[2] };            /* -Z ohne den Schwerkraftanteil (aufrecht gehalten, Rueckseite zum Bildschirm) */
    float nx = sqrtf(v3_dot(hx, hx)), nz = sqrtf(v3_dot(hz, hz));
    float *cand = nx >= nz ? hx : hz, nc = nx >= nz ? nx : nz;
    float *f = imu->im_f;
    if (!imu->im_f_ok) {
        for (int k = 0; k < 3; k++) f[k] = cand[k];
        if (v3_unit(f) > 0.05f) { imu->im_f_ok = true; imu->im_pax = nx >= nz ? 0 : 1; imu->im_gate = 1.f; imu->im_gate_hold = 0.f; }
    } else {
        float c[3]; v3_cross(w, f, c);
        for (int k = 0; k < 3; k++) f[k] -= c[k] * DEG * dt;
        float d = v3_dot(f, up);
        for (int k = 0; k < 3; k++) f[k] -= d * up[k];                     /* waagrecht halten */
        if (v3_unit(f) < 0.2f) imu->im_f_ok = false;
        else if (nc > 0.75f) {                                             /* langsam zur Joy-Con-Achse nachziehen (gleiche Richtung, nie umgeklappt) */
            float cn[3] = { cand[0] / nc, cand[1] / nc, cand[2] / nc };
            float dd = v3_dot(cn, f);
            if (dd < 0) { for (int k = 0; k < 3; k++) cn[k] = -cn[k]; dd = -dd; }
            if (dd > 0.5f) {
                float r = fminf(0.5f * dt, 0.2f);
                for (int k = 0; k < 3; k++) f[k] += (cn[k] - f[k]) * r;
                v3_unit(f);
            }
        }
    }

    float vx = 0, vy = 0;
    Pad *t = o ? jc_core(o) : NULL;
    bool aim = o && g.active && !monitoring() && cfg.jc_gyro && dt > 0.f && imu->im_f_ok;
    if (aim && o->jcpair && (o->jc == 2) != (cfg.jc_gyro_src == 0)) aim = false;     /* Dual: nur der gewaehlte Joy-Con zeigt */
    if (aim && cfg.jc_gyro == 1 && (!t->down[cfg.jc_gyro_btn] || t->ignore[cfg.jc_gyro_btn])) aim = false;   /* Hold: Zielen-Taste gehalten */
    /* Haltung: X flach gehalten (wie eine Fernbedienung) oder -Z aufrecht gehalten (Rueckseite zum Bildschirm), je nachdem, welche Achse besser zu f
     * passt (mit Traegheit, nur im Ruhigen wechseln). Dazu je Haltung eine Rollachse: die Achse, um die das Handgelenk wirklich dreht. Sie liegt meist
     * NICHT genau auf der Joy-Con-Achse (der Unterarm sitzt schraeg zum Controller) und wird deshalb aus dem Rollen gelernt. */
    if (imu->im_ax[0][0] == 0.f && imu->im_ax[0][1] == 0.f && imu->im_ax[0][2] == 0.f) { imu->im_ax[0][0] = 1.f; imu->im_ax[1][2] = -1.f; }
    if (imu->im_f_ok) {
        float dxf = fabsf(f[0]), dzf = fabsf(f[2]);
        if (wm < 30.f && (imu->im_pax == 0 ? dzf > dxf * 1.25f : dxf > dzf * 1.25f)) { imu->im_pax = !imu->im_pax; imu->im_yax[0] = imu->im_yax[1] = imu->im_yax[2] = 0; }
    }
    float *ra = imu->im_ax[imu->im_pax];                                   /* Rollachse (zeigt zum Bildschirm) */
    float g_wp = 0, g_rest = 0, g_r = 0;
    if (imu->im_f_ok) {
        float wp = v3_dot(w, ra), wr[3] = { w[0] - wp * ra[0], w[1] - wp * ra[1], w[2] - wp * ra[2] };
        float rest = sqrtf(v3_dot(wr, wr)), a = fabsf(wp);
        /* Waagerechte Bezugsachse (Gieren): "oben" der Welt, soweit es quer zur Rollachse liegt. Zeigt der Joy-Con fast senkrecht, wird es unscharf:
         * dann bleibt die Achse im Joy-Con-System stehen (lokales Gieren) und springt nie um, auch nicht beim Kippen ueber 90 Grad. */
        float u1[3], da = v3_dot(up, ra); for (int k = 0; k < 3; k++) u1[k] = up[k] - da * ra[k];
        float nu = sqrtf(v3_dot(u1, u1)), hold[3], gw = 0.f;
        float *ya = imu->im_yax, dy = v3_dot(ya, ra);
        for (int k = 0; k < 3; k++) hold[k] = ya[k] - dy * ra[k];
        if (v3_unit(hold) < 0.3f) {                                        /* noch keine Achse: "oben" der Welt, sonst die Joy-Con-Achse quer zur Rollachse (Z flach, X aufrecht) */
            if (nu > 0.3f) for (int k = 0; k < 3; k++) hold[k] = u1[k] / nu;
            else {
                static const float ZP[3] = { 0.f, 0.f, 1.f }, XP[3] = { 1.f, 0.f, 0.f };
                const float *ref = imu->im_pax ? XP : ZP; float dr = v3_dot(ref, ra);
                for (int k = 0; k < 3; k++) hold[k] = ref[k] - dr * ra[k];
                v3_unit(hold);
            }
        }
        float y[3] = { hold[0], hold[1], hold[2] };
        if (nu > 0.3f) {
            float cand[3] = { u1[0] / nu, u1[1] / nu, u1[2] / nu };
            if (v3_dot(cand, hold) < 0.f) { cand[0] = -cand[0]; cand[1] = -cand[1]; cand[2] = -cand[2]; }
            gw = clampf((nu - 0.3f) / 0.3f, 0.f, 1.f);
            for (int k = 0; k < 3; k++) y[k] = gw * cand[k] + (1.f - gw) * hold[k];
            v3_unit(y);
        }
        for (int k = 0; k < 3; k++) ya[k] = y[k];
        float gain = gw / fmaxf(nu, 0.7f) + (1.f - gw);                    /* Drehrate des Strahls um die Senkrechte (Azimut) statt Drehrate um die Senkrechte */
        /* Rollen lernen: schnelle Drehung um eine Achse nahe der Rollachse (und kaum etwas anderes) zieht die Rollachse langsam dorthin */
        if (cfg.jc_roll_learn && cfg.jc_roll_gate > 0.f && a > 60.f && rest < a * tanf(cfg.jc_roll_angle * DEG) && nu > 0.5f && gw > 0.f) {
            float sg = wp >= 0.f ? 1.f : -1.f, eta = fminf(0.004f * dt / 0.005f, 0.05f);
            const float *def = imu->im_pax ? AX_Z_ : AX_X_;
            float n[3];
            for (int k = 0; k < 3; k++) n[k] = ra[k] + (sg * w[k] / sqrtf(a * a + rest * rest) - ra[k]) * eta;
            v3_unit(n);
            if (v3_dot(n, def) > cosf(50.f * DEG)) for (int k = 0; k < 3; k++) ra[k] = n[k];     /* nie weiter als 50 Grad von der Joy-Con-Achse weg */
        }
        if (aim) {
            float yaw = v3_dot(w, y) * gain, pb[3];
            v3_cross(y, ra, pb);                                           /* waagrechte Querachse: Nicken = Drehung darum (Spitze runter = positiv) */
            float pitch = v3_dot(w, pb);
            if (cfg.jc_roll_gate > 0.f) {
                /* Roll-Sperre: Drehung um die Rollachse (Handgelenk drehen) bewegt den Zeiger nicht: sie steckt weder in yaw noch in pitch (beide Achsen liegen
                 * quer dazu). Bleibt beim Rollen trotzdem Restdrehung um andere Achsen uebrig (das Handgelenk ist nie ganz sauber), wird die Zeigerbewegung
                 * zusaetzlich weich gesperrt, solange schnell gerollt wird: Huellkurve der Rollrate, damit die Sperre beim Richtungswechsel nicht aufgeht. */
                float G = cfg.jc_roll_gate;
                imu->im_env = fmaxf(a, imu->im_env * expf(-dt / 0.12f));
                imu->im_rl += (rest - imu->im_rl) * (1.f - expf(-dt / 0.06f));
                float r = 0.f;
                if (imu->im_env > G) {
                    float r0 = tanf(cfg.jc_roll_angle * DEG), r1 = r0 * 1.6f, rho = imu->im_rl / imu->im_env;
                    r = clampf((imu->im_env - G) / (0.5f * G), 0.f, 1.f) * clampf((r1 - rho) / (r1 - r0), 0.f, 1.f) * clampf((nu - 0.4f) / 0.2f, 0.f, 1.f);
                }
                if (1.f - r < imu->im_gate) imu->im_gate = 1.f - r;           /* zu: sofort */
                else if (imu->im_gate_hold <= 0.f) imu->im_gate += (1.f - r - imu->im_gate) * (1.f - expf(-dt / 0.05f));   /* auf: weich */
                if (r > 0.3f) imu->im_gate_hold = 0.05f;
                else if (imu->im_gate_hold > 0.f) imu->im_gate_hold -= dt;
                g_r = r;
            } else imu->im_gate = 1.f;
            g_wp = wp; g_rest = rest;
            if (fabsf(yaw) < 0.4f) yaw = 0;
            if (fabsf(pitch) < 0.4f) pitch = 0;
            vx = (cfg.jc_gyro_flip_x ? 1.f : -1.f) * yaw * cfg.jc_gyro_sens * imu->im_gate;           /* Pixel pro Sekunde */
            vy = (cfg.jc_gyro_flip_y ? -1.f : 1.f) * pitch * cfg.jc_gyro_sens * imu->im_gate;
        } else { imu->im_gate = 1.f; imu->im_gate_hold = 0.f; imu->im_env = imu->im_rl = 0.f; }
    }
    /* leicht glaetten (die 3 Messwerte eines Berichts kommen auf einmal), danach gibt der Tick gleichmaessig aus */
    imu->im_vx += (vx - imu->im_vx) * 0.6f;
    imu->im_vy += (vy - imu->im_vy) * 0.6f;
    if (fabsf(imu->im_vx) < 0.01f) imu->im_vx = 0;
    if (fabsf(imu->im_vy) < 0.01f) imu->im_vy = 0;
    if (aim && t) t->jc_aim_move += hypotf(imu->im_vx, imu->im_vy) * dt;
    imu->im_live = clock_ms() + 60;                              /* ohne neue Daten stoppt der Zeiger nach 60 ms */
    if (imu->im_vx != 0 || imu->im_vy != 0) jc_live_until = imu->im_live;
    if (gyro_log) gyro_log_row(imu, w, aim, g_wp, g_rest, g_r);
}

/* ─────────────────────────────── Wiimote ───────────────────────────────
 * hid-wiimote legt mehrere evdev-Knoten an: "Nintendo Wii Remote" (Tasten, Rumble),
 * "... Nunchuk" (Stick, C, Z) und "... IR" (bis zu 4 Kamerapunkte). Alle drei fliessen
 * in EIN logisches Pad (den Tasten-Knoten): Home-Ebene, Toggle usw. gelten gemeinsam.
 * Zeiger: absolutes uinput-Geraet "TrafkPad Pointer", Mitte der beiden Sensorleisten-Punkte. */
/* Bei mehreren Wiimotes gehoeren Nunchuk/IR zum Wiimote mit gleicher Adresse (uniq).
 * Der IR-Zeiger kommt nur vom ersten (Haupt-)Wiimote. */
static Pad *wii_core_for(const Pad *src) {
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i] && pads[i]->wii == 1 && (!src->uniq[0] || !pads[i]->uniq[0] || !strcmp(pads[i]->uniq, src->uniq))) return pads[i];
    return NULL;
}
static bool wii_ir_primary(const Pad *ir_pad) {
    for (int i = 0; i < MAX_PADS; i++)
        if (pads[i] && pads[i]->wii == 1) return !ir_pad->uniq[0] || !pads[i]->uniq[0] || !strcmp(pads[i]->uniq, ir_pad->uniq);
    return false;
}

/* Kalibrierung: 1 = oben links zeigen + A, 2 = unten rechts zeigen + A */
static int wii_cal_step;
static float cal_u0 = 0.20f, cal_v0 = 0.20f, cal_u1 = 0.80f, cal_v1 = 0.80f;   /* Kamerabereich = Bildschirm */
static void wii_cal_save(void);
static void wii_cal_notify(const char *msg);
static bool ir_vis_now(void);
static float ir_u_now(void), ir_v_now(void);

static void wii_button(Pad *p, int code, int value) {
    int in = -1;
    if (wii_cal_step && code == BTN_SOUTH) {
        if (value == 1 && ir_vis_now()) {
            if (wii_cal_step == 1) { cal_u0 = ir_u_now(); cal_v0 = ir_v_now(); wii_cal_step = 2; wii_cal_notify("Kalibrierung 2/2: auf die UNTERE RECHTE Bildschirmecke zeigen und A druecken"); }
            else if (ir_u_now() - cal_u0 > 0.05f && ir_v_now() - cal_v0 > 0.05f) { cal_u1 = ir_u_now(); cal_v1 = ir_v_now(); wii_cal_step = 0; wii_cal_save(); wii_cal_notify("Kalibrierung fertig"); }
            else wii_cal_notify("Unten rechts muss unter/rechts von oben links liegen - nochmal");
        } else if (value == 1) wii_cal_notify("Sensorleiste nicht sichtbar");
        return;                              /* A gehoert waehrend der Kalibrierung nur der Kalibrierung */
    }
    switch (code) {
    case BTN_SOUTH: in = I_L2; break;       /* A = Linksklick */
    case BTN_EAST:  in = I_R2; break;       /* B (Zielknopf) = Rechtsklick */
    case BTN_1: in = I_A; break;            /* 1 = Space   */
    case BTN_2: in = I_B; break;            /* 2 = X       */
    case KEY_NEXT: in = I_START; break;     /* +  */
    case KEY_PREVIOUS: in = I_SELECT; break;/* -  */
    case BTN_MODE: in = I_HOME; break;
    case KEY_UP: in = I_DU; break;   case KEY_DOWN: in = I_DD; break;
    case KEY_LEFT: in = I_DL; break; case KEY_RIGHT: in = I_DR; break;
    }
    if (in >= 0 && value != 2) set_src(p, in, false, value != 0);
}

#define NUN_RANGE 95.0f
static void wii_nunchuk(Pad *p, int type, int code, int value) {
    Pad *c = wii_core_for(p);
    if (!c) return;
    if (type == EV_KEY) {
        if (code == BTN_Z && value != 2) set_src(c, I_L1, false, value != 0);   /* Z = Q */
        if (code == BTN_C && value != 2) set_src(c, I_R1, false, value != 0);   /* C = E */
    } else if (type == EV_ABS) {
        float sg = cfg.wii_nun_flip_y ? -1.f : 1.f;
        if (code == ABS_HAT0X) { c->lx = clampf((value - p->cx) / NUN_RANGE, -1.f, 1.f); update_left_stick(c); }
        if (code == ABS_HAT0Y) { c->ly = sg * clampf((value - p->cy) / NUN_RANGE, -1.f, 1.f); update_left_stick(c); }
        if (g.gpad && (code == ABS_HAT0X || code == ABS_HAT0Y)) {
            float x = c->lx, y = c->ly, m = hypotf(x, y);
            if (m < 0.12f) x = y = 0;                      /* kleine Totzone gegen Zittern */
            gpad_left(x, y);
        }
    }
}

/* Modus: absolut (Desktop), relativ/Joystick (Spiele mit Mausfang). Umschalten per Tastenkombi
 * (wii_mode_combo) oder Socket ("wii-mode toggle"); bleibt bis zum naechsten Config-Reload. */
static int wii_mode_rt = -1;
static int wii_mode_eff(void) { return wii_mode_rt >= 0 ? wii_mode_rt : cfg.wii_mode; }
static void wii_mode_toggle(void) {
    static const char *names[] = { "absolut", "relativ", "Joystick" };
    wii_mode_rt = (wii_mode_eff() + 1) % 3;                 /* absolut -> relativ -> Joystick -> absolut */
    char m[96]; snprintf(m, sizeof m, "Zeiger-Modus: %s", names[wii_mode_rt]); wii_cal_notify(m);
}
static float act_rect[4]; static bool act_ok;
static void set_active_mon(const char *name) {
    char list[sizeof cfg.wii_mons]; snprintf(list, sizeof list, "%s", cfg.wii_mons);
    for (char *e = strtok(list, ";"); e; e = strtok(NULL, ";")) {
        char nm[64]; float a, b, c2, d;
        if (sscanf(e, "%63s %f %f %f %f", nm, &a, &b, &c2, &d) == 5 && !strcmp(nm, name) && c2 - a > 0.01f && d - b > 0.01f) {
            act_rect[0] = a; act_rect[1] = b; act_rect[2] = c2; act_rect[3] = d; act_ok = true;
        }
    }
}
/* Echte Monitor-Geometrie von Hyprland ("hyprctl monitors -j"): der Zeigerbereich "aktiver Workspace" rechnet
 * damit selbst (Bounding-Box aller Monitore = Flaeche des absoluten Zeigegeraets), statt sich auf beim Einrichten
 * gespeicherte Anteile zu verlassen (die veralten, wenn sich Aufloesung/Skalierung/Anordnung aendern). */
typedef struct { char name[64]; float x, y, w, h, scale; int transform; bool focused; } HMon;
static int hypr_parse_monitors(const char *buf, HMon *m, int max) {
    int depth = 0, cnt = -1; bool instr = false;
    for (const char *c = buf; *c; c++) {
        if (instr) { if (*c == '\\' && c[1]) c++; else if (*c == '"') instr = false; continue; }
        if (*c == '{' || *c == '[') {
            depth++;
            if (*c == '{' && depth == 2) { if (++cnt >= max) { cnt = max - 1; break; } memset(&m[cnt], 0, sizeof m[cnt]); m[cnt].scale = 1.f; }
            continue;
        }
        if (*c == '}' || *c == ']') { depth--; continue; }
        if (*c != '"') continue;
        if (depth != 2 || cnt < 0) { instr = true; continue; }
        char key[32]; int i = 0; const char *q = c + 1;
        while (*q && *q != '"' && i < 31) key[i++] = *q++;
        key[i] = 0;
        if (*q != '"') break;
        const char *v = q + 1; while (isspace((unsigned char)*v)) v++;
        if (*v != ':') { c = q; continue; }                      /* war ein String-Wert */
        v++; while (isspace((unsigned char)*v)) v++;
        if (!strcmp(key, "name") && *v == '"') { v++; size_t k = 0; while (*v && *v != '"' && k < sizeof m[cnt].name - 1) m[cnt].name[k++] = *v++; m[cnt].name[k] = 0; }
        else if (!strcmp(key, "width")) m[cnt].w = (float)atof(v);
        else if (!strcmp(key, "height")) m[cnt].h = (float)atof(v);
        else if (!strcmp(key, "x")) m[cnt].x = (float)atof(v);
        else if (!strcmp(key, "y")) m[cnt].y = (float)atof(v);
        else if (!strcmp(key, "scale")) { float sc = (float)atof(v); if (sc > 0.f) m[cnt].scale = sc; }
        else if (!strcmp(key, "transform")) m[cnt].transform = atoi(v);
        else if (!strcmp(key, "focused")) m[cnt].focused = !strncmp(v, "true", 4);
        c = q;
    }
    return cnt + 1;
}
/* Aus der Monitorliste den Bereich (Anteile der Bounding-Box) von "name" bzw. dem fokussierten Monitor (name == NULL) */
static bool hypr_rect_from(const HMon *m, int n, const char *name, float out[4]) {
    float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f; int sel = -1;
    for (int i = 0; i < n; i++) {
        float w = m[i].w / m[i].scale, h = m[i].h / m[i].scale;
        if (m[i].transform % 2) { float t = w; w = h; h = t; }
        if (m[i].x < bx0) bx0 = m[i].x;
        if (m[i].y < by0) by0 = m[i].y;
        if (m[i].x + w > bx1) bx1 = m[i].x + w;
        if (m[i].y + h > by1) by1 = m[i].y + h;
        if (name ? !strcmp(m[i].name, name) : m[i].focused) sel = i;
    }
    if (sel < 0 || bx1 <= bx0 || by1 <= by0) return false;
    float w = m[sel].w / m[sel].scale, h = m[sel].h / m[sel].scale;
    if (m[sel].transform % 2) { float t = w; w = h; h = t; }
    out[0] = (m[sel].x - bx0) / (bx1 - bx0); out[1] = (m[sel].y - by0) / (by1 - by0);
    out[2] = (m[sel].x + w - bx0) / (bx1 - bx0); out[3] = (m[sel].y + h - by0) / (by1 - by0);
    return true;
}
static bool hypr_query_active(const char *name) {
#ifdef TRAFKPAD_TEST
    (void)name; return false;
#else
    FILE *f = popen("hyprctl monitors -j 2>/dev/null", "r");
    if (!f) return false;
    static char buf[65536];
    size_t n = fread(buf, 1, sizeof buf - 1, f); buf[n] = 0; pclose(f);
    HMon m[8]; int cnt = hypr_parse_monitors(buf, m, 8);
    float r[4];
    if (cnt > 0 && hypr_rect_from(m, cnt, name, r)) { memcpy(act_rect, r, sizeof r); act_ok = true; return true; }
    return false;
#endif
}
static void hypr_line(const char *line) {
    int pre = !strncmp(line, "focusedmonv2>>", 14) ? 14 : !strncmp(line, "focusedmon>>", 12) ? 12 : 0;
    if (!pre) return;                                           /* aktiver Workspace/Monitor wechselt */
    char name[64]; size_t i = 0;
    for (const char *c = line + pre; *c && *c != ',' && i < sizeof name - 1; c++) name[i++] = *c;
    name[i] = 0;
    if (!hypr_query_active(name)) set_active_mon(name);
}

/* IR-Zeiger */
static struct {
    bool have2, vis, init, theta_ok;
    int64_t lost_at;         /* seit wann der Zeiger nicht mehr gesehen wird (ms) */
    float theta;             /* Rollwinkel der Sensorleiste im Kamerabild (rad), fortlaufend verfolgt */
    float pa[2], pb[2], mid[2];
    float u, v;              /* roh, normiert 0..1 (nach Spiegelung) */
    float sx, sy;            /* geglaettet, Bildschirm 0..1 */
    int last_x, last_y;
    float tx, ty;            /* Ziel (kalibriert, 0..1) */
    bool dirty, fresh;       /* neue Rohdaten da / Zeiger gerade neu aufgetaucht */
    Pad *pad;                /* IR-Knoten */
} ir;
static void ir_reset_orientation(void) { ir.theta_ok = false; ir.have2 = false; }
static bool ir_vis_now(void) { return ir.vis; }
static float ir_u_now(void) { return ir.u; }
static float ir_v_now(void) { return ir.v; }


static void ir_process(const int pts[][2], int n) {
    if (n <= 0) { if (ir.vis) ir.lost_at = clock_ms(); ir.vis = false; return; }
    if (!ir.vis && ir.theta_ok && ir.lost_at && clock_ms() - ir.lost_at > 800) ir.theta_ok = false;   /* lange weg: Winkel neu bestimmen (sonst bleibt die 180-Grad-Wahl von frueher haengen) */
    float mx_, my_;
    if (n >= 2) {
        int bi = 0, bj = 1; float bd = -1;
        for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) {
            float d = hypotf((float)(pts[i][0] - pts[j][0]), (float)(pts[i][1] - pts[j][1]));
            if (d > bd) { bd = d; bi = i; bj = j; }
        }
        ir.pa[0] = pts[bi][0]; ir.pa[1] = pts[bi][1]; ir.pb[0] = pts[bj][0]; ir.pb[1] = pts[bj][1];
        ir.have2 = true;
        mx_ = (ir.pa[0] + ir.pb[0]) / 2; my_ = (ir.pa[1] + ir.pb[1]) / 2;
        /* Rollwinkel: Richtung der Linie durch beide Punkte. Die Leiste sieht um 180 Grad gedreht gleich aus,
         * darum den zum letzten Winkel naechsten der beiden Kandidaten nehmen (beim ersten Mal: -90..90 Grad). */
        float th = atan2f(ir.pb[1] - ir.pa[1], ir.pb[0] - ir.pa[0]);
        const float PI_ = 3.14159265f;
        if (ir.theta_ok) {
            while (th - ir.theta > PI_ / 2) th -= PI_;
            while (th - ir.theta < -PI_ / 2) th += PI_;
        } else {
            while (th > PI_ / 2) th -= PI_;
            while (th <= -PI_ / 2) th += PI_;
        }
        ir.theta = th; ir.theta_ok = true;
    } else {
        float q[2] = { (float)pts[0][0], (float)pts[0][1] };
        if (ir.have2) {      /* ein Punkt sichtbar: Versatz zur letzten Mitte vom naeheren Punkt uebernehmen */
            float da = hypotf(q[0] - ir.pa[0], q[1] - ir.pa[1]), db = hypotf(q[0] - ir.pb[0], q[1] - ir.pb[1]);
            float *near_ = da <= db ? ir.pa : ir.pb;
            float ox = (ir.pa[0] + ir.pb[0]) / 2 - near_[0], oy = (ir.pa[1] + ir.pb[1]) / 2 - near_[1];
            near_[0] = q[0]; near_[1] = q[1];
            mx_ = q[0] + ox; my_ = q[1] + oy;
        } else { mx_ = q[0]; my_ = q[1]; }
    }
    if (cfg.wii_roll && ir.theta_ok && ir.have2) {      /* Bildmitte um -Rollwinkel zurueckdrehen */
        float cx = mx_ - 511.5f, cy = my_ - 383.5f, c = cosf(ir.theta), s = sinf(ir.theta);
        mx_ = 511.5f + c * cx + s * cy; my_ = 383.5f - s * cx + c * cy;
    }
    if (!ir.vis) ir.fresh = true;
    ir.vis = true;
    float u = clampf(mx_ / 1023.f, 0.f, 1.f), v = clampf(my_ / 767.f, 0.f, 1.f);
    if (cfg.wii_flip_x) u = 1.f - u;
    if (cfg.wii_flip_y) v = 1.f - v;
    ir.u = u; ir.v = v;
    ir.tx = clampf((u - cal_u0) / (cal_u1 - cal_u0), 0.f, 1.f);
    ir.ty = clampf((v - cal_v0) / (cal_v1 - cal_v0), 0.f, 1.f);
    if (cfg.wii_edge > 0.f) {          /* die aeusseren Prozent der Kamera = Bildschirmrand (Rand sonst kaum erreichbar) */
        float e = cfg.wii_edge, k = 1.f / (1.f - 2.f * e);
        ir.tx = clampf((ir.tx - e) * k, 0.f, 1.f); ir.ty = clampf((ir.ty - e) * k, 0.f, 1.f);
    }
}

/* Glaettung nach ZEIT (nicht pro Ereignis) und Ausgabe; wird vom Tick aufgerufen. */
static void ir_emit(float dt) {
    static bool prev_reset;
    if (!ir.vis) { prev_reset = true; if (g.gpad) gpad_right(0, 0); return; }
    if (!ir.init || ir.fresh) { prev_reset = true; ir.sx = ir.tx; ir.sy = ir.ty; ir.init = true; ir.fresh = false; ir.last_x = ir.last_y = -1; }
    else {
        float d = hypotf(ir.tx - ir.sx, ir.ty - ir.sy);
        float a = cfg.wii_tau > 0.f ? 1.f - expf(-dt / cfg.wii_tau) : 1.f;
        if (d > 0.25f) a = clampf(a + (d - 0.25f) * 4.f, a, 1.f);   /* nur echte Spruenge (neuer Zielpunkt) ohne Verzoegerung */
        ir.sx += (ir.tx - ir.sx) * a; ir.sy += (ir.ty - ir.sy) * a;
    }
    if (g.gpad && cfg.wii_pointer && !monitoring()) {          /* Gamepad-Modus: Zeigerabstand zur Mitte = rechter Stick */
        float vx = (ir.sx - 0.5f) * 2.f, vy = (ir.sy - 0.5f) * 2.f, dz = 0.12f, mag = hypotf(vx, vy);
        if (ir.pad && wii_has_nunchuk(ir.pad) && mag > dz) { float k = clampf((mag - dz) / (1.f - dz), 0.f, 1.f) / mag; gpad_right(vx * k, vy * k); }
        else gpad_right(0, 0);               /* seitlich ohne Nunchuk wird der Zeiger nicht gebraucht (Wiimote liegt quer) */
        return;
    }
    if (!g.active || !cfg.wii_pointer || monitoring()) return;
    int mode = wii_mode_eff();
    static float racc_x, racc_y, prev_sx, prev_sy; static bool prev_ok; static int prev_mode;
    if (mode != prev_mode || prev_reset) { prev_ok = false; racc_x = racc_y = 0; prev_mode = mode; prev_reset = false; }
    if (mode != 0) {
        float fx = 0, fy = 0;
        if (mode == 1) {                                   /* Delta wie eine Maus */
            if (prev_ok) { fx = (ir.sx - prev_sx) * cfg.wii_rel_scale; fy = (ir.sy - prev_sy) * cfg.wii_rel_scale * 0.5625f; }
            prev_sx = ir.sx; prev_sy = ir.sy; prev_ok = true;
        } else {                                            /* Abstand zur Bildschirmmitte = Geschwindigkeit */
            float vx = (ir.sx - 0.5f) * 2.f, vy = (ir.sy - 0.5f) * 2.f, dz = 0.15f;
            float mag = hypotf(vx, vy);
            if (mag > dz) {
                float k = powf(clampf((mag - dz) / (1.f - dz), 0.f, 1.f), 1.5f) / mag;
                fx = vx * k * cfg.mouse_speed * dt; fy = vy * k * cfg.mouse_speed * dt;
            }
        }
        racc_x += fx; racc_y += fy;
        int ix = (int)racc_x, iy = (int)racc_y;
        racc_x -= ix; racc_y -= iy;
        if (ix) out_rel(REL_X, ix);
        if (iy) out_rel(REL_Y, iy);
#ifndef TRAFKPAD_TEST
        if (ix || iy) out_rel_sync();
#endif
        return;
    }
    prev_ok = false;
    float rc[4] = { cfg.wii_x0, cfg.wii_y0, cfg.wii_x1, cfg.wii_y1 };
    if (cfg.wii_area_active) {                 /* Sicherheitsnetz: Monitor alle paar Sekunden neu erfragen (verpasste Events, geaenderte Anordnung) */
        static int64_t last_q = -100000; int64_t tn = clock_ms();
        if (tn - last_q > 3000) { last_q = tn; hypr_query_active(NULL); }
    }
    if (cfg.wii_area_active && !act_ok && cfg.wii_cur[0]) set_active_mon(cfg.wii_cur);
    if (cfg.wii_area_active && act_ok) memcpy(rc, act_rect, sizeof rc);
    int ox = (int)((rc[0] + ir.sx * (rc[2] - rc[0])) * 32767.f + 0.5f);
    int oy = (int)((rc[1] + ir.sy * (rc[3] - rc[1])) * 32767.f + 0.5f);
    if (ox == ir.last_x && oy == ir.last_y) return;
    ir.last_x = ox; ir.last_y = oy;
    out_abs(ABS_X, ox); out_abs(ABS_Y, oy);
#ifndef TRAFKPAD_TEST
    out_abs_sync();
#endif
}

/* Rohpunkte aus dem libevdev-Zustand des IR-Knotens lesen (erst im Tick: ein IR-Bericht kommt
 * in mehreren SYN-Paketen, halbe Zustaende duerfen nicht ausgewertet werden). */
static void ir_poll(void) {
    if (!ir.dirty || !ir.pad) return;
    ir.dirty = false;
    int pts[4][2], n = 0;
    for (int k = 0; k < 4; k++) {
        int x = libevdev_get_event_value(ir.pad->dev, EV_ABS, ABS_HAT0X + 2 * k);
        int y = libevdev_get_event_value(ir.pad->dev, EV_ABS, ABS_HAT0Y + 2 * k);
        if (x >= 1023 && y >= 1023) continue;
        pts[n][0] = x; pts[n][1] = y; n++;
    }
    ir_process(pts, n);
}

/* ─────────────────────────── Tick: Maus, Scrollen, Timer ─────────────────────────── */
static int notch_x, notch_y;
static int64_t last_tick;

/* Welcher Stick steuert Maus/Scrollen? (Standard rechts; mouse_stick = left: linker Stick) */
static float mx(const Pad *p) { return cfg.mouse_left ? p->lx : p->rx; }
static float my(const Pad *p) { return cfg.mouse_left ? p->ly : p->ry; }
static bool rstick_live(const Pad *p) { return hypotf(mx(p), my(p)) > cfg.mouse_dz; }

static void emit_wheel(int hires_code, int legacy_code, float *acc, int *notch) {
    int h = (int)*acc;
    if (!h) return;
    *acc -= h;
    out_rel(hires_code, h);
    *notch += h;
    while (*notch >= 120)  { out_rel(legacy_code, 1);  *notch -= 120; }
    while (*notch <= -120) { out_rel(legacy_code, -1); *notch += 120; }
}

/* true = weitere Ticks noetig */
static bool tick(int64_t now) {
    bool need = false;
    float dt = last_tick ? (float)(now - last_tick) / 1000.f : 0.f;
    if (dt > 0.05f) dt = 0.05f;
    last_tick = now;

    for (int n = 0; n < MAX_PADS; n++) {
        Pad *p = pads[n];
        if (!p) continue;
        if (p->rumble_off_at) { if (now >= p->rumble_off_at) rumble_stop(p); else need = true; }
        if (p->home_rel_pending) {
            if (now >= p->home_rel_at) { p->home_rel_pending = false; set_src(p, I_HOME, false, false); return true; }
            need = true;
        }
        for (int i = 0; i < I_COUNT; i++)
            if (p->pending[i]) {
                if (now >= p->pending_at[i]) { p->pending[i] = false; press_action_l(p, i, p->pending_lay[i]); }
                else need = true;
            }
        if (p->combo_armed) {
            if (!combo_down(p)) { p->combo_armed = false; if (cfg.debug) logf_("Kombi: vor Ablauf losgelassen"); }
            else if (now - p->combo_since >= cfg.combo_hold_ms) {
                p->combo_armed = false;
                p->combo_latch = true;
                set_mode(mode_next(cur_mode()), true);          /* Tastatur -> Gamepad -> Aus -> Tastatur */
                return true;                  /* Zustand hat sich geaendert, neu bewerten */
            } else need = true;
        }
        if (p->mcombo_armed) {
            if (!g.active || !mcombo_down(p)) p->mcombo_armed = false;
            else if (now - p->mcombo_since >= cfg.wii_mode_hold_ms) {
                p->mcombo_armed = false; p->mcombo_latch = true;
                wii_mode_toggle(); rumble(p, 120);
            } else need = true;
        }
        if (p->jc == 3 && p->im_live > now && (p->im_vx != 0 || p->im_vy != 0)) {   /* Gyro-Zeiger: gleichmaessig ausgeben */
            if (g.active && !monitoring()) {
                acc_x += p->im_vx * dt; acc_y += p->im_vy * dt;
                Pad *jo = jc_button_node(p), *jt = jo ? jc_core(jo) : NULL;
                if (jt) { jt->jc_aim_dx += p->im_vx * dt; jt->jc_aim_dy += p->im_vy * dt; }
            }
            need = true;
        }
        if (g.active)                              /* Scroll-Aktionen (Mapping): laufen solange die Taste gehalten wird */
            for (int i = 0; i < I_COUNT; i++)
                if (p->held_valid[i] && p->held[i].kind == 3) {
                    float sp = cfg.scroll_speed * dt * (cfg.scroll_invert ? -1.f : 1.f);
                    switch (p->held[i].code) { case 0: acc_sy += sp; break; case 1: acc_sy -= sp; break; case 2: acc_sx -= sp; break; default: acc_sx += sp; }
                    need = true;
                }
        if (!g.active || !rstick_live(p) || monitoring()) continue;
        need = true;
        float mag = hypotf(mx(p), my(p));
        float s = clampf((mag - cfg.mouse_dz) / (1.f - cfg.mouse_dz), 0.f, 1.f);
        s = powf(s, cfg.mouse_curve);
        float ux = mx(p) / mag, uy = my(p) / mag;
        int smode = layer_on(p) ? cfg.stick_home : cfg.stick_base;
        if (smode == 0) continue;
        if (layer_on(p) && !p->wii && p->down[SHIFT_IN] && map_home[SHIFT_IN].kind == 0) continue;   /* Shift-Ebene (Home + R3): Zeigerstick unbelegt */
        if (smode == 2) {                      /* Scrollen */
            float sp = cfg.scroll_speed * s * dt;
            acc_sx += ux * sp * (cfg.scroll_invert ? -1.f : 1.f);
            acc_sy += -uy * sp * (cfg.scroll_invert ? -1.f : 1.f);
        } else {
            acc_x += ux * cfg.mouse_speed * s * dt;
            acc_y += uy * cfg.mouse_speed * s * dt;
        }
    }
    bool any = false;
    int ix = (int)acc_x, iy = (int)acc_y;
    if (ix) { acc_x -= ix; out_rel(REL_X, ix); any = true; }
    if (iy) { acc_y -= iy; out_rel(REL_Y, iy); any = true; }
    int before = (int)(acc_sx != 0) + (int)(acc_sy != 0);
    (void)before;
    if ((int)acc_sy) { emit_wheel(REL_WHEEL_HI_RES, REL_WHEEL, &acc_sy, &notch_y); any = true; }
    if ((int)acc_sx) { emit_wheel(REL_HWHEEL_HI_RES, REL_HWHEEL, &acc_sx, &notch_x); any = true; }
#ifndef TRAFKPAD_TEST
    if (any) out_rel_sync();
#else
    (void)any;
#endif
    ir_poll();
    ir_emit(dt);
    if (ir.vis && (g.active || g.gpad) && cfg.wii_pointer) need = true;
    if (jc_live_until > now) need = true;
    return need;
}

#ifndef TRAFKPAD_TEST
/* ─────────────────────────────── Geraete ─────────────────────────────── */
static int epfd = -1, tickfd = -1, infd = -1, sockfd = -1, hyprfd = -1;
static int64_t hypr_retry_at;
static char hbuf[1024];
static size_t hlen;
static bool tick_armed;
static int64_t rescan_at;

/* Hyprland-Eventsocket: focusedmon>> -> Zeigerbereich folgt dem aktiven Monitor */
static bool hypr_wanted(void) { return cfg.wii_area_active; }
static void hypr_close(void) {
    if (hyprfd >= 0) { epoll_ctl(epfd, EPOLL_CTL_DEL, hyprfd, NULL); close(hyprfd); hyprfd = -1; }
    hlen = 0;
}
static void hypr_connect(void) {
    hypr_retry_at = clock_ms() + 5000;
    const char *xrd = getenv("XDG_RUNTIME_DIR"), *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!xrd || !sig || !hypr_wanted()) return;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s/hypr/%s/.socket2.sock", xrd, sig);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return; }
    struct epoll_event e = { .events = EPOLLIN, .data.ptr = &hyprfd };
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &e) < 0) { close(fd); return; }
    hyprfd = fd; hlen = 0;
}
static void hypr_read(void) {
    ssize_t n = read(hyprfd, hbuf + hlen, sizeof hbuf - 1 - hlen);
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) { hypr_close(); return; }
    if (n < 0) return;
    hlen += (size_t)n; hbuf[hlen] = 0;
    char *start = hbuf, *nl;
    while ((nl = strchr(start, '\n'))) { *nl = 0; hypr_line(start); start = nl + 1; }
    hlen = strlen(start); memmove(hbuf, start, hlen + 1);
    if (hlen >= sizeof hbuf - 1) hlen = 0;      /* Zeile zu lang: verwerfen */
}

static void tick_set(bool on) {
    if (on == tick_armed) return;
    struct itimerspec its = {0};
    if (on) {
        its.it_interval.tv_nsec = TICK_MS * 1000000L;
        its.it_value.tv_nsec = TICK_MS * 1000000L;
        last_tick = clock_ms();
    }
    timerfd_settime(tickfd, 0, &its, NULL);
    tick_armed = on;
}
static bool need_tick(void) {
    for (int n = 0; n < MAX_PADS; n++) {
        Pad *p = pads[n];
        if (!p) continue;
        if (p->rumble_off_at) return true;
        if (p->combo_armed || p->mcombo_armed || p->home_rel_pending || (g.active && rstick_live(p))) return true;
        for (int i = 0; i < I_COUNT; i++) if (g.active && p->held_valid[i] && p->held[i].kind == 3) return true;
        if (p->wii == 3 && (ir.dirty || (ir.vis && (g.active || g.gpad) && cfg.wii_pointer))) return true;
        if (p->jc == 3 && jc_live_until > clock_ms()) return true;
        for (int i = 0; i < I_COUNT; i++) if (p->pending[i]) return true;
    }
    return false;
}
static void update_tick(void) { tick_set(need_tick()); }

static void pad_close(Pad *p) {
    if (ir.pad == p) { ir.pad = NULL; ir.vis = false; ir.dirty = false; }
    for (int k = 0; k < I_COUNT; k++) if (p->held_valid[k]) release_action(p, k);
    if (p->rumble_off_at) rumble_stop(p);
    if (p->fd >= 0) epoll_ctl(epfd, EPOLL_CTL_DEL, p->fd, NULL);
    if (p->dev) libevdev_free(p->dev);
    if (p->fd >= 0) close(p->fd);
    for (int i = 0; i < MAX_PADS; i++) if (pads[i] == p) pads[i] = NULL;
    if (p->jc == 1 || p->jc == 2) { p->jc = 0; jc_refresh(); }      /* der Partner wird wieder zum Einzel-Pad */
    logf_("Pad entfernt: %s", p->name);
    free(p);
}

static bool pad_known(const char *path) {
    for (int i = 0; i < MAX_PADS; i++) if (pads[i] && !strcmp(pads[i]->path, path)) return true;
    return false;
}

static void pad_try_open(const char *path) {
    if (pad_known(path)) return;
    int fd = open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) { if (errno == EACCES) rescan_at = clock_ms() + 300; return; }
    struct libevdev *dev = NULL;
    if (libevdev_new_from_fd(fd, &dev) < 0) { close(fd); return; }
    const char *nm = libevdev_get_name(dev);
    int wk = 0;
    if (nm && !strcmp(nm, "Nintendo Wii Remote") && libevdev_has_event_code(dev, EV_KEY, BTN_1)) wk = 1;
    else if (nm && !strcmp(nm, "Nintendo Wii Remote Nunchuk")) wk = 2;
    else if (nm && !strcmp(nm, "Nintendo Wii Remote IR")) wk = 3;
    int jk = 0, jside = 0;                    /* Joy-Con: 1 L, 2 R, 3 IMU (jside = zu welchem) */
    if (nm && strcasestr(nm, "Joy-Con")) {
        bool imu = strcasestr(nm, "(IMU)") != NULL;
        if (strstr(nm, "(L)") || strcasestr(nm, "Left")) jside = 1;
        else if (strstr(nm, "(R)") || strcasestr(nm, "Right")) jside = 2;
        if (!jside && !imu) jside = libevdev_has_event_code(dev, EV_KEY, BTN_DPAD_UP) ? 1 : libevdev_has_event_code(dev, EV_KEY, BTN_SOUTH) ? 2 : 0;
        if (jside) jk = imu ? 3 : jside;
    }
    bool is_pad = wk || jk || (libevdev_has_event_code(dev, EV_KEY, BTN_SOUTH) && libevdev_has_event_code(dev, EV_ABS, ABS_X)
                  && !libevdev_has_event_type(dev, EV_REL) && strncmp(nm ? nm : "", "TrafkPad", 8) != 0);
    if (!is_pad) { libevdev_free(dev); close(fd); return; }
    int slot = -1;
    for (int i = 0; i < MAX_PADS; i++) if (!pads[i]) { slot = i; break; }
    if (slot < 0) { libevdev_free(dev); close(fd); return; }
    Pad *p = calloc(1, sizeof *p);
    p->fd = fd; p->dev = dev; p->ff_id = -1; p->wii = wk; p->jc = jk; p->jc_side = jk == 3 ? jside : 0;
    { const char *u = libevdev_get_uniq(dev); if (u) snprintf(p->uniq, sizeof p->uniq, "%s", u); }
    if (wk == 3) {      /* Kernel-Fuzz (2) wuerde den Zeiger in groben Stufen ruckeln lassen */
        for (int c = ABS_HAT0X; c <= ABS_HAT3Y; c++) {
            const struct input_absinfo *ai = libevdev_get_abs_info(dev, c);
            if (!ai) continue;
            struct input_absinfo n = *ai; n.fuzz = 0; n.flat = 0;
            libevdev_kernel_set_abs_info(dev, c, &n);
        }
    }
    if (wk == 2) { p->cx = libevdev_get_event_value(dev, EV_ABS, ABS_HAT0X); p->cy = libevdev_get_event_value(dev, EV_ABS, ABS_HAT0Y); }
    snprintf(p->path, sizeof p->path, "%s", path);
    snprintf(p->name, sizeof p->name, "%s", nm ? nm : "?");
    for (int c = 0; c < 64; c++) {
        const struct input_absinfo *a = libevdev_get_abs_info(dev, c);
        if (a) p->ai[c] = *a;
    }
    p->ff_ok = libevdev_has_event_code(dev, EV_FF, FF_RUMBLE) && fcntl(fd, F_GETFL) >= 0;
    if (!wk && !jk) {                           /* Zusatztasten: alles, was das Pad kann und wir nicht kennen */
        for (int c = BTN_MISC; c < KEY_MAX && p->nextra < NEXTRA; c++) {
            if (!libevdev_has_event_code(dev, EV_KEY, c)) continue;
            switch (c) {
            case BTN_SOUTH: case BTN_EAST: case BTN_NORTH: case BTN_WEST: case BTN_TL: case BTN_TR: case BTN_TL2: case BTN_TR2:
            case BTN_SELECT: case BTN_START: case BTN_MODE: case BTN_THUMBL: case BTN_THUMBR:
            case BTN_DPAD_UP: case BTN_DPAD_DOWN: case BTN_DPAD_LEFT: case BTN_DPAD_RIGHT: continue;
            }
            if (c >= BTN_MOUSE && c < BTN_JOYSTICK) continue;         /* Maustasten */
            if (c >= BTN_DIGI && c < BTN_WHEEL) continue;             /* Stift/Tablet */
            if (c > BTN_TRIGGER_HAPPY40) break;
            p->extra[p->nextra++] = c;
        }
    }
    /* Startzustand lesen (Trigger in Ruhe, schon gehaltene Tasten) */
    static const int btns[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_TL2, BTN_TR2,
        BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR, BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT };
    static const int axes[] = { ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_Z, ABS_RZ, ABS_HAT0X, ABS_HAT0Y };
    /* Rechter Stick / Trigger-Achsen: Standard RX/RY + Z/RZ. Viele DInput-Pads (u.a.
     * 8BitDo) melden den rechten Stick aber als Z/RZ und die Trigger nur als Tasten. */
    {
        bool rxy = libevdev_has_event_code(dev, EV_ABS, ABS_RX) && libevdev_has_event_code(dev, EV_ABS, ABS_RY);
        bool zrz = libevdev_has_event_code(dev, EV_ABS, ABS_Z) && libevdev_has_event_code(dev, EV_ABS, ABS_RZ);
        bool trig_btn = libevdev_has_event_code(dev, EV_KEY, BTN_TL2) && libevdev_has_event_code(dev, EV_KEY, BTN_TR2);
        p->ax_set = true;
        p->ax[0] = ABS_RX; p->ax[1] = ABS_RY; p->ax[2] = ABS_Z; p->ax[3] = ABS_RZ;
        if (!rxy && zrz && trig_btn) { p->ax[0] = ABS_Z; p->ax[1] = ABS_RZ; p->ax[2] = p->ax[3] = -1; }
        if (cfg.ov_rx != -2) p->ax[0] = cfg.ov_rx;
        if (cfg.ov_ry != -2) p->ax[1] = cfg.ov_ry;
        if (cfg.ov_l2 != -2) p->ax[2] = cfg.ov_l2;
        if (cfg.ov_r2 != -2) p->ax[3] = cfg.ov_r2;
    }
    pads[slot] = p;
    if (jk == 1 || jk == 2) {
        static const int jbtns[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_TL2, BTN_TR2, BTN_SELECT, BTN_START,
            BTN_MODE, BTN_THUMBL, BTN_THUMBR, BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT, BTN_Z };
        for (size_t k = 0; k < sizeof jbtns / sizeof *jbtns; k++)
            if (libevdev_has_event_code(dev, EV_KEY, jbtns[k]) && libevdev_get_event_value(dev, EV_KEY, jbtns[k])) jc_btn(p, jbtns[k], 1);
        jc_refresh();
    }
    if (jk == 3) for (int c = 0; c < 6; c++) p->im_rate[c % 3] = 0;
    for (size_t k = 0; !wk && !jk && k < sizeof btns / sizeof *btns; k++)
        if (libevdev_has_event_code(dev, EV_KEY, btns[k]))
            pad_event(p, EV_KEY, btns[k], libevdev_get_event_value(dev, EV_KEY, btns[k]));
    for (size_t k = 0; !wk && !jk && k < sizeof axes / sizeof *axes; k++)
        if (libevdev_has_event_code(dev, EV_ABS, axes[k]))
            pad_event(p, EV_ABS, axes[k], libevdev_get_event_value(dev, EV_ABS, axes[k]));
    struct epoll_event ee = { .events = EPOLLIN, .data.ptr = p };
    epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ee);
    logf_("Pad gefunden: %s (%s)%s%s%s%s", p->name, path, p->ff_ok ? " [rumble]" : "", wk && p->uniq[0] ? " " : "", wk ? p->uniq : "",
          wk == 1 ? " [Wiimote]" : wk == 2 ? " [Nunchuk]" : wk == 3 ? " [IR-Zeiger]" : jk == 1 ? " [Joy-Con L]" : jk == 2 ? " [Joy-Con R]" : jk == 3 ? " [Joy-Con IMU]" : "");
    logf_("  rechter Stick: X=%s Y=%s | L2-Achse=%s R2-Achse=%s | Home-Taste=%s",
          p->ax[0] < 0 ? "-" : libevdev_event_code_get_name(EV_ABS, p->ax[0]),
          p->ax[1] < 0 ? "-" : libevdev_event_code_get_name(EV_ABS, p->ax[1]),
          p->ax[2] < 0 ? "-" : libevdev_event_code_get_name(EV_ABS, p->ax[2]),
          p->ax[3] < 0 ? "-" : libevdev_event_code_get_name(EV_ABS, p->ax[3]),
          libevdev_event_code_get_name(EV_KEY, cfg.home_btn));
    if (cfg.debug) {
        for (int c = 0; c < 64; c++)
            if (libevdev_has_event_code(dev, EV_ABS, c))
                logf_("  hat Achse %s (%d..%d)", libevdev_event_code_get_name(EV_ABS, c), p->ai[c].minimum, p->ai[c].maximum);
        for (int c = 0; c < KEY_MAX; c++)
            if (libevdev_has_event_code(dev, EV_KEY, c)) logf_("  hat Taste %s (%d)", libevdev_event_code_get_name(EV_KEY, c), c);
    }
    if (mode_grabs(p)) {
        for (int k = 0; k < I_COUNT; k++) p->ignore[k] = p->down[k];
        p->combo_latch = true;
        pad_grab(p, true);
    }
}

static void scan_pads(void) {
    DIR *d = opendir("/dev/input");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "event", 5)) continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/input/%s", de->d_name);
        pad_try_open(path);
    }
    closedir(d);
}
static void close_all_pads(void) {
    for (int i = 0; i < MAX_PADS; i++) if (pads[i]) pad_close(pads[i]);
}

static void pad_read(Pad *p) {
    struct input_event ev;
    unsigned flags = LIBEVDEV_READ_FLAG_NORMAL;
    int rc;
    do {
        rc = libevdev_next_event(p->dev, flags, &ev);
        /* Nach einem Ueberlauf (SYN_DROPPED) liefert libevdev im SYNC-Modus die verpassten Aenderungen (Taste los, Stick zurueck ...) als
         * Ereignisse nach. Die muessen GENAUSO verarbeitet werden - sonst bleiben Tasten/Ebenen haengen. */
        if (rc == LIBEVDEV_READ_STATUS_SYNC && flags != LIBEVDEV_READ_FLAG_SYNC) {
            flags = LIBEVDEV_READ_FLAG_SYNC;
            if (cfg.debug) logf_("SYN_DROPPED bei %s - Zustand wird nachgeholt", p->name);
            continue;                                   /* dieses Ereignis ist das SYN_DROPPED selbst */
        }
        if (rc == LIBEVDEV_READ_STATUS_SYNC || rc == LIBEVDEV_READ_STATUS_SUCCESS) {
            if (rc == LIBEVDEV_READ_STATUS_SUCCESS) flags = LIBEVDEV_READ_FLAG_NORMAL;
            if (p->wii) {
                if (p->wii == 1 && ev.type == EV_KEY) wii_button(p, ev.code, ev.value);
                else if (p->wii == 2) wii_nunchuk(p, ev.type, ev.code, ev.value);
                else if (p->wii == 3 && ev.type == EV_SYN && ev.code == SYN_REPORT) { if (wii_ir_primary(p)) { ir.pad = p; ir.dirty = true; } }
                if (cfg.debug && p->wii != 3 && (ev.type == EV_KEY || ev.type == EV_ABS))
                    logf_("WII%d %s = %d", p->wii, libevdev_event_code_get_name(ev.type, ev.code) ? libevdev_event_code_get_name(ev.type, ev.code) : "?", ev.value);
            } else if (p->jc == 3) {
                if (ev.type == EV_ABS) {
                    float res = p->ai[ev.code < 64 ? ev.code : 0].resolution > 0 ? (float)p->ai[ev.code < 64 ? ev.code : 0].resolution : (ev.code >= ABS_RX ? 14247.f : 4096.f);
                    if (ev.code <= ABS_Z) p->im_acc[ev.code - ABS_X] = (float)ev.value / res;
                    else if (ev.code >= ABS_RX && ev.code <= ABS_RZ) p->im_rate[ev.code - ABS_RX] = (float)ev.value / res;
                } else if (ev.type == EV_MSC && ev.code == MSC_TIMESTAMP) p->im_ts_new = ev.value;
                else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    float dt = p->im_ts && p->im_ts_new > p->im_ts ? (float)(p->im_ts_new - p->im_ts) / 1e6f : 0.005f;
                    if (dt > 0.1f) dt = 0.005f;
                    p->im_ts = p->im_ts_new;
                    jc_imu_sample(p, dt);
                    if (jc_live_until > clock_ms()) update_tick();
                }
            } else if (p->jc) {
                if (cfg.debug && (ev.type == EV_KEY || ev.type == EV_ABS))
                    logf_("JC%d %s = %d", p->jc, libevdev_event_code_get_name(ev.type, ev.code) ? libevdev_event_code_get_name(ev.type, ev.code) : "?", ev.value);
                jc_event(p, ev.type, ev.code, ev.value);
            } else if (ev.type == EV_KEY || ev.type == EV_ABS) {
                if (cfg.debug) {
                    const char *cn = libevdev_event_code_get_name(ev.type, ev.code);
                    logf_("EV %s %s (%d) = %d", ev.type == EV_KEY ? "KEY" : "ABS", cn ? cn : "?", ev.code, ev.value);
                }
                pad_event(p, ev.type, ev.code, ev.value);
            }
        }
    } while (rc == LIBEVDEV_READ_STATUS_SUCCESS || rc == LIBEVDEV_READ_STATUS_SYNC);
    if (rc == -ENODEV || rc == -EIO) pad_close(p);
}

/* ─────────────────────────── Virtuelle Geraete ─────────────────────────── */
static int create_outputs(void) {
    struct libevdev *k = libevdev_new();
    libevdev_set_name(k, "TrafkPad Keyboard");
    libevdev_set_id_bustype(k, BUS_VIRTUAL);
    libevdev_enable_event_type(k, EV_KEY);
    for (int c = 1; c < KEYS_USED; c++) libevdev_enable_event_code(k, EV_KEY, c, NULL);
    int rc = libevdev_uinput_create_from_device(k, LIBEVDEV_UINPUT_OPEN_MANAGED, &ui_kbd);
    libevdev_free(k);
    if (rc < 0) { logf_("uinput (Tastatur) fehlgeschlagen: %s - /dev/uinput Rechte? modules-load uinput?", strerror(-rc)); return -1; }

    struct libevdev *m = libevdev_new();
    libevdev_set_name(m, "TrafkPad Mouse");
    libevdev_set_id_bustype(m, BUS_VIRTUAL);
    libevdev_enable_event_type(m, EV_KEY);
    libevdev_enable_event_code(m, EV_KEY, BTN_LEFT, NULL);
    libevdev_enable_event_code(m, EV_KEY, BTN_RIGHT, NULL);
    libevdev_enable_event_code(m, EV_KEY, BTN_MIDDLE, NULL);
    libevdev_enable_event_type(m, EV_REL);
    int rels[] = { REL_X, REL_Y, REL_WHEEL, REL_HWHEEL, REL_WHEEL_HI_RES, REL_HWHEEL_HI_RES };
    for (size_t i = 0; i < sizeof rels / sizeof *rels; i++) libevdev_enable_event_code(m, EV_REL, rels[i], NULL);
    libevdev_enable_property(m, INPUT_PROP_POINTER);
    rc = libevdev_uinput_create_from_device(m, LIBEVDEV_UINPUT_OPEN_MANAGED, &ui_mouse);
    libevdev_free(m);
    if (rc < 0) { logf_("uinput (Maus) fehlgeschlagen: %s", strerror(-rc)); return -1; }

    /* Absoluter Zeiger (Wiimote-IR). BTN_LEFT nur damit udev/libinput es als Zeigegeraet einstuft. */
    struct libevdev *a = libevdev_new();
    libevdev_set_name(a, "TrafkPad Pointer");
    libevdev_set_id_bustype(a, BUS_VIRTUAL);
    libevdev_enable_event_type(a, EV_KEY);
    libevdev_enable_event_code(a, EV_KEY, BTN_LEFT, NULL);
    libevdev_enable_event_type(a, EV_ABS);
    struct input_absinfo ai = { .minimum = 0, .maximum = 32767, .resolution = 0 };
    libevdev_enable_event_code(a, EV_ABS, ABS_X, &ai);
    libevdev_enable_event_code(a, EV_ABS, ABS_Y, &ai);
    rc = libevdev_uinput_create_from_device(a, LIBEVDEV_UINPUT_OPEN_MANAGED, &ui_ptr);
    libevdev_free(a);
    if (rc < 0) logf_("uinput (Zeiger) fehlgeschlagen: %s - Wiimote-Zeiger aus", strerror(-rc));

    /* Virtuelles Gamepad (Gamepad-Modus). Xbox-360-Kennung, damit SDL/Steam/Wine es ohne eigene Zuordnung kennen. */
    struct libevdev *gp = libevdev_new();
    libevdev_set_name(gp, "TrafkPad Virtual Gamepad");
    libevdev_set_id_bustype(gp, BUS_USB);
    libevdev_set_id_vendor(gp, 0x045e); libevdev_set_id_product(gp, 0x028e); libevdev_set_id_version(gp, 0x0114);
    libevdev_enable_event_type(gp, EV_KEY);
    static const int gbtns[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_TL2, BTN_TR2, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL, BTN_THUMBR };
    for (size_t i = 0; i < sizeof gbtns / sizeof *gbtns; i++) libevdev_enable_event_code(gp, EV_KEY, gbtns[i], NULL);
    libevdev_enable_event_type(gp, EV_ABS);
    struct input_absinfo sa = { .minimum = -32768, .maximum = 32767, .fuzz = 16, .flat = 128 };
    struct input_absinfo ta = { .minimum = 0, .maximum = 255 };
    struct input_absinfo ha = { .minimum = -1, .maximum = 1 };
    static const int saxes[] = { ABS_X, ABS_Y, ABS_RX, ABS_RY };
    for (size_t i = 0; i < 4; i++) libevdev_enable_event_code(gp, EV_ABS, saxes[i], &sa);
    libevdev_enable_event_code(gp, EV_ABS, ABS_Z, &ta);   libevdev_enable_event_code(gp, EV_ABS, ABS_RZ, &ta);
    libevdev_enable_event_code(gp, EV_ABS, ABS_HAT0X, &ha); libevdev_enable_event_code(gp, EV_ABS, ABS_HAT0Y, &ha);
    rc = libevdev_uinput_create_from_device(gp, LIBEVDEV_UINPUT_OPEN_MANAGED, &ui_gpad);
    libevdev_free(gp);
    if (rc < 0) logf_("uinput (Gamepad) fehlgeschlagen: %s - Gamepad-Modus ohne Wirkung", strerror(-rc));
    return 0;
}

/* ─────────────────────────────── Steuer-Socket ─────────────────────────────── */
static char cal_path[512];
static void wii_cal_notify(const char *msg) {
    char cmd[400];
    snprintf(cmd, sizeof cmd, "command -v notify-send >/dev/null && notify-send -a TrafkPad -t 4000 -i input-gaming 'Wiimote' '%s'", msg);
    spawn_sh(cmd);
    logf_("%s", msg);
}
static void wii_cal_load(void) {
    FILE *f = fopen(cal_path, "r");
    if (!f) return;
    float a, b, c, d;
    if (fscanf(f, "%f %f %f %f", &a, &b, &c, &d) == 4 && c - a > 0.05f && d - b > 0.05f) { cal_u0 = a; cal_v0 = b; cal_u1 = c; cal_v1 = d; }
    fclose(f);
}
static void wii_cal_save(void) {
    FILE *f = fopen(cal_path, "w");
    if (!f) return;
    fprintf(f, "%.4f %.4f %.4f %.4f\n", cal_u0, cal_v0, cal_u1, cal_v1);
    fclose(f);
}

static void apply_enabled(bool first) {
    if (!cfg.enabled) {
        set_active(false, false);
        close_all_pads();
        return;
    }
    scan_pads();
    if (first) set_active(cfg.start_active, false);
}

static void handle_cmd(int c) {
    char buf[64] = {0};
    ssize_t n = read(c, buf, sizeof buf - 1);
    if (n <= 0) return;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) buf[--n] = 0;
    char reply[256];
    bool was_enabled = cfg.enabled;
    if (!strcmp(buf, "toggle") || !strcmp(buf, "cycle")) { if (cfg.enabled) set_mode(mode_next(cur_mode()), true); snprintf(reply, sizeof reply, "ok %s", mode_name(cur_mode())); }
    else if (!strcmp(buf, "on"))  { if (cfg.enabled) set_mode(MODE_KEYBOARD, true);  snprintf(reply, sizeof reply, "ok on"); }
    else if (!strcmp(buf, "off")) { set_mode(MODE_OFF, true); snprintf(reply, sizeof reply, "ok off"); }
    else if (!strncmp(buf, "mode ", 5)) {
        const char *w = buf + 5;
        int m = !strcmp(w, "keyboard") ? MODE_KEYBOARD : !strcmp(w, "gamepad") ? MODE_GAMEPAD : !strcmp(w, "off") ? MODE_OFF : -1;
        if (m < 0) snprintf(reply, sizeof reply, "error mode keyboard|gamepad|off");
        else { if (cfg.enabled || m == MODE_OFF) set_mode(m, true); snprintf(reply, sizeof reply, "ok %s", mode_name(cur_mode())); }
    }
    else if (!strcmp(buf, "reload")) {
        cfg_load();
        jc_refresh();                            /* Einzel/Dual-Einstellung gilt sofort */
        wii_mode_rt = -1;                        /* geaenderte Einstellung gilt sofort */
        if (!cfg.enabled) apply_enabled(false);
        else if (!was_enabled) { apply_enabled(false); set_active(cfg.start_active, false); }
        snprintf(reply, sizeof reply, "ok reloaded enabled=%d", cfg.enabled);
    } else if (!strcmp(buf, "dump")) {
        char big[12288]; size_t l = dump_maps(big, sizeof big);
        (void)!write(c, big, l);
        return;
    } else if (!strncmp(buf, "jc ", 3)) {         /* Joy-Con: jc single|dual|toggle */
        const char *w = buf + 3;
        if (!strcmp(w, "toggle")) cfg.jc_dual = !cfg.jc_dual;
        else if (!strcmp(w, "single")) cfg.jc_dual = false;
        else if (!strcmp(w, "dual")) cfg.jc_dual = true;
        else { snprintf(reply, sizeof reply, "error jc single|dual|toggle"); goto jc_done; }
        jc_refresh();
        snprintf(reply, sizeof reply, "ok %s", cfg.jc_dual ? "dual" : "single");
        jc_done:;
    } else if (!strcmp(buf, "extras")) {          /* Zusatztasten des ersten Gamepads: "E1=BTN_C E2=..." */
        char ex[400]; size_t l = 0; ex[0] = 0;
        for (int i = 0; i < MAX_PADS && !l; i++) {
            if (pads[i] && pads[i]->jc == 1 && pads[i]->jcpair) {      /* verschmolzene Joy-Cons: feste Namen */
                l = (size_t)snprintf(ex, sizeof ex, "E1=SL(L) E2=SR(L) E3=SL(R) E4=SR(R)");
                break;
            }
            if (!pads[i] || pads[i]->wii || pads[i]->jc || !pads[i]->nextra) continue;
            for (int k = 0; k < pads[i]->nextra; k++) {
                const char *nm = libevdev_event_code_get_name(EV_KEY, (unsigned)pads[i]->extra[k]);
                l += (size_t)snprintf(ex + l, sizeof ex - l, "%sE%d=%s", k ? " " : "", k + 1, nm ? nm : "?");
            }
        }
        if (!l) snprintf(ex, sizeof ex, "-");
        (void)!write(c, ex, strlen(ex));
        return;
    } else if (!strcmp(buf, "padmon")) {
        mon_until = clock_ms() + 800;
        char pr[400]; pressed_str(pr, sizeof pr);
        (void)!write(c, pr, strlen(pr));
        return;
    } else if (!strcmp(buf, "version")) { snprintf(reply, sizeof reply, "TrafkPad proto=%d", PAD_PROTO);
    } else if (!strcmp(buf, "pressed")) {
        char pr[400]; pressed_str(pr, sizeof pr);
        (void)!write(c, pr, strlen(pr));
        return;
    } else if (!strcmp(buf, "outputs")) {          /* Diagnose: was ist nach aussen gerade gedrueckt (haengende Tasten?) */
        char o[300]; size_t l = (size_t)snprintf(o, sizeof o, "mode=%s keys=", mode_name(cur_mode()));
        bool any = false;
        for (int k = 1; k < KEYS_USED && l < sizeof o - 24; k++) if (kref[k] > 0) { l += (size_t)snprintf(o + l, sizeof o - l, "%s%d", any ? "," : "", k); any = true; }
        if (!any) l += (size_t)snprintf(o + l, sizeof o - l, "-");
        l += (size_t)snprintf(o + l, sizeof o - l, " btns=%d%d%d", bref[0] > 0, bref[1] > 0, bref[2] > 0);
        int fx = outputs_audit();
        snprintf(o + l, sizeof o - l, " audit_fixed=%d", fx);
        (void)!write(c, o, strlen(o));
        return;
    } else if (!strncmp(buf, "gyrolog", 7)) {      /* Diagnose: Gyro-Rohdaten als CSV aufzeichnen (60 s), "gyrolog off" beendet */
        const char *w = buf + 7;
        while (*w == ' ') w++;
        if (!strcmp(w, "off")) { gyro_log_stop(); snprintf(reply, sizeof reply, "ok " GYRO_LOG_PATH); }
        else if (!*w || !strcmp(w, "on")) snprintf(reply, sizeof reply, gyro_log_start(60) ? "ok " GYRO_LOG_PATH : "error Datei nicht schreibbar");
        else snprintf(reply, sizeof reply, "error gyrolog on|off");
    } else if (!strcmp(buf, "detect start")) { detect_on = true; detect_name[0] = 0; snprintf(reply, sizeof reply, "ok");
    } else if (!strcmp(buf, "detect stop")) { detect_on = false; snprintf(reply, sizeof reply, "ok");
    } else if (!strcmp(buf, "detect")) { snprintf(reply, sizeof reply, "%s", detect_name[0] ? detect_name : (detect_on ? "waiting" : "-")); if (detect_name[0]) detect_name[0] = 0;
    } else if (!strcmp(buf, "status")) {
        int np = 0, ng = 0, nw = 0, ne = 0, nj = 0, jm = 0;
        for (int i = 0; i < MAX_PADS; i++) if (pads[i]) {
            np++;
            if (pads[i]->jc == 1 || pads[i]->jc == 2) { nj++; if (pads[i]->jcpair) jm = 1; ng++; if (pads[i]->jcpair && ne < 4) ne = 4; }
            else if (pads[i]->jc == 3) { /* IMU zaehlt nicht */ }
            else if (pads[i]->wii == 0) { ng++; if (pads[i]->nextra > ne) ne = pads[i]->nextra; }
            else if (pads[i]->wii == 1) nw++;
        }
        static const char *wm[] = { "abs", "rel", "joy" };
        snprintf(reply, sizeof reply, "%s pads=%d gpads=%d wiis=%d ebtn=%d enabled=%d proto=%d wii=%s mode=%s jc=%s jcs=%d jcm=%d", g.active ? "on" : "off", np, ng, nw, ne, cfg.enabled, PAD_PROTO, wm[wii_mode_eff()], mode_name(cur_mode()), cfg.jc_dual ? "dual" : "single", nj, jm);
    } else if (!strncmp(buf, "wii-mode", 8)) {
        const char *w = buf + 8;
        while (*w == ' ') w++;
        static const char *names[] = { "abs", "rel", "joy" };
        if (!strcmp(w, "toggle")) wii_mode_toggle();
        else if (!strcmp(w, "auto")) wii_mode_rt = -1;
        else if (!strcmp(w, "abs")) wii_mode_rt = 0;
        else if (!strcmp(w, "rel")) wii_mode_rt = 1;
        else if (!strcmp(w, "joy")) wii_mode_rt = 2;
        else { snprintf(reply, sizeof reply, "error wii-mode abs|rel|joy|toggle|auto"); goto wii_mode_done; }
        if (strcmp(w, "toggle")) { char m[96]; snprintf(m, sizeof m, "Zeiger-Modus: %s", names[wii_mode_eff()]); wii_cal_notify(m); }
        snprintf(reply, sizeof reply, "ok %s", names[wii_mode_eff()]);
        wii_mode_done:;
    } else if (!strncmp(buf, "wii-cal", 7)) {
        const char *w = buf + 7;
        while (*w == ' ') w++;
        if (!strcmp(w, "start")) { wii_cal_step = 1; wii_cal_notify("Kalibrierung 1/2: auf die OBERE LINKE Bildschirmecke zeigen und A druecken"); snprintf(reply, sizeof reply, "ok Kalibrierung gestartet"); }
        else if (!strcmp(w, "reset")) { cal_u0 = cal_v0 = 0.20f; cal_u1 = cal_v1 = 0.80f; unlink(cal_path); snprintf(reply, sizeof reply, "ok reset"); }
        else if (!ir.vis) snprintf(reply, sizeof reply, "error Sensorleiste nicht sichtbar");
        else if (!strcmp(w, "tl")) { cal_u0 = ir.u; cal_v0 = ir.v; wii_cal_save(); snprintf(reply, sizeof reply, "ok oben-links gespeichert"); }
        else if (!strcmp(w, "br")) {
            if (ir.u - cal_u0 > 0.05f && ir.v - cal_v0 > 0.05f) { cal_u1 = ir.u; cal_v1 = ir.v; wii_cal_save(); snprintf(reply, sizeof reply, "ok unten-rechts gespeichert"); }
            else snprintf(reply, sizeof reply, "error erst 'wii-cal tl' (oben links) zeigen");
        } else snprintf(reply, sizeof reply, "error wii-cal start|tl|br|reset");
    } else if (!strcmp(buf, "quit")) { snprintf(reply, sizeof reply, "ok bye"); (void)!write(c, reply, strlen(reply)); raise(SIGTERM); return; }
    else snprintf(reply, sizeof reply, "error unknown command");
    (void)!write(c, reply, strlen(reply));
}

static int ctl_client(const char *cmd) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", sock_path);
    if (connect(s, (struct sockaddr *)&a, sizeof a) < 0) { fprintf(stderr, "TrafkPad laeuft nicht (%s)\n", sock_path); return 1; }
    (void)!write(s, cmd, strlen(cmd));
    shutdown(s, SHUT_WR);
    char b[256];
    ssize_t n = read(s, b, sizeof b - 1);
    if (n > 0) { b[n] = 0; printf("%s\n", b); }
    close(s);
    return 0;
}

static int listen_sock(void) {
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", sock_path);
    unlink(sock_path);
    if (bind(s, (struct sockaddr *)&a, sizeof a) < 0 || listen(s, 4) < 0) { logf_("Socket %s: %s", sock_path, strerror(errno)); return -1; }
    chmod(sock_path, 0600);
    return s;
}

int main(int argc, char **argv) {
    clock_ms = real_clock_ms;
    const char *home = getenv("HOME");
    const char *xrd = getenv("XDG_RUNTIME_DIR");
    if (!home) home = "/tmp";
    snprintf(cfg_path, sizeof cfg_path, "%s/.config/TrafkTuxPad/TrafkPad.conf", home);
    snprintf(layout_dir, sizeof layout_dir, "%s/.config/TrafkTuxPad/layouts", home);
    snprintf(flag_path, sizeof flag_path, "%s/.cache/hypr/controller_mode_active", home);
    if (xrd && strlen(xrd) < 90) snprintf(sock_path, sizeof sock_path, "%s/TrafkPad.sock", xrd);
    else snprintf(sock_path, sizeof sock_path, "/tmp/TrafkPad-%u.sock", (unsigned)getuid());

    snprintf(cal_path, sizeof cal_path, "%s/.config/TrafkTuxPad/wii.cal", home);
    if (argc >= 3 && !strcmp(argv[1], "--ctl")) return ctl_client(argv[2]);

    signal(SIGCHLD, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    {   /* laeuft schon? */
        int s = socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        snprintf(a.sun_path, sizeof a.sun_path, "%s", sock_path);
        if (connect(s, (struct sockaddr *)&a, sizeof a) == 0) { fprintf(stderr, "TrafkPad laeuft bereits\n"); return 0; }
        close(s);
    }
    cfg_load();
    wii_cal_load();
    if (create_outputs() < 0) return 1;

    epfd = epoll_create1(EPOLL_CLOEXEC);
    tickfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    infd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    inotify_add_watch(infd, "/dev/input", IN_CREATE | IN_ATTRIB);
    sockfd = listen_sock();
    sigset_t ss;
    sigemptyset(&ss);
    sigaddset(&ss, SIGTERM); sigaddset(&ss, SIGINT); sigaddset(&ss, SIGHUP);
    sigprocmask(SIG_BLOCK, &ss, NULL);
    int sigfd = signalfd(-1, &ss, SFD_NONBLOCK | SFD_CLOEXEC);

    struct epoll_event e;
    int *tags[] = { &tickfd, &infd, &sockfd, &sigfd };
    for (int i = 0; i < 4; i++) {
        e.events = EPOLLIN;
        e.data.ptr = tags[i];
        epoll_ctl(epfd, EPOLL_CTL_ADD, *tags[i], &e);
    }

    apply_enabled(true);
    logf_("gestartet (enabled=%d, aktiv=%d)", cfg.enabled, g.active);

    bool run = true;
    int64_t audit_at = 0;
    while (run) {
        if (hyprfd < 0 && hypr_wanted() && clock_ms() >= hypr_retry_at) hypr_connect();
        int timeout = rescan_at ? 300 : (hyprfd < 0 && hypr_wanted() ? 5000 : -1);
        if (outputs_held() && (timeout < 0 || timeout > 600)) timeout = 600;        /* solange etwas gedrueckt ist: regelmaessig nachpruefen */
        struct epoll_event evs[16];
        int n = epoll_wait(epfd, evs, 16, timeout);
        if (n < 0 && errno != EINTR) break;
        for (int i = 0; i < n; i++) {
            void *ptr = evs[i].data.ptr;
            if (ptr == &tickfd) {
                uint64_t x;
                (void)!read(tickfd, &x, sizeof x);
                tick(clock_ms());
            } else if (ptr == &infd) {
                char buf[4096];
                while (read(infd, buf, sizeof buf) > 0) {}
                if (cfg.enabled) rescan_at = clock_ms() + 150;
            } else if (ptr == &sockfd) {
                int c = accept4(sockfd, NULL, NULL, SOCK_CLOEXEC);
                if (c >= 0) {
                    struct timeval tv = { .tv_sec = 1 };
                    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
                    handle_cmd(c);
                    close(c);
                }
            } else if (ptr == &hyprfd) {
                hypr_read();
            } else if (ptr == &sigfd) {
                struct signalfd_siginfo si;
                while (read(sigfd, &si, sizeof si) == sizeof si) {
                    if (si.ssi_signo == SIGHUP) { cfg_load(); if (cfg.enabled) scan_pads(); }
                    else run = false;
                }
            } else {
                pad_read((Pad *)ptr);
            }
        }
        if (rescan_at && clock_ms() >= rescan_at) { rescan_at = 0; if (cfg.enabled) scan_pads(); }
        if (outputs_held() && clock_ms() >= audit_at) { audit_at = clock_ms() + 600; outputs_audit(); }
        update_tick();
    }
    hypr_close();
    release_all_outputs();
    set_flag_file(false);
    unlink(sock_path);
    close_all_pads();
    return 0;
}

#else  /* ───────────────────────────── Selbsttest ───────────────────────────── */
static int64_t fake_now;
static int64_t fake_clock(void) { return fake_now; }
static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void clear(void) { rec[0] = 0; }
static bool has(const char *s) { return strstr(rec, s) != NULL; }
static bool hasf(const char *fmt, ...) { char b[64]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap); return strstr(rec, b) != NULL; }
static void adv(int ms) { for (int t = 0; t < ms; t += TICK_MS) { fake_now += TICK_MS; tick(fake_now); } }
static Pad *mk(void) {
    Pad *p = calloc(1, sizeof *p);
    p->fd = -1;
    for (int c = 0; c < 64; c++) { p->ai[c].minimum = -32768; p->ai[c].maximum = 32767; }
    p->ai[ABS_Z].minimum = 0; p->ai[ABS_Z].maximum = 255;
    p->ai[ABS_RZ].minimum = 0; p->ai[ABS_RZ].maximum = 255;
    return p;
}
typedef struct { float m[3][3]; } Mat;                 /* Joy-Con -> Welt (Spalten = Joy-Con-Achsen in Weltkoordinaten; Welt: x zum Bildschirm, y links, z oben) */
static Mat mat_id(void) { Mat r; memset(&r, 0, sizeof r); r.m[0][0] = r.m[1][1] = r.m[2][2] = 1.f; return r; }
static void sim_rot(Mat *R, const float wb[3], float dt) {           /* R = R * (I + [wb x] dt), danach wieder orthonormal */
    float k = 0.017453293f * dt, S[3][3] = { { 0, -wb[2] * k, wb[1] * k }, { wb[2] * k, 0, -wb[0] * k }, { -wb[1] * k, wb[0] * k, 0 } };
    Mat n;
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) { n.m[i][j] = R->m[i][j]; for (int q = 0; q < 3; q++) n.m[i][j] += R->m[i][q] * S[q][j]; }
    for (int j = 0; j < 3; j++) {                                        /* Gram-Schmidt auf den Spalten */
        for (int q = 0; q < j; q++) { float d = 0; for (int i = 0; i < 3; i++) d += n.m[i][j] * n.m[i][q]; for (int i = 0; i < 3; i++) n.m[i][j] -= d * n.m[i][q]; }
        float m = sqrtf(n.m[0][j] * n.m[0][j] + n.m[1][j] * n.m[1][j] + n.m[2][j] * n.m[2][j]);
        for (int i = 0; i < 3; i++) n.m[i][j] /= m;
    }
    *R = n;
}
static void sim_feed_body(Pad *im, Mat *R, const float wb[3], int n) {       /* Drehrate im Joy-Con-System (Grad/s) */
    for (int k = 0; k < n; k++) {
        sim_rot(R, wb, 0.005f);
        for (int q = 0; q < 3; q++) { im->im_rate[q] = wb[q]; im->im_acc[q] = R->m[2][q]; }   /* Beschleunigung = "oben" im Joy-Con-System (1 G) = 3. Zeile */
        jc_imu_sample(im, 0.005f);
    }
}
static void sim_feed_world(Pad *im, Mat *R, const float ww[3], int n) {      /* Drehrate in Weltachsen (Grad/s) */
    for (int k = 0; k < n; k++) {
        float wb[3];
        for (int q = 0; q < 3; q++) wb[q] = R->m[0][q] * ww[0] + R->m[1][q] * ww[1] + R->m[2][q] * ww[2];
        sim_feed_body(im, R, wb, 1);
    }
}
int main(void) {
    clock_ms = fake_clock;
    cfg_defaults();
    cfg.home_release_ms = 0;               /* alte Tests: Home sofort loslassen */
    build_maps();
    Pad *p = mk();
    pads[0] = p;

    /* AUS: nichts darf ausgegeben werden */
    g.active = false;
    pad_event(p, EV_KEY, BTN_SOUTH, 1); pad_event(p, EV_KEY, BTN_SOUTH, 0);
    CHECK(rec[0] == 0, "AUS gibt nichts aus: '%s'", rec);

    set_active(true, false); clear();
    /* Basis-Tasten */
    pad_event(p, EV_KEY, BTN_SOUTH, 1);  CHECK(has("K57=1"), "A=Space down '%s'", rec);
    pad_event(p, EV_KEY, BTN_SOUTH, 0);  CHECK(has("K57=0"), "A=Space up");
    clear();
    pad_event(p, EV_ABS, ABS_HAT0Y, -1); CHECK(has("K103=1"), "Dpad hoch = KEY_UP '%s'", rec);
    pad_event(p, EV_ABS, ABS_HAT0Y, 0);  CHECK(has("K103=0"), "Dpad los");
    clear();
    pad_event(p, EV_ABS, ABS_X, -30000); CHECK(has("K30=1"), "Linker Stick links = A '%s'", rec);
    pad_event(p, EV_ABS, ABS_X, 0);      CHECK(has("K30=0"), "Stick los -> A up");
    clear();
    pad_event(p, EV_ABS, ABS_Z, 255);    CHECK(has("B272=1"), "L2 = Linksklick '%s'", rec);
    pad_event(p, EV_ABS, ABS_Z, 0);      CHECK(has("B272=0"), "L2 los");
    clear();
    /* Start/Select einzeln: erst nach Karenzzeit, Tap sofort bei Release */
    pad_event(p, EV_KEY, BTN_START, 1);  CHECK(!has("K28"), "Start verzoegert (Karenz) '%s'", rec);
    adv(100);                            CHECK(has("K28=1"), "Start nach Karenz = Enter '%s'", rec);
    pad_event(p, EV_KEY, BTN_START, 0);  CHECK(has("K28=0"), "Start los");
    clear();
    pad_event(p, EV_KEY, BTN_SELECT, 1); pad_event(p, EV_KEY, BTN_SELECT, 0);
    CHECK(has("K1=1 K1=0"), "Select-Tap vor Karenz = Esc-Tap '%s'", rec);

    /* Home-Ebene */
    clear();
    pad_event(p, EV_KEY, BTN_MODE, 1);
    pad_event(p, EV_ABS, ABS_HAT0Y, -1); adv(80); CHECK(has("K189=1"), "Home+Dpad hoch = F19 Pin(%d) '%s'", KEY_F19, rec);
    pad_event(p, EV_KEY, BTN_MODE, 0);   /* Home vor Dpad losgelassen */
    pad_event(p, EV_ABS, ABS_HAT0Y, 0);  CHECK(has("K189=0"), "F19 wird trotzdem losgelassen (kein haengender Key) '%s'", rec);
    clear();
    pad_event(p, EV_KEY, BTN_MODE, 1);
    pad_event(p, EV_ABS, ABS_Z, 255);    CHECK(has("K125=1 B272=1"), "Home+L2 = Super+LMB '%s'", rec);
    pad_event(p, EV_ABS, ABS_Z, 0);      CHECK(has("B272=0 K125=0"), "Super+LMB los '%s'", rec);
    pad_event(p, EV_KEY, BTN_MODE, 0);
    clear();
    pad_event(p, EV_KEY, BTN_MODE, 1);
    pad_event(p, EV_ABS, ABS_X, 30000);  adv(80); CHECK(has("K29=1 K186=1"), "Home+Stick rechts = Ctrl+F16 '%s'", rec);
    pad_event(p, EV_ABS, ABS_X, 0);      pad_event(p, EV_KEY, BTN_MODE, 0);
    CHECK(kref[KEY_LEFTCTRL] == 0 && kref[KEY_F16] == 0, "nichts haengt");
    clear();
    pad_event(p, EV_KEY, BTN_MODE, 1); pad_event(p, EV_KEY, BTN_THUMBR, 1);
    pad_event(p, EV_ABS, ABS_HAT0Y, 1);  adv(80); CHECK(has("K42=1 K188=1") && !has("K42=1 K188=1 K42"), "Shift-Ebene: Home+R3+Dpad runter = Shift+F18 (alle verstecken) '%s'", rec);
    pad_event(p, EV_ABS, ABS_HAT0Y, 0);  pad_event(p, EV_KEY, BTN_THUMBR, 0); pad_event(p, EV_KEY, BTN_MODE, 0);
    CHECK(kref[KEY_LEFTSHIFT] == 0 && kref[KEY_F18] == 0, "Shift-Ebene: nichts haengt");
    {   /* Shift-Ebene liegt fest auf R3: der alte Schluessel shift_btn = L3 wird ignoriert, Home + L3 ist KEINE Shift-Ebene mehr */
        cfg_apply_kv("shift_btn", "L3");
        clear(); pad_event(p, EV_KEY, BTN_MODE, 1); pad_event(p, EV_KEY, BTN_THUMBL, 1);
        pad_event(p, EV_ABS, ABS_HAT0Y, 1);  adv(80); CHECK(!has("K42=1"), "shift_btn=L3 wird ignoriert: Home+L3 ist keine Shift-Ebene '%s'", rec);
        pad_event(p, EV_ABS, ABS_HAT0Y, 0);  pad_event(p, EV_KEY, BTN_THUMBL, 0); pad_event(p, EV_KEY, BTN_MODE, 0); adv(20);
    }
    {   /* Zusatztasten */
        p->extra[0] = BTN_C; p->extra[1] = BTN_TRIGGER_HAPPY1; p->nextra = 2;
        map_base[I_E1] = K(KEY_P); clear();
        pad_event(p, EV_KEY, BTN_C, 1);  CHECK(has("K25=1"), "Zusatztaste E1 = P '%s'", rec);
        pad_event(p, EV_KEY, BTN_C, 0);
        clear(); pad_event(p, EV_KEY, BTN_TRIGGER_HAPPY1, 1); pad_event(p, EV_KEY, BTN_TRIGGER_HAPPY1, 0);
        CHECK(!has("K25=1"), "E2 unbelegt macht nichts '%s'", rec);
        map_base[I_E1] = NOACT; p->nextra = 0;
    }
    {   /* Hyprland-Monitorliste -> Zeigerbereich (zwei Monitore, 2. skaliert) */
        const char *js = "[{\n\t\"id\": 0,\n\t\"name\": \"eDP-1\",\n\t\"width\": 2560,\n\t\"height\": 1600,\n\t\"x\": 0,\n\t\"y\": 0,\n"
            "\t\"activeWorkspace\": {\"id\": 1, \"name\": \"1\"},\n\t\"scale\": 1.60,\n\t\"transform\": 0,\n\t\"focused\": false\n},"
            "{\n\t\"name\": \"HDMI-A-1\",\n\t\"width\": 1920,\n\t\"height\": 1080,\n\t\"x\": 1600,\n\t\"y\": 0,\n\t\"scale\": 1.00,\n\t\"transform\": 0,\n\t\"focused\": true\n}]";
        HMon hm[8]; int hn = hypr_parse_monitors(js, hm, 8); float r[4];
        CHECK(hn == 2 && !strcmp(hm[1].name, "HDMI-A-1") && hm[1].focused && !hm[0].focused, "hyprctl-JSON: Monitore '%d'", hn);
        CHECK(hypr_rect_from(hm, hn, NULL, r) && fabsf(r[0] - 1600.f / 3520.f) < 0.001f && fabsf(r[2] - 1.f) < 0.001f && fabsf(r[3] - 1.f) < 0.001f,
              "hyprctl-JSON: Rechter Monitor reicht bis zum Rand (%.3f %.3f %.3f %.3f)", r[0], r[1], r[2], r[3]);
        CHECK(hypr_rect_from(hm, hn, "eDP-1", r) && fabsf(r[2] - 1600.f / 3520.f) < 0.001f && fabsf(r[3] - 1000.f / 1080.f) < 0.001f, "hyprctl-JSON: Laptop-Monitor (skaliert)");
    }

    /* Maus */
    clear();
    pad_event(p, EV_ABS, ABS_RX, 32767);
    adv(100);
    CHECK(has("R0:"), "Rechter Stick bewegt Maus X '%s'", rec);
    int moved = 0;
    for (char *s = rec; (s = strstr(s, "R0:")); s += 3) moved += atoi(s + 3);
    CHECK(moved > 60 && moved < 120, "Mausweg bei 100ms Vollausschlag ~90px, war %d", moved);
    pad_event(p, EV_ABS, ABS_RX, 0);
    /* Scrollen: Home + rechter Stick, 4 Richtungen */
    clear();
    pad_event(p, EV_KEY, BTN_MODE, 1);
    pad_event(p, EV_ABS, ABS_RY, -32767);
    adv(200);
    CHECK(has("R11:") && has("R8:1"), "Home+Stick hoch = Rad hoch (hires 11, legacy 8) '%s'", rec);
    pad_event(p, EV_ABS, ABS_RY, 0);
    clear();
    pad_event(p, EV_ABS, ABS_RX, 32767); adv(200);
    CHECK(has("R12:") && has("R6:1"), "Home+Stick rechts = horizontal (hires 12, legacy 6) '%s'", rec);
    pad_event(p, EV_ABS, ABS_RX, 0);
    pad_event(p, EV_KEY, BTN_MODE, 0);

    /* Toggle-Kombi: AN -> AUS, ohne Geister-Tasten (Enter/Esc/Q/E) */
    clear();
    pad_event(p, EV_KEY, BTN_TL, 1);  adv(10);
    pad_event(p, EV_KEY, BTN_TR, 1);  adv(10);
    pad_event(p, EV_KEY, BTN_SELECT, 1); adv(10);
    pad_event(p, EV_KEY, BTN_START, 1);
    adv(1100);
    CHECK(!g.active && g.gpad, "Kombi 1s gehalten -> Gamepad-Modus (Tastatur -> Gamepad)");
    CHECK(!has("K28=1") && !has("K1=1"), "Keine Geister-Tasten (Enter/Esc) bei der Kombi '%s'", rec);
    CHECK(has("FLAG=0"), "Flag-Datei weg");
    pad_event(p, EV_KEY, BTN_TL, 0); pad_event(p, EV_KEY, BTN_TR, 0);
    pad_event(p, EV_KEY, BTN_SELECT, 0); pad_event(p, EV_KEY, BTN_START, 0);
    adv(50);

    /* nochmal: Gamepad -> AUS */
    clear();
    pad_event(p, EV_KEY, BTN_TL, 1); pad_event(p, EV_KEY, BTN_TR, 1);
    pad_event(p, EV_KEY, BTN_SELECT, 1); pad_event(p, EV_KEY, BTN_START, 1);
    adv(1100);
    CHECK(!g.active && !g.gpad && cur_mode() == MODE_OFF, "Kombi nochmal -> AUS");
    pad_event(p, EV_KEY, BTN_TL, 0); pad_event(p, EV_KEY, BTN_TR, 0);
    pad_event(p, EV_KEY, BTN_SELECT, 0); pad_event(p, EV_KEY, BTN_START, 0);
    adv(50);

    /* AUS: Kombi schaltet wieder AN, aber kein erneutes Umschalten durch Weiterhalten */
    clear();
    pad_event(p, EV_KEY, BTN_TL, 1); pad_event(p, EV_KEY, BTN_TR, 1);
    pad_event(p, EV_KEY, BTN_SELECT, 1); pad_event(p, EV_KEY, BTN_START, 1);
    adv(1100);
    CHECK(g.active, "AUS -> Tastatur per Kombi (Zyklus Tastatur -> Gamepad -> Aus -> Tastatur)");
    adv(3000);
    CHECK(g.active, "Weiterhalten schaltet nicht erneut um");
    clear();
    pad_event(p, EV_KEY, BTN_TL, 0); pad_event(p, EV_KEY, BTN_TR, 0);
    pad_event(p, EV_KEY, BTN_SELECT, 0); pad_event(p, EV_KEY, BTN_START, 0);
    CHECK(rec[0] == 0 || !has("K"), "Loslassen nach Aktivierung gibt keine Tasten aus '%s'", rec);

    /* Zu kurz gehaltene Kombi loest nichts aus */
    pad_event(p, EV_KEY, BTN_TL, 1); pad_event(p, EV_KEY, BTN_TR, 1);
    pad_event(p, EV_KEY, BTN_SELECT, 1); pad_event(p, EV_KEY, BTN_START, 1);
    adv(500);
    pad_event(p, EV_KEY, BTN_TL, 0); pad_event(p, EV_KEY, BTN_TR, 0);
    pad_event(p, EV_KEY, BTN_SELECT, 0); pad_event(p, EV_KEY, BTN_START, 0);
    adv(1200);
    CHECK(g.active, "0,5s halten toggelt nicht");

    /* Zwei Pads: gemeinsamer Key bleibt bis BEIDE los sind */
    Pad *p2 = mk(); pads[1] = p2;
    clear();
    pad_event(p, EV_KEY, BTN_SOUTH, 1); pad_event(p2, EV_KEY, BTN_SOUTH, 1);
    pad_event(p, EV_KEY, BTN_SOUTH, 0);
    CHECK(has("K57=1") && !has("K57=0"), "Space bleibt solange Pad 2 haelt '%s'", rec);
    pad_event(p2, EV_KEY, BTN_SOUTH, 0);
    CHECK(has("K57=0"), "Space los wenn beide los");

    /* Modus AUS gibt alles frei */
    pad_event(p, EV_ABS, ABS_X, 30000);
    set_active(false, false);
    CHECK(kref[KEY_D] == 0, "AUS laesst nichts haengen");

    /* Config-Parser */
    {
        snprintf(cfg_path, sizeof cfg_path, "/tmp/trafkpad_test.conf");
        FILE *f = fopen(cfg_path, "w");
        fputs("# Kommentar\nenabled = false   # aus\nleft_stick=arrows\ntoggle_combo = A+B+L1\nmouse_speed = 1234\nmouse_curve = 99\nswap_ab = yes\ntoggle_hold_ms=50\n", f);
        fclose(f);
        cfg_load();
        CHECK(!cfg.enabled, "enabled=false");
        CHECK(!cfg.left_wasd && map_base[I_SLU].code == KEY_UP, "left_stick=arrows -> Pfeile");
        CHECK(cfg.combo_mask == ((1u << I_A) | (1u << I_B) | (1u << I_L1)), "combo A+B+L1");
        CHECK(cfg.mouse_speed == 1234.f && cfg.mouse_curve == 4.0f, "Wert + Clamp (curve 99 -> 4)");
        CHECK(cfg.swap_ab && cfg.combo_hold_ms == 300, "swap_ab yes, hold clamp 300");
        snprintf(cfg_path, sizeof cfg_path, "/nonexistent/x.conf");
        cfg_load();
        CHECK(cfg.enabled && cfg.start_active && cfg.left_wasd, "fehlende Datei = Standard AN");
        unlink("/tmp/trafkpad_test.conf");
    }

    /* 8BitDo: Home als 100 ms-Impulsfolge = gehalten (Entprellung) */
    {
        cfg.home_release_ms = 350;
        Pad *q = mk(); pads[4] = q; g.active = true; clear();
        pad_event(q, EV_KEY, BTN_MODE, 1); adv(100); pad_event(q, EV_KEY, BTN_MODE, 0); adv(150);
        pad_event(q, EV_KEY, BTN_MODE, 1); adv(100); pad_event(q, EV_KEY, BTN_MODE, 0); adv(150);
        pad_event(q, EV_ABS, ABS_HAT0Y, -1); adv(80);
        CHECK(has("K189=1"), "Home als Impulsfolge + Dpad hoch = F19 '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0); adv(500);
        CHECK(!q->home && !q->home_armed, "Home nach Impulsfolge wieder losgelassen");
        pads[4] = NULL; free(q); g.active = true; cfg.home_release_ms = 0;
    }

    /* Pad sendet Home nur als kurzen Impuls: Tipp = naechste Taste aus der Home-Ebene */
    {
        Pad *q = mk(); pads[4] = q; g.active = true; clear();
        pad_event(q, EV_KEY, BTN_MODE, 1); adv(40); pad_event(q, EV_KEY, BTN_MODE, 0);
        pad_event(q, EV_ABS, ABS_HAT0Y, -1); adv(80);
        CHECK(has("K189=1"), "Home-Tipp + Dpad hoch = F19 '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0); clear();
        pad_event(q, EV_ABS, ABS_HAT0Y, -1);
        CHECK(has("K103=1") && !has("K187"), "danach wieder normal (Pfeil hoch) '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0);
        clear();
        pad_event(q, EV_KEY, BTN_MODE, 1); adv(40); pad_event(q, EV_KEY, BTN_MODE, 0);
        adv(4500);
        pad_event(q, EV_ABS, ABS_HAT0Y, -1);
        CHECK(has("K103=1"), "Tipp verfaellt nach 4 s '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0);
        clear();
        pad_event(q, EV_KEY, BTN_MODE, 1); adv(40); pad_event(q, EV_KEY, BTN_MODE, 0);
        pad_event(q, EV_KEY, BTN_MODE, 1); adv(40); pad_event(q, EV_KEY, BTN_MODE, 0);
        pad_event(q, EV_ABS, ABS_HAT0Y, -1);
        CHECK(has("K103=1"), "zweiter Tipp bricht ab '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0);
        pads[4] = NULL; free(q);
    }

    /* D-Pad <-> Stick tauschen, linker Stick = Maus */
    {
        cfg.swap_dpad = true; cfg.mouse_left = true; cfg.left_wasd = true; build_maps();
        Pad *q = mk(); pads[6] = q; g.active = true; clear();
        pad_event(q, EV_ABS, ABS_HAT0Y, -1);  CHECK(has("K17=1"), "Dpad hoch = W (getauscht) '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0);
        clear();
        pad_event(q, EV_KEY, BTN_MODE, 1);
        pad_event(q, EV_ABS, ABS_HAT0Y, -1);  adv(80); CHECK(has("K29=1 K183=1"), "Home+Dpad hoch = Fokus (Ctrl+F13) '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0);
        clear();
        pad_event(q, EV_KEY, BTN_THUMBL, 1);  CHECK(has("K183=1"), "Home+L3 = Launcher (F13) '%s'", rec);
        pad_event(q, EV_KEY, BTN_THUMBL, 0);
        pad_event(q, EV_KEY, BTN_MODE, 0);
        clear();
        pad_event(q, EV_ABS, ABS_X, 30000);
        CHECK(!has("K32") && !has("K106"), "linker Stick = Maus: keine Tasten '%s'", rec);
        CHECK(rstick_live(q), "linker Stick bewegt die Maus");
        adv(100); CHECK(has("R0:"), "Maus X bewegt sich '%s'", rec);
        pad_event(q, EV_ABS, ABS_X, 0);
        clear();
        pad_event(q, EV_ABS, ABS_RX, 30000);  CHECK(!rstick_live(q), "rechter Stick deaktiviert");
        pad_event(q, EV_ABS, ABS_RX, 0);
        /* nur tauschen, Stick bleibt Tasten-Stick: Home+Stick hoch = Launcher */
        cfg.mouse_left = false; build_maps(); clear();
        pad_event(q, EV_ABS, ABS_RX, 0);
        pad_event(q, EV_KEY, BTN_MODE, 1);
        pad_event(q, EV_ABS, ABS_Y, -30000);  adv(80); CHECK(has("K189=1"), "Tausch: Home+Stick hoch = F19 '%s'", rec);
        pad_event(q, EV_ABS, ABS_Y, 0);
        pad_event(q, EV_KEY, BTN_MODE, 0);
        pads[6] = NULL; free(q);
        cfg.swap_dpad = cfg.mouse_left = false; build_maps();
    }

    /* Nintendo-Layout: A<->B und X<->Y getauscht */
    {
        Pad *q = mk(); pads[5] = q; g.active = true; cfg.swap_ab = cfg.swap_xy = true; clear();
        pad_event(q, EV_KEY, BTN_EAST, 1);  CHECK(has("K57=1"), "Nintendo: rechte Taste (A) = Space '%s'", rec);
        pad_event(q, EV_KEY, BTN_EAST, 0);
        pad_event(q, EV_KEY, BTN_NORTH, 1); pad_event(q, EV_KEY, BTN_WEST, 1);
        pad_event(q, EV_KEY, BTN_NORTH, 0); pad_event(q, EV_KEY, BTN_WEST, 0);
        cfg.swap_ab = cfg.swap_xy = false; pads[5] = NULL; free(q);
    }

    /* DInput-Pad: rechter Stick = Z/RZ (0..255), Trigger nur als Tasten */
    {
        Pad *q = mk();
        q->ax_set = true; q->ax[0] = ABS_Z; q->ax[1] = ABS_RZ; q->ax[2] = q->ax[3] = -1;
        q->ai[ABS_Z].minimum = 0; q->ai[ABS_Z].maximum = 255;
        q->ai[ABS_RZ].minimum = 0; q->ai[ABS_RZ].maximum = 255;
        pads[3] = q;
        g.active = true; clear();
        pad_event(q, EV_ABS, ABS_Z, 255);
        CHECK(!has("B272"), "Z als Stick loest KEIN L2 aus '%s'", rec);
        CHECK(q->rx > 0.9f && fabsf(q->ry) < 0.05f, "Z = rechter Stick X (rx=%.2f ry=%.2f)", q->rx, q->ry);
        pad_event(q, EV_ABS, ABS_Z, 128);
        pad_event(q, EV_KEY, BTN_TL2, 1);
        CHECK(has("B272=1"), "BTN_TL2 = L2 '%s'", rec);
        pad_event(q, EV_KEY, BTN_TL2, 0);
        pads[3] = NULL; free(q);
    }


    /* Wiimote: Tasten, Nunchuk, IR-Zeiger */
    {
        Pad *w = mk(); w->wii = 1; pads[6] = w;
        Pad *nk = mk(); nk->wii = 2; nk->cx = -13; nk->cy = 10; pads[7] = nk;
        g.active = true; cfg.mouse_left = false; clear();
        wii_button(w, BTN_SOUTH, 1); wii_button(w, BTN_SOUTH, 0);
        CHECK(has("B273=1") && has("B273=0"), "Wii A = Rechtsklick '%s'", rec);
        clear(); wii_button(w, BTN_EAST, 1); wii_button(w, BTN_EAST, 0);
        CHECK(has("B272=1"), "Wii B = Linksklick '%s'", rec);
        clear(); wii_button(w, KEY_UP, 1); wii_button(w, KEY_UP, 0);
        CHECK(has("K103=1"), "Wii Steuerkreuz hoch = Pfeil hoch '%s'", rec);
        clear(); wii_button(w, BTN_1, 1); wii_button(w, BTN_1, 0);
        CHECK(wmap_base[I_A].kind == 3 && wmap_base[I_A].code == 0 && wmap_base[I_B].code == 1, "Wii 1/2 = Scroll hoch/runter");
        clear(); wii_nunchuk(nk, EV_ABS, ABS_HAT0Y, 10 + 90);   /* Stick nach oben (positiv) */
        adv(10);
        CHECK(has("K17=1"), "Nunchuk hoch = W '%s'", rec);
        wii_nunchuk(nk, EV_ABS, ABS_HAT0Y, 10);
        CHECK(has("K17=0"), "Nunchuk Ruhe = W los '%s'", rec);
        clear(); wii_nunchuk(nk, EV_KEY, BTN_Z, 1); wii_nunchuk(nk, EV_KEY, BTN_Z, 0);
        adv(100);
        CHECK(has("K16=1"), "Nunchuk Z = Q '%s'", rec);
        /* Home auf der Wiimote = Ebene */
        clear(); wii_button(w, BTN_MODE, 1); wii_button(w, BTN_1, 1); wii_button(w, BTN_1, 0); wii_button(w, BTN_MODE, 0);
        CHECK(has("K187=1"), "Wii Home+1 = F17 Screenshot '%s'", rec);
        /* IR: zwei Punkte -> Mitte, gespiegelt */
        ir.init = false; ir.have2 = false; ir.vis = false; ir.last_x = ir.last_y = 0;
        cal_u0 = cal_v0 = 0.f; cal_u1 = cal_v1 = 1.f; clear(); cfg.wii_roll = false; ir.theta_ok = false;
        int two[2][2] = { { 400, 300 }, { 600, 500 } };
        ir_process(two, 2); ir_emit(0.5f);
        CHECK(has("A0:") && has("A1:"), "IR gibt Zeiger aus '%s'", rec);
        CHECK(fabsf(ir.u - (1.f - 500.f / 1023.f)) < 0.002f, "IR X gespiegelt u=%.3f", ir.u);
        /* ein Punkt: Mitte bleibt (Versatz vom naeheren Punkt) */
        float u0 = ir.u, v0 = ir.v;
        int one[1][2] = { { 410, 310 } };
        ir_process(one, 1); ir_emit(0.5f);
        CHECK(fabsf(ir.u - (u0 - 10.f / 1023.f)) < 0.002f && fabsf(ir.v - (v0 + 10.f / 767.f)) < 0.002f, "IR 1 Punkt folgt (u=%.3f v=%.3f)", ir.u, ir.v);
        cfg.wii_roll = true; ir.theta_ok = false;
        clear(); ir_process(NULL, 0);
        CHECK(!ir.vis && rec[0] == 0, "IR weg: Zeiger bleibt stehen '%s'", rec);
        /* Kalibrierung: A zeigt Ecken */
        ir.init = false; ir.vis = false; cal_u0 = cal_v0 = 0.f; cal_u1 = cal_v1 = 1.f;
        {   /* Rollausgleich: gleiches Ziel bei 0, 60, 89 und -90 Grad Drehung der Wiimote */
            const float PI_ = 3.14159265f;
            float base_u = 0, base_v = 0;
            for (int k = 0; k < 4; k++) {
                float al = k == 0 ? 0.f : k == 1 ? PI_ / 3 : k == 2 ? 89.f * PI_ / 180.f : -PI_ / 2 + 0.02f;
                float mxo = 640 - 511.5f, myo = 300 - 383.5f, hx = 112.f;          /* Zielmitte (640,300), Leiste waagrecht */
                float c = cosf(al), s = sinf(al);
                int pt[2][2];
                float ax = -hx, ay = 0, bx = hx, by = 0;
                pt[0][0] = (int)lroundf(511.5f + c * (mxo + ax) - s * (myo + ay)); pt[0][1] = (int)lroundf(383.5f + s * (mxo + ax) + c * (myo + ay));
                pt[1][0] = (int)lroundf(511.5f + c * (mxo + bx) - s * (myo + by)); pt[1][1] = (int)lroundf(383.5f + s * (mxo + bx) + c * (myo + by));
                ir.theta_ok = false; ir.have2 = false; ir.vis = false;
                bool ok_in = true;
                for (int q = 0; q < 2; q++) if (pt[q][0] < 0 || pt[q][0] > 1023 || pt[q][1] < 0 || pt[q][1] > 767) ok_in = false;
                if (!ok_in) { CHECK(false, "Testpunkte ausserhalb der Kamera (k=%d)", k); continue; }
                ir_process(pt, 2);
                if (k == 0) { base_u = ir.u; base_v = ir.v; }
                else CHECK(fabsf(ir.u - base_u) < 0.01f && fabsf(ir.v - base_v) < 0.01f, "Rollausgleich %d: u=%.3f v=%.3f erwartet %.3f %.3f", k, ir.u, ir.v, base_u, base_v);
            }
            cfg.wii_roll = false; { int pt[2][2] = { { 300, 600 }, { 520, 700 } }; ir.theta_ok = false; ir_process(pt, 2); CHECK(ir.theta_ok, "theta wird auch ohne Ausgleich verfolgt"); }
            cfg.wii_roll = true; ir.theta_ok = false; ir.have2 = false; ir.vis = false;
        }
        int c1[2][2] = { { 800, 150 }, { 800, 150 } }; ir_process(c1, 2);
        wii_cal_step = 1; clear(); wii_button(w, BTN_SOUTH, 1); wii_button(w, BTN_SOUTH, 0);
        CHECK(wii_cal_step == 2 && rec[0] == 0, "Kal. Schritt 1: A kein Klick '%s'", rec);
        int c2[2][2] = { { 200, 600 }, { 200, 600 } }; ir_process(c2, 2);
        wii_button(w, BTN_SOUTH, 1); wii_button(w, BTN_SOUTH, 0);
        CHECK(wii_cal_step == 0 && cal_u1 > cal_u0 && cal_v1 > cal_v0, "Kal. fertig u=%.2f..%.2f v=%.2f..%.2f", cal_u0, cal_u1, cal_v0, cal_v1);
        cal_u0 = cal_v0 = 0.f; cal_u1 = cal_v1 = 1.f;
        /* Bereich: rechte Haelfte */
        cfg_apply_kv("wii_rect", "0.5 0 1 1"); cfg_apply_kv("wii_smooth", "5");
        CHECK(cfg.wii_tau == 0.f, "wii_smooth 5 = roh");
        ir.init = false; ir.vis = false; clear();
        int mid[2][2] = { { 511, 383 }, { 511, 383 } };
        ir_process(mid, 2); ir_emit(0.5f);
        CHECK(has("A0:2457") || has("A0:245") , "Zeiger in rechter Haelfte '%s'", rec);
        cfg_apply_kv("wii_rect", "0 0 1 1");
        /* Glaettung nach Zeit: kleiner Schritt wird ueber mehrere Ticks genommen, nicht sofort */
        cfg_apply_kv("wii_smooth", "3"); cal_u0 = cal_v0 = 0.f; cal_u1 = cal_v1 = 1.f;
        ir.init = false; ir.vis = false;
        int s0[2][2] = { { 500, 380 }, { 500, 380 } }, s1[2][2] = { { 480, 380 }, { 480, 380 } };
        ir_process(s0, 2); ir_emit(0.008f);
        float sx0 = ir.sx; ir_process(s1, 2); ir_emit(0.008f);
        CHECK(ir.sx != sx0 && fabsf(ir.sx - ir.tx) > 0.003f, "Glaettung: nach 8 ms noch nicht am Ziel (sx=%.4f tx=%.4f)", ir.sx, ir.tx);
        for (int i = 0; i < 60; i++) ir_emit(0.008f);
        CHECK(fabsf(ir.sx - ir.tx) < 0.002f, "Glaettung: nach 0.5 s am Ziel");
        cfg_apply_kv("wii_rect", "0 0 1 1");
        /* Zwei Wiimotes: Nunchuk/IR gehoeren zum Wiimote mit gleicher Adresse, IR-Zeiger nur vom ersten */
        {
            Pad *w1 = mk(), *w2 = mk(), *n2 = mk(), *i1 = mk(), *i2 = mk();
            w1->wii = 1; w2->wii = 1; n2->wii = 2; i1->wii = 3; i2->wii = 3;
            snprintf(w1->uniq, sizeof w1->uniq, "AA:01"); snprintf(w2->uniq, sizeof w2->uniq, "BB:02");
            snprintf(n2->uniq, sizeof n2->uniq, "BB:02"); snprintf(i1->uniq, sizeof i1->uniq, "AA:01"); snprintf(i2->uniq, sizeof i2->uniq, "BB:02");
            Pad *save[MAX_PADS]; memcpy(save, pads, sizeof save); memset(pads, 0, sizeof pads);
            pads[0] = w1; pads[1] = w2;
            CHECK(wii_core_for(n2) == w2, "Nunchuk von Wiimote 2 gehoert zu Wiimote 2");
            CHECK(wii_ir_primary(i1) && !wii_ir_primary(i2), "IR-Zeiger nur vom ersten Wiimote");
            memcpy(pads, save, sizeof pads);
            free(w1); free(w2); free(n2); free(i1); free(i2);
        }
        /* Modi: relativ (Delta), Joystick (Mitte), Auto per Fenster */
        {
            cfg_apply_kv("wii_smooth", "5"); cfg_apply_kv("wii_rel_scale", "1000"); cal_u0 = cal_v0 = 0.f; cal_u1 = cal_v1 = 1.f;
            wii_mode_rt = 1; ir.init = false; ir.vis = false; clear();
            int m0[2][2] = { { 511, 383 }, { 511, 383 } }, m1[2][2] = { { 460, 383 }, { 460, 383 } };   /* nach links im Bild = Zeiger nach rechts (gespiegelt) */
            ir_process(m0, 2); ir_emit(0.5f);
            CHECK(rec[0] == 0, "rel: erstes Bild gibt nichts aus '%s'", rec);
            ir_process(m1, 2); ir_emit(0.5f);
            CHECK(has("R0:") , "rel: Bewegung -> REL_X '%s'", rec);
            wii_mode_rt = 2; ir.init = false; ir.vis = false; clear();
            int j[2][2] = { { 100, 383 }, { 100, 383 } };        /* weit links im Bild = Zeiger rechts */
            ir_process(j, 2); ir_emit(0.1f);
            CHECK(has("R0:") && !has("R0:-"), "joy: rechts von der Mitte -> positive REL_X '%s'", rec);
            ir.init = false; ir.vis = false; clear();
            int c0[2][2] = { { 511, 383 }, { 511, 383 } };
            ir_process(c0, 2); ir_emit(0.1f);
            CHECK(rec[0] == 0, "joy: Mitte = Ruhe '%s'", rec);
            wii_mode_rt = -1;
            CHECK(wii_mode_eff() == 0, "Standard absolut");
            hypr_line("activewindow>>Minecraft* 1.20.1,Minecraft* 1.20.1");
            CHECK(wii_mode_eff() == 0, "kein Auto-Modus mehr (activewindow wird ignoriert)");
            cfg_apply_kv("wii_mons", "DP-1 0 0 0.6 1;HDMI-A-1 0.6 0 1 0.75"); cfg_apply_kv("wii_area", "active");
            hypr_line("focusedmon>>HDMI-A-1,3");
            CHECK(cfg.wii_area_active && act_ok && fabsf(act_rect[0] - 0.6f) < 0.001f && fabsf(act_rect[3] - 0.75f) < 0.001f, "Aktiver Monitor -> Zeigerbereich");
            hypr_line("focusedmonv2>>DP-1,2");
            CHECK(act_ok && fabsf(act_rect[2] - 0.6f) < 0.001f, "focusedmonv2 wird auch verstanden");
            act_ok = false; cfg_apply_kv("wii_cur", "HDMI-A-1");
            { int c1[2][2] = { { 511, 383 }, { 511, 383 } }; ir.init = false; ir.vis = false; wii_mode_rt = 0; ir_process(c1, 2); ir_emit(0.1f); }
            CHECK(act_ok && fabsf(act_rect[0] - 0.6f) < 0.001f, "Startwert wii_cur -> Zeigerbereich ohne Event");
            cfg_apply_kv("wii_cur", ""); wii_mode_rt = -1;
            cfg_apply_kv("wii_area", "all"); act_ok = false;
            cfg_apply_kv("wii_rel_scale", "2500");
        }
        /* Smoothing: Stufe 1 deutlich traeger als Stufe 4 */
        {
            cal_u0 = cal_v0 = 0.f; cal_u1 = cal_v1 = 1.f;
            float res[2];
            int lv[2] = { 1, 4 };
            for (int k = 0; k < 2; k++) {
                char sv[4]; snprintf(sv, sizeof sv, "%d", lv[k]); cfg_apply_kv("wii_smooth", sv);
                ir.init = false; ir.vis = false; wii_mode_rt = 0;
                int a0[2][2] = { { 500, 380 }, { 500, 380 } }, a1[2][2] = { { 460, 380 }, { 460, 380 } };
                ir_process(a0, 2); ir_emit(0.008f); float x0 = ir.sx;
                ir_process(a1, 2);
                for (int i = 0; i < 10; i++) ir_emit(0.008f);    /* 80 ms */
                res[k] = fabsf(ir.sx - x0) / fabsf(ir.tx - x0);
            }
            CHECK(res[0] < 0.2f && res[1] > 0.45f && res[0] < res[1] * 0.5f, "Smoothing 1 viel traeger als 4 (%.2f vs %.2f nach 80ms)", res[0], res[1]);
            wii_mode_rt = -1; cfg_apply_kv("wii_smooth", "3");
        }
        /* Mapping-Editor: Aktionen parsen/ausgeben */
        {
            Action ac; char sb[96];
            CHECK(parse_action("ctrl+shift+t", &ac) && ac.kind == 1 && ac.code == KEY_T && ac.mods == 3, "parse ctrl+shift+t");
            action_str(&ac, sb, sizeof sb); CHECK(!strcmp(sb, "shift+ctrl+t"), "action_str '%s'", sb);
            CHECK(parse_action("super+mouse:left", &ac) && ac.kind == 2 && ac.code == BTN_LEFT && ac.mods == 8, "parse super+mouse:left");
            CHECK(parse_action("scroll:down", &ac) && ac.kind == 3 && ac.code == 1, "parse scroll:down");
            CHECK(parse_action("none", &ac) && ac.kind == 0, "parse none");
            CHECK(parse_action("shift", &ac) && ac.kind == 1 && ac.code == KEY_LEFTSHIFT, "parse shift allein");
            CHECK(!parse_action("ctrl+gibtsnicht", &ac) && !parse_action("mouse:x", &ac), "parse Fehler");
            /* Layout-Datei */
            snprintf(layout_dir, sizeof layout_dir, "/tmp/trafkpad_test_layouts"); mkdir(layout_dir, 0755);
            FILE *lf = fopen("/tmp/trafkpad_test_layouts/spiel.conf", "w");
            fputs("# test\nbase.A = enter\nhome.A = ctrl+c\nbase.DU = scroll:up\nbase.L2 = none\nstick.base = none\nstick.home = mouse\nbase.HOME = x\nbase.QQ = y\nbase.B = kaputt+\n", lf);
            fclose(lf);
            cfg_defaults(); snprintf(cfg.layout, sizeof cfg.layout, "spiel"); build_maps();
            CHECK(map_base[I_A].code == KEY_ENTER, "Layout: base.A = Enter");
            CHECK(map_home[I_A].code == KEY_C && map_home[I_A].mods == 2, "Layout: home.A = Ctrl+C");
            CHECK(map_base[I_DU].kind == 3 && map_base[I_L2].kind == 0, "Layout: Scroll + none");
            CHECK(map_base[I_B].code == KEY_LEFTCTRL, "Layout: kaputte Zeile ignoriert");
            CHECK(cfg.stick_base == 0 && cfg.stick_home == 1, "Layout: Stick-Modi");
            char big[12288]; dump_maps(big, sizeof big);
            CHECK(strstr(big, "base.A=enter") && strstr(big, "home.A=ctrl+c") && strstr(big, "layout=spiel") && strstr(big, "stick.home=mouse"), "dump_maps");
            /* Scroll-Aktion laeuft im Tick, solange gehalten */
            Pad *sp = mk(); pads[5] = sp; g.active = true; clear();
            press_action(sp, I_DU);
            tick(clock_ms() + 16);
            tick(clock_ms() + 40);
            CHECK(has("R11:") || has("R8:"), "Scroll-Taste scrollt '%s'", rec);
            release_action(sp, I_DU); pads[5] = NULL; free(sp);
            cfg_defaults(); build_maps();
            CHECK(map_base[I_A].code == KEY_SPACE, "Standard nach Layout-Reset");
        }
        /* Erkennung */
        {
            Pad *dp = mk(); memset(dp->down, 0, sizeof dp->down); memset(dp->src_btn, 0, sizeof dp->src_btn); memset(dp->src_abs, 0, sizeof dp->src_abs); dp->lx = dp->ly = 0; Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof keep); memset(pads, 0, sizeof pads); pads[5] = dp; g.active = true; clear();
            detect_on = true; detect_name[0] = 0;
            set_src(dp, I_Y, false, true);
            CHECK(!strcmp(detect_name, "Y") && !detect_on && rec[0] == 0, "detect meldet Y, fuehrt nichts aus '%s'", rec);
            set_src(dp, I_Y, false, false);
            CHECK(rec[0] == 0, "detect: Loslassen ohne Folgen");
            set_src(dp, I_A, false, true);
            CHECK(has("K57=1"), "nach detect wieder normal '%s'", rec);
            set_src(dp, I_A, false, false);
            char pr[320]; set_src(dp, I_B, false, true); pressed_str(pr, sizeof pr);
            CHECK(strstr(pr, "down=B ") != NULL, "pressed '%s'", pr);
            set_src(dp, I_B, false, false); memcpy(pads, keep, sizeof pads); free(dp);
        }
        /* Eigene Wiimote-Belegung, Modus-Kombi, Monitor-Sperre */
        {
            cfg_defaults(); snprintf(layout_dir, sizeof layout_dir, "/tmp/trafkpad_test_layouts");
            FILE *lf = fopen("/tmp/trafkpad_test_layouts/wiitest.conf", "w");
            fputs("wbase.L2 = enter\nwhome.A = ctrl+c\nbase.L2 = none\n", lf); fclose(lf);
            snprintf(cfg.layout, sizeof cfg.layout, "wiitest"); build_maps();
            CHECK(wmap_base[I_L2].code == KEY_ENTER && map_base[I_L2].kind == 0, "wbase. nur fuer Wiimote, base. nur fuer Gamepad");
            CHECK(wmap_home[I_A].code == KEY_C && map_home[I_A].kind == 0, "whome.");
            char big[12288]; dump_maps(big, sizeof big);
            CHECK(strstr(big, "wbase.L2=enter") && strstr(big, "whome.A=ctrl+c") && strstr(big, "base.L2=none"), "dump enthaelt Wiimote-Belegung");
            Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof keep); memset(pads, 0, sizeof pads);
            Pad *wp = mk(); wp->wii = 1; pads[3] = wp; Pad *gp = mk(); pads[4] = gp;
            memset(wp->down, 0, sizeof wp->down); memset(wp->src_btn, 0, sizeof wp->src_btn); memset(wp->src_abs, 0, sizeof wp->src_abs);
            memset(gp->down, 0, sizeof gp->down); memset(gp->src_btn, 0, sizeof gp->src_btn); memset(gp->src_abs, 0, sizeof gp->src_abs);
            g.active = true; clear();
            press_action(wp, I_L2); CHECK(has("K28=1"), "Wiimote-A -> Enter laut Wiimote-Belegung '%s'", rec); release_action(wp, I_L2);
            clear(); press_action(gp, I_L2); CHECK(rec[0] == 0, "Gamepad-L2 = none '%s'", rec);
            /* Modus-Kombi 1+2 */
            wii_mode_rt = -1; cfg_defaults(); build_maps();
            int64_t t0 = clock_ms();
            set_src(wp, I_A, false, true); set_src(wp, I_B, false, true);
            CHECK(rec[0] == 0 || !has("K57=1"), "1+2 innerhalb der Gnadenfrist werden verschluckt '%s'", rec);
            CHECK(wp->mcombo_armed, "Modus-Kombi scharf");
            tick(t0 + 300); CHECK(wii_mode_eff() == 0, "zu frueh: noch absolut");
            tick(t0 + 700); CHECK(wii_mode_eff() == 1, "nach 600 ms: relativ");
            set_src(wp, I_A, false, false); set_src(wp, I_B, false, false);
            set_src(wp, I_A, false, true); set_src(wp, I_B, false, true);
            tick(clock_ms() + 700); CHECK(wii_mode_eff() == 2, "nochmal: Joystick");
            set_src(wp, I_A, false, false); set_src(wp, I_B, false, false);
            set_src(wp, I_A, false, true); set_src(wp, I_B, false, true);
            tick(clock_ms() + 700); CHECK(wii_mode_eff() == 0, "und nochmal: zurueck auf absolut (abs -> rel -> joy -> abs)");
            set_src(wp, I_A, false, false); set_src(wp, I_B, false, false);

            /* Gamepad-Modus: Wiimote (+ Nunchuk) als virtuelles Gamepad */
            {
                cfg_defaults(); build_maps();
                set_mode(MODE_GAMEPAD, false); clear();
                CHECK(!g.active && g.gpad && cur_mode() == MODE_GAMEPAD, "Gamepad-Modus aktiv");
                CHECK(wp->grabbed && !gp->grabbed, "Gamepad-Modus: Wiimote abgefangen, echtes Pad frei");
                /* --- Wiimote seitlich, ohne Nunchuk --- */
                set_src(wp, I_A, false, true);
                CHECK(hasf("gb%d=1", BTN_SOUTH) && !has("K"), "seitlich: Wiimote 1 = A '%s'", rec);
                set_src(wp, I_A, false, false); CHECK(hasf("gb%d=0", BTN_SOUTH), "los");
                clear(); set_src(wp, I_B, false, true); CHECK(hasf("gb%d=1", BTN_EAST), "seitlich: 2 = B"); set_src(wp, I_B, false, false);
                clear(); set_src(wp, I_L2, false, true); CHECK(hasf("gb%d=1", BTN_TL) && !hasf("ga%d", ABS_Z), "seitlich: A-Knopf = LB '%s'", rec);
                set_src(wp, I_L2, false, false);
                clear(); set_src(wp, I_R2, false, true); CHECK(hasf("gb%d=1", BTN_TR), "seitlich: B-Knopf = RB"); set_src(wp, I_R2, false, false);
                clear(); set_src(wp, I_DU, false, true); CHECK(hasf("ga%d:-1", ABS_HAT0X), "seitlich: Kreuz oben = Pad links (gedreht) '%s'", rec);
                set_src(wp, I_DU, false, false); CHECK(hasf("ga%d:0", ABS_HAT0X), "Kreuz los");
                clear(); set_src(wp, I_DR, false, true); CHECK(hasf("ga%d:-1", ABS_HAT0Y), "seitlich: Kreuz rechts = Pad hoch '%s'", rec);
                set_src(wp, I_DR, false, false);
                clear(); set_src(wp, I_DL, false, true); CHECK(hasf("ga%d:1", ABS_HAT0Y), "seitlich: Kreuz links = Pad runter");
                set_src(wp, I_DL, false, false);
                clear(); set_src(wp, I_START, false, true); CHECK(hasf("gb%d=1", BTN_START), "+ = Start"); set_src(wp, I_START, false, false);
                clear(); set_src(wp, I_SELECT, false, true); CHECK(hasf("gb%d=1", BTN_SELECT), "- = Back"); set_src(wp, I_SELECT, false, false);
                /* Home-Ebene seitlich */
                clear(); set_src(wp, I_HOME, false, true); set_src(wp, I_A, false, true);
                CHECK(hasf("gb%d=1", BTN_WEST) && !hasf("gb%d=1", BTN_SOUTH) && !hasf("gb%d", BTN_MODE), "seitlich Home + 1 = Y '%s'", rec);
                set_src(wp, I_A, false, false); set_src(wp, I_HOME, false, false);
                CHECK(!hasf("gb%d=1", BTN_MODE), "Home als Ebene benutzt: kein Guide");
                clear(); set_src(wp, I_HOME, false, true); set_src(wp, I_B, false, true); CHECK(hasf("gb%d=1", BTN_NORTH), "seitlich Home + 2 = X");
                set_src(wp, I_B, false, false);
                set_src(wp, I_L2, false, true); CHECK(hasf("gb%d=1", BTN_TL2) && hasf("ga%d:255", ABS_Z), "seitlich Home + A-Knopf = LT '%s'", rec);
                set_src(wp, I_L2, false, false);
                set_src(wp, I_R2, false, true); CHECK(hasf("gb%d=1", BTN_TR2) && hasf("ga%d:255", ABS_RZ), "seitlich Home + B-Knopf = RT");
                set_src(wp, I_R2, false, false);
                clear(); set_src(wp, I_DU, false, true); CHECK(hasf("ga%d:-32767", ABS_RX), "seitlich Home + Kreuz oben = rechter Stick links '%s'", rec);
                set_src(wp, I_DU, false, false); CHECK(hasf("ga%d:0", ABS_RX), "rechter Stick zurueck"); set_src(wp, I_HOME, false, false);
                clear(); set_src(wp, I_HOME, false, true); set_src(wp, I_HOME, false, false);
                CHECK(hasf("gb%d=1", BTN_MODE) && hasf("gb%d=0", BTN_MODE), "Home kurz getippt = Guide '%s'", rec);
                /* Kreuz als linker Stick (Einstellung gp_dpad_stick) */
                cfg_apply_kv("gp_dpad_stick", "true"); build_maps(); clear();
                set_src(wp, I_DU, false, true); CHECK(hasf("ga%d:-32767", ABS_X) && !hasf("ga%d", ABS_HAT0X), "gp_dpad_stick: Kreuz oben = Stick links '%s'", rec);
                set_src(wp, I_DU, false, false); CHECK(hasf("ga%d:0", ABS_X), "Stick zurueck");
                cfg_apply_kv("gp_dpad_stick", "false"); build_maps();

                /* --- mit Nunchuk --- */
                Pad *np = mk(); np->wii = 2; np->cx = 128; np->cy = 128; pads[2] = np;
                clear(); set_src(wp, I_L2, false, true); CHECK(hasf("gb%d=1", BTN_SOUTH), "Nunchuk: A-Knopf = A '%s'", rec); set_src(wp, I_L2, false, false);
                clear(); set_src(wp, I_R2, false, true); CHECK(hasf("gb%d=1", BTN_TR), "Nunchuk: B-Knopf = RB"); set_src(wp, I_R2, false, false);
                clear(); set_src(wp, I_R1, false, true); CHECK(hasf("gb%d=1", BTN_EAST), "Nunchuk: C = B"); set_src(wp, I_R1, false, false);
                clear(); set_src(wp, I_L1, false, true); CHECK(hasf("gb%d=1", BTN_TL), "Nunchuk: Z = LB"); set_src(wp, I_L1, false, false);
                clear(); set_src(wp, I_A, false, true); CHECK(hasf("gb%d=1", BTN_WEST), "Nunchuk: 1 = Y"); set_src(wp, I_A, false, false);
                clear(); set_src(wp, I_B, false, true); CHECK(hasf("gb%d=1", BTN_NORTH), "Nunchuk: 2 = X"); set_src(wp, I_B, false, false);
                clear(); set_src(wp, I_DU, false, true); CHECK(hasf("ga%d:-1", ABS_HAT0Y), "Nunchuk: Kreuz oben = Pad hoch (nicht gedreht) '%s'", rec);
                set_src(wp, I_DU, false, false); CHECK(hasf("ga%d:0", ABS_HAT0Y), "Kreuz los");
                clear(); set_src(wp, I_HOME, false, true); set_src(wp, I_L1, false, true);
                CHECK(hasf("gb%d=1", BTN_TL2) && hasf("ga%d:255", ABS_Z), "Nunchuk: Home + Z = LT '%s'", rec); set_src(wp, I_L1, false, false);
                set_src(wp, I_R2, false, true); CHECK(hasf("gb%d=1", BTN_TR2), "Nunchuk: Home + B-Knopf = RT"); set_src(wp, I_R2, false, false);
                set_src(wp, I_DU, false, true); CHECK(hasf("gb%d=1", BTN_THUMBL), "Nunchuk: Home + hoch = L3"); set_src(wp, I_DU, false, false);
                set_src(wp, I_DD, false, true); CHECK(hasf("gb%d=1", BTN_THUMBR), "Nunchuk: Home + runter = R3"); set_src(wp, I_DD, false, false);
                set_src(wp, I_HOME, false, false);
                clear(); wii_nunchuk(np, EV_ABS, ABS_HAT0X, 128 + 95);
                CHECK(hasf("ga%d:32767", ABS_X) && !has("K"), "Nunchuk-Stick rechts = linker Stick, keine Taste D '%s'", rec);
                wii_nunchuk(np, EV_ABS, ABS_HAT0X, 128);
                clear(); ir.init = true; ir.fresh = false; ir.vis = true; ir.sx = ir.tx = 1.0f; ir.sy = ir.ty = 0.5f;
                Pad *ip = mk(); ip->wii = 3; ir.pad = ip;
                ir_emit(0.016f);
                CHECK(hasf("ga%d:32767", ABS_RX) && !has("R0:") && !has("A0:"), "Nunchuk: IR-Zeiger rechts = rechter Stick '%s'", rec);
                ir.sx = ir.tx = 0.5f; clear(); ir_emit(0.016f); CHECK(hasf("ga%d:0", ABS_RX), "Zeiger in der Mitte = Stick 0");
                pads[2] = NULL; free(np);                       /* Nunchuk ab: Zeiger zaehlt nicht mehr */
                ir.sx = ir.tx = 1.0f; clear(); ir_emit(0.016f); CHECK(!hasf("ga%d:32767", ABS_RX), "ohne Nunchuk: IR-Zeiger ohne Wirkung '%s'", rec);
                ir.pad = NULL; free(ip); ir.vis = false;
                clear(); set_src(gp, I_A, false, true); set_src(gp, I_A, false, false);
                CHECK(rec[0] == 0, "echtes Pad im Gamepad-Modus: nichts ausgegeben '%s'", rec);
                set_src(wp, I_B, false, true); clear();
                set_mode(MODE_OFF, false);
                CHECK(hasf("gb%d=0", BTN_EAST), "Moduswechsel laesst keine Gamepad-Taste haengen '%s'", rec);
                set_src(wp, I_B, false, false);
                CHECK(!wp->grabbed && !gp->grabbed, "AUS: alles frei");
                ir.theta_ok = true;
                set_mode(MODE_KEYBOARD, false); CHECK(wp->grabbed && gp->grabbed, "Tastatur: alle abgefangen");
                CHECK(!ir.theta_ok, "Moduswechsel setzt den Rollwinkel zurueck (Zeiger oben/unten nicht vertauscht)");
                g.active = true; clear();
            }
            cfg_apply_kv("wii_mode_combo", "none"); CHECK(cfg.wii_mode_mask == 0, "Modus-Kombi aus");
            cfg_apply_kv("wii_mode_combo", "L2+R2"); CHECK(cfg.wii_mode_mask == ((1u << I_L2) | (1u << I_R2)), "Modus-Kombi A+B der Wiimote");
            cfg_apply_kv("wii_toggle_combo", "A+B"); CHECK(cfg.wii_combo_mask == ((1u << I_A) | (1u << I_B)), "Wiimote-Toggle-Kombi frei waehlbar");
            cfg_defaults(); build_maps();
            /* Monitor-Sperre */
            clear(); mon_until = clock_ms() + 5000;
            set_src(gp, I_A, false, true);
            CHECK(rec[0] == 0 && !strcmp(mon_last, "A") && !mon_last_w, "Sperre: A wird nur gemeldet '%s'", rec);
            char pr[400]; pressed_str(pr, sizeof pr);
            CHECK(strstr(pr, "down=A ") && strstr(pr, "last=A") && strstr(pr, "lastw=0"), "pressed meldet A '%s'", pr);
            set_src(gp, I_A, false, false);
            clear(); set_src(wp, I_L2, false, true); pressed_str(pr, sizeof pr);
            CHECK(rec[0] == 0 && mon_last_w && strstr(pr, "wdown=L2 ") && strstr(pr, "lastw=1"), "Sperre: Wiimote getrennt gemeldet '%s'", pr);
            set_src(wp, I_L2, false, false);
            mon_until = 0; clear();
            set_src(gp, I_A, false, true); CHECK(has("K57=1"), "Sperre abgelaufen: wieder normal '%s'", rec);
            set_src(gp, I_A, false, false);
            pads[3] = pads[4] = NULL; free(wp); free(gp); memcpy(pads, keep, sizeof pads);
        }
        /* Toggle-Kombi: + und - */
        CHECK(combo_down(w) == false, "Kombi nicht ohne Tasten");
        w->down[I_START] = w->down[I_SELECT] = true;
        CHECK(combo_down(w), "Wii-Kombi + und -");
        w->down[I_START] = w->down[I_SELECT] = false;
        pads[6] = pads[7] = NULL; free(w); free(nk);
    }


    /* ───────── Joy-Con ───────── */
    {
        Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof pads);
        memset(pads, 0, sizeof pads);
        cfg_defaults(); cfg.home_release_ms = 0; build_maps();
        g.active = false; g.gpad = false; set_mode(MODE_KEYBOARD, false);
        Pad *jl = mk(), *jr = mk(), *im = mk();
        jl->jc = 1; jr->jc = 2; im->jc = 3; im->jc_side = 2;
        for (int c = 0; c < 64; c++) { im->ai[c].resolution = c >= ABS_RX ? 14247 : 4096; }
        pads[12] = jl; pads[13] = jr; pads[14] = im;

        /* Einzel-Modus, horizontal (Standard) */
        cfg.jc_dual = false; jc_refresh();
        CHECK(!jl->jcpair && !jr->jcpair, "Einzel: kein Paar");
        clear(); jc_event(jl, EV_KEY, BTN_DPAD_LEFT, 1); CHECK(has("K57=1"), "L horizontal: linke Kreuztaste = A = Space '%s'", rec);
        jc_event(jl, EV_KEY, BTN_DPAD_LEFT, 0);
        clear(); jc_event(jl, EV_ABS, ABS_Y, -30000); CHECK(has("K30=1"), "L horizontal: Stick hoch = links = A '%s'", rec);
        jc_event(jl, EV_ABS, ABS_Y, 0); CHECK(has("K30=0"), "L horizontal: Stick los");
        clear(); jc_event(jl, EV_ABS, ABS_X, 30000); CHECK(has("K17=1"), "L horizontal: Stick rechts = hoch = W '%s'", rec);
        jc_event(jl, EV_ABS, ABS_X, 0);
        clear(); jc_event(jr, EV_KEY, BTN_EAST, 1); CHECK(has("K57=1"), "R horizontal: rechte Taste = A = Space '%s'", rec);
        jc_event(jr, EV_KEY, BTN_EAST, 0);
        clear(); jc_event(jr, EV_ABS, ABS_RY, -30000); CHECK(has("K32=1"), "R horizontal: Stick hoch = rechts = D '%s'", rec);
        jc_event(jr, EV_ABS, ABS_RY, 0);
        /* gedreht (alte Haltung, 180 Grad anders) */
        cfg_apply_kv("jc_layout", "horizontal_flip"); jc_refresh();
        clear(); jc_event(jl, EV_KEY, BTN_DPAD_RIGHT, 1); CHECK(has("K57=1"), "L gedreht: rechte Kreuztaste = A '%s'", rec);
        jc_event(jl, EV_KEY, BTN_DPAD_RIGHT, 0);
        clear(); jc_event(jl, EV_ABS, ABS_Y, -30000); CHECK(has("K32=1"), "L gedreht: Stick hoch = rechts = D '%s'", rec);
        jc_event(jl, EV_ABS, ABS_Y, 0);
        clear(); jc_event(jr, EV_KEY, BTN_WEST, 1); CHECK(has("K57=1"), "R gedreht: linke Taste = A '%s'", rec);
        jc_event(jr, EV_KEY, BTN_WEST, 0);
        /* vertikal */
        cfg_apply_kv("jc_layout", "vertical"); jc_refresh();
        clear(); jc_event(jl, EV_KEY, BTN_DPAD_UP, 1); CHECK(has("K103=1"), "L vertikal: Kreuz hoch = Pfeil hoch '%s'", rec);
        jc_event(jl, EV_KEY, BTN_DPAD_UP, 0);
        clear(); jc_event(jl, EV_ABS, ABS_Y, -30000); CHECK(has("K17=1"), "L vertikal: Stick hoch = W '%s'", rec);
        jc_event(jl, EV_ABS, ABS_Y, 0);
        clear(); jc_event(jr, EV_KEY, BTN_SOUTH, 1); CHECK(has("K57=1"), "R vertikal: untere Taste = A = Space '%s'", rec);
        jc_event(jr, EV_KEY, BTN_SOUTH, 0);
        clear(); jc_event(jr, EV_ABS, ABS_RY, -30000); CHECK(has("K17=1"), "R vertikal: Stick hoch = W '%s'", rec);
        jc_event(jr, EV_ABS, ABS_RY, 0);
        cfg_apply_kv("jc_layout", "horizontal"); jc_refresh();
        /* Capture = zweite Home-Taste */
        jc_event(jl, EV_KEY, BTN_Z, 1); CHECK(jl->down[I_HOME], "L einzeln: Capture = Home");
        jc_event(jl, EV_KEY, BTN_Z, 0); CHECK(!jl->down[I_HOME], "Capture los");
        jc_event(jr, EV_KEY, BTN_MODE, 1); CHECK(jr->down[I_HOME], "R einzeln: Home = Home");
        jc_event(jr, EV_KEY, BTN_MODE, 0);
        /* Modus-Kombi einzeln: SL+SR gehalten */
        CHECK(cur_mode() == MODE_KEYBOARD, "Start Tastatur");
        jc_event(jl, EV_KEY, BTN_TR, 1); jc_event(jl, EV_KEY, BTN_TR2, 1);
        adv(1100);
        CHECK(cur_mode() == MODE_GAMEPAD, "SL+SR halten wechselt den Modus (%d)", cur_mode());
        CHECK(jl->grabbed, "Gamepad-Modus: auch ein einzelner Joy-Con wird abgefangen (virtuelles Gamepad statt halber Joy-Con)");
        jc_event(jl, EV_KEY, BTN_TR, 0); jc_event(jl, EV_KEY, BTN_TR2, 0);
        set_mode(MODE_KEYBOARD, false);
        CHECK(jl->grabbed && jr->grabbed, "Tastatur: Joy-Cons abgefangen");
        CHECK(!im->grabbed, "IMU nie abgefangen");

        /* Dual-Modus */
        cfg.jc_dual = true; jc_refresh();
        CHECK(jl->jcpair == jr && jr->jcpair == jl, "Dual: verschmolzen");
        clear(); jc_event(jr, EV_KEY, BTN_SOUTH, 1); CHECK(has("K57=1"), "Dual: R Unten = A = Space '%s'", rec);
        jc_event(jr, EV_KEY, BTN_SOUTH, 0);
        clear(); jc_event(jl, EV_ABS, ABS_X, 30000); CHECK(has("K32=1"), "Dual: linker Stick rechts = D '%s'", rec);
        jc_event(jl, EV_ABS, ABS_X, 0);
        clear(); jc_event(jr, EV_ABS, ABS_RX, 30000); adv(100); CHECK(has("R0:"), "Dual: rechter Stick = Maus '%s'", rec);
        jc_event(jr, EV_ABS, ABS_RX, 0); adv(30);
        clear(); jc_event(jr, EV_KEY, BTN_MODE, 1); jc_event(jl, EV_KEY, BTN_DPAD_UP, 1);
        adv(80); CHECK(has("K189=1"), "Dual: Home (rechts) + Kreuz hoch (links) = F19 '%s'", rec);
        jc_event(jl, EV_KEY, BTN_DPAD_UP, 0); jc_event(jr, EV_KEY, BTN_MODE, 0);
        jc_event(jl, EV_KEY, BTN_Z, 1); CHECK(jl->down[I_HOME], "Dual: Capture = Home");
        jc_event(jr, EV_KEY, BTN_MODE, 1); jc_event(jl, EV_KEY, BTN_Z, 0); CHECK(jl->down[I_HOME], "Dual: Home bleibt, solange eine der beiden Home-Tasten gehalten wird");
        jc_event(jr, EV_KEY, BTN_MODE, 0); CHECK(!jl->down[I_HOME], "Dual: beide los");
        jc_event(jl, EV_KEY, BTN_TR, 1); CHECK(jl->down[I_E1], "Dual: SL links = E1"); jc_event(jl, EV_KEY, BTN_TR, 0);
        jc_event(jr, EV_KEY, BTN_TL, 1); CHECK(jl->down[I_E3], "Dual: SL rechts = E3"); jc_event(jr, EV_KEY, BTN_TL, 0);
        /* Dual-Kombi: L + R + Minus + Plus */
        jc_event(jl, EV_KEY, BTN_TL, 1); jc_event(jr, EV_KEY, BTN_TR, 1); jc_event(jl, EV_KEY, BTN_SELECT, 1); jc_event(jr, EV_KEY, BTN_START, 1);
        adv(1100); CHECK(cur_mode() == MODE_GAMEPAD, "Dual-Kombi wechselt den Modus (%d)", cur_mode());
        jc_event(jl, EV_KEY, BTN_TL, 0); jc_event(jr, EV_KEY, BTN_TR, 0); jc_event(jl, EV_KEY, BTN_SELECT, 0); jc_event(jr, EV_KEY, BTN_START, 0);
        CHECK(jl->grabbed && jr->grabbed, "Gamepad + Dual: beide abgefangen");
        clear(); jc_event(jr, EV_KEY, BTN_SOUTH, 1); CHECK(hasf("gb%d=1", BTN_SOUTH), "Gamepad: R Unten = A '%s'", rec);
        jc_event(jr, EV_KEY, BTN_SOUTH, 0); CHECK(hasf("gb%d=0", BTN_SOUTH), "Gamepad: A los");
        clear(); jc_event(jl, EV_KEY, BTN_TL2, 1); CHECK(hasf("gb%d=1", BTN_TL2) && has("ga2:255"), "Gamepad: ZL = LT '%s'", rec);
        jc_event(jl, EV_KEY, BTN_TL2, 0);
        clear(); jc_event(jl, EV_ABS, ABS_X, 16384); CHECK(has("ga0:16383") || has("ga0:16384"), "Gamepad: linker Stick analog '%s'", rec);
        jc_event(jl, EV_ABS, ABS_X, 0);
        clear(); jc_event(jr, EV_ABS, ABS_RY, -32767); CHECK(has("ga4:-3276"), "Gamepad: rechter Stick analog '%s'", rec);
        jc_event(jr, EV_ABS, ABS_RY, 0);
        clear(); jc_event(jl, EV_KEY, BTN_DPAD_UP, 1); CHECK(has("ga17:-1"), "Gamepad: Kreuz hoch '%s'", rec);
        jc_event(jl, EV_KEY, BTN_DPAD_UP, 0);
        clear(); jc_event(jl, EV_KEY, BTN_Z, 1); CHECK(hasf("gb%d=1", BTN_MODE), "Gamepad: Capture = Guide '%s'", rec); jc_event(jl, EV_KEY, BTN_Z, 0);
        set_mode(MODE_KEYBOARD, false);

        /* Stick-Drift: ruht der Stick leicht ausgelenkt, wird das die neue Mitte */
        jc_event(jr, EV_ABS, ABS_RX, 3000); adv(1000); jc_event(jr, EV_ABS, ABS_RX, 3010);
        CHECK(fabsf(jl->rx) < 0.01f, "Stick-Drift wird als Mitte gelernt (%.3f)", jl->rx);
        jc_event(jr, EV_ABS, ABS_RX, 30000); CHECK(jl->rx > 0.7f, "danach normal ausschlagen (%.2f)", jl->rx);
        jc_event(jr, EV_ABS, ABS_RX, 3010); adv(30);
        jr->jc_c[0] = jr->jc_c[1] = 0; jr->jc_t0[0] = jr->jc_t0[1] = 0;

        /* Gyro-Zeiger (Dual, rechter Joy-Con, Zielen = R2). Starrer Koerper wird simuliert: Welt x = zum Bildschirm, y = links, z = oben */
        cfg.jc_gyro = 1; cfg.jc_gyro_src = 0; cfg.jc_gyro_btn = I_R2; cfg.jc_gyro_sens = 20.f; cfg.jc_aim_ms = 220;
        Mat R = mat_id();
        memset(im->im_bias, 0, sizeof im->im_bias); im->im_cal = 100;    /* Lernphase vorbei (kein Nachlernen im Test) */
        im->im_ok = false; im->im_f_ok = false; im->im_vx = im->im_vy = 0;
        { float z[3] = {0, 0, 0}; sim_feed_world(im, &R, z, 40); }                       /* Ruhe: initialisiert oben + Zeigerichtung */
        { float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &R, yw, 20); }                 /* nach rechts drehen ... */
        CHECK(im->im_vx == 0.f, "Gyro: ohne Zielen-Taste passiert nichts (%.2f)", im->im_vx);
        clear(); jc_event(jr, EV_KEY, BTN_TR2, 1);
        { float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &R, yw, 6); }
        CHECK(im->im_vx > 400.f, "Gyro: Zeiger folgt SOFORT beim Druecken der Zielen-Taste, ohne Wartezeit (%.1f)", im->im_vx);
        { float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &R, yw, 20); }
        CHECK(im->im_vx > 540.f && im->im_vx < 610.f, "Gyro: nach rechts drehen = Zeiger nach rechts, ~600 px/s (%.1f)", im->im_vx);
        clear(); adv(100); CHECK(has("R0:"), "Gyro-Bewegung wird gleichmaessig vom Tick als Maus ausgegeben '%s'", rec);
        CHECK(!has("B273"), "Zielen-Taste gehalten: kein Klick '%s'", rec);
        { float z[3] = {0, 0, 0}; sim_feed_world(im, &R, z, 20); }
        adv(250);                                                      /* laenger gehalten als die Tippzeit */
        clear(); jc_event(jr, EV_KEY, BTN_TR2, 0); CHECK(!has("B273"), "Nach dem Zielen loslassen: kein Klick '%s'", rec);
        /* kurzer Tipp: Klick, Klick-Ruckler wird zurueckgenommen (Summe der Mausbewegung = 0) */
        clear(); jc_event(jr, EV_KEY, BTN_TR2, 1);
        { float yw[3] = {0, 0, -40.f}; for (int k = 0; k < 3; k++) { sim_feed_world(im, &R, yw, 4); adv(16); } }
        { float z[3] = {0, 0, 0}; sim_feed_world(im, &R, z, 8); }
        jc_event(jr, EV_KEY, BTN_TR2, 0);
        CHECK(has("B273=1") && has("B273=0"), "Kurz tippen = normaler Klick '%s'", rec);
        { int sum = 0; for (const char *q = rec; (q = strstr(q, "R0:")); q += 3) sum += atoi(q + 3); CHECK(abs(sum) <= 1, "Tipp: Ruckler beim Druecken wird zurueckgenommen (Summe %d) '%s'", sum, rec); }
        adv(100);
        { float z[3] = {0, 0, 0}; sim_feed_world(im, &R, z, 40); }
        /* Nicken (Weltachse y, Spitze runter = positiv) */
        jc_event(jr, EV_KEY, BTN_TR2, 1); adv(250);
        { float pw[3] = {0, 30.f, 0}; sim_feed_world(im, &R, pw, 30); }
        CHECK(im->im_vy > 540.f && im->im_vy < 610.f && fabsf(im->im_vx) < 15.f, "Gyro: Spitze runter = Zeiger runter (%.1f / %.1f)", im->im_vy, im->im_vx);
        /* Rollen herausgerechnet: 60 Grad seitlich gekippt, dann dieselbe Welt-Nickbewegung */
        { float rb[3] = {60.f, 0, 0}; sim_feed_body(im, &R, rb, 200); }             /* 60 Grad um die Joy-Con-Laengsachse */
        { float pw[3] = {0, 30.f, 0}; sim_feed_world(im, &R, pw, 60); }
        CHECK(im->im_vy > 540.f && im->im_vy < 610.f && fabsf(im->im_vx) < 30.f, "Gyro: Rollen wird herausgerechnet (%.1f / %.1f)", im->im_vy, im->im_vx);
        /* Zustand bleibt ueber Loslassen/Wiederdruecken erhalten: loslassen, dabei weiter kippen/drehen, sofort wieder zielen = sofort richtig */
        jc_event(jr, EV_KEY, BTN_TR2, 0); adv(30);
        { float rb[3] = {-50.f, 0, 0}; sim_feed_body(im, &R, rb, 150); }
        { float yw[3] = {0, 0, 40.f}; sim_feed_world(im, &R, yw, 100); }
        jc_event(jr, EV_KEY, BTN_TR2, 1);
        { float pw[3] = {0, 30.f, 0}; sim_feed_world(im, &R, pw, 8); }
        CHECK(im->im_vy > 400.f && fabsf(im->im_vx) < 40.f, "Gyro: nach kurzem Loslassen sofort wieder richtig, Rollausgleich bleibt (%.1f / %.1f)", im->im_vy, im->im_vx);
        { float pw[3] = {0, 0, 0}; sim_feed_world(im, &R, pw, 30); }
        /* Kippen ueber 90 Grad nach unten: kein Umklappen. Rotation um die Joy-Con-Querachse (Spitze runter) 30 Grad/s, 5 s = 150 Grad */
        { Mat R2 = mat_id(); im->im_ok = false; im->im_f_ok = false; im->im_vx = im->im_vy = 0;
          float z[3] = {0, 0, 0}; sim_feed_world(im, &R2, z, 20);
          float pb[3] = {0, 30.f, 0}; int bad = 0;
          for (int k = 0; k < 1000; k++) {
              sim_feed_body(im, &R2, pb, 1);
              if (k > 80 && (im->im_vy < 450.f || fabsf(im->im_vx) > 60.f)) { bad++; if (bad == 1) CHECK(0, "Kippen ueber 90 Grad: Zeiger geht falsch herum (k=%d vy=%.1f vx=%.1f)", k, im->im_vy, im->im_vx); }
          }
          CHECK(!bad, "Kippen von 0 bis 150 Grad nach unten: Zeiger bleibt richtig (%d Fehler)", bad);
          /* und wieder zurueck nach oben */
          float pu[3] = {0, -30.f, 0}; bad = 0;
          for (int k = 0; k < 1000; k++) { sim_feed_body(im, &R2, pu, 1); if (k > 80 && (im->im_vy > -450.f || fabsf(im->im_vx) > 60.f)) bad++; }
          CHECK(!bad, "Zurueckkippen: Zeiger bleibt richtig (%d Fehler)", bad);
        }
        /* aufrecht (Rueckseite zum Bildschirm): Welt-Gieren und -Nicken wie flach */
        { Mat R3 = mat_id(); R3.m[0][0] = 0; R3.m[0][1] = 0; R3.m[0][2] = -1; R3.m[1][0] = 0; R3.m[1][1] = 1; R3.m[1][2] = 0; R3.m[2][0] = 1; R3.m[2][1] = 0; R3.m[2][2] = 0;
          im->im_ok = false; im->im_f_ok = false; im->im_vx = im->im_vy = 0;
          float z[3] = {0, 0, 0}; sim_feed_world(im, &R3, z, 20);
          float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &R3, yw, 30);
          CHECK(im->im_vx > 540.f && fabsf(im->im_vy) < 15.f, "Gyro aufrecht: Drehen um die Senkrechte = links/rechts (%.1f / %.1f)", im->im_vx, im->im_vy);
          float pw[3] = {0, 30.f, 0}; sim_feed_world(im, &R3, pw, 30);
          CHECK(im->im_vy > 540.f && fabsf(im->im_vx) < 15.f, "Gyro aufrecht: Nicken = hoch/runter (%.1f / %.1f)", im->im_vy, im->im_vx);
        }
        jc_event(jr, EV_KEY, BTN_TR2, 0);
        { float z[3] = {0, 0, 0}; sim_feed_world(im, &R, z, 40); }
        CHECK(im->im_vx == 0.f, "Zielen-Taste los: Zeiger steht (%.2f)", im->im_vx);
        /* Roll-Sperre: Controller um die Zeigeachse drehen (gerade oder schraeg) bewegt den Zeiger nicht */
        {
            Mat RR = mat_id(); float z[3] = {0, 0, 0}; float mx = 0; int k;
            jc_event(jr, EV_KEY, BTN_TR2, 1); adv(250);
#define TILT(deg) do { RR = mat_id(); im->im_ok = false; im->im_f_ok = false; im->im_vx = im->im_vy = 0; sim_feed_world(im, &RR, z, 40); \
                       float pu_[3] = {0, -(deg), 0}; sim_feed_body(im, &RR, pu_, 200); sim_feed_world(im, &RR, z, 60); } while (0)
            TILT(20.f);                                                                   /* Spitze 20 Grad nach oben (dabei wandert der Zeiger, egal) */
            { float rb[3] = {90.f, 0, 0};                                                /* gerade rollen, 90 Grad/s, 2 s, Spitze nach oben geneigt */
              for (k = 0; k < 400; k++) { sim_feed_body(im, &RR, rb, 1); mx = fmaxf(mx, hypotf(im->im_vx, im->im_vy)); } }
            CHECK(mx < 8.f, "Roll-Sperre: gerades Rollen (Spitze 20 Grad hoch) bewegt den Zeiger nicht (max %.1f px/s)", mx);
            TILT(20.f);
            { float rb[3] = {90.f * 0.9063f, 90.f * 0.4226f, 0}; mx = 0;                  /* schraeg: Achse 25 Grad neben der Zeigeachse, 2 s = 180 Grad */
              for (k = 0; k < 400; k++) { sim_feed_body(im, &RR, rb, 1); mx = fmaxf(mx, hypotf(im->im_vx, im->im_vy)); } }
            CHECK(mx < 30.f, "Roll-Sperre: schraeges Rollen (25 Grad neben der Achse) bewegt den Zeiger nicht (max %.1f px/s)", mx);
            { float *la = im->im_ax[0]; float dd = la[0] * 0.9063f + la[1] * 0.4226f;
              CHECK(dd > 0.985f, "Rollachse wird aus dem schraegen Rollen gelernt (cos %.3f, Achse %.2f %.2f %.2f)", dd, la[0], la[1], la[2]); }
            TILT(0.f);
            { /* weich anlaufendes schraeges Rollen: der Zeiger darf insgesamt nur ein paar Pixel wandern */
              float sx = 0, sy = 0;
              for (k = 0; k < 120; k++) { float r = 90.f * fminf(1.f, (float)k / 40.f), rb[3] = { r * 0.9063f, r * 0.4226f, 0 }; sim_feed_body(im, &RR, rb, 1); sx += im->im_vx * 0.005f; sy += im->im_vy * 0.005f; }
              CHECK(hypotf(sx, sy) < 25.f, "Roll-Sperre: sanft anlaufendes schraeges Rollen: Zeiger wandert nur %.1f px", hypotf(sx, sy)); }
            { float rb[3] = {-90.f, 0, 0}; for (k = 0; k < 80; k++) sim_feed_body(im, &RR, rb, 1); }     /* und wieder zurueck rollen */
            sim_feed_world(im, &RR, z, 100);                                              /* ausrollen / ruhen */
            { float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &RR, yw, 120);               /* danach geht echtes Zielen wieder voll */
              CHECK(im->im_vx > 540.f && im->im_vx < 610.f, "nach dem Rollen zielt der Zeiger wieder normal (%.1f)", im->im_vx); }
            /* echtes Gieren bei 20 Grad Neigung bleibt exakt gleich schnell (Normierung) */
            TILT(20.f);
            { float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &RR, yw, 60);
              CHECK(im->im_vx > 570.f && im->im_vx < 630.f && fabsf(im->im_vy) < 15.f, "Gieren bei geneigtem Joy-Con unveraendert (%.1f / %.1f)", im->im_vx, im->im_vy); }
            /* Gieren mit leichtem Mitrollen (15 Grad/s Rollen, 30 Grad/s Gieren): kein Sperren */
            TILT(20.f);
            { float yw[3] = {0, 0, -30.f}; int bad = 0;
              for (k = 0; k < 100; k++) { float wbody[3], rb[3] = {15.f, 0, 0}; for (int q = 0; q < 3; q++) { wbody[q] = rb[q]; for (int r2 = 0; r2 < 3; r2++) wbody[q] += RR.m[r2][q] * yw[r2]; } sim_feed_body(im, &RR, wbody, 1); if (k > 20 && im->im_vx < 480.f) bad++; }
              CHECK(!bad, "Zielen mit leichtem Mitrollen wird nicht gesperrt (%d Abweichungen, vx %.1f)", bad, im->im_vx); }
            /* Lernen aus: die Rollachse bleibt wie sie ist */
            { float keep[3] = { im->im_ax[0][0], im->im_ax[0][1], im->im_ax[0][2] }; cfg_apply_kv("jc_roll_learn", "false"); TILT(20.f);
              float rb[3] = {90.f * 0.9063f, 90.f * 0.4226f, 0};
              for (k = 0; k < 200; k++) sim_feed_body(im, &RR, rb, 1);
              CHECK(fabsf(im->im_ax[0][0] - keep[0]) < 1e-4f && fabsf(im->im_ax[0][1] - keep[1]) < 1e-4f, "jc_roll_learn = false: Rollachse bleibt");
              cfg_apply_kv("jc_roll_learn", "true"); }
            /* Zufallsdrehungen (Fuzz): nie NaN, nie absurd schnell, in allen Lagen (auch steil nach oben, kopfueber) */
            { unsigned sd = 12345u; Mat RF = mat_id(); int bad = 0; float rb[3] = {0, 0, 0}; im->im_ok = false; im->im_f_ok = false; sim_feed_world(im, &RF, z, 40);
              for (k = 0; k < 60000; k++) {
                  if (k % 40 == 0) for (int q = 0; q < 3; q++) { sd = sd * 1103515245u + 12345u; rb[q] = ((int)((sd >> 16) & 0x7fff) - 16384) / 16384.f * (((k / 6000) % 2) ? 800.f : 150.f); }
                  sim_feed_body(im, &RF, rb, 1);
                  if (!isfinite(im->im_vx) || !isfinite(im->im_vy) || fabsf(im->im_vx) > 60000.f || fabsf(im->im_vy) > 60000.f || !isfinite(im->im_ax[0][0]) || !isfinite(im->im_ax[1][0]) || !isfinite(im->im_yax[0])) bad++;
              }
              CHECK(!bad, "Zufallsdrehungen: Zeigerwerte immer endlich und begrenzt (%d Fehler)", bad); }
            /* aufrecht gehalten (Rueckseite zum Bildschirm, Zeigeachse -Z): Rollen um diese Achse bewegt den Zeiger ebenfalls nicht */
            { Mat R9 = mat_id(); R9.m[0][0] = 0; R9.m[0][1] = 0; R9.m[0][2] = -1; R9.m[1][0] = 0; R9.m[1][1] = 1; R9.m[1][2] = 0; R9.m[2][0] = 1; R9.m[2][1] = 0; R9.m[2][2] = 0;
              im->im_ok = false; im->im_f_ok = false; im->im_vx = im->im_vy = 0; sim_feed_world(im, &R9, z, 40);
              float pu[3] = {-20.f, 0, 0}; sim_feed_body(im, &R9, pu, 200);                  /* ein wenig kippen */
              sim_feed_world(im, &R9, z, 60);
              float rb[3] = {0, 0, -90.f}, rs[3] = {0, 0, 0}; float m9 = 0;
              for (k = 0; k < 300; k++) { sim_feed_body(im, &R9, rb, 1); m9 = fmaxf(m9, hypotf(im->im_vx, im->im_vy)); }
              CHECK(m9 < 8.f, "Roll-Sperre aufrecht: Rollen um die Zeigeachse bewegt den Zeiger nicht (max %.1f px/s) pax=%d", m9, im->im_pax);
              (void)rs; }
            /* steil nach oben gehalten (60 Grad): echtes Gieren (Drehung um die Senkrechte) wird NICHT als Rollen gesperrt */
            { Mat R6 = mat_id(); im->im_ok = false; im->im_f_ok = false; float zz[3] = {0, 0, 0}; sim_feed_world(im, &R6, zz, 40);
              float pu[3] = {0, -60.f, 0}; sim_feed_body(im, &R6, pu, 200); sim_feed_world(im, &R6, zz, 60);
              float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &R6, yw, 60);
              CHECK(im->im_vx > 540.f && im->im_vx < 650.f, "Gieren bei 60 Grad Neigung wird nicht gesperrt (%.1f)", im->im_vx); }
            /* Roll-Sperre aus (0): altes Verhalten, Rollen bei geneigtem Joy-Con bewegt den Zeiger */
            { Mat R7 = mat_id(); cfg_apply_kv("jc_roll_gate", "0"); CHECK(cfg.jc_roll_gate == 0.f, "Roll-Sperre abschaltbar");
              im->im_ok = false; im->im_f_ok = false; float zz[3] = {0, 0, 0}; sim_feed_world(im, &R7, zz, 40);
              float pu[3] = {0, -20.f, 0}; sim_feed_body(im, &R7, pu, 200); sim_feed_world(im, &R7, zz, 60);
              float rb[3] = {90.f, 0, 0}; float mm = 0; for (k = 0; k < 200; k++) { sim_feed_body(im, &R7, rb, 1); mm = fmaxf(mm, hypotf(im->im_vx, im->im_vy)); }
              CHECK(mm > 100.f, "ohne Roll-Sperre bewegt Rollen den Zeiger (max %.1f px/s)", mm);
              cfg_apply_kv("jc_roll_gate", "20"); CHECK(cfg.jc_roll_gate == 20.f, "Roll-Sperre Schwelle 20");
              cfg_apply_kv("jc_roll_angle", "99"); CHECK(cfg.jc_roll_angle == 60.f, "Roll-Winkel begrenzt");
              cfg_apply_kv("jc_roll_angle", "30"); }
            /* Aufzeichnung (Diagnose) */
            { CHECK(gyro_log_start(5), "Gyro-Aufzeichnung startet"); float zz[3] = {0, 0, 0}; Mat R8 = mat_id(); sim_feed_world(im, &R8, zz, 10); gyro_log_stop();
              FILE *fl = fopen(GYRO_LOG_PATH, "r"); int lines = 0; char ln[400]; if (fl) { while (fgets(ln, sizeof ln, fl)) lines++; fclose(fl); }
              CHECK(lines >= 10, "Gyro-Aufzeichnung schreibt Zeilen (%d)", lines); }
            jc_event(jr, EV_KEY, BTN_TR2, 0); adv(30);
            { float zz[3] = {0, 0, 0}; sim_feed_world(im, &RR, zz, 20); }
        }
        /* Haltezeit 0: reine Zielen-Taste - die Taste loest NIE ihre normale Aktion aus, nur der Gyro-Zeiger geht */
        cfg_apply_kv("jc_aim_ms", "0"); CHECK(cfg.jc_aim_ms == 0, "Haltezeit 0 einstellbar");
        { Mat R4 = mat_id(); im->im_ok = false; im->im_f_ok = false; float z[3] = {0, 0, 0}; sim_feed_world(im, &R4, z, 20);
          clear(); jc_event(jr, EV_KEY, BTN_TR2, 1); CHECK(!has("B273"), "Haltezeit 0: Taste ist blockiert (kein Klick) '%s'", rec);
          float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &R4, yw, 30);
          CHECK(im->im_vx > 540.f, "Haltezeit 0: gezielt wird trotzdem (%.1f)", im->im_vx);
          adv(100); jc_event(jr, EV_KEY, BTN_TR2, 0); CHECK(!has("B273"), "Haltezeit 0: auch beim Loslassen kein Klick '%s'", rec);
          sim_feed_world(im, &R4, z, 20); CHECK(im->im_vx == 0.f, "Haltezeit 0: Taste los = Zeiger steht (%.1f)", im->im_vx);
          clear(); jc_event(jr, EV_KEY, BTN_TR2, 1); adv(30); jc_event(jr, EV_KEY, BTN_TR2, 0); adv(30);
          CHECK(!has("B273"), "Haltezeit 0: auch ein kurzer Tipp klickt nicht '%s'", rec); }
        cfg.jc_aim_ms = 220;
        { float z[3] = {0, 0, 0}; sim_feed_world(im, &R, z, 40); }
        /* Offset-Lernen: konstanter Gyro-Offset verschwindet, auch direkt nach dem Verbinden */
        cfg.jc_gyro = 2;
        { Mat R5 = mat_id(); im->im_ok = false; im->im_f_ok = false; memset(im->im_bias, 0, sizeof im->im_bias); im->im_cal = 0; im->im_wn = 0; im->im_vx = im->im_vy = 0;
          float off[3] = {2.f, 6.f, -7.f};
          for (int k = 0; k < 800; k++) { im->im_rate[0] = off[0]; im->im_rate[1] = off[1]; im->im_rate[2] = off[2]; im->im_acc[0] = R5.m[2][0]; im->im_acc[1] = R5.m[2][1]; im->im_acc[2] = R5.m[2][2]; jc_imu_sample(im, 0.005f); }
          CHECK(fabsf(im->im_vx) < 3.f && fabsf(im->im_vy) < 3.f, "Gyro-Offset (2/6/-7 Grad/s) wird gelernt (%.2f / %.2f)", im->im_vx, im->im_vy);
          float yw[3] = {0, 0, -30.f};
          for (int k = 0; k < 12; k++) { float wb[3]; for (int q = 0; q < 3; q++) wb[q] = yw[q] + off[q]; im->im_rate[0] = wb[0]; im->im_rate[1] = wb[1]; im->im_rate[2] = wb[2]; jc_imu_sample(im, 0.005f); }
          CHECK(im->im_vx > 450.f, "danach zeigt eine echte Drehung trotzdem (%.1f)", im->im_vx);
          /* langsame echte Drehung (3 Grad/s) wird NICHT als Offset weggelernt */
          for (int k = 0; k < 600; k++) { im->im_rate[0] = off[0]; im->im_rate[1] = off[1]; im->im_rate[2] = off[2] + 3.f; jc_imu_sample(im, 0.005f); }
          CHECK(fabsf(im->im_bias[2] - off[2]) < 1.0f, "Langsame Drehung bleibt erhalten, Ruhewert wandert nicht weg (%.2f)", im->im_bias[2]);
        }
        /* immer an: Taste ist normale Taste */
        clear(); jc_event(jr, EV_KEY, BTN_TR2, 1); CHECK(has("B273=1"), "Gyro 'immer': R2 ist normale Taste '%s'", rec);
        jc_event(jr, EV_KEY, BTN_TR2, 0);
        cfg_apply_kv("jc_gyro", "off"); { Mat R6 = mat_id(); float yw[3] = {0, 0, -30.f}; sim_feed_world(im, &R6, yw, 30); } CHECK(im->im_vx == 0.f, "Gyro aus");
        cfg_apply_kv("jc_gyro", "hold");
        cfg_apply_kv("jc_gyro_side", "left"); CHECK(cfg.jc_gyro_src == 1, "Gyro-Seite links");
        cfg_apply_kv("jc_gyro_button", "L2"); CHECK(cfg.jc_gyro_btn == I_L2, "Zielen-Taste L2");
        cfg_apply_kv("jc_gyro_speed", "40"); CHECK(cfg.jc_gyro_sens == 40.f, "Empfindlichkeit");
        cfg_apply_kv("jc_aim_ms", "220"); CHECK(cfg.jc_aim_ms == 220, "Haltezeit");
        /* Partner weg -> der andere wird wieder einzeln */
        pads[13] = NULL; jc_refresh();
        CHECK(!jl->jcpair, "Partner weg: L wieder einzeln");
        cfg_defaults(); build_maps();
        pads[12] = pads[13] = pads[14] = NULL; free(jl); free(jr); free(im); memcpy(pads, keep, sizeof pads);
    }

    /* ───────── Zufallstest: nach beliebigem Gedruecke darf nichts haengen bleiben (Super/Linksklick!) ───────── */
    {
        Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof pads);
        memset(pads, 0, sizeof pads);
        cfg_defaults(); cfg.home_release_ms = 0; build_maps();
        g.active = false; g.gpad = false; set_mode(MODE_KEYBOARD, false);
        Pad *jl = mk(), *jr = mk();
        jl->jc = 1; jr->jc = 2;
        pads[12] = jl; pads[13] = jr;
        static const int lc[] = { BTN_TL, BTN_TL2, BTN_SELECT, BTN_THUMBL, BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT, BTN_Z, BTN_TR, BTN_TR2 };
        static const int rc[] = { BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR, BTN_TL2, BTN_TR2, BTN_START, BTN_MODE, BTN_THUMBR };
        unsigned seed = 12345;
        int bad = 0;
        for (int round = 0; round < 60 && !bad; round++) {
            cfg.jc_dual = (round & 1) == 0;
            cfg.jc_layout = round % 3;
            cfg.jc_gyro = round % 3;                       /* aus / halten / immer */
            cfg.jc_gyro_btn = round % 2 ? I_R2 : I_L2;
            jc_refresh();
            for (int step = 0; step < 400; step++) {
                seed = seed * 1103515245u + 12345u;
                int r = (int)((seed >> 8) % 100);
                Pad *p = (seed >> 3) & 1 ? jl : jr;
                const int *tab = p == jl ? lc : rc;
                int code = tab[(seed >> 12) % 11];
                if (r < 70) jc_event(p, EV_KEY, code, (seed >> 20) & 1);
                else if (r < 80) jc_event(p, EV_ABS, p == jl ? ((seed >> 5) & 1 ? ABS_X : ABS_Y) : ((seed >> 5) & 1 ? ABS_RX : ABS_RY), (int)((seed >> 9) % 65535) - 32767);
                else adv((int)((seed >> 6) % 400));
            }
            for (int k = 0; k < 11; k++) { jc_event(jl, EV_KEY, lc[k], 0); jc_event(jr, EV_KEY, rc[k], 0); }
            jc_event(jl, EV_ABS, ABS_X, 0); jc_event(jl, EV_ABS, ABS_Y, 0); jc_event(jr, EV_ABS, ABS_RX, 0); jc_event(jr, EV_ABS, ABS_RY, 0);
            adv(1500);
            for (int c = 1; c < KEYS_USED; c++) if (kref[c]) { CHECK(0, "haengende Taste %d nach Runde %d (dual=%d layout=%d gyro=%d)", c, round, cfg.jc_dual, cfg.jc_layout, cfg.jc_gyro); bad = 1; }
            for (int c = 0; c < 3; c++) if (bref[c]) { CHECK(0, "haengende Maustaste %d nach Runde %d (dual=%d layout=%d gyro=%d btn=%d)", c, round, cfg.jc_dual, cfg.jc_layout, cfg.jc_gyro, cfg.jc_gyro_btn); bad = 1; }
        }
        CHECK(!bad, "Zufallstest Joy-Con: nichts bleibt haengen");
        CHECK(outputs_audit() == 0, "Zufallstest: Buchfuehrung stimmt, Selbstheilung musste nie eingreifen");
        cfg_defaults(); build_maps();
        pads[12] = pads[13] = NULL; free(jl); free(jr); memcpy(pads, keep, sizeof pads);
    }

    /* ───────── Scrollen mit Home/Capture + rechter Stick (Dual) ───────── */
    {
        Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof pads);
        memset(pads, 0, sizeof pads);
        cfg_defaults(); cfg.home_release_ms = 0; build_maps();
        g.active = false; g.gpad = false; set_mode(MODE_KEYBOARD, false);
        Pad *jl = mk(), *jr = mk();
        jl->jc = 1; jr->jc = 2; pads[12] = jl; pads[13] = jr;
        cfg.jc_dual = true; jc_refresh();
        clear(); jc_event(jr, EV_ABS, ABS_RY, -30000); adv(200);
        CHECK(has("R1:") && !has("R11:"), "Dual: rechter Stick ohne Home = Maus (nicht Scroll) '%s'", rec);
        jc_event(jr, EV_ABS, ABS_RY, 0); adv(50);
        jc_event(jl, EV_KEY, BTN_Z, 1);
        clear(); jc_event(jr, EV_ABS, ABS_RY, -30000); adv(300);
        CHECK(has("R11:") && has("R8:"), "Dual: Capture + rechter Stick = Scrollen (HiRes+Rad) '%s'", rec);
        jc_event(jr, EV_ABS, ABS_RY, 0); adv(50); jc_event(jl, EV_KEY, BTN_Z, 0);
        jc_event(jr, EV_KEY, BTN_MODE, 1);
        clear(); jc_event(jr, EV_ABS, ABS_RY, 30000); adv(300);
        CHECK(has("R11:-") , "Dual: Home + Stick runter = Scroll runter '%s'", rec);
        jc_event(jr, EV_ABS, ABS_RY, 0); adv(50); jc_event(jr, EV_KEY, BTN_MODE, 0);
        cfg_defaults(); build_maps();
        pads[12] = pads[13] = NULL; free(jl); free(jr); memcpy(pads, keep, sizeof pads);
    }

    /* ───────── Kombi-Erkennung: Einzeltasten bleiben benutzbar, solange nicht fast die ganze Kombi gehalten wird ───────── */
    {
        Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof pads);
        memset(pads, 0, sizeof pads);
        cfg_defaults(); cfg.home_release_ms = 0; build_maps();
        g.active = false; g.gpad = false; set_mode(MODE_KEYBOARD, false);
        Pad *q = mk(); pads[5] = q;
        /* R1 gehalten, dann L1 (frueher verschluckt) */
        clear(); pad_event(q, EV_KEY, BTN_TR, 1); adv(100); pad_event(q, EV_KEY, BTN_TL, 1); adv(100);
        CHECK(has("K18=1") && has("K16=1"), "R1 gehalten + L1: beide Tasten kommen (E, Q) '%s'", rec);
        pad_event(q, EV_KEY, BTN_TL, 0); pad_event(q, EV_KEY, BTN_TR, 0);
        /* R1 gehalten + Select / Start (Esc / Enter) */
        clear(); pad_event(q, EV_KEY, BTN_TR, 1); adv(100);
        pad_event(q, EV_KEY, BTN_SELECT, 1); adv(100); pad_event(q, EV_KEY, BTN_SELECT, 0);
        pad_event(q, EV_KEY, BTN_START, 1); adv(100); pad_event(q, EV_KEY, BTN_START, 0);
        CHECK(has("K1=1") && has("K28=1"), "R1 gehalten + Minus/Plus: Esc und Enter kommen '%s'", rec);
        pad_event(q, EV_KEY, BTN_TR, 0); adv(50);
        /* Select kurz getippt (ohne etwas anderes) */
        clear(); pad_event(q, EV_KEY, BTN_SELECT, 1); pad_event(q, EV_KEY, BTN_SELECT, 0);
        CHECK(has("K1=1") && has("K1=0"), "Select einzeln = Esc '%s'", rec);
        /* die echte Kombi funktioniert weiter und gibt dabei nichts aus (3. und 4. Taste verschluckt) */
        clear();
        pad_event(q, EV_KEY, BTN_TL, 1); pad_event(q, EV_KEY, BTN_TR, 1); pad_event(q, EV_KEY, BTN_SELECT, 1); pad_event(q, EV_KEY, BTN_START, 1);
        adv(1100);
        CHECK(cur_mode() == MODE_GAMEPAD, "Kombi wechselt weiter den Modus (%d)", cur_mode());
        CHECK(!has("K1=1") && !has("K28=1") && !has("K16=1"), "waehrend der Kombi kommen keine Tasten '%s'", rec);
        pad_event(q, EV_KEY, BTN_TL, 0); pad_event(q, EV_KEY, BTN_TR, 0); pad_event(q, EV_KEY, BTN_SELECT, 0); pad_event(q, EV_KEY, BTN_START, 0);
        set_mode(MODE_KEYBOARD, false);
        pads[5] = NULL; free(q); memcpy(pads, keep, sizeof pads);
    }

    /* ───────── Diagonalen in der Home-Ebene (Stick und Steuerkreuz) ───────── */
    {
        Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof pads);
        memset(pads, 0, sizeof pads);
        cfg_defaults(); cfg.home_release_ms = 0; build_maps();
        g.active = false; g.gpad = false; set_mode(MODE_KEYBOARD, false);
        Pad *q = mk(); pads[5] = q;
        pad_event(q, EV_KEY, BTN_MODE, 1);
        /* Stick schraeg: nur Super+q, nicht erst "hoch" */
        clear(); pad_event(q, EV_ABS, ABS_Y, -30000); adv(24); pad_event(q, EV_ABS, ABS_X, -30000); adv(120);
        CHECK(has("K125=1 K16=1") && !has("K29=1"), "Home+Stick oben-links = Super+Q, keine Einzelrichtung '%s'", rec);
        pad_event(q, EV_ABS, ABS_Y, 0); adv(30); clear(); adv(120);
        CHECK(!has("=1"), "Stick: nach Loslassen EINER Richtung kein erneutes Ausloesen '%s'", rec);
        pad_event(q, EV_ABS, ABS_X, 0); adv(30);
        CHECK(kref[KEY_LEFTMETA] == 0 && kref[KEY_Q] == 0, "Diagonale wird losgelassen");
        /* die anderen Ecken */
        clear(); pad_event(q, EV_ABS, ABS_Y, -30000); pad_event(q, EV_ABS, ABS_X, 30000); adv(120); CHECK(has("K125=1 K18=1"), "oben-rechts = Super+E '%s'", rec);
        pad_event(q, EV_ABS, ABS_Y, 0); pad_event(q, EV_ABS, ABS_X, 0); adv(30);
        clear(); pad_event(q, EV_ABS, ABS_X, 30000); adv(10); pad_event(q, EV_ABS, ABS_Y, 30000); adv(120); CHECK(has("K125=1 K45=1"), "unten-rechts = Super+X '%s'", rec);
        pad_event(q, EV_ABS, ABS_Y, 0); pad_event(q, EV_ABS, ABS_X, 0); adv(30);
        clear(); pad_event(q, EV_ABS, ABS_Y, 30000); pad_event(q, EV_ABS, ABS_X, -30000); adv(120); CHECK(has("K125=1 K86=1"), "unten-links = Super+< '%s'", rec);
        pad_event(q, EV_ABS, ABS_Y, 0); pad_event(q, EV_ABS, ABS_X, 0); adv(30);
        /* Steuerkreuz diagonal */
        clear(); pad_event(q, EV_ABS, ABS_HAT0Y, -1); adv(20); pad_event(q, EV_ABS, ABS_HAT0X, -1); adv(120);
        CHECK(has("K125=1 K16=1") && !has("K189=1"), "Home+Kreuz oben-links = Super+Q (nicht Pin) '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0); pad_event(q, EV_ABS, ABS_HAT0X, 0); adv(30);
        CHECK(kref[KEY_LEFTMETA] == 0 && kref[KEY_Q] == 0, "Kreuz-Diagonale wird losgelassen");
        /* eine einzelne Richtung geht weiter, nur 70 ms spaeter */
        clear(); pad_event(q, EV_ABS, ABS_HAT0Y, -1); adv(30); CHECK(!has("K189=1"), "Kreuz hoch: noch in der Wartezeit '%s'", rec); adv(80);
        CHECK(has("K189=1"), "Kreuz hoch allein = F19 nach der Wartezeit '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0);
        /* Kurzer Tipp (vor Ablauf der Wartezeit losgelassen) loest trotzdem aus */
        clear(); pad_event(q, EV_ABS, ABS_HAT0Y, -1); adv(16); pad_event(q, EV_ABS, ABS_HAT0Y, 0);
        CHECK(has("K189=1") && has("K189=0"), "kurzer Tipp in der Home-Ebene geht auch '%s'", rec);
        /* Home vor Ablauf der Wartezeit losgelassen: die Taste gilt trotzdem fuer die Home-Ebene */
        clear(); pad_event(q, EV_ABS, ABS_HAT0Y, -1); adv(16); pad_event(q, EV_KEY, BTN_MODE, 0); adv(120);
        CHECK(has("K189=1") && !has("K103=1"), "Home zuerst los: Taste bleibt Home-Ebene (F19), kein Pfeil hoch '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0); adv(30);
        /* Basis-Ebene: Stick/Kreuz sofort, keine Wartezeit, keine Diagonale */
        clear(); pad_event(q, EV_ABS, ABS_HAT0Y, -1); CHECK(has("K103=1"), "Basis-Ebene: Kreuz hoch sofort '%s'", rec);
        pad_event(q, EV_ABS, ABS_HAT0Y, 0);
        clear(); pad_event(q, EV_ABS, ABS_Y, -30000); pad_event(q, EV_ABS, ABS_X, -30000); CHECK(has("K17=1") && has("K30=1"), "Basis-Ebene: Stick diagonal = W+A '%s'", rec);
        pad_event(q, EV_ABS, ABS_Y, 0); pad_event(q, EV_ABS, ABS_X, 0);
        /* Diagonale nicht belegt: beide Einzelrichtungen wie gehabt */
        pad_event(q, EV_KEY, BTN_MODE, 1);
        Action keepa = map_home[I_SUL]; map_home[I_SUL] = NOACT;
        clear(); pad_event(q, EV_ABS, ABS_Y, -30000); pad_event(q, EV_ABS, ABS_X, -30000); adv(120);
        CHECK(has("K29=1 K183=1 K184=1"), "ohne Diagonale: beide Einzelrichtungen (Ctrl+F13, Ctrl+F14) '%s'", rec);
        pad_event(q, EV_ABS, ABS_Y, 0); pad_event(q, EV_ABS, ABS_X, 0); adv(30);
        map_home[I_SUL] = keepa;
        /* Diagonalen mit diag_grace_ms = 0 aus */
        cfg_apply_kv("diag_grace_ms", "0");
        clear(); pad_event(q, EV_ABS, ABS_Y, -30000); CHECK(has("K29=1 K183=1"), "diag_grace_ms=0: sofort wie frueher '%s'", rec);
        pad_event(q, EV_ABS, ABS_Y, 0); cfg_apply_kv("diag_grace_ms", "70");
        pad_event(q, EV_KEY, BTN_MODE, 0); adv(30);
        CHECK(!outputs_held(), "nichts haengt nach den Diagonal-Tests");
        pads[5] = NULL; free(q); memcpy(pads, keep, sizeof pads);
    }

    /* ───────── Selbstheilung haengender Tasten ───────── */
    {
        Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof pads);
        memset(pads, 0, sizeof pads);
        cfg_defaults(); cfg.home_release_ms = 0; build_maps();
        g.active = false; g.gpad = false; set_mode(MODE_KEYBOARD, false);
        Pad *q = mk(); pads[5] = q;
        clear(); key_ref(KEY_LEFTMETA, 1); btn_ref(BTN_LEFT, 1);               /* simuliert: Loslassen ging verloren */
        CHECK(outputs_held(), "haengende Taste wird erkannt");
        int fx = outputs_audit();
        CHECK(fx == 2 && has("K125=0") && has("B272=0") && !outputs_held(), "Selbstheilung gibt Super und Linksklick frei (%d) '%s'", fx, rec);
        /* Eine tatsaechlich gehaltene Taste bleibt unangetastet */
        clear(); pad_event(q, EV_KEY, BTN_SOUTH, 1); CHECK(outputs_audit() == 0 && kref[KEY_SPACE] == 1, "gehaltene Taste bleibt bestehen");
        /* Eingabe laengst los, Aktion haengt noch (verlorenes Event) */
        q->down[I_A] = false; q->src_btn[I_A] = false;
        clear(); fx = outputs_audit(); CHECK(fx == 1 && has("K57=0") && kref[KEY_SPACE] == 0, "Aktion einer losgelassenen Taste wird freigegeben '%s'", rec);
        pads[5] = NULL; free(q); memcpy(pads, keep, sizeof pads);
    }

    /* ───────── Joy-Con: eigenes Layout + einzelner Joy-Con im Gamepad-Modus ───────── */
    {
        Pad *keep[MAX_PADS]; memcpy(keep, pads, sizeof pads);
        memset(pads, 0, sizeof pads);
        cfg_defaults(); cfg.home_release_ms = 0; build_maps();
        snprintf(layout_dir, sizeof layout_dir, "/nonexistent-trafkpad-test");
        cfg_apply_kv("layout", "joycon"); build_maps();
        CHECK(map_base[I_L1].kind == 2 && map_base[I_L1].code == BTN_RIGHT, "Layout joycon: L1 = Rechtsklick");
        CHECK(map_base[I_R1].kind == 1 && map_base[I_R1].code == KEY_E && map_base[I_R2].kind == 1 && map_base[I_R2].code == KEY_Q, "Layout joycon: R1 = E, R2 = Q");
        CHECK(map_base[I_L2].kind == 2 && map_base[I_L2].code == BTN_LEFT, "Layout joycon: L2 bleibt Linksklick");
        CHECK(map_home[I_L1].kind == 2 && map_home[I_L1].mods == 8 && map_home[I_R1].code == KEY_E && map_home[I_R1].mods == 8 && map_home[I_R2].code == KEY_Q && map_home[I_R2].mods == 8,
              "Layout joycon: Home-Ebene = Super + dieselbe Taste");
        { char b[64]; action_str(&map_home[I_L1], b, sizeof b); CHECK(!strcmp(b, "super+mouse:right"), "Anzeige '%s'", b);
          action_str(&map_home[I_SDL], b, sizeof b); CHECK(!strcmp(b, "super+102nd"), "Diagonale unten-links = '%s'", b); }
        cfg_apply_kv("layout", "default"); layout_dir[0] = 0; build_maps();
        CHECK(map_base[I_L1].code == KEY_Q && map_base[I_R1].code == KEY_E, "Standard-Layout unveraendert (L1 = Q, R1 = E)");

        g.active = false; g.gpad = false; set_mode(MODE_KEYBOARD, false);
        Pad *jl = mk(), *jr = mk(); jl->jc = 1; jr->jc = 2; pads[12] = jl; pads[13] = jr;
        cfg.jc_dual = false; jc_refresh();
        set_mode(MODE_GAMEPAD, false);
        CHECK(jl->grabbed && jr->grabbed, "Gamepad-Modus: beide einzelnen Joy-Cons abgefangen");
        clear(); jc_event(jl, EV_KEY, BTN_DPAD_LEFT, 1); CHECK(hasf("gb%d=1", BTN_SOUTH), "Einzelner Joy-Con (L) im Gamepad-Modus: linke Taste = A '%s'", rec);
        jc_event(jl, EV_KEY, BTN_DPAD_LEFT, 0);
        clear(); jc_event(jl, EV_ABS, ABS_Y, -30000); CHECK(has("ga0:") && !has("K"), "Einzeln im Gamepad-Modus: Stick -> linker Stick des virtuellen Pads '%s'", rec);
        jc_event(jl, EV_ABS, ABS_Y, 0);
        clear(); jc_event(jr, EV_KEY, BTN_TR2, 1); CHECK(hasf("gb%d=1", BTN_TR2) && has("ga5:255"), "Einzeln: ZR = RT '%s'", rec);
        jc_event(jr, EV_KEY, BTN_TR2, 0);
        clear(); jc_event(jl, EV_KEY, BTN_START + 0, 1); jc_event(jl, EV_KEY, BTN_START + 0, 0);
        set_mode(MODE_KEYBOARD, false);
        pads[12] = pads[13] = NULL; free(jl); free(jr); memcpy(pads, keep, sizeof pads);
        cfg_defaults(); build_maps();
    }
    printf(fails ? "\n%d FEHLER\n" : "\nalle Tests ok\n", fails);
    return fails != 0;
}
#endif
