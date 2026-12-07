/*
 * Waveshare ESP32-S3-Touch-AMOLED-1.75 simulator: entry point and the round
 * screen window.
 *
 * The window is the case, drawn from its CAD (sim_case_geom.h, generated from
 * Final Project/buddy_case.py): pink front, cream back and loop, the three teal
 * buttons A, B, C under the screen and the PWR (upper) and BOOT (lower)
 * plungers out of the right-hand side. Click or hold any of them; hover for its
 * name. The mouse is a finger on the glass (press, drag, long-press, swipe; one
 * finger, as the CST9217 is driven), a two-finger trackpad swipe drags a finger
 * across the glass, a pinch is a pinch. Drag the case to move the window.
 *
 * Keys: with a text field on screen the keyboard types into it (Return sends,
 * Cmd-V pastes). Otherwise A / B / C = hold that button, arrows = swipe,
 * Space = hold BOOT (talk), P = save a PNG, 1 / 2 / 3 = 1x / actual size / 2x,
 * Cmd-, = the control panel, Cmd-Q quits.
 *
 * Without a window (--headless, or SDL_VIDEODRIVER=dummy like the other
 * simulator) it runs the same firmware and takes the same stdin commands.
 */
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sim.h"
#include "sim_case_geom.h"

void sim_hw_init(void);
void sim_gps_init(void);
void sim_wifi_init(void);
void sim_link_init(void);
void sim_net_init(void);
void sim_board_boot(void);
void sim_board_set_calibration(size_t int_free, size_t psram_free, bool on);
void sim_heap_configure(size_t int_total, size_t psram_total, size_t int_largest);
void sim_print_status(void);
void sim_ble_set_enabled(bool on);
extern bool g_sim_stdin_quits;

static char **s_argv;
static int s_scale_mode;   /* 0 = 1x, 1 = actual size, 2 = 2x */

void sim_main_power_on(void)
{
    fprintf(stderr, "@power on: cold boot\n");
    fflush(stderr);
    execv(s_argv[0], s_argv);
    perror("execv");
}

/* ======================= the screen window ======================= */


/* The window is the case, drawn from its CAD (sim_case_geom.h, mm, board-
 * centred, +y up): the pink front with its halo and lower-third line, the
 * cream back's teardrop loop above, the three teal buttons below the screen
 * and the PWR / BOOT plungers standing proud of the right-hand side. */
#define PLUNGER_OUT 2.0   /* mm the side plungers stand proud of the skin (exaggerated a little, so they're easy to hit) */
#define PLUNGER_IN 3.0    /* mm of plunger drawn inside the skin (hidden under the front) */
#define PLUNGER_TRAVEL 1.0

static CGRect case_bounds(void)
{
    static CGRect b;
    if (b.size.width > 0) return b;
    CGFloat x0 = 1e9, x1 = -1e9, y0 = 1e9, y1 = -1e9;
    for (size_t i = 0; i < sizeof(CASE_BACK) / sizeof(CASE_BACK[0]); i++) {
        x0 = fmin(x0, CASE_BACK[i][0]); x1 = fmax(x1, CASE_BACK[i][0]);
        y0 = fmin(y0, CASE_BACK[i][1]); y1 = fmax(y1, CASE_BACK[i][1]);
    }
    for (size_t i = 0; i < sizeof(CASE_FRONT) / sizeof(CASE_FRONT[0]); i++) {
        x0 = fmin(x0, CASE_FRONT[i][0]); x1 = fmax(x1, CASE_FRONT[i][0]);
        y0 = fmin(y0, CASE_FRONT[i][1]); y1 = fmax(y1, CASE_FRONT[i][1]);
    }
    x1 += PLUNGER_OUT + 1;
    const CGFloat m = 3;   /* room for the window's shadow */
    b = CGRectMake(x0 - m, y0 - m, x1 - x0 + 2 * m, y1 - y0 + 2 * m);
    return b;
}

/* Points a mm when the panel is drawn at px points a pixel. */
static CGFloat mm_k(CGFloat px) { return px * SIM_W / CASE_SCREEN_D; }

static NSSize case_size(CGFloat px)
{
    CGRect b = case_bounds();
    return NSMakeSize(ceil(b.size.width * mm_k(px)), ceil(b.size.height * mm_k(px)));
}

static CGPathRef poly_path(const float (*pts)[2], size_t n)
{
    CGMutablePathRef p = CGPathCreateMutable();
    /* smooth: a closed Catmull-Rom through the CAD's points */
    for (size_t i = 0; i < n; i++) {
        const float *a = pts[(i + n - 1) % n], *b = pts[i], *c = pts[(i + 1) % n], *d = pts[(i + 2) % n];
        if (i == 0) CGPathMoveToPoint(p, NULL, b[0], b[1]);
        CGPathAddCurveToPoint(p, NULL, b[0] + (c[0] - a[0]) / 6, b[1] + (c[1] - a[1]) / 6,
                              c[0] - (d[0] - b[0]) / 6, c[1] - (d[1] - b[1]) / 6, c[0], c[1]);
    }
    CGPathCloseSubpath(p);
    return p;
}

static CGColorRef rgb(int r, int g, int b, CGFloat a)
{
    return CGColorCreateSRGB(r / 255.0, g / 255.0, b / 255.0, a);
}

static void fill_gradient(CGContextRef ctx, CGPathRef clip, CGColorRef top, CGColorRef bottom, CGFloat y0, CGFloat y1)
{
    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, clip);
    CGContextEOClip(ctx);
    CFArrayRef cols = CFArrayCreate(NULL, (const void *[]){ top, bottom }, 2, &kCFTypeArrayCallBacks);
    CGGradientRef g = CGGradientCreateWithColors(NULL, cols, NULL);
    CGContextDrawLinearGradient(ctx, g, CGPointMake(0, y1), CGPointMake(0, y0), 0);
    CGGradientRelease(g);
    CFRelease(cols);
    CGContextRestoreGState(ctx);
}

static void radial(CGContextRef ctx, CGPoint c0, CGFloat r0, CGPoint c1, CGFloat r1, CGColorRef a, CGColorRef b, CGColorRef cc)
{
    const void *v[3] = { a, b, cc };
    CFArrayRef cols = CFArrayCreate(NULL, v, cc ? 3 : 2, &kCFTypeArrayCallBacks);
    CGGradientRef g = CGGradientCreateWithColors(NULL, cols, NULL);
    CGContextDrawRadialGradient(ctx, g, c0, r0, c1, r1, kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation);
    CGGradientRelease(g);
    CFRelease(cols);
}

@interface MuseScreenView : NSView
@property(nonatomic) CGFloat px;   /* points per panel pixel */
@end

@interface MuseScreenWindow : NSWindow
@end

@implementation MuseScreenWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

@implementation MuseScreenView {
    uint8_t *_rgba;
    CGImageRef _img;
    uint32_t _seenFrame;
    int _seenBright;
    bool _seenOff;
    bool _touching, _onPwr, _onBoot, _dragging;
    bool _typed;                 /* the last key went into a text field */
    int _onCase;                 /* case button under the mouse, or -1 */
    bool _scrolling;             /* a two-finger trackpad swipe acting as a finger */
    CGFloat _sx, _sy;            /* its finger, in panel pixels */
    NSTrackingArea *_track;
}

- (instancetype)initWithFrame:(NSRect)f
{
    if ((self = [super initWithFrame:f])) {
        _rgba = malloc(SIM_W * SIM_H * 4);
        _px = 1;
        _seenFrame = UINT32_MAX;
        _onCase = -1;
        self.wantsLayer = YES;
        self.allowedTouchTypes = NSTouchTypeMaskIndirect;
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }

- (CGFloat)k { return mm_k(_px); }
/* The screen's centre in the view (the case's origin). */
- (NSPoint)centre
{
    CGRect b = case_bounds();
    return NSMakePoint(-b.origin.x * [self k], (b.origin.y + b.size.height) * [self k]);
}
- (CGFloat)screenR { return SIM_W * _px / 2; }
- (NSPoint)mm:(CGFloat)x :(CGFloat)y
{
    NSPoint c = [self centre];
    return NSMakePoint(c.x + x * [self k], c.y - y * [self k]);
}

/* A side plunger under a point (view coords): its frame runs out along the
 * plunger's axis from the screen's centre. */
- (bool)onPlunger:(bool)pwr at:(NSPoint)p
{
    NSPoint c = [self centre];
    CGFloat a = (pwr ? CASE_PWR_ANG : CASE_BOOT_ANG) * M_PI / 180, r0 = pwr ? CASE_PWR_R : CASE_BOOT_R;
    CGFloat x = (p.x - c.x) / [self k], y = -(p.y - c.y) / [self k];
    CGFloat u = x * cos(a) + y * sin(a), v = -x * sin(a) + y * cos(a);
    return u > r0 - 2 && u < r0 + PLUNGER_OUT + 2.5 && fabs(v) < CASE_PLUNGER_D / 2 + 1.5;
}

- (NSPoint)caseCentre:(int)i { return [self mm:CASE_BUTTONS[i][0] :CASE_BUTTONS[i][1]]; }

- (int)caseAt:(NSPoint)p
{
    for (int i = 0; i < 3; i++) {
        NSPoint q = [self caseCentre:i];
        if (hypot(p.x - q.x, p.y - q.y) <= (CASE_BTN_CAP_D / 2 + 1.2) * [self k]) return i;
    }
    return -1;
}

/* Hover names, so each part can be found by pointing at it. */
- (void)setFrameSize:(NSSize)sz
{
    [super setFrameSize:sz];
    [self removeAllToolTips];
    CGFloat k = [self k], rb = (CASE_BTN_CAP_D / 2 + 1) * k;
    NSString *names[] = { @"A (one dent)", @"B (two dents)", @"C (three dents)" };
    for (int i = 0; i < 3; i++) {
        NSPoint q = [self caseCentre:i];
        [self addToolTipRect:NSMakeRect(q.x - rb, q.y - rb, 2 * rb, 2 * rb) owner:names[i] userData:NULL];
    }
    for (int i = 0; i < 2; i++) {
        CGFloat a = (i ? CASE_BOOT_ANG : CASE_PWR_ANG) * M_PI / 180, r = (i ? CASE_BOOT_R : CASE_PWR_R) + PLUNGER_OUT / 2;
        NSPoint q = [self mm:r * cos(a) :r * sin(a)];
        CGFloat h = (CASE_PLUNGER_D / 2 + 1.5) * k;
        [self addToolTipRect:NSMakeRect(q.x - h, q.y - h, 2 * h, 2 * h) owner:i ? @"BOOT (hold to talk)" : @"PWR" userData:NULL];
    }
}

- (void)refresh
{
    uint32_t f = sim_display_frame_count();
    int b = g_sim.brightness;
    bool off = g_sim.panel_sleep || g_sim.powered_off;
    static bool seenCase[5];   /* A, B, C, PWR, BOOT: redraw when one is pressed or let go */
    bool caseChanged = false;
    for (int i = 0; i < 5; i++) {
        bool h = i < 3 ? g_sim.case_held[i] : i == 3 ? g_sim.pwr_held : g_sim.boot_held;
        if (seenCase[i] != h) { seenCase[i] = h; caseChanged = true; }
    }
    if (caseChanged) [self setNeedsDisplay:YES];
    if (f == _seenFrame && b == _seenBright && off == _seenOff) return;
    _seenFrame = f;
    _seenBright = b;
    _seenOff = off;
    sim_display_compose(_rgba, true);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(_rgba, SIM_W, SIM_H, 8, SIM_W * 4, cs,
                                             kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    if (_img) CGImageRelease(_img);
    _img = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    CGColorSpaceRelease(cs);
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirty
{
    CGContextRef ctx = [NSGraphicsContext currentContext].CGContext;
    NSPoint c = [self centre];
    CGFloat r = [self screenR], k = [self k];
    CGPathRef front = poly_path(CASE_FRONT, sizeof(CASE_FRONT) / sizeof(CASE_FRONT[0]));
    CGPathRef back = poly_path(CASE_BACK, sizeof(CASE_BACK) / sizeof(CASE_BACK[0]));
    CGRect fb = CGPathGetBoundingBox(front), bb = CGPathGetBoundingBox(back);

    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, c.x, c.y);
    CGContextScaleCTM(ctx, k, -k);   /* mm, +y up */

    /* The back shell: only its teardrop loop shows above the front. */
    CGMutablePathRef shell = CGPathCreateMutableCopy(back);
    CGPathAddEllipseInRect(shell, NULL, CGRectMake(-CASE_LOOP_D / 2, CASE_LOOP_Y - CASE_LOOP_D / 2, CASE_LOOP_D, CASE_LOOP_D));
    CGColorRef cream0 = rgb(250, 240, 218, 1), cream1 = rgb(228, 208, 172, 1);
    fill_gradient(ctx, shell, cream0, cream1, CGRectGetMinY(bb), CGRectGetMaxY(bb));
    CGContextSetStrokeColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(200, 178, 140, 1)));
    CGContextSetLineWidth(ctx, 0.5);
    CGContextAddEllipseInRect(ctx, CGRectMake(-CASE_LOOP_D / 2 - 0.25, CASE_LOOP_Y - CASE_LOOP_D / 2 - 0.25, CASE_LOOP_D + 0.5, CASE_LOOP_D + 0.5));
    CGContextStrokePath(ctx);
    CGPathRelease(shell);

    /* The side plungers, teal, standing out of the right-hand side. */
    for (int i = 0; i < 2; i++) {
        bool pwr = i == 0, held = pwr ? g_sim.pwr_held : g_sim.boot_held;
        CGFloat a = pwr ? CASE_PWR_ANG : CASE_BOOT_ANG, r0 = pwr ? CASE_PWR_R : CASE_BOOT_R;
        CGFloat out = PLUNGER_OUT - (held ? PLUNGER_TRAVEL : 0), w = CASE_PLUNGER_D;
        CGContextSaveGState(ctx);
        CGContextRotateCTM(ctx, a * M_PI / 180);
        CGRect head = CGRectMake(r0 - PLUNGER_IN, -w / 2, PLUNGER_IN + out, w);
        CGPathRef hp = CGPathCreateWithRoundedRect(head, fmin(w / 2 - 0.01, (PLUNGER_IN + out) / 2 - 0.01), w / 2 - 0.01, NULL);
        CGColorRef t0 = held ? rgb(20, 150, 140, 1) : rgb(70, 214, 200, 1), t1 = held ? rgb(10, 105, 98, 1) : rgb(22, 160, 148, 1);
        fill_gradient(ctx, hp, t0, t1, -w / 2, w / 2);
        CGContextAddPath(ctx, hp);
        CGContextSetStrokeColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(10, 100, 94, 1)));
        CGContextSetLineWidth(ctx, 0.25);
        CGContextStrokePath(ctx);
        CGPathRelease(hp);
        CFRelease(t0); CFRelease(t1);
        CGContextRestoreGState(ctx);
    }

    /* The pink front, rolled off at its edge by the 5 mm fillet. */
    CGColorRef pink0 = rgb(252, 184, 196, 1), pink1 = rgb(238, 150, 168, 1);
    fill_gradient(ctx, front, pink0, pink1, CGRectGetMinY(fb), CGRectGetMaxY(fb));
    CGContextSaveGState(ctx);
    CGContextAddPath(ctx, front);
    CGContextClip(ctx);
    /* many faint strokes, narrowing toward the edge: a smooth roll-off with no bands */
    for (int i = 0; i < 24; i++) {
        CGFloat t = i / 23.0;
        CGContextAddPath(ctx, front);
        CGContextSetStrokeColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(170, 80, 104, 0.022 + 0.02 * t * t)));
        CGContextSetLineWidth(ctx, 2 * CASE_FILLET * (1 - t) + 0.5);
        CGContextStrokePath(ctx);
    }
    /* a soft light on the upper edge */
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, 0.5, -0.9);
    CGContextAddPath(ctx, front);
    CGContextSetStrokeColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(255, 236, 240, 0.35)));
    CGContextSetLineWidth(ctx, 1.4);
    CGContextClipToRect(ctx, CGRectMake(-60, 0, 120, 60));
    CGContextStrokePath(ctx);
    CGContextRestoreGState(ctx);

    /* the lower-third line, stopping short of the halo */
    CGContextSaveGState(ctx);
    CGMutablePathRef band = CGPathCreateMutable();
    CGPathAddRect(band, NULL, CGRectMake(-60, CASE_LINE_Y - CASE_LINE_W / 2, 120, CASE_LINE_W));
    CGPathAddEllipseInRect(band, NULL, CGRectMake(-29.3, -29.3, 58.6, 58.6));
    CGContextAddPath(ctx, band);
    CGContextEOClip(ctx);
    CGContextSetFillColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(196, 104, 126, 0.55)));
    CGContextFillRect(ctx, CGRectMake(-60, CASE_LINE_Y - CASE_LINE_W / 2, 120, CASE_LINE_W * 0.55));
    CGContextSetFillColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(255, 225, 232, 0.6)));
    CGContextFillRect(ctx, CGRectMake(-60, CASE_LINE_Y - CASE_LINE_W / 2 - 0.25, 120, 0.3));
    CGPathRelease(band);
    CGContextRestoreGState(ctx);

    /* the halo dished round the glass */
    CGColorRef h0 = rgb(214, 118, 140, 1), h1 = rgb(236, 152, 170, 0.6), h2 = rgb(244, 168, 184, 0);
    CGContextSaveGState(ctx);
    CGContextAddEllipseInRect(ctx, CGRectMake(-CASE_HALO_R, -CASE_HALO_R, 2 * CASE_HALO_R, 2 * CASE_HALO_R));
    CGContextClip(ctx);
    radial(ctx, CGPointMake(0, 0), CASE_WINDOW_D / 2, CGPointMake(0, 0), CASE_HALO_R, h0, h1, h2);
    CGContextRestoreGState(ctx);
    CFRelease(h0); CFRelease(h1); CFRelease(h2);
    CGContextRestoreGState(ctx);   /* front clip */

    /* the glass, sitting 0.8 under the rim */
    CGContextSetFillColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(150, 70, 92, 1)));
    CGContextFillEllipseInRect(ctx, CGRectMake(-CASE_WINDOW_D / 2 - 0.35, -CASE_WINDOW_D / 2 - 0.35, CASE_WINDOW_D + 0.7, CASE_WINDOW_D + 0.7));
    CGContextSetFillColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(12, 14, 18, 1)));
    CGContextFillEllipseInRect(ctx, CGRectMake(-CASE_WINDOW_D / 2, -CASE_WINDOW_D / 2, CASE_WINDOW_D, CASE_WINDOW_D));

    /* The three buttons: teal domes in their holes, with one, two, three dimples. */
    for (int i = 0; i < 3; i++) {
        bool held = g_sim.case_held[i];
        CGFloat x = CASE_BUTTONS[i][0], y = CASE_BUTTONS[i][1], rc = CASE_BTN_CAP_D / 2 * (held ? 0.95 : 1);
        CGContextSetFillColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(176, 86, 110, 1)));
        CGContextFillEllipseInRect(ctx, CGRectMake(x - CASE_BTN_CAP_D / 2 - 0.5, y - CASE_BTN_CAP_D / 2 - 0.5, CASE_BTN_CAP_D + 1, CASE_BTN_CAP_D + 1));
        CGContextSaveGState(ctx);
        CGContextAddEllipseInRect(ctx, CGRectMake(x - rc, y - rc, 2 * rc, 2 * rc));
        CGContextClip(ctx);
        CGColorRef d0 = held ? rgb(40, 170, 158, 1) : rgb(120, 232, 220, 1),
                   d1 = held ? rgb(18, 128, 120, 1) : rgb(34, 194, 180, 1),
                   d2 = held ? rgb(8, 90, 84, 1) : rgb(16, 140, 130, 1);
        radial(ctx, CGPointMake(x - rc * 0.3, y + rc * 0.35), 0, CGPointMake(x, y), rc, d0, d1, d2);
        CFRelease(d0); CFRelease(d1); CFRelease(d2);
        CGContextRestoreGState(ctx);
        for (int d = 0; d <= i; d++) {
            CGFloat dx = x + (d - i / 2.0) * 1.35, dy = y + 0.25;
            CGContextSetFillColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(200, 255, 248, 0.45)));
            CGContextFillEllipseInRect(ctx, CGRectMake(dx - 0.42, dy - 0.52, 0.84, 0.84));
            CGContextSetFillColorWithColor(ctx, (CGColorRef)CFAutorelease(rgb(10, 100, 94, 1)));
            CGContextFillEllipseInRect(ctx, CGRectMake(dx - 0.42, dy - 0.42, 0.84, 0.84));
        }
    }
    CGContextRestoreGState(ctx);
    CFRelease(cream0); CFRelease(cream1); CFRelease(pink0); CFRelease(pink1);
    CGPathRelease(front);
    CGPathRelease(back);

    if (_img) {
        CGContextSaveGState(ctx);
        CGContextAddEllipseInRect(ctx, CGRectMake(c.x - r, c.y - r, 2 * r, 2 * r));
        CGContextClip(ctx);
        CGContextSetInterpolationQuality(ctx, _px >= 1 ? kCGInterpolationNone : kCGInterpolationHigh);
        /* Flipped view: draw the image upside down so it lands upright. */
        CGContextTranslateCTM(ctx, c.x - r, c.y + r);
        CGContextScaleCTM(ctx, 1, -1);
        CGContextDrawImage(ctx, CGRectMake(0, 0, 2 * r, 2 * r), _img);
        CGContextRestoreGState(ctx);
    }
}

/* Panel pixel under a point, and whether it's on the glass. */
- (bool)toPanel:(NSPoint)p x:(int *)x y:(int *)y
{
    NSPoint c = [self centre];
    CGFloat r = [self screenR];
    *x = (int)lround((p.x - (c.x - r)) / _px);
    *y = (int)lround((p.y - (c.y - r)) / _px);
    CGFloat dx = p.x - c.x, dy = p.y - c.y;
    return dx * dx + dy * dy <= r * r;
}

- (void)mouseDown:(NSEvent *)e
{
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    int x, y;
    if ([self onPlunger:true at:p]) {
        _onPwr = true;
        if (g_sim.powered_off) sim_main_power_on();
        sim_board_power_key(true);
    } else if ([self onPlunger:false at:p]) {
        _onBoot = true;
        sim_board_boot_key(true);
    } else if ([self caseAt:p] >= 0) {
        _onCase = [self caseAt:p];
        sim_board_case_button(_onCase, true);
    } else if ([self toPanel:p x:&x y:&y]) {
        _touching = true;
        sim_touch_set(true, x, y);
    } else {
        _dragging = true;
        [self.window performWindowDragWithEvent:e];
    }
    [self setNeedsDisplay:YES];
}

- (void)mouseDragged:(NSEvent *)e
{
    if (!_touching) return;
    int x, y;
    [self toPanel:[self convertPoint:e.locationInWindow fromView:nil] x:&x y:&y];
    sim_touch_set(true, x, y);   /* off the glass the finger keeps its last point inside */
}

- (void)mouseUp:(NSEvent *)e
{
    if (_touching) {
        int x, y;
        [self toPanel:[self convertPoint:e.locationInWindow fromView:nil] x:&x y:&y];
        sim_touch_set(false, x, y);
    }
    if (_onPwr) sim_board_power_key(false);
    if (_onBoot) sim_board_boot_key(false);
    if (_onCase >= 0) sim_board_case_button(_onCase, false);
    _onCase = -1;
    _touching = _onPwr = _onBoot = _dragging = false;
    [self setNeedsDisplay:YES];
}

/* A two-finger trackpad swipe is a finger dragged across the glass: it lands
 * where the pointer is (or the centre, off the glass), follows the fingers and
 * lifts when they do. Momentum after the lift is ignored. */
- (void)scrollWithEvent:(NSEvent *)e { [self scrollWheel:e]; }
- (void)scrollWheel:(NSEvent *)e
{
    if (!e.hasPreciseScrollingDeltas) return;        /* a mouse wheel */
    if (e.momentumPhase != NSEventPhaseNone) return;
    if (e.phase == NSEventPhaseBegan || (!_scrolling && e.phase == NSEventPhaseChanged)) {
        if (_touching) return;
        int x, y;
        NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
        if (![self toPanel:p x:&x y:&y]) { x = SIM_W / 2; y = SIM_H / 2; }
        _sx = x; _sy = y;
        _scrolling = true;
        sim_touch_set(true, x, y);
    }
    if (!_scrolling) return;
    /* Where the fingers went, whatever the scroll-direction setting. */
    CGFloat s = (e.isDirectionInvertedFromDevice ? 1 : -1) * 1.4 / _px;
    _sx += e.scrollingDeltaX * s;
    _sy += e.scrollingDeltaY * s;
    CGFloat dx = _sx - SIM_W / 2.0, dy = _sy - SIM_H / 2.0, d = hypot(dx, dy), lim = SIM_W / 2.0 - 2;
    if (d > lim) { _sx = SIM_W / 2.0 + dx / d * lim; _sy = SIM_H / 2.0 + dy / d * lim; }
    bool ended = e.phase == NSEventPhaseEnded || e.phase == NSEventPhaseCancelled;
    sim_touch_set(!ended, (int)lround(_sx), (int)lround(_sy));
    if (ended) _scrolling = false;
}

- (void)magnifyWithEvent:(NSEvent *)e
{
    static float scale = 1;
    if (e.phase == NSEventPhaseBegan) scale = 1;
    scale *= 1 + e.magnification;
    if (scale < 0.3f) scale = 0.3f;
    if (scale > 3) scale = 3;
    bool ended = e.phase == NSEventPhaseEnded || e.phase == NSEventPhaseCancelled;
    sim_touch_pinch(!ended, scale);
}

/* With a text field open, the keyboard types into it (Return sends it, Esc
 * leaves the keys to the shortcuts below, Cmd-V pastes); otherwise the keys
 * are shortcuts. */
- (BOOL)typeKey:(NSEvent *)e
{
    NSString *k = e.charactersIgnoringModifiers;
    unichar ch = k.length ? [k characterAtIndex:0] : 0;
    NSEventModifierFlags mods = e.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl);
    if (mods == NSEventModifierFlagCommand && [k isEqualToString:@"v"]) {
        NSString *clip = [NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString];
        return clip.length && sim_text_key(SIM_KEY_TEXT, clip.UTF8String);
    }
    if (mods || ch == 0x1b) return NO;
    switch (ch) {
    case NSDeleteCharacter:       return sim_text_key(SIM_KEY_BACKSPACE, NULL);
    case NSDeleteFunctionKey:     return sim_text_key(SIM_KEY_DELETE, NULL);
    case NSLeftArrowFunctionKey:  return sim_text_key(SIM_KEY_LEFT, NULL);
    case NSRightArrowFunctionKey: return sim_text_key(SIM_KEY_RIGHT, NULL);
    case '\r': case NSEnterCharacter: return sim_text_key(SIM_KEY_RETURN, NULL);
    }
    if (ch >= 0xF700 && ch <= 0xF8FF) return NO;   /* other function keys */
    NSString *t = e.characters;
    if (!t.length || [t characterAtIndex:0] < 0x20) return NO;
    return sim_text_key(SIM_KEY_TEXT, t.UTF8String);
}

- (void)keyDown:(NSEvent *)e
{
    if ([self typeKey:e]) { _typed = true; return; }
    if (e.isARepeat) return;
    NSString *k = e.charactersIgnoringModifiers;
    if ([k isEqualToString:@" "]) {
        g_sim.mic_level = g_sim.mic_level > 0 ? g_sim.mic_level : 0.5f;
        sim_board_boot_key(true);
    } else if (k.length == 1 && strchr("abcABC", [k characterAtIndex:0])) {
        sim_board_case_button(tolower([k characterAtIndex:0]) - 'a', true);
    } else if (e.modifierFlags & NSEventModifierFlagFunction && k.length == 1 &&
               [k characterAtIndex:0] >= NSUpArrowFunctionKey && [k characterAtIndex:0] <= NSRightArrowFunctionKey) {
        /* Arrow keys swipe the way the arrow points. */
        unichar a = [k characterAtIndex:0];
        int m = SIM_W / 2, x2 = m, y2 = m, x1 = m, y1 = m, d = 150;
        if (a == NSLeftArrowFunctionKey)  { x1 = m + d; x2 = m - d; }
        if (a == NSRightArrowFunctionKey) { x1 = m - d; x2 = m + d; }
        if (a == NSUpArrowFunctionKey)    { y1 = m + d; y2 = m - d; }
        if (a == NSDownArrowFunctionKey)  { y1 = m - d; y2 = m + d; }
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "sim.swipe=%d,%d,%d,%d,180", x1, y1, x2, y2);
        sim_command(cmd);
    } else if ([k isEqualToString:@"p"]) {
        char path[256];
        snprintf(path, sizeof(path), "muse-sim-%ld.png", (long)time(NULL));
        sim_display_shot(path);
    } else if ([k isEqualToString:@"1"]) {
        sim_main_set_scale(0);
    } else if ([k isEqualToString:@"2"]) {
        sim_main_set_scale(1);
    } else if ([k isEqualToString:@"3"]) {
        sim_main_set_scale(2);
    } else {
        [super keyDown:e];
    }
}

- (void)keyUp:(NSEvent *)e
{
    NSString *k = e.charactersIgnoringModifiers;
    if (_typed) { _typed = false; if (!g_sim.boot_held && !g_sim.case_held[0] && !g_sim.case_held[1] && !g_sim.case_held[2]) return; }
    if ([k isEqualToString:@" "]) sim_board_boot_key(false);
    else if (k.length == 1 && strchr("abcABC", [k characterAtIndex:0]))
        sim_board_case_button(tolower([k characterAtIndex:0]) - 'a', false);
}
@end

static MuseScreenWindow *s_win;
static MuseScreenView *s_view;

/* Points per panel pixel: 1x, the 1.75" panel at its real size on this Mac's
 * display, or 2x. */
static CGFloat scale_for(int mode)
{
    NSScreen *scr = s_win.screen ?: NSScreen.mainScreen;
    /* 1x and 2x shrink to fit the screen: the case is taller than the panel */
    CGFloat fit = (scr.visibleFrame.size.height - 24) / case_size(1).height;
    if (mode == 2) return fmin(2, fit);
    if (mode != 1) return fmin(1, fit);
    CGDirectDisplayID did = [scr.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
    CGSize mm = CGDisplayScreenSize(did);
    if (mm.width <= 0) return 1;
    CGFloat points_per_in = scr.frame.size.width / (mm.width / 25.4);
    return SIM_PANEL_DIAG_IN * points_per_in / SIM_W;
}

void sim_main_set_scale(int mode)
{
    if (!s_win) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        s_scale_mode = mode;
        CGFloat px = scale_for(mode);
        s_view.px = px;
        NSSize sz = case_size(px);
        NSRect f = s_win.frame;
        NSPoint mid = NSMakePoint(NSMidX(f), NSMidY(f));
        [s_win setFrame:NSMakeRect(mid.x - sz.width / 2, mid.y - sz.height / 2, sz.width, sz.height) display:YES];
        [s_win invalidateShadow];
        fprintf(stderr, "@scale %s: %.3f points a pixel\n", mode == 1 ? "actual size" : mode == 2 ? "2x" : "1x", px);
    });
}

/* The app's own rendering of a view to PNG (not a screen capture). */
void sim_view_png(NSView *v, const char *path)
{
    NSBitmapImageRep *rep = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
    [v cacheDisplayInRect:v.bounds toBitmapImageRep:rep];
    NSData *d = [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    bool ok = [d writeToFile:@(path) atomically:YES];
    fprintf(stderr, "%s %s\n", ok ? "@winshot" : "@winshot FAILED", path);
}

void sim_window_png(const char *path)
{
    if (!s_view) return;
    NSString *p = @(path);
    dispatch_async(dispatch_get_main_queue(), ^{ sim_view_png(s_view, p.UTF8String); });
}

@interface MuseAppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation MuseAppDelegate
- (void)applicationDidFinishLaunching:(NSNotification *)n
{
    NSRect vis = NSScreen.mainScreen.visibleFrame;
    CGFloat px0 = fmin(1, (vis.size.height - 24) / case_size(1).height);
    NSSize sz = case_size(px0);
    NSRect r = NSMakeRect(NSMidX(vis) - sz.width - 20, NSMidY(vis) - sz.height / 2, sz.width, sz.height);
    s_win = [[MuseScreenWindow alloc] initWithContentRect:r styleMask:NSWindowStyleMaskBorderless
                                                  backing:NSBackingStoreBuffered defer:NO];
    s_win.opaque = NO;
    s_win.backgroundColor = NSColor.clearColor;
    s_win.hasShadow = YES;
    s_win.title = @"Muse 1.75";
    s_win.acceptsMouseMovedEvents = YES;
    s_view = [[MuseScreenView alloc] initWithFrame:NSMakeRect(0, 0, sz.width, sz.height)];
    s_view.px = px0;
    [s_view setFrameSize:sz];
    s_win.contentView = s_view;
    [s_win makeKeyAndOrderFront:nil];
    [s_win makeFirstResponder:s_view];
    if (s_scale_mode) sim_main_set_scale(s_scale_mode);

    NSMenu *bar = [NSMenu new], *app = [NSMenu new];
    NSMenuItem *item = [NSMenuItem new];
    item.submenu = app;
    [bar addItem:item];
    [app addItemWithTitle:@"Control Panel" action:@selector(showPanel:) keyEquivalent:@","].target = self;
    [app addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
    NSApp.mainMenu = bar;

    [NSTimer scheduledTimerWithTimeInterval:1.0 / 60 repeats:YES block:^(NSTimer *t) {
        [s_view refresh];
        if (g_sim.quit) [NSApp terminate:nil];
    }];
    sim_panel_open();
    if (!getenv("MUSE_SIM_NO_ACTIVATE")) [NSApp activateIgnoringOtherApps:YES];
    fprintf(stderr, "@window up: %.0fx%.0f points, the case, borderless\n", sz.width, sz.height);
}

- (void)showPanel:(id)sender { sim_panel_open(); }
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)a { return NO; }
@end

/* ======================= startup ======================= */

static void usage(void)
{
    puts("muse_sim_175 [options]   Waveshare ESP32-S3-Touch-AMOLED-1.75 simulator\n"
         "  --headless            no window (also with SDL_VIDEODRIVER=dummy)\n"
         "  --script FILE         run console/sim lines from FILE (see sim.help)\n"
         "  --run-ms MS           quit after MS milliseconds\n"
         "  --shot PATH           save a PNG of the screen when quitting\n"
         "  --sd DIR              the microSD card's folder (default simulator/build-sim-data/sd)\n"
         "  --state DIR           NVS and saved networks (default simulator/build-sim-data/state)\n"
         "  --fresh               start with empty NVS (factory settings)\n"
         "  --scale 1|actual|2    window scale\n"
         "  --fast                no board-speed throttling of the panel link\n"
         "  --cpu X               slow LVGL's drawing X times (the S3's CPU)\n"
         "  --no-panel            no control panel window\n"
         "  --ble / --no-ble      Link's setup on the Mac's Bluetooth, so the Muse app can pair\n"
         "                        (default: on with a window, off headless; off, sim.ble=... drives it)\n"
         "  --no-calibrate        don't set aside the radios' share of the heap\n"
         "  --free-int KB         internal RAM free at calibration (default 13: ~21 KB idle, as the board)\n"
         "  --free-psram KB       PSRAM free at calibration (default 2850: ~590 KB with Maps open, as the board)\n"
         "  --largest BYTES       largest internal block once up (default 7680)\n"
         "Commands on stdin: sim.help");
}

static void mkdirs(const char *path)
{
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

int main(int argc, char **argv)
{
    s_argv = argv;
    setvbuf(stdout, NULL, _IOLBF, 0);
    bool headless = false, no_panel = false, fresh = false, calibrate = true;
    int ble = -1;   /* the Mac's Bluetooth for Link's GATT server: on with a window, off headless */
    const char *script = NULL, *shot = NULL;
    long run_ms = 0;
    double free_int = 13, free_psram = 2850;
    long largest = 7680;
    const char *dummy = getenv("SDL_VIDEODRIVER");
    if (dummy && !strcmp(dummy, "dummy")) headless = true;

    /* Defaults: a powered board on battery at 82 %, Wi-Fi in range, a card in. */
    g_sim.battery_pct = 82;
    g_sim.battery_present = true;
    g_sim.charge_enabled = true;
    g_sim.brightness = 255;
    g_sim.board_speed = true;
    g_sim.cpu_scale = 1;
    g_sim.wifi_radio = true;
    g_sim.net_online = true;
    g_sim.sd_inserted = true;
    g_sim.gps_mode = SIM_GPS_NONE;
    g_sim.gps_lat = 37.7749;   /* San Francisco, on the bayarea map pack (sim.pos= moves it) */
    g_sim.gps_lon = -122.4194;
    g_sim.gps_acc_m = 5;
    g_sim.gps_baud = 9600;
    g_sim.gps_sats = 9;
    g_sim.gps_replay_rate = 1;
    g_sim.agent_online = true;
    snprintf(g_sim.agent_reply, sizeof(g_sim.agent_reply),
             "This is the simulator's stand-in for Muse. Real replies need the board and your account.");
    snprintf(g_sim.sd_dir, sizeof(g_sim.sd_dir), "%s/build-sim-data/sd", MUSE_SIM_SIMULATOR_DIR);
    snprintf(g_sim.state_dir, sizeof(g_sim.state_dir), "%s/build-sim-data/state", MUSE_SIM_SIMULATOR_DIR);

    static const struct option opts[] = {
        { "headless", no_argument, NULL, 'H' }, { "script", required_argument, NULL, 's' },
        { "run-ms", required_argument, NULL, 'r' }, { "shot", required_argument, NULL, 'o' },
        { "sd", required_argument, NULL, 'd' }, { "state", required_argument, NULL, 't' },
        { "fresh", no_argument, NULL, 'F' }, { "scale", required_argument, NULL, 'S' },
        { "fast", no_argument, NULL, 'f' }, { "cpu", required_argument, NULL, 'c' },
        { "no-panel", no_argument, NULL, 'P' }, { "no-calibrate", no_argument, NULL, 'C' },
        { "free-int", required_argument, NULL, 'i' }, { "free-psram", required_argument, NULL, 'p' },
        { "largest", required_argument, NULL, 'l' }, { "help", no_argument, NULL, 'h' },
        { "ble", no_argument, NULL, 'B' }, { "no-ble", no_argument, NULL, 'N' }, { 0 }
    };
    int c;
    while ((c = getopt_long(argc, argv, "h", opts, NULL)) != -1) {
        switch (c) {
        case 'H': headless = true; break;
        case 's': script = optarg; break;
        case 'r': run_ms = atol(optarg); break;
        case 'o': shot = optarg; break;
        case 'd': snprintf(g_sim.sd_dir, sizeof(g_sim.sd_dir), "%s", optarg); break;
        case 't': snprintf(g_sim.state_dir, sizeof(g_sim.state_dir), "%s", optarg); break;
        case 'F': fresh = true; break;
        case 'S': s_scale_mode = !strcmp(optarg, "actual") ? 1 : atoi(optarg) == 2 ? 2 : 0; break;
        case 'f': g_sim.board_speed = false; break;
        case 'c': g_sim.cpu_scale = (float)atof(optarg); break;
        case 'P': no_panel = true; break;
        case 'C': calibrate = false; break;
        case 'i': free_int = atof(optarg); break;
        case 'p': free_psram = atof(optarg); break;
        case 'l': largest = atol(optarg); break;
        case 'B': ble = 1; break;
        case 'N': ble = 0; break;
        default: usage(); return c == 'h' ? 0 : 2;
        }
    }
    g_sim.headless = headless;
    sim_ble_set_enabled(ble < 0 ? !headless : ble);
    mkdirs(g_sim.state_dir);
    mkdirs(g_sim.sd_dir);
    if (fresh) {
        char p[1100];
        snprintf(p, sizeof(p), "%s/nvs.txt", g_sim.state_dir);
        unlink(p);
        snprintf(p, sizeof(p), "%s/wifi.txt", g_sim.state_dir);
        unlink(p);
        snprintf(p, sizeof(p), "%s/link_secrets.txt", g_sim.state_dir);
        unlink(p);
        snprintf(p, sizeof(p), "%s/link_aps.txt", g_sim.state_dir);
        unlink(p);
    }
    fprintf(stderr, "Muse 1.75 simulator: card %s, state %s%s\n", g_sim.sd_dir, g_sim.state_dir,
            headless ? ", headless" : "");

    sim_heap_configure(0, 0, (size_t)largest);
    sim_board_set_calibration((size_t)(free_int * 1024), (size_t)(free_psram * 1024), calibrate);
    sim_net_init();
    sim_hw_init();
    sim_gps_init();
    sim_wifi_set_aps_default();
    sim_wifi_init();
    sim_link_init();
    sim_board_boot();
    g_sim_stdin_quits = !script && !run_ms;
    sim_console_start();
    if (script) sim_script_run(script);

    if (headless) {
        int64_t until = run_ms ? sim_uptime_us() + run_ms * 1000 : INT64_MAX;
        while (!g_sim.quit && sim_uptime_us() < until) sim_sleep_us(20000);
        if (shot) sim_display_shot(shot);
        sim_print_status();
        fflush(stdout);
        _exit(0);
    }

    (void)no_panel;
    @autoreleasepool {
        NSApplication *app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        MuseAppDelegate *d = [MuseAppDelegate new];
        app.delegate = d;
        if (no_panel) setenv("MUSE_SIM_NO_PANEL", "1", 1);
        if (run_ms) {
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, run_ms * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
                if (shot) sim_display_shot(shot);
                _exit(0);
            });
        }
        [app run];
    }
    if (shot) sim_display_shot(shot);
    return 0;
}
