// Chibi Pet - a tiny desktop companion. Plain Win32, no runtime dependencies.
#define UNICODE
#define _UNICODE
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <algorithm>
using std::min; using std::max;

enum { IDLE0, IDLE1, IDLE_BLINK, IDLE3, WALK0, RUN0 = WALK0 + 5, SIT0 = RUN0 + 5, SIT_BLINK, SIT_LOOK,
       SLEEP0, SLEEP1, SLEEP2, JUMP_CROUCH, JUMP_UP, JUMP_TOP, JUMP_LAND, PLAY0, STRETCH0 = PLAY0 + 4, NFRAMES = STRETCH0 + 4 };

struct Img { int w = 0, h = 0, ax = 0; std::vector<uint32_t> px; };
static Img src[NFRAMES], frm[NFRAMES];

enum State { IDLE, WALK, RUN, SIT, SLEEP, WAKE, STRETCH, PLAY, CROUCH, AIR, LAND, CHASE, HAPPY, DRAG };

static HWND g_wnd, g_owner;   // g_owner: hidden window that owns the menu
static float g_scale = 0.5f, g_dpi = 1.0f, g_size = 0.50f;
static double px, py;                 // feet position, screen pixels
static double vx, vy;
static State st = IDLE, afterLand = IDLE;
static double stT = 0, stDur = 3;     // time in state, planned duration
static double targetX;
static int dir = 1;
static double clockT = 0;
static HWND perch = nullptr; static RECT perchRect;
static bool g_hidden = false, g_fullscreen = false, g_quiet = false, g_perching = true, g_chasing = true, g_ghost = false, g_menu = false;

// cross-fade between poses
static int curFrame = IDLE0, curDir = 1, prevFrame = IDLE0, prevDir = 1;
static double fade = 1.0;
static double squash = 0;             // >0 flat, <0 tall

struct Part { int kind; double x, y, vx, vy, age, life; };
static std::vector<Part> parts;

static double rnd() { return rand() / (RAND_MAX + 1.0); }
static double rr(double a, double b) { return a + rnd() * (b - a); }

// ---------------------------------------------------------------- sprites
static void loadSprites() {
    HRSRC r = FindResource(nullptr, L"SPRITES", RT_RCDATA);
    const uint8_t* p = (const uint8_t*)LockResource(LoadResource(nullptr, r));
    p += 4;
    for (int i = 0; i < NFRAMES; i++) {
        uint32_t h[3]; memcpy(h, p, 12); p += 12;
        src[i].w = h[0]; src[i].h = h[1]; src[i].ax = h[2];
        src[i].px.resize(h[0] * h[1]); memcpy(src[i].px.data(), p, h[0] * h[1] * 4); p += h[0] * h[1] * 4;
    }
}
// area-average downscale so the small pet stays crisp
static void rescale() {
    g_scale = g_size * g_dpi;
    for (int i = 0; i < NFRAMES; i++) {
        const Img& s = src[i]; Img& d = frm[i];
        d.w = max(1, (int)lround(s.w * g_scale)); d.h = max(1, (int)lround(s.h * g_scale)); d.ax = (int)lround(s.ax * g_scale);
        d.px.assign(d.w * d.h, 0);
        double kx = (double)s.w / d.w, ky = (double)s.h / d.h;
        for (int y = 0; y < d.h; y++) for (int x = 0; x < d.w; x++) {
            double x0 = x * kx, x1 = (x + 1) * kx, y0 = y * ky, y1 = (y + 1) * ky, acc[4] = {0}, W = 0;
            for (int sy = (int)y0; sy < y1 && sy < s.h; sy++) for (int sx = (int)x0; sx < x1 && sx < s.w; sx++) {
                double w = (min(x1, sx + 1.0) - max(x0, (double)sx)) * (min(y1, sy + 1.0) - max(y0, (double)sy));
                uint32_t c = s.px[sy * s.w + sx];
                for (int k = 0; k < 4; k++) acc[k] += w * ((c >> (8 * k)) & 255);
                W += w;
            }
            uint32_t out = 0;
            for (int k = 0; k < 4; k++) out |= (uint32_t)min(255.0, acc[k] / W + 0.5) << (8 * k);
            d.px[y * d.w + x] = out;
        }
    }
}

// ---------------------------------------------------------------- world
static RECT monitorWork(double x, double y, RECT* full = nullptr) {
    POINT pt = { (LONG)x, (LONG)y };
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfo(MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST), &mi);
    if (full) *full = mi.rcMonitor;
    return mi.rcWork;
}
static double petH() { return 234 * g_scale; }
static double floorAt(double x) { return monitorWork(x, py - petH() / 2).bottom; }
static double groundY() { return perch ? (double)perchRect.top : floorAt(px); }

static bool isShell(HWND h) {
    wchar_t c[64] = {0}; GetClassName(h, c, 63);
    return !wcscmp(c, L"Progman") || !wcscmp(c, L"WorkerW") || !wcscmp(c, L"Shell_TrayWnd") || !wcscmp(c, L"Shell_SecondaryTrayWnd");
}
static bool frameRect(HWND h, RECT* r) {
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, r, sizeof(RECT))) || r->right <= r->left)
        return GetWindowRect(h, r) != 0;
    return true;
}
static bool perchable(HWND h, RECT* r) {
    if (!h || h == g_wnd || !IsWindowVisible(h) || IsIconic(h) || IsZoomed(h) || isShell(h)) return false;
    if (!(GetWindowLongPtr(h, GWL_STYLE) & WS_CAPTION)) return false;
    if (!frameRect(h, r)) return false;
    RECT w = monitorWork((r->left + r->right) / 2, r->top);
    return r->right - r->left > 260 * g_dpi && r->top - petH() > w.top && r->top < w.bottom - petH() / 2;
}

// ---------------------------------------------------------------- behaviour
static void go(State s, double dur = 3) { st = s; stT = 0; stDur = dur; }
static void puff(int kind, int n, double ox, double oy) {
    for (int i = 0; i < n; i++)
        parts.push_back({ kind, ox + rr(-20, 20) * g_dpi, oy + rr(-8, 8) * g_dpi,
                          rr(-18, 18) * g_dpi, (kind == 2 ? -rr(2, 14) : -rr(22, 45)) * g_dpi, -i * 0.12, kind == 2 ? 0.5 : 1.6 });
}
static void jumpTo(double tx, double ty, State then) {
    // ballistic arc that clears both the start and the destination
    double g = 1800 * g_dpi, apex = min(py, ty) - 55 * g_dpi;
    double up = sqrt(2 * max(1.0, py - apex) / g), down = sqrt(2 * max(1.0, ty - apex) / g);
    vy = -g * up; vx = (tx - px) / (up + down); targetX = tx;
    if (fabs(vx) > 1) dir = vx > 0 ? 1 : -1;
    afterLand = then; perch = nullptr; go(CROUCH, 0.16);
}
static void walkTo(double x, bool run) { targetX = x; go(run ? RUN : WALK, 20); }

static void chooseNext() {
    RECT w = monitorWork(px, py - 10);
    if (g_quiet) { go(rnd() < 0.5 ? SIT : SLEEP, rr(20, 60)); return; }
    if (perch) {
        double r = rnd();
        if (r < 0.80) {   // pace up and down the title bar, always a decent stretch
            double l = perchRect.left + 40 * g_dpi, rt = perchRect.right - 40 * g_dpi;
            double x = px < (l + rt) / 2 ? rr((l + rt) / 2, rt) : rr(l, (l + rt) / 2);
            walkTo(x, r > 0.55);
        }
        else if (r < 0.86) go(SIT, rr(2, 4));
        else jumpTo(px + rr(-160, 160) * g_dpi, floorAt(px), IDLE);
        return;
    }
    // pick somewhere well away from where he is now, so every trip is worth watching
    auto farX = [&]() {
        double mid = (w.left + w.right) / 2.0;
        return px < mid ? rr(mid, w.right - 60.0) : rr(w.left + 60.0, mid);
    };
    POINT c; GetCursorPos(&c);
    double r = rnd();
    if (r < 0.80) {
        bool run = rnd() < 0.45;
        int vl = GetSystemMetrics(SM_XVIRTUALSCREEN), vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        walkTo(rnd() < 0.12 ? rr(vl + 60, vl + vw - 60) : farX(), run);
    }
    else if (r < 0.85 && g_chasing && c.x > w.left && c.x < w.right) go(CHASE, rr(6, 10));
    else if (r < 0.90 && g_perching) {
        RECT fr; HWND f = GetForegroundWindow();
        if (perchable(f, &fr)) {
            double tx = rr(fr.left + 60 * g_dpi, fr.right - 60 * g_dpi);
            if (fabs(tx - px) > 260 * g_dpi) walkTo(tx, true);      // get closer first
            else jumpTo(tx, fr.top, IDLE);
        } else walkTo(farX(), true);
    }
    else if (r < 0.92) jumpTo(px + dir * rr(60, 140) * g_dpi, floorAt(px), IDLE);
    else if (r < 0.94) go(SIT, rr(3, 5));
    else if (r < 0.96) go(PLAY, rr(3, 5));
    else if (r < 0.98) go(STRETCH, 3.4);
    else if (r < 0.99) go(SLEEP, rr(10, 18));
    else go(IDLE, rr(1, 2));
}

static void react() {
    static double last = -10; static int streak = 0;
    streak = clockT - last < 1.2 ? streak + 1 : 1; last = clockT;
    if (st == AIR || st == CROUCH) return;
    if (st == SLEEP) { puff(3, 1, px, py - petH() * 0.6); go(WAKE, 2.6); return; }
    if (streak >= 5 && !perch) {                 // too much poking: scamper off
        streak = 0; RECT w = monitorWork(px, py - 10);
        walkTo(px < (w.left + w.right) / 2 ? w.right - 80 : w.left + 80, true); return;
    }
    puff(0, 3, px, py - petH() * 0.75);
    double r = rnd();
    if (r < 0.6) jumpTo(px, groundY(), HAPPY);
    else if (r < 0.8) go(HAPPY, 1.6);
    else go(STRETCH, 3.4);
}

static void update(double dt) {
    clockT += dt; stT += dt;
    // ride the window he is sitting on; hop off if it goes away
    if (perch && st != DRAG) {
        RECT r; HWND f = GetForegroundWindow();
        bool other = f && f != perch && f != g_wnd && f != g_owner && !isShell(f);
        if (!perchable(perch, &r) || other) { perch = nullptr; vx = 0; vy = 0; afterLand = IDLE; go(AIR); }
        else {
            px += r.left - perchRect.left; py = r.top; perchRect = r;
            if (px < r.left + 10 || px > r.right - 10) { perch = nullptr; vx = 0; vy = 0; afterLand = IDLE; go(AIR); }
        }
    }
    bool grounded = st != AIR && st != DRAG;
    if (grounded && !perch) {
        double f = floorAt(px);
        if (py < f - 6) { vx = 0; vy = 0; afterLand = IDLE; go(AIR); }
        else py = f;
    }

    switch (st) {
    case IDLE: case SIT: case PLAY:
        if (stT > stDur) chooseNext();
        break;
    case SLEEP: {
        static double z = 0; z += dt;
        if (stT > 3 && z > 1.4) { z = 0; parts.push_back({ 1, px + 25 * g_dpi, py - petH() * 0.45, 9 * g_dpi, -18 * g_dpi, 0, 2.6 }); }
        if (stT > stDur) go(WAKE, 2.6);
    } break;
    case WAKE: case STRETCH: if (stT > stDur) go(IDLE, rr(1, 3)); break;
    case HAPPY: if (stT > stDur) go(IDLE, rr(1.5, 3)); break;
    case WALK: case RUN: {
        double sp = (st == RUN ? 250 : 65) * g_dpi * (g_size / 0.5);
        double d = targetX - px; dir = d >= 0 ? 1 : -1;
        if (fabs(d) <= sp * dt || stT > stDur) { if (fabs(d) <= sp * dt) px = targetX; go(IDLE, rr(0.25, 0.9)); break; }
        double nx = px + dir * sp * dt;
        if (!perch) {
            double nf = floorAt(nx);
            if (nf < py - 6) { jumpTo(nx + dir * 70 * g_dpi, nf, IDLE); break; }   // step up to a higher screen
        } else if (nx < perchRect.left + 16 || nx > perchRect.right - 16) { go(SIT, rr(3, 7)); break; }
        px = nx;
        if (st == RUN && rnd() < dt * 7) puff(2, 1, px - dir * 25 * g_dpi, py - 4);
    } break;
    case CHASE: {
        POINT c; GetCursorPos(&c);
        double d = c.x - px, reach = 45 * g_dpi;
        if (fabs(d) > 8) dir = d > 0 ? 1 : -1;
        if (fabs(d) > reach) px += dir * min(230 * g_dpi * dt, fabs(d) - reach);
        else {
            double above = py - c.y;
            if (above > petH() * 0.8 && above < petH() * 3.5 && stT > 0.6) jumpTo(c.x, groundY(), CHASE);   // swat at it
            else if (above >= -20 && above <= petH() * 0.8) { puff(0, 4, px, py - petH() * 0.8); go(HAPPY, 1.6); }   // caught it!
        }
        if (st == CHASE && stT > stDur) go(SIT, rr(3, 6));      // out of breath
    } break;
    case CROUCH: if (stT > stDur) { go(AIR); squash = -0.14; } break;
    case AIR: {
        double g = 1800 * g_dpi, ny;
        vy += g * dt; px += vx * dt; ny = py + vy * dt;
        int vl = GetSystemMetrics(SM_XVIRTUALSCREEN), vr = vl + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        if (px < vl + 20) { px = vl + 20; vx = fabs(vx) * 0.5; }
        if (px > vr - 20) { px = vr - 20; vx = -fabs(vx) * 0.5; }
        bool landed = false;
        if (vy > 0) {
            RECT fr; HWND f = GetForegroundWindow();
            if (g_perching && perchable(f, &fr) && py <= fr.top + 2 && ny >= fr.top && px > fr.left + 20 && px < fr.right - 20) {
                perch = f; perchRect = fr; ny = fr.top; landed = true;
            }
            double fl = monitorWork(px, ny - petH()).bottom;
            if (!landed && ny >= fl) { ny = fl; landed = true; }
        }
        py = ny;
        if (landed) {
            squash = min(0.22, vy / (5000 * g_dpi)); if (vy > 500 * g_dpi) puff(2, 6, px, py - 4);
            vx = vy = 0; go(LAND, 0.22);
        }
    } break;
    case LAND:
        if (stT > stDur) {
            if (afterLand == CHASE) go(CHASE, 4);
            else if (afterLand == HAPPY) go(HAPPY, 1.0);
            else go(IDLE, rr(1, 3));
            afterLand = IDLE;
        }
        break;
    case DRAG: break;
    }
    squash *= exp(-10 * dt);
    for (auto& p : parts) { p.age += dt; if (p.age > 0) { p.x += p.vx * dt; p.y += p.vy * dt; } }
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const Part& p) { return p.age > p.life; }), parts.end());
}

// which pose to show right now
static int pose() {
    double t = stT;
    switch (st) {
    case IDLE: { double b = fmod(clockT, 3.7); if (b < 0.14) return IDLE_BLINK;
                 static const int s[] = { IDLE0, IDLE1, IDLE0, IDLE3 }; return s[(int)(clockT / 1.3) % 4]; }
    case WALK: return WALK0 + (int)(t * 8) % 5;
    case RUN: return RUN0 + (int)(t * 13) % 5;
    case CHASE: { POINT c; GetCursorPos(&c); return fabs(c.x - px) > 50 * g_dpi ? RUN0 + (int)(t * 13) % 5 : JUMP_CROUCH; }
    case SIT: { if (fmod(clockT, 4.1) < 0.16) return SIT_BLINK; return fmod(t, 9) > 6 ? SIT_LOOK : SIT0; }
    case SLEEP: if (t < 0.9) return SIT0; if (t < 1.8) return SIT_BLINK; if (t < 3.0) return SLEEP0;
                return fmod(t, 3.2) < 1.6 ? SLEEP1 : SLEEP2;
    case WAKE: if (t < 0.5) return SLEEP0; if (t < 1.0) return STRETCH0; if (t < 1.6) return STRETCH0 + 1;
               if (t < 2.1) return STRETCH0 + 2; return STRETCH0 + 3;
    case STRETCH: if (t < 0.6) return STRETCH0; if (t < 1.3) return STRETCH0 + 1; if (t < 2.3) return STRETCH0 + 2; return STRETCH0 + 3;
    case PLAY: { static const int s[] = { 0, 1, 2, 1, 0, 3 }; return PLAY0 + s[(int)(t * 2.6) % 6]; }
    case CROUCH: return JUMP_CROUCH;
    case AIR: return vy < -150 * g_dpi ? JUMP_UP : vy < 250 * g_dpi ? JUMP_TOP : JUMP_LAND;
    case LAND: return JUMP_LAND;
    case HAPPY: return fmod(t, 0.5) < 0.25 ? JUMP_UP : STRETCH0 + 1;
    case DRAG: return fmod(t, 0.5) < 0.25 ? JUMP_UP : JUMP_TOP;
    }
    return IDLE0;
}

// ---------------------------------------------------------------- drawing
static HDC memDC; static HBITMAP dib; static uint32_t* bits; static int CW, CH, footX, footY;
static std::vector<uint32_t> last;

static void makeCanvas() {
    CW = (int)(360 * g_scale) + 40; CH = (int)(360 * g_scale) + 50; footX = CW / 2; footY = CH - (int)(12 * g_scale) - 4;
    if (dib) DeleteObject(dib);
    BITMAPINFO bi = {}; bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = CW; bi.bmiHeader.biHeight = -CH;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* p; dib = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &p, nullptr, 0); bits = (uint32_t*)p;
    SelectObject(memDC, dib); last.clear();
}
static inline uint32_t mul(uint32_t c, int a) {   // a: 0..256
    return ((((c & 0x00ff00ff) * a) >> 8) & 0x00ff00ff) | ((((c >> 8) & 0x00ff00ff) * a) & 0xff00ff00);
}
static inline void over(int x, int y, uint32_t s) {
    if (x < 0 || y < 0 || x >= CW || y >= CH || !s) return;
    uint32_t& d = bits[y * CW + x]; d = s + mul(d, 256 - ((s >> 24) * 256 / 255));
}
// draw a pose with bilinear sampling into a scratch layer, weighted for cross-fading
static void drawPose(std::vector<uint32_t>& layer, int f, int d, double sx, double sy, int weight) {
    const Img& im = frm[f];
    int x0 = (int)floor(footX - im.w * sx), x1 = (int)ceil(footX + im.w * sx), y0 = (int)floor(footY - im.h * sy) - 1;
    for (int y = max(0, y0); y < min(CH, footY + 1); y++) for (int x = max(0, x0); x < min(CW, x1); x++) {
        double u = (x + 0.5 - footX) / sx * d + im.ax - 0.5, v = (y + 0.5 - footY) / sy + im.h - 0.5;
        int iu = (int)floor(u), iv = (int)floor(v); int fu = (int)((u - iu) * 256), fv = (int)((v - iv) * 256);
        auto at = [&](int a, int b) -> uint32_t { return a < 0 || b < 0 || a >= im.w || b >= im.h ? 0 : im.px[b * im.w + a]; };
        uint32_t top = mul(at(iu, iv), 256 - fu) + mul(at(iu + 1, iv), fu);
        uint32_t bot = mul(at(iu, iv + 1), 256 - fu) + mul(at(iu + 1, iv + 1), fu);
        uint32_t c = mul(mul(top, 256 - fv) + mul(bot, fv), weight);
        layer[y * CW + x] += c;
    }
}
static const char* GLYPH[4][7] = {
    { ".XX.XX.", "XXXXXXX", "XXXXXXX", "XXXXXXX", ".XXXXX.", "..XXX..", "...X..." },   // heart
    { "XXXXXX.", "....X..", "...X...", "..X....", ".X.....", "XXXXXX.", "......." },   // Z
    { ".......", "..XXX..", ".XXXXX.", ".XXXXX.", "..XXX..", ".......", "......." },   // dust
    { "..XXX..", "..XXX..", "..XXX..", "..XXX..", ".......", "..XXX..", "..XXX.." } }; // !
static void drawPart(const Part& p, double ox, double oy) {
    if (p.age < 0) return;
    static const uint32_t col[4] = { 0xfff0607a, 0xff7c8cf0, 0xffcdb59c, 0xfff59a1c };
    double a = min(1.0, (p.life - p.age) / (p.life * 0.4)) * (p.kind == 2 ? 0.8 : 1);
    int k = max(1, (int)lround(2.0 * g_dpi * g_size / 0.5));
    int bx = (int)(p.x - ox) - 3 * k, by = (int)(p.y - oy) - 3 * k;
    auto G = [&](int x, int y) { return x >= 0 && y >= 0 && x < 7 && y < 7 && GLYPH[p.kind][y][x] == 'X'; };
    for (int gy = -1; gy <= 7; gy++) for (int gx = -1; gx <= 7; gx++) {
        uint32_t c = 0;
        if (G(gx, gy)) c = col[p.kind];
        else if ((p.kind == 0 || p.kind == 3) && (G(gx - 1, gy) || G(gx + 1, gy) || G(gx, gy - 1) || G(gx, gy + 1))) c = 0xffffffff;
        if (!c) continue;
        c = mul(c, (int)(a * 256));
        for (int j = 0; j < k; j++) for (int i = 0; i < k; i++) over(bx + gx * k + i, by + gy * k + j, c);
    }
}

static void render(double dt) {
    int f = pose();
    bool cycle = (st == WALK || st == RUN || st == CHASE);
    int d = cycle ? dir : (st == AIR || st == CROUCH) && fabs(vx) > 40 ? dir : 1;
    if (f != curFrame || d != curDir) {
        // gentle blend for pose changes; step cycles and blinks stay snappy
        bool snap = cycle || d != curDir || f == IDLE_BLINK || f == SIT_BLINK || curFrame == IDLE_BLINK || curFrame == SIT_BLINK || st == AIR || st == HAPPY || st == DRAG;
        prevFrame = curFrame; prevDir = curDir; curFrame = f; curDir = d; fade = snap ? 1 : 0;
    }
    fade = min(1.0, fade + dt / 0.11);

    double breathe = (st == IDLE || st == SIT) ? sin(clockT * 2.4) * 0.008 : st == SLEEP ? sin(clockT * 1.6) * 0.022 : 0;
    double sy = 1 - squash + breathe, sx = 1 + squash * 0.7 - breathe * 0.4;
    double bob = 0;
    if (cycle && f >= RUN0 && f < RUN0 + 5) bob = fabs(sin(stT * 13 * 3.14159 / 2.5)) * 7 * g_scale * 2;
    if (st == HAPPY) bob = fabs(sin(stT * 9)) * 12 * g_scale * 2;

    memset(bits, 0, CW * CH * 4);
    // soft contact shadow, fading as he leaves the ground
    double height = (st == AIR) ? max(0.0, floorAt(px) - py) : 0;
    if (st != DRAG && (st != AIR || height < petH())) {
        double k = 1 - min(1.0, height / petH()), rx = 52 * g_scale * (0.6 + 0.4 * k), ry = 9 * g_scale;
        int cy = footY + (int)height;
        for (int y = (int)-ry; y <= ry; y++) for (int x = (int)-rx; x <= rx; x++) {
            double q = (x * x) / (rx * rx) + (y * y) / (ry * ry);
            if (q < 1) over(footX + x, cy + y, (uint32_t)(70 * (1 - q) * k + 0.5) << 24);
        }
    }
    static std::vector<uint32_t> layer; layer.assign(CW * CH, 0);
    int w = (int)(fade * 256);
    int oldFoot = footY; footY -= (int)bob;
    // cross-fade without going see-through: each pose reaches full strength for half of the blend
    drawPose(layer, curFrame, curDir, sx, sy, min(256, 2 * w));
    if (w < 256) {
        static std::vector<uint32_t> old; old.assign(CW * CH, 0);
        drawPose(old, prevFrame, prevDir, sx, sy, min(256, 2 * (256 - w)));
        for (int i = 0; i < CW * CH; i++) if (old[i]) layer[i] += mul(old[i], 256 - ((layer[i] >> 24) * 256 / 255));
    }
    footY = oldFoot;
    for (int i = 0; i < CW * CH; i++) if (layer[i]) bits[i] = layer[i] + mul(bits[i], 256 - ((layer[i] >> 24) * 256 / 255));

    double ox = floor(px + 0.5) - footX, oy = floor(py + 0.5) - footY;
    for (auto& p : parts) drawPart(p, ox, oy);

    static POINT lastPos = { -99999, -99999 };
    POINT pos = { (LONG)ox, (LONG)oy }, zero = { 0, 0 }; SIZE sz = { CW, CH };
    bool changed = last.size() != (size_t)(CW * CH) || memcmp(last.data(), bits, CW * CH * 4) || pos.x != lastPos.x || pos.y != lastPos.y;
    if (changed) {
        BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
        UpdateLayeredWindow(g_wnd, nullptr, &pos, &sz, memDC, &zero, 0, &bf, ULW_ALPHA);
        last.assign(bits, bits + CW * CH); lastPos = pos;
    }
}

// ---------------------------------------------------------------- shell integration
#define WM_TRAY (WM_APP + 1)
enum { M_CHASE = 100, M_HERE, M_PLAY, M_SLEEP, M_STRETCH, M_JUMP, M_QUIET, M_PERCH, M_AUTOCHASE, M_GHOST, M_HIDE, M_STARTUP, M_SMALL, M_MED, M_BIG, M_EXIT };
static NOTIFYICONDATA nid;
static const wchar_t* RUNKEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

static bool startsWithWindows() {
    return RegGetValue(HKEY_CURRENT_USER, RUNKEY, L"ChibiPet", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}
static void toggleStartup() {
    HKEY k; if (RegOpenKeyEx(HKEY_CURRENT_USER, RUNKEY, 0, KEY_SET_VALUE, &k)) return;
    if (startsWithWindows()) RegDeleteValue(k, L"ChibiPet");
    else {
        wchar_t p[MAX_PATH], q[MAX_PATH + 3]; GetModuleFileName(nullptr, p, MAX_PATH); wsprintf(q, L"\"%s\"", p);
        RegSetValueEx(k, L"ChibiPet", 0, REG_SZ, (BYTE*)q, (DWORD)(wcslen(q) + 1) * 2);
    }
    RegCloseKey(k);
}
static void setGhost(bool on) {
    g_ghost = on;
    LONG_PTR ex = GetWindowLongPtr(g_wnd, GWL_EXSTYLE);
    SetWindowLongPtr(g_wnd, GWL_EXSTYLE, on ? ex | WS_EX_TRANSPARENT : ex & ~WS_EX_TRANSPARENT);
}
static void command(int id) {
    POINT c; GetCursorPos(&c);
    bool busy = st == AIR || st == CROUCH;
    switch (id) {
    case M_CHASE: g_quiet = false; if (!busy) go(CHASE, 15); break;
    case M_HERE: g_quiet = false; if (!busy) { if (perch) { perch = nullptr; vx = vy = 0; go(AIR); } else walkTo(c.x, true); } break;
    case M_PLAY: if (!busy) go(PLAY, 9); break;
    case M_SLEEP: if (!busy) go(SLEEP, 90); break;
    case M_STRETCH: if (!busy) go(STRETCH, 3.4); break;
    case M_JUMP: if (!busy) jumpTo(px + dir * 90 * g_dpi, floorAt(px), IDLE); break;
    case M_QUIET: g_quiet = !g_quiet; if (!busy) go(g_quiet ? SIT : IDLE, g_quiet ? 8 : 1); break;
    case M_PERCH: g_perching = !g_perching; if (!g_perching && perch) { perch = nullptr; vx = vy = 0; go(AIR); } break;
    case M_AUTOCHASE: g_chasing = !g_chasing; break;
    case M_GHOST: setGhost(!g_ghost); break;
    case M_HIDE: g_hidden = !g_hidden; break;
    case M_STARTUP: toggleStartup(); break;
    case M_SMALL: case M_MED: case M_BIG:
        g_size = id == M_SMALL ? 0.36f : id == M_MED ? 0.50f : 0.70f; rescale(); makeCanvas(); break;
    case M_EXIT: DestroyWindow(g_wnd); break;
    }
}
static void showMenu() {
    HMENU m = CreatePopupMenu(), s = CreatePopupMenu();
    auto add = [&](HMENU h, int id, const wchar_t* t, bool on = false) { AppendMenu(h, MF_STRING | (on ? MF_CHECKED : 0), id, t); };
    add(m, M_HERE, L"Come here"); add(m, M_CHASE, L"Chase my mouse"); add(m, M_PLAY, L"Play with the ball");
    add(m, M_STRETCH, L"Stretch"); add(m, M_JUMP, L"Jump"); add(m, M_SLEEP, L"Take a nap");
    AppendMenu(m, MF_SEPARATOR, 0, nullptr);
    add(m, M_QUIET, L"Quiet mode (stay put)", g_quiet); add(m, M_AUTOCHASE, L"Chase the mouse on his own", g_chasing);
    add(m, M_PERCH, L"Climb onto windows", g_perching); add(m, M_GHOST, L"Click-through (use tray icon to undo)", g_ghost);
    add(s, M_SMALL, L"Small", g_size < 0.4f); add(s, M_MED, L"Medium", g_size > 0.4f && g_size < 0.6f); add(s, M_BIG, L"Large", g_size > 0.6f);
    AppendMenu(m, MF_POPUP, (UINT_PTR)s, L"Size");
    add(m, M_STARTUP, L"Start with Windows", startsWithWindows());
    add(m, M_HIDE, g_hidden ? L"Show\tCtrl+Alt+P" : L"Hide\tCtrl+Alt+P");
    AppendMenu(m, MF_SEPARATOR, 0, nullptr); add(m, M_EXIT, L"Exit");
    POINT c; GetCursorPos(&c);
    g_menu = true; HWND prevFg = GetForegroundWindow(); SetForegroundWindow(g_owner);
    int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, c.x, c.y, 0, g_owner, nullptr);
    PostMessage(g_owner, WM_NULL, 0, 0); g_menu = false; DestroyMenu(m);
    if (prevFg && GetForegroundWindow() == g_owner) SetForegroundWindow(prevFg);   // hand focus back
    if (id) command(id);
}

static bool fullscreenApp() {
    HWND f = GetForegroundWindow();
    if (!f || f == g_wnd || isShell(f) || f == GetDesktopWindow()) return false;
    if (IsZoomed(f) && (GetWindowLongPtr(f, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) return false;   // merely maximised
    RECT r, full; if (!GetWindowRect(f, &r)) return false;
    monitorWork(px, py - 10, &full);
    return r.left <= full.left && r.top <= full.top && r.right >= full.right && r.bottom >= full.bottom;
}

static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    static bool down = false; static POINT downAt, lastC; static double offX, offY, fvx, fvy; static DWORD lastMove;
    static double rub = 0, rubT = 0; static int rubDir = 0, rubX = 0;
    static UINT taskbarMsg = RegisterWindowMessage(L"TaskbarCreated");
    if (msg == taskbarMsg) { Shell_NotifyIcon(NIM_ADD, &nid); return 0; }
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;      // never steal keyboard focus
    case WM_TIMER: {
        static LARGE_INTEGER f, prev; LARGE_INTEGER now; QueryPerformanceCounter(&now);
        if (!f.QuadPart) { QueryPerformanceFrequency(&f); prev = now; }
        double dt = min(0.05, (now.QuadPart - prev.QuadPart) / (double)f.QuadPart); prev = now;
        static double house = 0; house += dt;
        if (house > 0.7) {
            house = 0; g_fullscreen = fullscreenApp();
            if (!g_menu && !g_hidden && !g_fullscreen)
                SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        bool vis = !g_hidden && !g_fullscreen;
        if (vis != (IsWindowVisible(h) != 0)) ShowWindow(h, vis ? SW_SHOWNOACTIVATE : SW_HIDE);
        if (vis) { update(dt); render(dt); }
        return 0;
    }
    case WM_LBUTTONDOWN:
        down = true; SetCapture(h); GetCursorPos(&downAt); lastC = downAt; offX = px - downAt.x; offY = py - downAt.y;
        fvx = fvy = 0; lastMove = GetTickCount(); return 0;
    case WM_MOUSEMOVE: {
        POINT c; GetCursorPos(&c);
        if (down) {
            if (st != DRAG && (abs(c.x - downAt.x) > 6 || abs(c.y - downAt.y) > 6)) { perch = nullptr; go(DRAG); parts.clear(); }
            if (st == DRAG) {
                DWORD now = GetTickCount(); double dt = max(1ul, now - lastMove) / 1000.0;
                fvx = fvx * 0.6 + (c.x - lastC.x) / dt * 0.4; fvy = fvy * 0.6 + (c.y - lastC.y) / dt * 0.4;
                lastMove = now; lastC = c; px = c.x + offX; py = c.y + offY;
            }
        } else {                                        // petting: rub back and forth
            if (clockT - rubT > 0.8) rub = 0;
            int d = c.x > rubX ? 1 : c.x < rubX ? -1 : 0; rubX = c.x;
            if (d && d != rubDir) { rubDir = d; rub++; rubT = clockT; }
            if (rub >= 5) { rub = 0; puff(0, 3, px, py - petH() * 0.75); if (st == IDLE || st == WALK) go(SIT, 5); }
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (!down) return 0;
        down = false; ReleaseCapture();
        if (st == DRAG) {
            double cap = 1500 * g_dpi, k = GetTickCount() - lastMove > 100 ? 0 : 1;
            vx = max(-cap, min(cap, fvx * k)); vy = max(-cap, min(cap, fvy * k)); afterLand = IDLE; go(AIR);
        } else react();
        return 0;
    case WM_CAPTURECHANGED:
        if (down) { down = false; if (st == DRAG) { vx = vy = 0; go(AIR); } }
        return 0;
    case WM_RBUTTONUP: showMenu(); return 0;
    case WM_HOTKEY: command(M_HIDE); return 0;
    case WM_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP) showMenu();
        else if (LOWORD(lp) == WM_LBUTTONDBLCLK) { g_hidden = false; if (g_ghost) setGhost(false); command(M_HERE); }
        return 0;
    case WM_DISPLAYCHANGE: {
        RECT w = monitorWork(px, py); px = max((double)w.left + 40, min((double)w.right - 40, px));
        py = min(py, (double)w.bottom); return 0;
    }
    case WM_DESTROY: Shell_NotifyIcon(NIM_DELETE, &nid); PostQuitMessage(0); return 0;
    }
    return DefWindowProc(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR cmd, int) {
    CreateMutex(nullptr, TRUE, L"ChibiPet.single");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    SetProcessDPIAware();
    HDC sc = GetDC(nullptr); g_dpi = GetDeviceCaps(sc, LOGPIXELSX) / 96.0f; memDC = CreateCompatibleDC(sc); ReleaseDC(nullptr, sc);
    srand(GetTickCount());
    loadSprites(); rescale(); makeCanvas();

    WNDCLASS wc = {}; wc.lpfnWndProc = proc; wc.hInstance = hi; wc.lpszClassName = L"ChibiPetWnd";
    wc.hCursor = LoadCursor(nullptr, IDC_HAND); wc.hIcon = LoadIcon(hi, MAKEINTRESOURCE(1)); RegisterClass(&wc);
    g_wnd = CreateWindowEx(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                           wc.lpszClassName, L"Chibi Pet", WS_POPUP, 0, 0, CW, CH, nullptr, nullptr, hi, nullptr);

    g_owner = CreateWindowEx(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, hi, nullptr);

    RECT w; SystemParametersInfo(SPI_GETWORKAREA, 0, &w, 0);
    px = w.right - 260 * g_dpi; py = w.top + petH();     // drops in from the top
    go(AIR);
    // optional: ChibiPet.exe --sleep | --play | --chase | --stretch
    int start = wcsstr(cmd, L"--sleep") ? M_SLEEP : wcsstr(cmd, L"--play") ? M_PLAY : wcsstr(cmd, L"--chase") ? M_CHASE : wcsstr(cmd, L"--stretch") ? M_STRETCH : 0;
    if (start) { py = w.bottom; go(IDLE, 1); command(start); }

    nid.cbSize = sizeof(nid); nid.hWnd = g_wnd; nid.uID = 1; nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP; nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = (HICON)LoadImage(hi, MAKEINTRESOURCE(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    lstrcpy(nid.szTip, L"Chibi Pet - right-click for options");
    Shell_NotifyIcon(NIM_ADD, &nid);
    RegisterHotKey(g_wnd, 1, MOD_CONTROL | MOD_ALT, 'P');

    render(0); ShowWindow(g_wnd, SW_SHOWNOACTIVATE);
    SetTimer(g_wnd, 1, 15, nullptr);
    MSG m; while (GetMessage(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessage(&m); }
    return 0;
}
