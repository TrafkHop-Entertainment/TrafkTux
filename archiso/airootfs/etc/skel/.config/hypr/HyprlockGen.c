/*
 * HyprlockGen.c - erzeugt pro Monitor eine passende hyprlock.conf fuer den TrafkTux-Lockscreen.
 *
 * Warum? hyprlock skaliert Bilder nur in Pixeln ("size" = kuerzere Seite des Bildes, kein Prozent)
 * und kann nichts strecken. Dieses Programm rechnet beim Sperren fuer jeden Monitor die Werte aus
 * und streckt Background + Vignette bei Nicht-16:9 vorher in eine Cache-Datei.
 *
 * Ebenen (oben -> unten):
 *   1 Logo   2 Vignette   3 BubbleFront   [Passwort-Feld]   4 BubbleMiddle   5 BubbleBack   6 Background
 *
 * Bauen:
 *   gcc -O2 -Wall -o HyprlockGen HyprlockGen.c $(pkg-config --cflags --libs gdk-pixbuf-2.0) -lm
 *
 * Aufruf (Flags klein geschrieben, wie bei den anderen Tools):
 *   HyprlockGen             Config + Cache erzeugen, Pfad ausgeben (auch zum Vorwaermen des Caches)
 *   HyprlockGen --launch    erzeugen, dann hyprlock damit starten (exec)
 *   HyprlockGen --test      wie --launch, entsperrt aber automatisch nach 15 s (zum sicheren Testen)
 *   HyprlockGen --shot      wie --test, macht nach 5 s per grim einen Screenshot jedes Monitors (shot_<Monitor>.png im Cache)
 *   HyprlockGen --calibrate Testbild pro Monitor (Randrahmen in 2%-Schritten, Kreuz, Ellipse), 20 s sichtbar
 *   HyprlockGen --logical   Pixelwerte durch den Monitor-Scale teilen (falls hyprlock logisch rechnet)
 *   HyprlockGen --print     Config nur auf stdout, nichts schreiben/starten
 * Unbekannte Argumente werden an hyprlock weitergereicht.
 *
 * Jeder Fehler ist unkritisch: es wird dann mit einer einfachen Notfall-Config gesperrt, damit der
 * Bildschirm nie ungesperrt bleibt.
 */
#define _GNU_SOURCE
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

enum { MaxMonitors = 16, MaxArgs = 64 };

/* Referenz-Leinwand der Assets (16:9) */
static const int RefW = 1920;
static const int RefH = 1080;

/* Passwortfeld, gemessen auf der 1920x1080-Leinwand (BubbleFront: Ellipse-Mitte y = 713) */
static const int FieldW = 640;
static const int FieldH = 110;
static const int FieldCenterY = 713;

/* Vignette: ist der Monitor breiter als dieses Seitenverhaeltnis (Breite/Hoehe), wird die Ellipse nur
 * so breit gezogen und der Rest links/rechts mit dem Randverlauf aufgefuellt - so wirkt sie auf
 * 16:9 nicht breiter gezogen als auf 16:10. 0 = aus (Vignette immer auf den ganzen Monitor strecken). */
static const double VignetteMaxAspect = 0;

static const char *AssetSubDir = "/.config/Assets/HyprLock/";
static const char *CacheSubDir = "/.cache/TrafkTux/hyprlock";
static const char *HyprlockBin = "/usr/bin/hyprlock";

typedef enum { LayerBg, LayerBack, LayerMiddle, LayerFront, LayerVignette, LayerLogo, LayerCount } LayerId;

static const char *LayerFile[LayerCount] = {
    "Background.png", "HyprlockBubbleBack.png", "HyprlockBubbleMiddle.png",
    "HyprlockBubbleFront.png", "Vignette.png", "HyprlockLogo.png",
};
/* z-index: groesser = weiter oben; das Passwortfeld liegt bei 3 (zwischen Middle und Front) */
static const int LayerZ[LayerCount] = { -1, 1, 2, 4, 5, 6 };
static const int FieldZ = 3;

typedef struct {
    char Name[64];
    int Width;      /* effektive Pixelbreite (Rotation schon beruecksichtigt) */
    int Height;
    double Scale;
    int Transform;
} Monitor;

static char HomeDir[PATH_MAX];
static char AssetDir[PATH_MAX];
static char CacheDir[PATH_MAX];
static char ConfPath[PATH_MAX];

/* ----------------------------------------------------------------- Hilfsfunktionen */

static void MakeDirs(const char *Path)
{
    char Tmp[PATH_MAX];
    snprintf(Tmp, sizeof Tmp, "%s", Path);
    for (char *P = Tmp + 1; *P; P++) {
        if (*P == '/') {
            *P = 0;
            mkdir(Tmp, 0755);
            *P = '/';
        }
    }
    mkdir(Tmp, 0755);
}

static int FileExists(const char *Path)
{
    struct stat St;
    return stat(Path, &St) == 0 && S_ISREG(St.st_mode);
}

static time_t FileMtime(const char *Path)
{
    struct stat St;
    return stat(Path, &St) == 0 ? St.st_mtime : 0;
}

/* ----------------------------------------------------------------- Monitore (hyprctl monitors -j) */

static char *ReadHyprctl(void)
{
    FILE *Pipe = popen("hyprctl monitors -j 2>/dev/null", "r");
    if (!Pipe)
        return NULL;
    size_t Cap = 8192, Len = 0;
    char *Buf = malloc(Cap);
    if (!Buf) {
        pclose(Pipe);
        return NULL;
    }
    size_t N;
    while ((N = fread(Buf + Len, 1, Cap - Len - 1, Pipe)) > 0) {
        Len += N;
        if (Len + 1 >= Cap) {
            Cap *= 2;
            char *Neu = realloc(Buf, Cap);
            if (!Neu) {
                free(Buf);
                pclose(Pipe);
                return NULL;
            }
            Buf = Neu;
        }
    }
    pclose(Pipe);
    Buf[Len] = 0;
    return Buf;
}

/* Minimaler JSON-Durchlauf: nur Schluessel direkt im Monitor-Objekt (Tiefe 2) zaehlen, damit
 * verschachtelte "name"-Felder (activeWorkspace, specialWorkspace) nicht stoeren. */
static int ParseMonitors(const char *Json, Monitor *Out, int Max)
{
    int Count = 0, Depth = 0;
    char Key[64] = "";
    Monitor Cur;
    memset(&Cur, 0, sizeof Cur);
    Cur.Scale = 1.0;

    for (const char *P = Json; *P;) {
        char C = *P;
        if (C == '{' || C == '[') {
            Depth++;
            if (C == '{' && Depth == 2) {
                memset(&Cur, 0, sizeof Cur);
                Cur.Scale = 1.0;
            }
            Key[0] = 0;
            P++;
        } else if (C == '}' || C == ']') {
            if (C == '}' && Depth == 2 && Cur.Name[0] && Cur.Width > 0 && Cur.Height > 0 && Count < Max) {
                if (Cur.Transform % 2 == 1) {
                    int T = Cur.Width;
                    Cur.Width = Cur.Height;
                    Cur.Height = T;
                }
                Out[Count++] = Cur;
            }
            Depth--;
            Key[0] = 0;
            P++;
        } else if (C == '"') {
            char Str[256];
            size_t L = 0;
            P++;
            while (*P && *P != '"') {
                if (*P == '\\' && P[1])
                    P++;
                if (L < sizeof Str - 1)
                    Str[L++] = *P;
                P++;
            }
            Str[L] = 0;
            if (*P == '"')
                P++;
            const char *Q = P;
            while (*Q == ' ' || *Q == '\n' || *Q == '\t' || *Q == '\r')
                Q++;
            if (*Q == ':') {                       /* Schluessel */
                snprintf(Key, sizeof Key, "%s", Str);
                P = Q + 1;
            } else if (Depth == 2 && strcmp(Key, "name") == 0) {   /* String-Wert */
                snprintf(Cur.Name, sizeof Cur.Name, "%s", Str);
                Key[0] = 0;
            }
        } else if ((C >= '0' && C <= '9') || C == '-') {
            char *End;
            double V = strtod(P, &End);
            if (End == P) {
                P++;
                continue;
            }
            if (Depth == 2) {
                if (strcmp(Key, "width") == 0)
                    Cur.Width = (int)V;
                else if (strcmp(Key, "height") == 0)
                    Cur.Height = (int)V;
                else if (strcmp(Key, "scale") == 0)
                    Cur.Scale = V > 0 ? V : 1.0;
                else if (strcmp(Key, "transform") == 0)
                    Cur.Transform = (int)V;
            }
            Key[0] = 0;
            P = End;
        } else {
            P++;
        }
    }
    return Count;
}

/* ----------------------------------------------------------------- Bilder strecken (gdk-pixbuf) */

/* Streckt Src verzerrt auf W x H, gibt den Cache-Pfad zurueck (in Dst); bei Fehler den Originalpfad. */
static void StretchImage(const char *Src, int W, int H, const char *Tag, char *Dst, size_t DstSize)
{
    char Cache[PATH_MAX + 64];
    snprintf(Cache, sizeof Cache, "%s/%s_%dx%d.png", CacheDir, Tag, W, H);
    if (FileExists(Cache) && FileMtime(Cache) >= FileMtime(Src)) {
        snprintf(Dst, DstSize, "%s", Cache);
        return;
    }
    snprintf(Dst, DstSize, "%s", Src);            /* Fallback: Original */

    GError *Err = NULL;
    GdkPixbuf *In = gdk_pixbuf_new_from_file(Src, &Err);
    if (!In) {
        fprintf(stderr, "[HyprlockGen] %s: %s\n", Src, Err ? Err->message : "Laden fehlgeschlagen");
        if (Err)
            g_error_free(Err);
        return;
    }
    GdkPixbuf *Scaled = gdk_pixbuf_scale_simple(In, W, H, GDK_INTERP_BILINEAR);
    g_object_unref(In);
    if (!Scaled) {
        fprintf(stderr, "[HyprlockGen] Strecken von %s fehlgeschlagen\n", Src);
        return;
    }
    char Tmp[PATH_MAX + 80];
    snprintf(Tmp, sizeof Tmp, "%s.tmp.png", Cache);
    if (gdk_pixbuf_save(Scaled, Tmp, "png", &Err, NULL) && rename(Tmp, Cache) == 0) {
        snprintf(Dst, DstSize, "%s", Cache);
    } else {
        fprintf(stderr, "[HyprlockGen] Speichern von %s fehlgeschlagen: %s\n", Cache, Err ? Err->message : "?");
        if (Err)
            g_error_free(Err);
        unlink(Tmp);
    }
    g_object_unref(Scaled);
}

/* Vignette mit begrenzter Breite: skaliert Src auf InnerW x H und fuellt links/rechts bis W mit der
 * jeweils aeussersten Pixelspalte auf (kein sichtbarer Absatz). Gibt den Cache-Pfad in Dst zurueck. */
static void MakeVignette(const char *Src, int W, int H, int InnerW, char *Dst, size_t DstSize)
{
    char Cache[PATH_MAX + 64];
    snprintf(Cache, sizeof Cache, "%s/vignette_%dx%d_w%d.png", CacheDir, W, H, InnerW);
    if (FileExists(Cache) && FileMtime(Cache) >= FileMtime(Src)) {
        snprintf(Dst, DstSize, "%s", Cache);
        return;
    }
    snprintf(Dst, DstSize, "%s", Src);            /* Fallback: Original */

    GError *Err = NULL;
    GdkPixbuf *In = gdk_pixbuf_new_from_file(Src, &Err);
    if (!In) {
        fprintf(stderr, "[HyprlockGen] %s: %s\n", Src, Err ? Err->message : "Laden fehlgeschlagen");
        if (Err)
            g_error_free(Err);
        return;
    }
    if (!gdk_pixbuf_get_has_alpha(In)) {
        GdkPixbuf *WithAlpha = gdk_pixbuf_add_alpha(In, FALSE, 0, 0, 0);
        g_object_unref(In);
        In = WithAlpha;
        if (!In)
            return;
    }
    GdkPixbuf *Inner = gdk_pixbuf_scale_simple(In, InnerW, H, GDK_INTERP_BILINEAR);
    g_object_unref(In);
    GdkPixbuf *Out = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, W, H);
    if (!Inner || !Out) {
        if (Inner)
            g_object_unref(Inner);
        if (Out)
            g_object_unref(Out);
        return;
    }

    int Off = (W - InnerW) / 2;
    int SrcStride = gdk_pixbuf_get_rowstride(Inner), DstStride = gdk_pixbuf_get_rowstride(Out);
    const guchar *SrcPix = gdk_pixbuf_get_pixels(Inner);
    guchar *DstPix = gdk_pixbuf_get_pixels(Out);
    for (int Y = 0; Y < H; Y++) {
        const guchar *Sr = SrcPix + (size_t)Y * SrcStride;
        guchar *Dr = DstPix + (size_t)Y * DstStride;
        for (int X = 0; X < W; X++) {
            int Sx = X - Off;
            if (Sx < 0)
                Sx = 0;
            if (Sx > InnerW - 1)
                Sx = InnerW - 1;
            memcpy(Dr + (size_t)X * 4, Sr + (size_t)Sx * 4, 4);
        }
    }
    g_object_unref(Inner);

    char Tmp[PATH_MAX + 80];
    snprintf(Tmp, sizeof Tmp, "%s.tmp.png", Cache);
    if (gdk_pixbuf_save(Out, Tmp, "png", &Err, NULL) && rename(Tmp, Cache) == 0) {
        snprintf(Dst, DstSize, "%s", Cache);
    } else {
        fprintf(stderr, "[HyprlockGen] Speichern von %s fehlgeschlagen: %s\n", Cache, Err ? Err->message : "?");
        if (Err)
            g_error_free(Err);
        unlink(Tmp);
    }
    g_object_unref(Out);
}

/* ----------------------------------------------------------------- Config schreiben */

static void WriteGeneral(FILE *Out)
{
    fputs("general {\n"
          "    hide_cursor = false\n"
          "    ignore_empty_input = true\n"
          "    immediate_render = true\n"
          "}\n\n"
          "auth {\n"
          "    pam:enabled = true\n"
          "    pam:module = hyprlock\n"
          "    fingerprint:enabled = false\n"
          "}\n\n",
          Out);
}

static void WriteFallback(FILE *Out)
{
    WriteGeneral(Out);
    fputs("background {\n"
          "    monitor =\n"
          "    color = rgb(35, 22, 59)\n"
          "}\n\n"
          "input-field {\n"
          "    monitor =\n"
          "    size = 300, 60\n"
          "    outline_thickness = 2\n"
          "    fade_on_empty = false\n"
          "    placeholder_text = Passwort\n"
          "    position = 0, -100\n"
          "    halign = center\n"
          "    valign = center\n"
          "}\n",
          Out);
}

static void WriteMonitor(FILE *Out, const Monitor *Mon, int Logical)
{
    double Div = Logical ? Mon->Scale : 1.0;
    double Pw = Mon->Width / Div, Ph = Mon->Height / Div;
    double S = fmax(Pw / RefW, Ph / RefH);        /* gleichmaessig skalieren, "cover" wie GRUB/Plymouth/SDDM */

    fprintf(Out, "# --- %s  %dx%d @ scale %.2f\n", Mon->Name, Mon->Width, Mon->Height, Mon->Scale);

    /* Background (auf Monitorformat gestreckt) */
    char Path[PATH_MAX], Full[PATH_MAX];
    snprintf(Full, sizeof Full, "%s/%s", AssetDir, LayerFile[LayerBg]);
    fprintf(Out, "background {\n    monitor = %s\n", Mon->Name);
    if (FileExists(Full)) {
        /* immer ueber den Cache (auch bei 16:9), damit alle Monitore denselben Weg nehmen */
        StretchImage(Full, Mon->Width, Mon->Height, "bg", Path, sizeof Path);
        fprintf(Out, "    path = %s\n", Path);
    }
    fprintf(Out, "    color = rgb(35, 22, 59)\n    zindex = %d\n}\n\n", LayerZ[LayerBg]);

    for (int L = LayerBack; L < LayerCount; L++) {
        snprintf(Full, sizeof Full, "%s/%s", AssetDir, LayerFile[L]);
        if (!FileExists(Full))
            continue;
        int Size;
        int Gestreckt = (L == LayerVignette);
        if (Gestreckt) {
            int Inner = Mon->Width;
            if (VignetteMaxAspect > 0 && (double)Mon->Width / Mon->Height > VignetteMaxAspect + 0.001)
                Inner = (int)lround(Mon->Height * VignetteMaxAspect);
            if (Inner == Mon->Width)
                StretchImage(Full, Mon->Width, Mon->Height, "vignette", Path, sizeof Path);
            else
                MakeVignette(Full, Mon->Width, Mon->Height, Inner, Path, sizeof Path);
            Size = (int)lround(fmin(Pw, Ph));     /* gestrecktes Bild: kuerzere Seite = Monitor-Kurzseite */
        } else {
            snprintf(Path, sizeof Path, "%s", Full);
            int ImgW = 0, ImgH = 0;
            double Aspect = 9.0 / 16.0;           /* Annahme 16:9, falls Abmessung nicht lesbar */
            if (gdk_pixbuf_get_file_info(Full, &ImgW, &ImgH) && ImgW > 0 && ImgH > 0)
                Aspect = (double)ImgH / ImgW;
            /* Bild wird auf Leinwandbreite (RefW * S) skaliert, "size" = kuerzere Seite davon */
            Size = (int)lround(RefW * S * (Aspect < 1.0 ? Aspect : 1.0));
        }
        if (Size < 1)
            Size = 1;
        fprintf(Out,
                "image {\n"
                "    monitor = %s\n"
                "    path = %s\n"
                "    size = %d\n"
                "    rounding = 0\n"
                "    border_size = 0\n"
                "    position = 0, 0\n"
                "    halign = center\n"
                "    valign = center\n"
                "    zindex = %d\n"
                "}\n\n",
                Mon->Name, Path, Size, LayerZ[L]);
    }

    /* Passwortfeld (unsichtbare Box, sichtbarer Text) zwischen Middle und Front */
    int Fw = (int)lround(FieldW * S), Fh = (int)lround(FieldH * S);
    int Fy = -(int)lround((FieldCenterY - RefH / 2.0) * S);   /* hyprlock: positives y = nach oben */
    fprintf(Out,
            "input-field {\n"
            "    monitor = %s\n"
            "    size = %d, %d\n"
            "    outline_thickness = 0\n"
            "    rounding = -1\n"
            "    dots_size = 0.25\n"
            "    dots_spacing = 0.2\n"
            "    dots_center = true\n"
            "    outer_color = rgba(0, 0, 0, 0)\n"
            "    inner_color = rgba(0, 0, 0, 0)\n"
            "    check_color = rgba(190, 180, 255, 0.20)\n"
            "    fail_color = rgba(204, 34, 34, 0.30)\n"
            "    font_color = rgb(255, 244, 149)\n"
            "    fade_on_empty = false\n"
            "    hide_input = false\n"
            "    placeholder_text = <span foreground=\"##fff495\">Passwort</span>\n"
            "    fail_text = <span foreground=\"##ff6b6b\">Falsch ($ATTEMPTS)</span>\n"
            "    position = 0, %d\n"
            "    halign = center\n"
            "    valign = center\n"
            "    zindex = %d\n"
            "}\n\n",
            Mon->Name, Fw, Fh, Fy, FieldZ);
}

/* ----------------------------------------------------------------- Kalibrierbild */

static void PutPixel(guchar *Pix, int Stride, int W, int H, int X, int Y, const guchar *Rgba)
{
    if (X < 0 || Y < 0 || X >= W || Y >= H)
        return;
    memcpy(Pix + (size_t)Y * Stride + (size_t)X * 4, Rgba, 4);
}

static void DrawRect(guchar *Pix, int Stride, int W, int H, int X0, int Y0, int X1, int Y1, int Thick, const guchar *Rgba)
{
    for (int T = 0; T < Thick; T++) {
        for (int X = X0; X <= X1; X++) {
            PutPixel(Pix, Stride, W, H, X, Y0 + T, Rgba);
            PutPixel(Pix, Stride, W, H, X, Y1 - T, Rgba);
        }
        for (int Y = Y0; Y <= Y1; Y++) {
            PutPixel(Pix, Stride, W, H, X0 + T, Y, Rgba);
            PutPixel(Pix, Stride, W, H, X1 - T, Y, Rgba);
        }
    }
}

/* Testbild W x H: Rahmen bei 0/2/4/6/8/10 % Einzug (rot, orange, gelb, gruen, cyan, blau),
 * weisses Kreuz in der Mitte, magenta Ellipse (genau wie die Vignette einbeschrieben). */
static void MakeCalibration(int W, int H, char *Dst, size_t DstSize)
{
    snprintf(Dst, DstSize, "%s/calibrate_%dx%d.png", CacheDir, W, H);
    GdkPixbuf *Pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, W, H);
    if (!Pb)
        return;
    guchar *Pix = gdk_pixbuf_get_pixels(Pb);
    int Stride = gdk_pixbuf_get_rowstride(Pb);
    for (int Y = 0; Y < H; Y++)
        for (int X = 0; X < W; X++) {
            guchar Bg[4] = { 24, 24, 40, 255 };
            memcpy(Pix + (size_t)Y * Stride + (size_t)X * 4, Bg, 4);
        }

    static const guchar Cols[6][4] = {
        { 255, 0, 0, 255 }, { 255, 140, 0, 255 }, { 255, 230, 0, 255 },
        { 0, 220, 0, 255 }, { 0, 220, 220, 255 }, { 60, 90, 255, 255 },
    };
    for (int I = 0; I < 6; I++) {
        int Dx = (int)lround(W * 0.02 * I), Dy = (int)lround(H * 0.02 * I);
        DrawRect(Pix, Stride, W, H, Dx, Dy, W - 1 - Dx, H - 1 - Dy, 3, Cols[I]);
    }
    static const guchar White[4] = { 255, 255, 255, 255 };
    for (int X = 0; X < W; X++)
        for (int T = -1; T <= 1; T++)
            PutPixel(Pix, Stride, W, H, X, H / 2 + T, White);
    for (int Y = 0; Y < H; Y++)
        for (int T = -1; T <= 1; T++)
            PutPixel(Pix, Stride, W, H, W / 2 + T, Y, White);
    static const guchar Mag[4] = { 255, 0, 255, 255 };
    for (int A = 0; A < 3600; A++) {
        double R = A * M_PI / 1800.0;
        int X = (int)lround(W / 2.0 + cos(R) * (W / 2.0 - 1)), Y = (int)lround(H / 2.0 + sin(R) * (H / 2.0 - 1));
        for (int T = 0; T < 2; T++) {
            PutPixel(Pix, Stride, W, H, X + T, Y, Mag);
            PutPixel(Pix, Stride, W, H, X, Y + T, Mag);
        }
    }
    GError *Err = NULL;
    if (!gdk_pixbuf_save(Pb, Dst, "png", &Err, NULL)) {
        fprintf(stderr, "[HyprlockGen] Kalibrierbild: %s\n", Err ? Err->message : "?");
        if (Err)
            g_error_free(Err);
    }
    g_object_unref(Pb);
}

/* ----------------------------------------------------------------- Testmodus */

/* Startet einen losgeloesten Kindprozess, der nach Seconds Sekunden SIGUSR1 an hyprlock schickt
 * (hyprlock entsperrt dann). Nach dem exec traegt der Elternprozess die PID von hyprlock. */
static void StartTestTimer(int Seconds)
{
    pid_t Parent = getpid();
    pid_t Child = fork();
    if (Child != 0)
        return;                                    /* Elternprozess (oder fork-Fehler): weiter */
    setsid();
    sleep((unsigned)Seconds);
    char Path[64], Comm[64] = "";
    snprintf(Path, sizeof Path, "/proc/%d/comm", (int)Parent);
    FILE *F = fopen(Path, "r");
    if (F) {
        if (!fgets(Comm, sizeof Comm, F))
            Comm[0] = 0;
        fclose(F);
    }
    if (strncmp(Comm, "hyprlock", 8) == 0)         /* nur wenn die PID wirklich noch hyprlock ist */
        kill(Parent, SIGUSR1);
    _exit(0);
}

/* Macht nach Seconds Sekunden mit grim einen Screenshot jedes Monitors (shot_<Name>.png im Cache), damit
 * man sieht, was hyprlock wirklich zeichnet. Laeuft als losgeloester Kindprozess. */
static void StartShotTimer(const Monitor *Mons, int Count, int Seconds)
{
    if (fork() != 0)
        return;
    setsid();
    sleep((unsigned)Seconds);
    for (int I = 0; I < Count; I++) {
        char Path[PATH_MAX + 80];
        snprintf(Path, sizeof Path, "%s/shot_%s.png", CacheDir, Mons[I].Name);
        pid_t P = fork();
        if (P == 0) {
            execlp("grim", "grim", "-o", Mons[I].Name, Path, (char *)NULL);
            _exit(127);
        }
        int St = 0;
        if (P > 0)
            waitpid(P, &St, 0);
        if (P > 0 && WIFEXITED(St) && WEXITSTATUS(St) == 0)
            fprintf(stderr, "[HyprlockGen] Screenshot %s: %s\n", Mons[I].Name, Path);
        else
            fprintf(stderr, "[HyprlockGen] Screenshot %s fehlgeschlagen (ist grim installiert?)\n", Mons[I].Name);
    }
    _exit(0);
}

/* ----------------------------------------------------------------- main */

int main(int Argc, char **Argv)
{
    int Launch = 0, Test = 0, Logical = 0, PrintOnly = 0, Calibrate = 0, Shot = 0;
    char *Pass[MaxArgs];
    int PassCount = 0;

    for (int I = 1; I < Argc; I++) {
        if (!strcmp(Argv[I], "--launch"))
            Launch = 1;
        else if (!strcmp(Argv[I], "--test"))
            Test = Launch = 1;
        else if (!strcmp(Argv[I], "--shot"))
            Shot = Test = Launch = 1;
        else if (!strcmp(Argv[I], "--calibrate"))
            Calibrate = Launch = 1;
        else if (!strcmp(Argv[I], "--logical"))
            Logical = 1;
        else if (!strcmp(Argv[I], "--print"))
            PrintOnly = 1;
        else if (PassCount < MaxArgs - 4)
            Pass[PassCount++] = Argv[I];
    }

    const char *Home = getenv("HOME");
    if (!Home || !*Home) {
        fprintf(stderr, "[HyprlockGen] HOME nicht gesetzt\n");
        Home = "/root";
    }
    snprintf(HomeDir, sizeof HomeDir, "%s", Home);
    snprintf(AssetDir, sizeof AssetDir, "%s%s", HomeDir, AssetSubDir);
    size_t L = strlen(AssetDir);
    if (L > 0 && AssetDir[L - 1] == '/')
        AssetDir[L - 1] = 0;
    snprintf(CacheDir, sizeof CacheDir, "%s%s", HomeDir, CacheSubDir);
    snprintf(ConfPath, sizeof ConfPath, "%s/hyprlock.conf", CacheDir);
    MakeDirs(CacheDir);

    Monitor Mons[MaxMonitors];
    int Count = 0;
    char *Json = ReadHyprctl();
    if (Json) {
        Count = ParseMonitors(Json, Mons, MaxMonitors);
        free(Json);
    }

    char *Buf = NULL;
    size_t BufLen = 0;
    FILE *Mem = open_memstream(&Buf, &BufLen);
    if (!Mem) {
        perror("open_memstream");
        return 1;
    }
    if (Calibrate && Count > 0) {
        WriteGeneral(Mem);
        for (int I = 0; I < Count; I++) {
            char Img[PATH_MAX + 64];
            MakeCalibration(Mons[I].Width, Mons[I].Height, Img, sizeof Img);
            double Div = Logical ? Mons[I].Scale : 1.0;
            int Size = (int)lround(fmin(Mons[I].Width / Div, Mons[I].Height / Div));
            fprintf(Mem, "# --- Kalibrierung %s  %dx%d @ scale %.2f\n", Mons[I].Name, Mons[I].Width, Mons[I].Height, Mons[I].Scale);
            fprintf(Mem, "background {\n    monitor = %s\n    color = rgb(0, 0, 0)\n}\n\n", Mons[I].Name);
            fprintf(Mem,
                    "image {\n    monitor = %s\n    path = %s\n    size = %d\n    rounding = 0\n    border_size = 0\n"
                    "    position = 0, 0\n    halign = center\n    valign = center\n}\n\n",
                    Mons[I].Name, Img, Size);
        }
    } else if (Count > 0) {
        WriteGeneral(Mem);
        for (int I = 0; I < Count; I++)
            WriteMonitor(Mem, &Mons[I], Logical);
    } else {
        fprintf(stderr, "[HyprlockGen] keine Monitore von hyprctl, nutze Notfall-Config\n");
        WriteFallback(Mem);
    }
    fclose(Mem);

    if (PrintOnly) {
        fwrite(Buf, 1, BufLen, stdout);
        free(Buf);
        return 0;
    }

    char Tmp[PATH_MAX + 16];
    snprintf(Tmp, sizeof Tmp, "%s.tmp", ConfPath);
    FILE *F = fopen(Tmp, "w");
    if (!F || fwrite(Buf, 1, BufLen, F) != BufLen || fclose(F) != 0 || rename(Tmp, ConfPath) != 0) {
        fprintf(stderr, "[HyprlockGen] Config schreiben fehlgeschlagen: %s\n", strerror(errno));
        free(Buf);
        if (Launch) {                              /* trotzdem sperren, mit hyprlocks Standard-Config */
            execv(HyprlockBin, (char *[]){ (char *)HyprlockBin, NULL });
        }
        return 1;
    }
    free(Buf);

    if (!Launch) {
        puts(ConfPath);
        return 0;
    }

    char *Args[MaxArgs + 4];
    int N = 0;
    Args[N++] = (char *)HyprlockBin;
    Args[N++] = "-c";
    Args[N++] = ConfPath;
    for (int I = 0; I < PassCount; I++)
        Args[N++] = Pass[I];
    Args[N] = NULL;
    if (Calibrate) {
        fprintf(stderr, "[HyprlockGen] Kalibrierung: entsperrt automatisch in 20 s\n");
        StartTestTimer(20);
    } else if (Test) {
        fprintf(stderr, "[HyprlockGen] Testmodus: entsperrt automatisch in 15 s\n");
        StartTestTimer(15);
    }
    if (Shot && Count > 0)
        StartShotTimer(Mons, Count, 5);
    execv(HyprlockBin, Args);
    perror("execv hyprlock");
    return 1;
}
