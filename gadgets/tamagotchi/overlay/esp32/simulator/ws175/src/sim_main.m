/*
 * Waveshare ESP32-S3-Touch-AMOLED-1.75 simulator: entry point and the round
 * screen window.
 *
 * The window is borderless and transparent: just the round 466 px panel in a
 * thin bezel, with the board's two side buttons (PWR above, BOOT below, where
 * the firmware's hints point). The mouse is a finger on the glass (press,
 * drag, long-press, swipe; one finger, as the CST9217 is driven), a trackpad
 * pinch is a two-finger pinch. Drag the bezel to move the window.
 *
 * Keys in the screen window: Space = hold BOOT (talk), P = save a PNG,
 * 1 / 2 / 3 = 1x / actual size / 2x, Cmd-, = the control panel, Cmd-Q quits.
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

void sim_hw_init(void);
void sim_gps_init(void);
void sim_wifi_init(void);
void sim_link_init(void);
void sim_net_init(void);
void sim_board_boot(void);
void sim_board_set_calibration(size_t int_free, size_t psram_free, bool on);
void sim_heap_configure(size_t int_total, size_t psram_total, size_t int_largest);
void sim_print_status(void);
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

#define BEZEL 16.0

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
    NSTrackingArea *_track;
}

- (instancetype)initWithFrame:(NSRect)f
{
    if ((self = [super initWithFrame:f])) {
        _rgba = malloc(SIM_W * SIM_H * 4);
        _px = 1;
        _seenFrame = UINT32_MAX;
        self.wantsLayer = YES;
        self.allowedTouchTypes = NSTouchTypeMaskIndirect;
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { return YES; }

- (NSPoint)centre { return NSMakePoint(NSMidX(self.bounds), NSMidY(self.bounds)); }
- (CGFloat)screenR { return SIM_W * _px / 2; }

/* The side buttons, as the board's: 40 degrees above (PWR) and below (BOOT) 3 o'clock. */
- (NSRect)buttonRect:(bool)pwr
{
    NSPoint c = [self centre];
    CGFloat r = [self screenR] + BEZEL, a = 40 * M_PI / 180;
    CGFloat x = c.x + r * cos(a) - 3, y = c.y + (pwr ? -1 : 1) * r * sin(a);
    return NSMakeRect(x, y - 14, 9, 28);
}

- (void)refresh
{
    uint32_t f = sim_display_frame_count();
    int b = g_sim.brightness;
    bool off = g_sim.panel_sleep || g_sim.powered_off;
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
    NSPoint c = [self centre];
    CGFloat r = [self screenR];
    /* Buttons, then the bezel over their inner ends, then the glass. */
    for (int i = 0; i < 2; i++) {
        bool held = i == 0 ? g_sim.pwr_held : g_sim.boot_held;
        [[NSColor colorWithWhite:held ? 0.55 : 0.32 alpha:1] setFill];
        [[NSBezierPath bezierPathWithRoundedRect:[self buttonRect:i == 0] xRadius:3 yRadius:3] fill];
    }
    NSRect outer = NSMakeRect(c.x - r - BEZEL, c.y - r - BEZEL, 2 * (r + BEZEL), 2 * (r + BEZEL));
    NSGradient *g = [[NSGradient alloc] initWithStartingColor:[NSColor colorWithWhite:0.30 alpha:1]
                                                  endingColor:[NSColor colorWithWhite:0.10 alpha:1]];
    [g drawInBezierPath:[NSBezierPath bezierPathWithOvalInRect:outer] angle:-90];
    [[NSColor blackColor] setFill];
    NSRect glass = NSMakeRect(c.x - r - 3, c.y - r - 3, 2 * r + 6, 2 * r + 6);
    [[NSBezierPath bezierPathWithOvalInRect:glass] fill];
    if (_img) {
        CGContextRef ctx = [NSGraphicsContext currentContext].CGContext;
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
    if (NSPointInRect(p, NSInsetRect([self buttonRect:true], -4, -4))) {
        _onPwr = true;
        if (g_sim.powered_off) sim_main_power_on();
        sim_board_power_key(true);
    } else if (NSPointInRect(p, NSInsetRect([self buttonRect:false], -4, -4))) {
        _onBoot = true;
        sim_board_boot_key(true);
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
    _touching = _onPwr = _onBoot = _dragging = false;
    [self setNeedsDisplay:YES];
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

- (void)keyDown:(NSEvent *)e
{
    if (e.isARepeat) return;
    NSString *k = e.charactersIgnoringModifiers;
    if ([k isEqualToString:@" "]) {
        g_sim.mic_level = g_sim.mic_level > 0 ? g_sim.mic_level : 0.5f;
        sim_board_boot_key(true);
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
    if ([e.charactersIgnoringModifiers isEqualToString:@" "]) sim_board_boot_key(false);
}
@end

static MuseScreenWindow *s_win;
static MuseScreenView *s_view;

/* Points per panel pixel: 1x, the 1.75" panel at its real size on this Mac's
 * display, or 2x. */
static CGFloat scale_for(int mode)
{
    if (mode == 2) return 2;
    if (mode != 1) return 1;
    NSScreen *scr = s_win.screen ?: NSScreen.mainScreen;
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
        CGFloat side = SIM_W * px + 2 * BEZEL + 16;
        NSRect f = s_win.frame;
        NSPoint mid = NSMakePoint(NSMidX(f), NSMidY(f));
        [s_win setFrame:NSMakeRect(mid.x - side / 2, mid.y - side / 2, side, side) display:YES];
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
    CGFloat side = SIM_W + 2 * BEZEL + 16;
    NSRect vis = NSScreen.mainScreen.visibleFrame;
    NSRect r = NSMakeRect(NSMidX(vis) - side - 20, NSMidY(vis) - side / 2, side, side);
    s_win = [[MuseScreenWindow alloc] initWithContentRect:r styleMask:NSWindowStyleMaskBorderless
                                                  backing:NSBackingStoreBuffered defer:NO];
    s_win.opaque = NO;
    s_win.backgroundColor = NSColor.clearColor;
    s_win.hasShadow = YES;
    s_win.title = @"Muse 1.75";
    s_win.acceptsMouseMovedEvents = YES;
    s_view = [[MuseScreenView alloc] initWithFrame:NSMakeRect(0, 0, side, side)];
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
    fprintf(stderr, "@window up: %.0fx%.0f points, round, borderless\n", side, side);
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
    g_sim.gps_lat = 43.4723;   /* Waterloo, where the map packs are */
    g_sim.gps_lon = -80.5449;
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
        { "largest", required_argument, NULL, 'l' }, { "help", no_argument, NULL, 'h' }, { 0 }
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
        default: usage(); return c == 'h' ? 0 : 2;
        }
    }
    g_sim.headless = headless;
    mkdirs(g_sim.state_dir);
    mkdirs(g_sim.sd_dir);
    if (fresh) {
        char p[1100];
        snprintf(p, sizeof(p), "%s/nvs.txt", g_sim.state_dir);
        unlink(p);
        snprintf(p, sizeof(p), "%s/wifi.txt", g_sim.state_dir);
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
