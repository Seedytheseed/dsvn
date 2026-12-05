// DS VN Engine v2
// Top screen : 16-bit background (BG3) + 16-bit multi-character layer (BG2)
// Bottom     : text box / choices / poem minigame (touch or D-pad)
// Audio      : 16-bit mono 22050 Hz PCM streamed from SD (/vn/mus/NAME.raw)
// Data       : /vn/script.vns, /vn/bg/*.bin, /vn/spr/*.bin, /vn/poem.txt
#include <nds.h>
#include <fat.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_VARS   128
#define MAX_PVARS  48
#define MAX_OPTS   6
#define MAX_SLOTS  6
#define MAX_WORDS  400
#define WRAP       30
#define BG_BYTES   (256 * 192 * 2)
#define MUS_RATE   22050
#define MUS_HALF   8192            // samples per half of the stream buffer

typedef struct { char name[40]; int line; } Label;
typedef struct { char tag[24]; char file[40]; int x; } Slot;
typedef struct {
    char magic[4];
    int  pc, nVars;
    char names[MAX_VARS][16];
    int  vals[MAX_VARS];
    char bg[40], mus[40];
    int  nSlots;
    Slot slots[MAX_SLOTS];
} SaveData;
typedef struct {
    char magic[4];
    int  n;
    char names[MAX_PVARS][16];
    int  vals[MAX_PVARS];
} PersistData;

static char   base[16] = "/vn/";
static char  *scriptBuf;
static char **lines;
static int    nLines, pc;
static Label *labels;
static int    nLabels;

static char   varNames[MAX_VARS][16];
static int    varVals[MAX_VARS];
static int    nVars;
static char   pNames[MAX_PVARS][16];
static int    pVals[MAX_PVARS];
static int    nP;

static char   curBg[40], curMus[40];
static Slot   slots[MAX_SLOTS];
static int    nSlots;
static int    bgLayer, sprLayer;
static u16   *bgGfx, *sprGfx, *canvas;
static u8    *tmp;

// audio stream state
static s16   *musBuf;
static FILE  *musFile;
static int    musChan = -1, musHalf;
static u32    musLast;
static u64    musPos, musRateQ;

// poem words
static struct { char w[24]; int p[3]; } words[MAX_WORDS];
static int nWords;

// ================================================================ helpers
static char *ltrim(char *s) { while (*s == ' ' || *s == '\t') s++; return s; }

static char *arg(char *l, const char *cmd) {
    size_t n = strlen(cmd);
    if (strncmp(l, cmd, n) != 0) return NULL;
    if (l[n] == 0) return l + n;
    if (l[n] == ' ') return l + n + 1;
    return NULL;
}

static void die(const char *msg) {
    iprintf("\x1b[2J\x1b[1;1H%s\n", msg);
    while (1) swiWaitForVBlank();
}

static void audioPump(void);
static void vsync(void) { swiWaitForVBlank(); audioPump(); }

static void persistPath(char *p, size_t n) { snprintf(p, n, "%spersist.dat", base); }

static void savePersist(void) {
    PersistData d; char p[96];
    memset(&d, 0, sizeof d);
    memcpy(d.magic, "DVP1", 4);
    d.n = nP;
    memcpy(d.names, pNames, sizeof d.names);
    memcpy(d.vals, pVals, sizeof d.vals);
    persistPath(p, sizeof p);
    FILE *f = fopen(p, "wb");
    if (f) { fwrite(&d, sizeof d, 1, f); fclose(f); }
}

static void loadPersist(void) {
    PersistData d; char p[96];
    persistPath(p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return;
    size_t n = fread(&d, sizeof d, 1, f);
    fclose(f);
    if (n != 1 || memcmp(d.magic, "DVP1", 4) != 0) return;
    nP = d.n;
    memcpy(pNames, d.names, sizeof pNames);
    memcpy(pVals, d.vals, sizeof pVals);
}

// Variables starting with "p_" are persistent across playthroughs.
static int *var(const char *name) {
    char (*names)[16] = varNames; int *vals = varVals; int *cnt = &nVars; int max = MAX_VARS;
    if (name[0] == 'p' && name[1] == '_') { names = pNames; vals = pVals; cnt = &nP; max = MAX_PVARS; }
    for (int i = 0; i < *cnt; i++)
        if (strcmp(names[i], name) == 0) return &vals[i];
    if (*cnt >= max) return &vals[max - 1];
    strncpy(names[*cnt], name, 15);
    names[*cnt][15] = 0;
    vals[*cnt] = 0;
    return &vals[(*cnt)++];
}

static void touchVar(const char *name) { if (name[0] == 'p' && name[1] == '_') savePersist(); }

static int value(const char *s) {
    if ((s[0] >= '0' && s[0] <= '9') || (s[0] == '-' && s[1] >= '0' && s[1] <= '9')) return atoi(s);
    return *var(s);
}

static int findLabel(const char *name) {
    for (int i = 0; i < nLabels; i++)
        if (strcmp(labels[i].name, name) == 0) return labels[i].line;
    return -1;
}

static void jumpTo(const char *name) {
    int l = findLabel(name);
    if (l < 0) {
        char m[80];
        snprintf(m, sizeof m, "Missing label:\n%.40s", name);
        die(m);
    }
    pc = l;
}

// ================================================================ audio
static void fillHalf(int h) {
    s16 *dst = musBuf + h * MUS_HALF;
    size_t want = MUS_HALF * sizeof(s16);
    size_t got = fread(dst, 1, want, musFile);
    if (got < want) {                                  // loop the track
        fseek(musFile, 0, SEEK_SET);
        got += fread((u8 *)dst + got, 1, want - got, musFile);
    }
    if (got < want) memset((u8 *)dst + got, 0, want - got);
    DC_FlushRange(dst, want);
}

static void stopMusic(void) {
    if (musChan >= 0) soundKill(musChan);
    musChan = -1;
    if (musFile) { fclose(musFile); musFile = NULL; }
    curMus[0] = 0;
}

static void playMusic(const char *name) {
    char p[96];
    stopMusic();
    if (!name || !*name || strcmp(name, "stop") == 0) return;
    snprintf(p, sizeof p, "%smus/%s.raw", base, name);
    musFile = fopen(p, "rb");
    if (!musFile) return;
    fillHalf(0);
    fillHalf(1);
    musHalf = 0;
    musRateQ = (1ULL << 32) / (2ULL * (0x1000000 / MUS_RATE));   // samples per bus tick (Q32)
    cpuStartTiming(0);
    musChan = soundPlaySample(musBuf, SoundFormat_16Bit, MUS_HALF * 2 * sizeof(s16),
                              MUS_RATE, 100, 64, true, 0);
    musLast = cpuGetTiming();
    musPos = 0;
    strncpy(curMus, name, 39); curMus[39] = 0;
}

// Call often (every vblank). Refills the half of the ring buffer that just finished playing.
static void audioPump(void) {
    if (musChan < 0 || !musFile) return;
    u32 now = cpuGetTiming();
    u32 dt = now - musLast;
    musLast = now;
    musPos += (u64)dt * musRateQ;
    musPos %= ((u64)MUS_HALF * 2) << 32;
    int half = ((musPos >> 32) >= MUS_HALF) ? 1 : 0;
    if (half != musHalf) { fillHalf(musHalf); musHalf = half; }
}

// ================================================================ graphics
static void fade(int toBlack) {
    REG_BLDCNT = BLEND_FADE_BLACK | BLEND_SRC_BG2 | BLEND_SRC_BG3;
    for (int i = 0; i <= 16; i++) {
        REG_BLDY = toBlack ? i : 16 - i;
        vsync();
    }
    if (!toBlack) { REG_BLDCNT = 0; REG_BLDY = 0; }
}

static void clearBg(void) { dmaFillHalfWords(0x8000, bgGfx, BG_BYTES); }

static void loadBg(const char *name) {
    char p[96];
    curBg[0] = 0;
    if (!name || !*name || strcmp(name, "black") == 0) { clearBg(); return; }
    snprintf(p, sizeof p, "%sbg/%s.bin", base, name);
    FILE *f = fopen(p, "rb");
    if (!f) { clearBg(); return; }
    size_t n = fread(tmp, 1, BG_BYTES, f);
    fclose(f);
    if (n != BG_BYTES) { clearBg(); return; }
    DC_FlushRange(tmp, BG_BYTES);
    dmaCopy(tmp, bgGfx, BG_BYTES);
    strncpy(curBg, name, 39); curBg[39] = 0;
}

// sprite file: u16 w, u16 h, then w*h RGB555 pixels (bit15 = opaque)
static void blit(const char *file, int cx) {
    char p[96];
    u16 hdr[2];
    snprintf(p, sizeof p, "%sspr/%s.bin", base, file);
    FILE *f = fopen(p, "rb");
    if (!f) return;
    if (fread(hdr, 2, 2, f) != 2) { fclose(f); return; }
    int w = hdr[0], h = hdr[1];
    if (w < 1 || h < 1 || w > 256 || h > 192) { fclose(f); return; }
    size_t n = fread(tmp, 2, (size_t)w * h, f);
    fclose(f);
    if (n != (size_t)w * h) return;
    const u16 *src = (const u16 *)tmp;
    int x0 = cx - w / 2, y0 = 192 - h;
    for (int y = 0; y < h; y++) {
        u16 *dst = canvas + (y0 + y) * 256;
        for (int x = 0; x < w; x++) {
            int dx = x0 + x;
            u16 px = src[y * w + x];
            if (dx >= 0 && dx < 256 && (px & 0x8000)) dst[dx] = px;
        }
    }
}

static void redrawSprites(void) {
    memset(canvas, 0, BG_BYTES);
    for (int i = 0; i < nSlots; i++) blit(slots[i].file, slots[i].x);
    DC_FlushRange(canvas, BG_BYTES);
    dmaCopy(canvas, sprGfx, BG_BYTES);
}

static void showSprite(const char *tag, const char *file, int x) {
    int i;
    for (i = 0; i < nSlots; i++) if (strcmp(slots[i].tag, tag) == 0) break;
    if (i == nSlots) {
        if (nSlots >= MAX_SLOTS) {                       // drop the oldest
            memmove(&slots[0], &slots[1], sizeof(Slot) * (MAX_SLOTS - 1));
            nSlots = MAX_SLOTS - 1; i = nSlots;
        }
        nSlots++;
        slots[i].x = 128;
        strncpy(slots[i].tag, tag, 23); slots[i].tag[23] = 0;
    }
    strncpy(slots[i].file, file, 39); slots[i].file[39] = 0;
    if (x >= 0) slots[i].x = x;
    redrawSprites();
}

static void hideSprite(const char *tag) {
    if (!tag || !*tag || strcmp(tag, "all") == 0) nSlots = 0;
    else for (int i = 0; i < nSlots; i++)
        if (strcmp(slots[i].tag, tag) == 0) {
            memmove(&slots[i], &slots[i + 1], sizeof(Slot) * (nSlots - i - 1));
            nSlots--;
            break;
        }
    redrawSprites();
}

// ---- effects
static void shake(int frames, int amt) {
    if (amt < 1) amt = 1;
    for (int i = 0; i < frames; i++) {
        int dx = rand() % (2 * amt + 1) - amt, dy = rand() % (2 * amt + 1) - amt;
        bgSetScroll(bgLayer, dx, dy);
        bgSetScroll(sprLayer, dx, dy);
        bgUpdate();
        vsync();
    }
    bgSetScroll(bgLayer, 0, 0);
    bgSetScroll(sprLayer, 0, 0);
    bgUpdate();
}

static void flash(int frames) {
    if (frames < 1) frames = 1;
    REG_BLDCNT = BLEND_FADE_WHITE | BLEND_SRC_BG2 | BLEND_SRC_BG3;
    for (int i = 0; i <= frames; i++) { REG_BLDY = 16 - (16 * i) / frames; vsync(); }
    REG_BLDCNT = 0; REG_BLDY = 0;
}

static void glitch(int frames) {
    for (int i = 0; i < frames; i++) {
        int dx = rand() % 33 - 16, dy = rand() % 9 - 4;
        bgSetScroll(bgLayer, dx, dy);
        bgSetScroll(sprLayer, -dx, dy);
        bgUpdate();
        if (rand() % 3 == 0) {
            REG_BLDCNT = (rand() & 1 ? BLEND_FADE_WHITE : BLEND_FADE_BLACK) | BLEND_SRC_BG2 | BLEND_SRC_BG3;
            REG_BLDY = rand() % 17;
        } else REG_BLDCNT = 0;
        for (int k = 0; k < 10; k++)
            iprintf("\x1b[%d;%dH%c", 1 + rand() % 23, 1 + rand() % 30, 33 + rand() % 90);
        vsync();
    }
    REG_BLDCNT = 0; REG_BLDY = 0;
    bgSetScroll(bgLayer, 0, 0);
    bgSetScroll(sprLayer, 0, 0);
    bgUpdate();
}

// ================================================================ save / load
static void savePath(char *p, size_t n) { snprintf(p, n, "%ssave.dat", base); }

static void saveGame(int resumePc) {
    SaveData s; char p[96];
    memset(&s, 0, sizeof s);
    memcpy(s.magic, "DVN2", 4);
    s.pc = resumePc;
    s.nVars = nVars;
    memcpy(s.names, varNames, sizeof s.names);
    memcpy(s.vals, varVals, sizeof s.vals);
    strcpy(s.bg, curBg);
    strcpy(s.mus, curMus);
    s.nSlots = nSlots;
    memcpy(s.slots, slots, sizeof s.slots);
    savePath(p, sizeof p);
    FILE *f = fopen(p, "wb");
    if (f) { fwrite(&s, sizeof s, 1, f); fclose(f); }
}

static int loadGame(void) {
    static SaveData s; char p[96];
    savePath(p, sizeof p);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    size_t n = fread(&s, sizeof s, 1, f);
    fclose(f);
    if (n != 1 || memcmp(s.magic, "DVN2", 4) != 0) return 0;
    if (s.pc < 0 || s.pc >= nLines) return 0;
    pc = s.pc;
    nVars = s.nVars;
    memcpy(varNames, s.names, sizeof varNames);
    memcpy(varVals, s.vals, sizeof varVals);
    memcpy(slots, s.slots, sizeof slots);
    nSlots = s.nSlots;
    loadBg(s.bg);
    redrawSprites();
    playMusic(s.mus);
    return 1;
}

// ================================================================ text UI
// Returns 1 if a save was loaded (caller continues from the new pc).
static int say(const char *name, const char *text, int thisLine) {
    static char wrapped[900];
    int n = 0, col = 0;
    const char *p = text;

    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;
        const char *w = p;
        int len = 0;
        while (w[len] && w[len] != ' ') len++;
        if (col && col + len > WRAP) { wrapped[n++] = '\n'; col = 0; }
        for (int i = 0; i < len; i++) {
            if (col >= WRAP) { wrapped[n++] = '\n'; col = 0; }
            if (n >= (int)sizeof wrapped - 4) break;
            wrapped[n++] = w[i]; col++;
        }
        p = w + len;
        if (*p == ' ' && col < WRAP) { wrapped[n++] = ' '; col++; }
        if (n >= (int)sizeof wrapped - 40) break;
    }
    wrapped[n] = 0;

    iprintf("\x1b[2J");
    if (name && *name) iprintf("\x1b[1;1H%.28s", name);

    int row = 3, c = 1, skip = 0;
    for (int i = 0; wrapped[i]; i++) {
        if (wrapped[i] == '\n') { row++; c = 1; continue; }
        if (row > 21) break;
        iprintf("\x1b[%d;%dH%c", row, c, wrapped[i]);
        c++;
        if (!skip) {
            scanKeys();
            if (keysDown() & (KEY_A | KEY_TOUCH)) skip = 1;
            else vsync();
        }
    }
    iprintf("\x1b[24;1HA:next START:save SELECT:load");

    while (1) {
        vsync();
        scanKeys();
        u32 k = keysDown();
        if (k & (KEY_A | KEY_TOUCH)) return 0;
        if (k & KEY_START) {
            saveGame(thisLine);
            iprintf("\x1b[24;1HSaved!                       ");
        }
        if (k & KEY_SELECT) {
            if (loadGame()) return 1;
            iprintf("\x1b[24;1HNo save found.               ");
        }
    }
}

static int choose(char text[][64], int n) {
    int sel = 0;
    iprintf("\x1b[2J\x1b[1;1HChoose:");
    for (int i = 0; i < n; i++) {
        int row = 4 + 3 * i;
        size_t len = strlen(text[i]);
        iprintf("\x1b[%d;3H%.28s", row, text[i]);
        if (len > 28) iprintf("\x1b[%d;3H%.28s", row + 1, text[i] + 28);
    }
    while (1) {
        for (int i = 0; i < n; i++)
            iprintf("\x1b[%d;1H%c", 4 + 3 * i, i == sel ? '>' : ' ');
        vsync();
        scanKeys();
        u32 k = keysDown();
        if (k & KEY_UP)   sel = (sel + n - 1) % n;
        if (k & KEY_DOWN) sel = (sel + 1) % n;
        if (k & KEY_A) return sel;
        if (k & KEY_TOUCH) {
            touchPosition t;
            touchRead(&t);
            int r = t.py / 8;
            if (r >= 4) {
                int i = (r - 4) / 3;
                if (i < n) return i;
            }
        }
    }
}

// ================================================================ poem minigame
static int loadWords(void) {
    char p[96], line[96];
    snprintf(p, sizeof p, "%spoem.txt", base);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    while (nWords < MAX_WORDS && fgets(line, sizeof line, f)) {
        char w[24]; int a = 0, b = 0, c = 0;
        if (sscanf(line, " %23[^,],%d,%d,%d", w, &a, &b, &c) >= 1) {
            strcpy(words[nWords].w, w);
            words[nWords].p[0] = a; words[nWords].p[1] = b; words[nWords].p[2] = c;
            nWords++;
        }
    }
    fclose(f);
    return nWords > 0;
}

// Picks `rounds` words, 10 choices each. Points go to vars sPoint, nPoint, yPoint.
static void poem(int rounds) {
    if (!nWords && !loadWords()) {
        iprintf("\x1b[2J\x1b[1;1HMissing /vn/poem.txt\n\nPress A.");
        while (1) { vsync(); scanKeys(); if (keysDown() & KEY_A) return; }
    }
    int per = nWords < 10 ? nWords : 10;
    int picks[10];
    for (int r = 0; r < rounds; r++) {
        for (int i = 0; i < per; i++) {
            int ok, k;
            do {
                k = rand() % nWords; ok = 1;
                for (int j = 0; j < i; j++) if (picks[j] == k) ok = 0;
            } while (!ok);
            picks[i] = k;
        }
        iprintf("\x1b[2J\x1b[1;1HWrite your poem  %d/%d", r + 1, rounds);
        for (int i = 0; i < per; i++)
            iprintf("\x1b[%d;%dH%.12s", 4 + 3 * (i / 2), (i % 2) ? 17 : 3, words[picks[i]].w);
        iprintf("\x1b[24;1HTouch or D-pad + A to pick");

        int sel = 0, done = 0;
        while (!done) {
            for (int i = 0; i < per; i++)
                iprintf("\x1b[%d;%dH%c", 4 + 3 * (i / 2), (i % 2) ? 15 : 1, i == sel ? '>' : ' ');
            vsync();
            scanKeys();
            u32 k = keysDown();
            if (k & KEY_LEFT)  { if (sel % 2) sel--; }
            if (k & KEY_RIGHT) { if (!(sel % 2) && sel + 1 < per) sel++; }
            if (k & KEY_UP)    { if (sel >= 2) sel -= 2; }
            if (k & KEY_DOWN)  { if (sel + 2 < per) sel += 2; }
            if (k & KEY_A) done = 1;
            if (k & KEY_TOUCH) {
                touchPosition t;
                touchRead(&t);
                int row = t.py / 8;
                if (row >= 4) {
                    int i = ((row - 4) / 3) * 2 + (t.px < 128 ? 0 : 1);
                    if (i < per) { sel = i; done = 1; }
                }
            }
        }
        *var("sPoint") += words[picks[sel]].p[0];
        *var("nPoint") += words[picks[sel]].p[1];
        *var("yPoint") += words[picks[sel]].p[2];
    }
}

// ================================================================ script loading
static int findBase(void) {
    const char *c[] = { "/vn/", "sd:/vn/", "fat:/vn/" };
    char p[96];
    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof p, "%sscript.vns", c[i]);
        FILE *f = fopen(p, "rb");
        if (f) { fclose(f); strcpy(base, c[i]); return 1; }
    }
    return 0;
}

static int loadScript(void) {
    char p[96];
    snprintf(p, sizeof p, "%sscript.vns", base);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    scriptBuf = (char *)malloc(sz + 2);
    if (!scriptBuf) { fclose(f); return 0; }
    size_t rd = fread(scriptBuf, 1, sz, f);
    fclose(f);
    scriptBuf[rd] = 0;

    int cnt = 1;
    for (size_t i = 0; i < rd; i++) if (scriptBuf[i] == '\n') cnt++;
    lines = (char **)malloc(cnt * sizeof(char *));
    if (!lines) return 0;

    int n = 0;
    char *s = scriptBuf;
    lines[n++] = s;
    for (; *s; s++) {
        if (*s == '\n') {
            *s = 0;
            if (s > scriptBuf && s[-1] == '\r') s[-1] = 0;
            lines[n++] = s + 1;
        }
    }
    nLines = n;

    int lc = 0;
    for (int i = 0; i < nLines; i++)
        if (arg(ltrim(lines[i]), "label")) lc++;
    labels = (Label *)malloc((lc + 1) * sizeof(Label));
    if (!labels) return 0;
    for (int i = 0; i < nLines; i++) {
        char *a = arg(ltrim(lines[i]), "label");
        if (a) {
            sscanf(a, "%39s", labels[nLabels].name);
            labels[nLabels].line = i + 1;
            nLabels++;
        }
    }
    return 1;
}

// ================================================================ interpreter
static int compare(int a, const char *op, int b) {
    if (!strcmp(op, "==")) return a == b;
    if (!strcmp(op, "!=")) return a != b;
    if (!strcmp(op, ">="))  return a >= b;
    if (!strcmp(op, "<="))  return a <= b;
    if (!strcmp(op, ">"))   return a > b;
    if (!strcmp(op, "<"))   return a < b;
    return 0;
}

static void run(void) {
    int first = 1;
    while (pc < nLines) {
        int thisLine = pc;
        char *l = ltrim(lines[pc++]);
        char *a;
        if (!*l || *l == '#') continue;
        if (arg(l, "label")) continue;

        if ((a = arg(l, "bg"))) {
            char nm[40] = {0};
            sscanf(a, "%39s", nm);
            if (!first) fade(1);
            loadBg(nm);
            fade(0);
            first = 0;
            continue;
        }
        if ((a = arg(l, "show"))) {                      // show TAG [FILE [X]]
            char tag[24] = {0}, file[40] = {0};
            int x = -1;
            int c = sscanf(a, "%23s %39s %d", tag, file, &x);
            if (c < 2) strncpy(file, tag, 39);
            if (c < 3) x = -1;
            showSprite(tag, file, x);
            continue;
        }
        if ((a = arg(l, "hide"))) {
            char tag[24] = {0};
            sscanf(a, "%23s", tag);
            hideSprite(tag);
            continue;
        }
        if ((a = arg(l, "music"))) {
            char nm[40] = {0};
            sscanf(a, "%39s", nm);
            playMusic(nm);
            continue;
        }
        if ((a = arg(l, "say"))) {
            char nm[40] = {0};
            const char *text = a;
            char *bar = strchr(a, '|');
            if (bar) {
                size_t len = (size_t)(bar - a);
                if (len > 39) len = 39;
                memcpy(nm, a, len);
                nm[len] = 0;
                text = bar + 1;
            }
            if (say(nm, text, thisLine)) first = 0;
            continue;
        }
        if (arg(l, "choice")) {
            static char otext[MAX_OPTS][64];
            static char olbl[MAX_OPTS][40];
            int n = 0;
            while (pc < nLines) {
                char *o = ltrim(lines[pc++]);
                if (strcmp(o, "endchoice") == 0) break;
                char *b = arg(o, "opt");
                if (!b || n >= MAX_OPTS) continue;
                char *bar = strrchr(b, '|');
                if (!bar) continue;
                size_t tl = (size_t)(bar - b);
                while (tl && b[tl - 1] == ' ') tl--;
                if (tl > 63) tl = 63;
                memcpy(otext[n], b, tl);
                otext[n][tl] = 0;
                sscanf(bar + 1, "%39s", olbl[n]);
                n++;
            }
            if (n == 0) continue;
            jumpTo(olbl[choose(otext, n)]);
            continue;
        }
        if ((a = arg(l, "jump"))) {
            char nm[40] = {0};
            sscanf(a, "%39s", nm);
            jumpTo(nm);
            continue;
        }
        if ((a = arg(l, "set"))) {
            char nm[16]; char v[16] = "0";
            if (sscanf(a, "%15s %15s", nm, v) >= 1) { *var(nm) = value(v); touchVar(nm); }
            continue;
        }
        if ((a = arg(l, "add"))) {
            char nm[16]; char v[16] = "0";
            if (sscanf(a, "%15s %15s", nm, v) >= 1) { *var(nm) += value(v); touchVar(nm); }
            continue;
        }
        if ((a = arg(l, "if"))) {                         // if VAR N LABEL
            char nm[16], lb[40]; int v = 0;
            if (sscanf(a, "%15s %d %39s", nm, &v, lb) == 3 && *var(nm) == v) jumpTo(lb);
            continue;
        }
        if ((a = arg(l, "cmp"))) {                        // cmp A OP B LABEL  (B = number or var)
            char an[16], op[4], bn[16], lb[40];
            if (sscanf(a, "%15s %3s %15s %39s", an, op, bn, lb) == 4 &&
                compare(value(an), op, value(bn))) jumpTo(lb);
            continue;
        }
        if ((a = arg(l, "wait"))) {
            int f = 0;
            sscanf(a, "%d", &f);
            while (f-- > 0) vsync();
            continue;
        }
        if ((a = arg(l, "shake")))  { int f = 20, m = 4; sscanf(a, "%d %d", &f, &m); shake(f, m); continue; }
        if ((a = arg(l, "flash")))  { int f = 20; sscanf(a, "%d", &f); flash(f); continue; }
        if ((a = arg(l, "glitch"))) { int f = 30; sscanf(a, "%d", &f); glitch(f); continue; }
        if ((a = arg(l, "poem")))   { int r = 20; sscanf(a, "%d", &r); poem(r); continue; }
        if ((a = arg(l, "delfile"))) {                    // delfile NAME  (inside /vn/)
            char nm[40] = {0}, p[96];
            sscanf(a, "%39s", nm);
            snprintf(p, sizeof p, "%s%s", base, nm);
            remove(p);
            continue;
        }
        if ((a = arg(l, "writefile"))) {                  // writefile NAME text...
            char nm[40] = {0}, p[96]; int off = 0;
            sscanf(a, "%39s%n", nm, &off);
            snprintf(p, sizeof p, "%s%s", base, nm);
            FILE *f = fopen(p, "w");
            if (f) { fputs(a + off + (a[off] == ' ' ? 1 : 0), f); fclose(f); }
            continue;
        }
        if ((a = arg(l, "ifexists"))) {                   // ifexists NAME LABEL
            char nm[40] = {0}, lb[40] = {0}, p[96];
            if (sscanf(a, "%39s %39s", nm, lb) == 2) {
                snprintf(p, sizeof p, "%s%s", base, nm);
                FILE *f = fopen(p, "rb");
                if (f) { fclose(f); jumpTo(lb); }
            }
            continue;
        }
        if (arg(l, "end")) break;
    }
    stopMusic();
    fade(1);
    iprintf("\x1b[2J\x1b[10;12HThe End");
    while (1) swiWaitForVBlank();
}

// ================================================================ main
int main(void) {
    lcdMainOnTop();

    videoSetMode(MODE_5_2D | DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE);
    vramSetBankA(VRAM_A_MAIN_BG_0x06000000);   // 128 KB: background
    vramSetBankB(VRAM_B_MAIN_BG_0x06020000);   // 128 KB: characters
    bgLayer  = bgInit(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    sprLayer = bgInit(2, BgType_Bmp16, BgSize_B16_256x256, 8, 0);
    bgSetPriority(sprLayer, 0);
    bgSetPriority(bgLayer, 1);
    bgGfx  = (u16 *)bgGetGfxPtr(bgLayer);
    sprGfx = (u16 *)bgGetGfxPtr(sprLayer);

    videoSetModeSub(MODE_0_2D);
    vramSetBankC(VRAM_C_SUB_BG);
    consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 31, 0, false, true);

    REG_BLDCNT = BLEND_FADE_BLACK | BLEND_SRC_BG2 | BLEND_SRC_BG3;
    REG_BLDY = 16;
    soundEnable();

    if (!fatInitDefault()) die("SD card not found.\nCheck your DLDI/SD setup.");
    if (!findBase())       die("Missing /vn/script.vns\nCopy the vn folder to\nthe SD card root.");

    tmp    = (u8 *)malloc(BG_BYTES);
    canvas = (u16 *)malloc(BG_BYTES);
    musBuf = (s16 *)malloc(MUS_HALF * 2 * sizeof(s16));
    if (!tmp || !canvas || !musBuf) die("Out of memory.");
    clearBg();
    memset(canvas, 0, BG_BYTES);
    dmaCopy(canvas, sprGfx, BG_BYTES);

    loadPersist();
    if (!loadScript()) die("Bad or missing script.");
    srand((unsigned)(time(NULL) ^ cpuGetTiming()));

    run();
    return 0;
}
