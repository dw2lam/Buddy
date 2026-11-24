/*
 * The control panel: the emulated board's hardware, beside the round screen.
 * Everything here is also a stdin command (sim.help); the panel follows
 * changes made either way four times a second.
 */
#import <AppKit/AppKit.h>
#import <MapKit/MapKit.h>

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "sim.h"

void sim_main_power_on(void);
void sim_print_status(void);
bool sim_sd_mounted(void);
extern bool g_sim_wifiloc_real;
static void refresh(void);

/* ---- small helpers: controls that run a block ---- */

@interface SimAction : NSObject
@property(copy) void (^block)(id sender);
- (void)fire:(id)sender;
@end
@implementation SimAction
- (void)fire:(id)sender { if (self.block) self.block(sender); }
@end

/* A button that reports press and release (PWR, BOOT, talk). */
@interface SimHoldButton : NSButton
@property(copy) void (^down)(void);
@property(copy) void (^up)(void);
@end
@implementation SimHoldButton
- (void)mouseDown:(NSEvent *)e
{
    self.highlighted = YES;
    if (self.down) self.down();
    NSEvent *ev;
    while ((ev = [self.window nextEventMatchingMask:NSEventMaskLeftMouseUp | NSEventMaskLeftMouseDragged])) {
        if (ev.type == NSEventTypeLeftMouseUp) break;
    }
    self.highlighted = NO;
    if (self.up) self.up();
}
@end

@interface SimFlipped : NSView
@end
@implementation SimFlipped
- (BOOL)isFlipped { return YES; }
@end

@interface SimMapDelegate : NSObject <MKMapViewDelegate>
@end
@implementation SimMapDelegate
- (MKOverlayRenderer *)mapView:(MKMapView *)m rendererForOverlay:(id<MKOverlay>)o
{
    MKPolylineRenderer *r = [[MKPolylineRenderer alloc] initWithPolyline:(MKPolyline *)o];
    r.strokeColor = NSColor.systemBlueColor;
    r.lineWidth = 3;
    return r;
}
@end

static NSPanel *s_panel;
static NSStackView *s_stack;
static NSMutableArray *s_keep;   /* targets, kept alive */
static NSTextField *s_fps, *s_mem, *s_bat, *s_pwr_state, *s_clock, *s_wifi_state, *s_sd_state, *s_gps_state, *s_audio,
    *s_cpu_l, *s_off_l, *s_roll_l, *s_pitch_l, *s_mic_l, *s_acc_l, *s_spd_l, *s_crs_l, *s_rspd_l, *s_lat, *s_lon,
    *s_reply, *s_route_l, *s_sd_path;
static NSSlider *s_bat_sl, *s_cpu_sl, *s_off_sl, *s_roll_sl, *s_pitch_sl, *s_mic_sl, *s_acc_sl, *s_spd_sl, *s_crs_sl, *s_rspd_sl;
static NSButton *s_usb_cb, *s_chg_cb, *s_batp_cb, *s_speed_cb, *s_spk_cb, *s_wifi_cb, *s_net_cb, *s_sd_cb, *s_agent_cb,
    *s_loop_cb, *s_poweron;
static NSPopUpButton *s_gps_pop, *s_baud_pop, *s_scale_pop, *s_loc_pop;
static NSLevelIndicator *s_spk_level;
static MKMapView *s_map;
static MKPointAnnotation *s_pin;
static SimMapDelegate *s_map_delegate;
static MKPolyline *s_route_line;
static char s_route_shown[1024];

static SimAction *act(void (^b)(id))
{
    SimAction *a = [SimAction new];
    a.block = b;
    [s_keep addObject:a];
    return a;
}

static NSTextField *label(NSString *s, CGFloat size, bool bold)
{
    NSTextField *t = [NSTextField labelWithString:s];
    t.font = bold ? [NSFont boldSystemFontOfSize:size] : [NSFont systemFontOfSize:size];
    t.lineBreakMode = NSLineBreakByTruncatingTail;
    return t;
}

static NSTextField *value_label(void)
{
    NSTextField *t = label(@"", 11, false);
    t.textColor = NSColor.secondaryLabelColor;
    t.font = [NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightRegular];
    return t;
}

static void add(NSView *v)
{
    [s_stack addArrangedSubview:v];
    [v.widthAnchor constraintLessThanOrEqualToConstant:360].active = YES;
}

static void section(NSString *title)
{
    NSTextField *t = label(title, 12, true);
    t.textColor = NSColor.labelColor;
    NSBox *line = [NSBox new];
    line.boxType = NSBoxSeparator;
    add(line);
    [line.widthAnchor constraintEqualToConstant:350].active = YES;
    add(t);
}

static NSStackView *row(NSArray<NSView *> *views)
{
    NSStackView *r = [NSStackView stackViewWithViews:views];
    r.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    r.spacing = 8;
    r.alignment = NSLayoutAttributeCenterY;
    add(r);
    return r;
}

static NSSlider *slider(double min, double max, double v, void (^b)(double))
{
    NSSlider *s = [NSSlider sliderWithValue:v minValue:min maxValue:max target:nil action:nil];
    SimAction *a = act(^(id sender) { b([(NSSlider *)sender doubleValue]); refresh(); });
    s.target = a;
    s.action = @selector(fire:);
    s.continuous = YES;
    [s.widthAnchor constraintEqualToConstant:170].active = YES;
    return s;
}

static NSButton *check(NSString *title, bool on, void (^b)(bool))
{
    NSButton *c = [NSButton checkboxWithTitle:title target:nil action:nil];
    c.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    SimAction *a = act(^(id sender) { b([(NSButton *)sender state] == NSControlStateValueOn); refresh(); });
    c.target = a;
    c.action = @selector(fire:);
    return c;
}

static NSButton *button(NSString *title, void (^b)(void))
{
    NSButton *btn = [NSButton buttonWithTitle:title target:nil action:nil];
    SimAction *a = act(^(id sender) { b(); refresh(); });
    btn.target = a;
    btn.action = @selector(fire:);
    btn.bezelStyle = NSBezelStyleRounded;
    return btn;
}

static SimHoldButton *hold(NSString *title, void (^down)(void), void (^up)(void))
{
    SimHoldButton *b = [SimHoldButton buttonWithTitle:title target:nil action:nil];
    b.bezelStyle = NSBezelStyleRounded;
    b.down = down;
    b.up = up;
    return b;
}

static NSPopUpButton *popup(NSArray<NSString *> *items, NSInteger sel, void (^b)(NSInteger))
{
    NSPopUpButton *p = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    [p addItemsWithTitles:items];
    [p selectItemAtIndex:sel];
    SimAction *a = act(^(id sender) { b([(NSPopUpButton *)sender indexOfSelectedItem]); refresh(); });
    p.target = a;
    p.action = @selector(fire:);
    return p;
}

static NSTextField *field(NSString *placeholder, CGFloat w, void (^enter)(NSString *))
{
    NSTextField *f = [NSTextField textFieldWithString:@""];
    f.placeholderString = placeholder;
    [f.widthAnchor constraintEqualToConstant:w].active = YES;
    SimAction *a = act(^(id sender) { enter([(NSTextField *)sender stringValue]); refresh(); });
    f.target = a;
    f.action = @selector(fire:);
    return f;
}

static void run_cmd(NSString *s)
{
    sim_command(s.UTF8String);
}

static NSString *choose_path(bool dirs)
{
    NSOpenPanel *o = [NSOpenPanel openPanel];
    o.canChooseDirectories = dirs;
    o.canChooseFiles = !dirs;
    o.allowsMultipleSelection = NO;
    return [o runModal] == NSModalResponseOK ? o.URL.path : nil;
}

/* ---- the panel ---- */

static void build(void)
{
    s_keep = [NSMutableArray array];
    NSRect scr = NSScreen.mainScreen.visibleFrame;
    s_panel = [[NSPanel alloc] initWithContentRect:NSMakeRect(NSMidX(scr) + 40, NSMinY(scr) + 40, 390, NSHeight(scr) - 80)
                                         styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                   NSWindowStyleMaskResizable | NSWindowStyleMaskUtilityWindow
                                           backing:NSBackingStoreBuffered defer:NO];
    s_panel.title = @"Waveshare 1.75 - board";
    s_panel.hidesOnDeactivate = NO;
    s_panel.floatingPanel = NO;
    s_panel.releasedWhenClosed = NO;

    NSScrollView *sv = [[NSScrollView alloc] initWithFrame:s_panel.contentView.bounds];
    sv.hasVerticalScroller = YES;
    sv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    SimFlipped *doc = [[SimFlipped alloc] initWithFrame:NSMakeRect(0, 0, 370, 100)];
    s_stack = [NSStackView new];
    s_stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    s_stack.alignment = NSLayoutAttributeLeading;
    s_stack.spacing = 6;
    s_stack.edgeInsets = NSEdgeInsetsMake(12, 14, 16, 14);
    s_stack.translatesAutoresizingMaskIntoConstraints = NO;
    [doc addSubview:s_stack];
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    sv.documentView = doc;
    [NSLayoutConstraint activateConstraints:@[
        [s_stack.topAnchor constraintEqualToAnchor:doc.topAnchor],
        [s_stack.leadingAnchor constraintEqualToAnchor:doc.leadingAnchor],
        [s_stack.trailingAnchor constraintEqualToAnchor:doc.trailingAnchor],
        [s_stack.bottomAnchor constraintEqualToAnchor:doc.bottomAnchor],
        [doc.widthAnchor constraintEqualToAnchor:sv.contentView.widthAnchor],
    ]];
    s_panel.contentView = sv;

    /* Screen */
    add(label(@"ESP32-S3-Touch-AMOLED-1.75 (simulated)", 13, true));
    s_fps = value_label();
    add(s_fps);
    s_speed_cb = check(@"Board speed: QSPI 80 MHz link, TE sync", g_sim.board_speed, ^(bool on) { g_sim.board_speed = on; });
    add(s_speed_cb);
    s_cpu_l = value_label();
    s_cpu_sl = slider(1, 40, g_sim.cpu_scale, ^(double v) { g_sim.cpu_scale = (float)v; });
    row(@[ label(@"CPU x", 11, false), s_cpu_sl, s_cpu_l ]);
    s_scale_pop = popup(@[ @"1x", @"Actual size (1.75\")", @"2x" ], 0, ^(NSInteger i) { sim_main_set_scale((int)i); });
    row(@[ label(@"Window", 11, false), s_scale_pop, button(@"Save PNG", ^{
              char p[1200];
              snprintf(p, sizeof(p), "%s/../shot-%ld.png", g_sim.state_dir, (long)time(NULL));
              sim_display_shot(p);
          }) ]);

    /* Memory */
    section(@"Memory (ESP32-S3: 8 MB PSRAM, internal SRAM)");
    s_mem = value_label();
    s_mem.lineBreakMode = NSLineBreakByWordWrapping;
    s_mem.maximumNumberOfLines = 4;
    add(s_mem);

    /* Power */
    section(@"Power (AXP2101)");
    s_bat = value_label();
    s_bat_sl = slider(0, 100, g_sim.battery_pct, ^(double v) { g_sim.battery_pct = (int)lround(v); });
    row(@[ label(@"Battery", 11, false), s_bat_sl, s_bat ]);
    s_usb_cb = check(@"USB plugged in", g_sim.usb, ^(bool on) { g_sim.usb = on; });
    s_chg_cb = check(@"Charging", g_sim.charge_enabled, ^(bool on) { g_sim.charge_enabled = on; });
    s_batp_cb = check(@"Battery fitted", g_sim.battery_present, ^(bool on) { g_sim.battery_present = on; });
    row(@[ s_usb_cb, s_chg_cb, s_batp_cb ]);
    SimHoldButton *pwr = hold(@"PWR", ^{ sim_board_power_key(true); }, ^{ sim_board_power_key(false); });
    SimHoldButton *boot = hold(@"BOOT (talk)", ^{ sim_board_boot_key(true); }, ^{ sim_board_boot_key(false); });
    s_poweron = button(@"Power on", ^{ sim_main_power_on(); });
    row(@[ pwr, boot, s_poweron ]);
    s_pwr_state = value_label();
    add(s_pwr_state);

    /* The case's three buttons on the header (A IO16, B IO17, C IO18). Click,
     * double/triple click or hold them like the real ones. */
    section(@"Case buttons (A, B, C)");
    row(@[ hold(@"A  (one dent)", ^{ sim_board_case_button(0, true); }, ^{ sim_board_case_button(0, false); }),
           hold(@"B  (two dents)", ^{ sim_board_case_button(1, true); }, ^{ sim_board_case_button(1, false); }),
           hold(@"C  (three dents)", ^{ sim_board_case_button(2, true); }, ^{ sim_board_case_button(2, false); }) ]);

    /* Motion */
    section(@"Motion (QMI8658)");
    s_roll_l = value_label();
    s_roll_sl = slider(-90, 90, g_sim.tilt_x_deg, ^(double v) { g_sim.tilt_x_deg = (float)v; });
    row(@[ label(@"Lean L/R", 11, false), s_roll_sl, s_roll_l ]);
    s_pitch_l = value_label();
    s_pitch_sl = slider(-90, 90, g_sim.tilt_y_deg, ^(double v) { g_sim.tilt_y_deg = (float)v; });
    row(@[ label(@"Tip back", 11, false), s_pitch_sl, s_pitch_l ]);
    row(@[ button(@"Shake", ^{ run_cmd(@"sim.shake"); }), button(@"Pick up", ^{ run_cmd(@"sim.nudge"); }),
           button(@"Level", ^{ g_sim.tilt_x_deg = g_sim.tilt_y_deg = 0; }) ]);

    /* Audio */
    section(@"Audio (ES8311 + mic)");
    s_mic_l = value_label();
    s_mic_sl = slider(0, 1, g_sim.mic_level, ^(double v) { g_sim.mic_level = (float)v; });
    row(@[ label(@"Mic hears", 11, false), s_mic_sl, s_mic_l ]);
    SimHoldButton *talk = hold(@"Hold to talk", ^{
        if (g_sim.mic_level <= 0) g_sim.mic_level = 0.5f;
        sim_board_boot_key(true);
    }, ^{ sim_board_boot_key(false); });
    s_spk_cb = check(@"Speaker out on the Mac", g_sim.speaker_out, ^(bool on) { g_sim.speaker_out = on; });
    row(@[ talk, s_spk_cb ]);
    s_spk_level = [NSLevelIndicator new];
    s_spk_level.levelIndicatorStyle = NSLevelIndicatorStyleContinuousCapacity;
    s_spk_level.maxValue = 1;
    [s_spk_level.widthAnchor constraintEqualToConstant:170].active = YES;
    s_audio = value_label();
    row(@[ label(@"Speaker", 11, false), s_spk_level, s_audio ]);

    /* Clock */
    section(@"Clock (RTC)");
    s_clock = value_label();
    add(s_clock);
    s_off_l = value_label();
    s_off_sl = slider(-12, 12, g_sim.rtc_offset_s / 3600.0, ^(double v) {
        g_sim.rtc_offset_s = (int64_t)lround(v * 4) * 900;   /* quarter hours */
    });
    row(@[ label(@"Offset h", 11, false), s_off_sl, s_off_l ]);
    NSTextField *tod = field(@"HH:MM", 70, ^(NSString *s) { run_cmd([@"sim.time=" stringByAppendingString:s]); });
    row(@[ label(@"Time of day", 11, false), tod, button(@"Real time", ^{ g_sim.rtc_offset_s = 0; }),
           button(@"Sync now", ^{ g_sim.rtc_synced = true; }) ]);

    /* Wi-Fi */
    section(@"Wi-Fi");
    s_wifi_cb = check(@"In range", g_sim.wifi_radio, ^(bool on) { run_cmd(on ? @"sim.wifi=1" : @"sim.wifi=0"); });
    s_net_cb = check(@"Internet", g_sim.net_online, ^(bool on) { g_sim.net_online = on; });
    row(@[ s_wifi_cb, s_net_cb ]);
    s_loc_pop = popup(@[ @"Wi-Fi location: board's position", @"Wi-Fi location: real BeaconDB" ], g_sim_wifiloc_real,
                      ^(NSInteger i) { g_sim_wifiloc_real = i == 1; });
    add(s_loc_pop);
    s_wifi_state = value_label();
    add(s_wifi_state);

    /* microSD */
    section(@"microSD");
    s_sd_cb = check(@"Card inserted", g_sim.sd_inserted, ^(bool on) { g_sim.sd_inserted = on; });
    row(@[ s_sd_cb, button(@"Choose folder...", ^{
              NSString *p = choose_path(true);
              if (p) run_cmd([@"sim.sddir=" stringByAppendingString:p]);
          }) ]);
    s_sd_path = value_label();
    s_sd_path.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [s_sd_path.widthAnchor constraintEqualToConstant:350].active = YES;
    add(s_sd_path);
    s_sd_state = value_label();
    add(s_sd_state);

    /* GPS */
    section(@"GPS module (UART1, GPIO17/18)");
    s_gps_pop = popup(@[ @"No module fitted", @"Fitted, no fix", @"Fix at the board's position", @"Replay a route" ],
                      g_sim.gps_mode, ^(NSInteger i) { g_sim.gps_mode = (sim_gps_mode_t)i; });
    s_baud_pop = popup(@[ @"9600", @"38400", @"57600", @"115200" ], 0, ^(NSInteger i) {
        static const int B[] = { 9600, 38400, 57600, 115200 };
        g_sim.gps_baud = B[i];
    });
    row(@[ s_gps_pop, s_baud_pop ]);
    s_map = [[MKMapView alloc] initWithFrame:NSMakeRect(0, 0, 350, 200)];
    [s_map.widthAnchor constraintEqualToConstant:350].active = YES;
    [s_map.heightAnchor constraintEqualToConstant:200].active = YES;
    s_map_delegate = [SimMapDelegate new];
    s_map.delegate = s_map_delegate;
    s_pin = [MKPointAnnotation new];
    s_pin.coordinate = CLLocationCoordinate2DMake(g_sim.gps_lat, g_sim.gps_lon);
    s_pin.title = @"Board";
    [s_map addAnnotation:s_pin];
    [s_map setRegion:MKCoordinateRegionMakeWithDistance(s_pin.coordinate, 3000, 3000) animated:NO];
    SimAction *click = act(^(id sender) {
        NSClickGestureRecognizer *g = sender;
        CLLocationCoordinate2D c = [s_map convertPoint:[g locationInView:s_map] toCoordinateFromView:s_map];
        g_sim.gps_lat = c.latitude;
        g_sim.gps_lon = c.longitude;
        refresh();
    });
    NSClickGestureRecognizer *cg = [[NSClickGestureRecognizer alloc] initWithTarget:click action:@selector(fire:)];
    [s_map addGestureRecognizer:cg];
    add(label(@"Click the map to move the board (GPS and Wi-Fi location)", 10, false));
    add(s_map);
    s_lat = field(@"lat", 100, ^(NSString *s) { g_sim.gps_lat = s.doubleValue; });
    s_lon = field(@"lon", 100, ^(NSString *s) { g_sim.gps_lon = s.doubleValue; });
    row(@[ s_lat, s_lon, button(@"Set", ^{
              g_sim.gps_lat = s_lat.doubleValue;
              g_sim.gps_lon = s_lon.doubleValue;
          }) ]);
    s_acc_l = value_label();
    s_acc_sl = slider(1, 100, g_sim.gps_acc_m, ^(double v) { g_sim.gps_acc_m = (float)v; });
    row(@[ label(@"Accuracy m", 11, false), s_acc_sl, s_acc_l ]);
    s_spd_l = value_label();
    s_spd_sl = slider(0, 40, g_sim.gps_speed_mps, ^(double v) { g_sim.gps_speed_mps = (float)v; });
    row(@[ label(@"Speed m/s", 11, false), s_spd_sl, s_spd_l ]);
    s_crs_l = value_label();
    s_crs_sl = slider(0, 359, g_sim.gps_course_deg, ^(double v) { g_sim.gps_course_deg = (float)v; });
    row(@[ label(@"Course", 11, false), s_crs_sl, s_crs_l ]);
    row(@[ button(@"Open route...", ^{
              NSString *p = choose_path(false);
              if (p) run_cmd([@"sim.replay=" stringByAppendingString:p]);
          }), button(@"Restart", ^{
              g_sim.gps_replay_pos = 0;
              g_sim.gps_replay_dist = 0;
          }), (s_loop_cb = check(@"Loop", g_sim.gps_replay_loop, ^(bool on) { g_sim.gps_replay_loop = on; })) ]);
    s_rspd_l = value_label();
    s_rspd_sl = slider(0, 40, g_sim.gps_replay_speed, ^(double v) { g_sim.gps_replay_speed = (float)v; });
    row(@[ label(@"Replay m/s", 11, false), s_rspd_sl, s_rspd_l ]);
    s_route_l = value_label();
    s_route_l.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [s_route_l.widthAnchor constraintEqualToConstant:350].active = YES;
    add(s_route_l);
    s_gps_state = value_label();
    add(s_gps_state);

    /* Muse */
    section(@"Muse (stand-in: no account, nothing sent)");
    s_agent_cb = check(@"Muse reachable", g_sim.agent_online, ^(bool on) { g_sim.agent_online = on; });
    add(s_agent_cb);
    s_reply = field(@"Reply text", 350, ^(NSString *s) { run_cmd([@"sim.reply=" stringByAppendingString:s]); });
    s_reply.stringValue = @(g_sim.agent_reply);
    add(s_reply);

    /* Console */
    section(@"Serial console");
    NSTextField *con = field(@">ui=apps, >app=Maps, sim.status ...", 350, ^(NSString *s) {
        if (!s.length) return;
        const char *line = s.UTF8String;
        if (!sim_command(line)) {
            sim_console_inject(line);
            sim_console_inject("\n");
        }
    });
    add(con);
    add(label(@"Answers print in the terminal the simulator runs in.", 10, false));

    [NSTimer scheduledTimerWithTimeInterval:0.25 repeats:YES block:^(NSTimer *t) { refresh(); }];
    refresh();
    fprintf(stderr, "@panel up: %lu rows\n", (unsigned long)s_stack.arrangedSubviews.count);
}

/* Sliders follow the state unless the mouse is on them. */
static void follow(NSSlider *s, double v)
{
    if (NSEvent.pressedMouseButtons == 0 && fabs(s.doubleValue - v) > 1e-3) s.doubleValue = v;
}

static void follow_check(NSButton *b, bool on)
{
    NSControlStateValue want = on ? NSControlStateValueOn : NSControlStateValueOff;
    if (b.state != want) b.state = want;
}

static void refresh(void)
{
    if (!s_panel) return;
    s_fps.stringValue = [NSString stringWithFormat:@"%.0f fps, last frame %.1f ms   panel %s, brightness %d/255",
                         g_sim.fps, g_sim.frame_ms, g_sim.powered_off ? "off" : g_sim.display_paused ? "paused" :
                         g_sim.panel_sleep ? "asleep" : "on", g_sim.brightness];
    follow_check(s_speed_cb, g_sim.board_speed);
    follow(s_cpu_sl, g_sim.cpu_scale);
    s_cpu_l.stringValue = [NSString stringWithFormat:@"%.1fx", g_sim.cpu_scale];

    sim_heap_stats_t m;
    sim_heap_stats(&m);
    s_mem.stringValue = [NSString stringWithFormat:
        @"Internal %zu KB free of %zu, largest %zu B, min %zu KB, fails %u\n"
         "PSRAM %zu KB free of %zu, min %zu KB, fails %u\n"
         "Set aside for radios/Link/chat: %zu KB internal, %zu KB PSRAM%s",
        m.int_free / 1024, m.int_total / 1024, m.int_largest, m.int_min / 1024, m.fails_int, m.psram_free / 1024,
        m.psram_total / 1024, m.psram_min / 1024, m.fails_psram, m.reserved_int / 1024, m.reserved_psram / 1024,
        g_sim.heap_calibrated ? "" : " (once up)"];

    follow(s_bat_sl, g_sim.battery_pct);
    s_bat.stringValue = [NSString stringWithFormat:@"%d %%", g_sim.battery_pct];
    follow_check(s_usb_cb, g_sim.usb);
    follow_check(s_chg_cb, g_sim.charge_enabled);
    follow_check(s_batp_cb, g_sim.battery_present);
    s_poweron.hidden = !g_sim.powered_off;
    char hw[256];
    void sim_hw_status(char *out, size_t cap);
    sim_hw_status(hw, sizeof(hw));
    s_pwr_state.stringValue = @(hw);

    follow(s_roll_sl, g_sim.tilt_x_deg);
    follow(s_pitch_sl, g_sim.tilt_y_deg);
    s_roll_l.stringValue = [NSString stringWithFormat:@"%.0f deg", g_sim.tilt_x_deg];
    s_pitch_l.stringValue = [NSString stringWithFormat:@"%.0f deg", g_sim.tilt_y_deg];

    follow(s_mic_sl, g_sim.mic_level);
    s_mic_l.stringValue = [NSString stringWithFormat:@"%.0f %%", g_sim.mic_level * 100];
    follow_check(s_spk_cb, g_sim.speaker_out);
    s_spk_level.doubleValue = fmin(1, g_sim.speaker_level);
    s_audio.stringValue = [NSString stringWithFormat:@"vol %d%s", g_sim.volume, g_sim.speaker_out ? "" : ", muted"];

    time_t t = sim_wall_time();
    struct tm lt;
    localtime_r(&t, &lt);
    char tb[64];
    strftime(tb, sizeof(tb), "%a %d %b %Y  %H:%M:%S", &lt);
    s_clock.stringValue = [NSString stringWithFormat:@"%s%s", tb, g_sim.rtc_synced ? "" : "   (not set: 1970 + uptime)"];
    follow(s_off_sl, g_sim.rtc_offset_s / 3600.0);
    s_off_l.stringValue = [NSString stringWithFormat:@"%+.2f h", g_sim.rtc_offset_s / 3600.0];

    follow_check(s_wifi_cb, g_sim.wifi_radio);
    follow_check(s_net_cb, g_sim.net_online);
    s_wifi_state.stringValue = [NSString stringWithFormat:@"Wi-Fi: %s", sim_wifi_state_name()];

    follow_check(s_sd_cb, g_sim.sd_inserted);
    s_sd_path.stringValue = @(g_sim.sd_dir);
    s_sd_state.stringValue = sim_sd_mounted() ? @"Mounted at /sdcard" : g_sim.sd_inserted ? @"Inserted (mounts within 5 s)" : @"No card";

    if ([s_gps_pop indexOfSelectedItem] != g_sim.gps_mode) [s_gps_pop selectItemAtIndex:g_sim.gps_mode];
    follow(s_acc_sl, g_sim.gps_acc_m);
    follow(s_spd_sl, g_sim.gps_speed_mps);
    follow(s_crs_sl, g_sim.gps_course_deg);
    follow(s_rspd_sl, g_sim.gps_replay_speed);
    follow_check(s_loop_cb, g_sim.gps_replay_loop);
    s_acc_l.stringValue = [NSString stringWithFormat:@"%.0f", g_sim.gps_acc_m];
    s_spd_l.stringValue = [NSString stringWithFormat:@"%.1f", g_sim.gps_speed_mps];
    s_crs_l.stringValue = [NSString stringWithFormat:@"%.0f", g_sim.gps_course_deg];
    s_rspd_l.stringValue = g_sim.gps_replay_speed > 0 ? [NSString stringWithFormat:@"%.1f", g_sim.gps_replay_speed] : @"1 pt/s";
    if (!s_lat.currentEditor) s_lat.stringValue = [NSString stringWithFormat:@"%.6f", g_sim.gps_lat];
    if (!s_lon.currentEditor) s_lon.stringValue = [NSString stringWithFormat:@"%.6f", g_sim.gps_lon];
    CLLocationCoordinate2D c = CLLocationCoordinate2DMake(g_sim.gps_lat, g_sim.gps_lon);
    if (fabs(s_pin.coordinate.latitude - c.latitude) > 1e-7 || fabs(s_pin.coordinate.longitude - c.longitude) > 1e-7) {
        s_pin.coordinate = c;
        MKMapRect vis = s_map.visibleMapRect;
        if (!MKMapRectContainsPoint(vis, MKMapPointForCoordinate(c))) [s_map setCenterCoordinate:c animated:YES];
    }
    s_route_l.stringValue = g_sim.gps_replay[0]
        ? [NSString stringWithFormat:@"%s: point %d of %d, %.0f m", g_sim.gps_replay, g_sim.gps_replay_pos + 1,
                                     g_sim.gps_replay_len, g_sim.gps_replay_dist]
        : @"No route loaded (a \"lat lon\" points file or an NMEA log)";
    if (strcmp(s_route_shown, g_sim.gps_replay)) {
        snprintf(s_route_shown, sizeof(s_route_shown), "%s", g_sim.gps_replay);
        if (s_route_line) [s_map removeOverlay:s_route_line];
        static double la[20000], lo[20000];
        int n = sim_gps_points(la, lo, 20000);
        if (n > 1) {
            CLLocationCoordinate2D *pts = malloc(sizeof(*pts) * (size_t)n);
            for (int i = 0; i < n; i++) pts[i] = CLLocationCoordinate2DMake(la[i], lo[i]);
            s_route_line = [MKPolyline polylineWithCoordinates:pts count:(NSUInteger)n];
            free(pts);
            [s_map addOverlay:s_route_line];
            [s_map setVisibleMapRect:s_route_line.boundingMapRect edgePadding:NSEdgeInsetsMake(20, 20, 20, 20) animated:NO];
        }
    }
    char g[256];
    sim_gps_status(g, sizeof(g));
    s_gps_state.stringValue = @(g);
    follow_check(s_agent_cb, g_sim.agent_online);
}

void sim_panel_open(void)
{
    if (g_sim.headless || !NSApp) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!s_panel) {
            if (getenv("MUSE_SIM_NO_PANEL")) {
                unsetenv("MUSE_SIM_NO_PANEL");   /* only the first, automatic opening */
                return;
            }
            build();
        }
        [s_panel orderFront:nil];
    });
}

void sim_view_png(NSView *v, const char *path);

void sim_panel_png(const char *path)
{
    if (g_sim.headless || !NSApp) return;
    NSString *p = @(path);
    dispatch_async(dispatch_get_main_queue(), ^{
        if (s_panel) sim_view_png(s_stack, p.UTF8String);
        fprintf(stderr, "@panel state: usb=%d charging=%d wifi=%d sd=%d gps_popup=%ld title0=%s\n",
                (int)s_usb_cb.state, (int)s_chg_cb.state, (int)s_wifi_cb.state, (int)s_sd_cb.state,
                (long)s_gps_pop.indexOfSelectedItem, s_gps_pop.titleOfSelectedItem.UTF8String);
    });
}

void sim_panel_refresh(void)
{
    if (g_sim.headless || !NSApp) return;
    dispatch_async(dispatch_get_main_queue(), ^{ refresh(); });
}
