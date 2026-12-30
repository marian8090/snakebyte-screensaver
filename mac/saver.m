/* Snake Byte screen saver for macOS. The game is c/snakebyte.c, an unmodified copy
 * from github.com/marian8090/snakebyte; it is included below and plays its demo.
 *
 * The game waits by blocking, so it has a thread of its own. There is one game per
 * process, however many views macOS makes (one per display, and the preview in System
 * Settings): each picture is handed to the main thread, where every view draws it in
 * its own size. When no view is running, the thread sleeps.
 */
#import <AudioToolbox/AudioToolbox.h>
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <ScreenSaver/ScreenSaver.h>
#include <os/lock.h>
#include <pthread.h>
#include <pwd.h>
#include <setjmp.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* The few SDL names the game uses. The only key it ever gets here is N. */

typedef int SDL_Keycode, SDL_Scancode, SDL_Event;
typedef struct { int x, y, w, h; } SDL_Rect;
#define SDL_max MAX
#define SDL_min MIN
enum {
    SDLK_ESCAPE = 27, SDLK_SPACE = ' ', SDLK_0 = '0', SDLK_4 = '4',
    SDLK_a = 'a', SDLK_c = 'c', SDLK_d = 'd', SDLK_m = 'm', SDLK_n = 'n', SDLK_q = 'q',
    SDLK_r = 'r', SDLK_s = 's', SDLK_v = 'v', SDLK_w = 'w',
    SDLK_UP = 0x100, SDLK_DOWN, SDLK_LEFT, SDLK_RIGHT, SDLK_F11, SDLK_PAUSE
};
enum {
    SDL_SCANCODE_0 = 1, SDL_SCANCODE_1, SDL_SCANCODE_4 = SDL_SCANCODE_1 + 3,
    SDL_SCANCODE_KP_0, SDL_SCANCODE_KP_1, SDL_SCANCODE_KP_4 = SDL_SCANCODE_KP_1 + 3
};

static void toggle_full_screen(void) {}
static void present(void);
static double now_ms(void);
static void lock_audio(void);
static void unlock_audio(void);

#define SNAKEBYTE_NO_SDL
#define SNAKEBYTE_SAVER
#define SNAKEBYTE_NO_MAIN
#include "c/snakebyte.c"

static double now_ms(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }

/* ------------------------------------------------------------------ */
/* Sound                                                               */

static os_unfair_lock sound_lock = OS_UNFAIR_LOCK_INIT;

static void lock_audio(void) { os_unfair_lock_lock(&sound_lock); }
static void unlock_audio(void) { os_unfair_lock_unlock(&sound_lock); }

static OSStatus fill_sound(void *user, AudioUnitRenderActionFlags *flags, const AudioTimeStamp *when,
                           UInt32 bus, UInt32 count, AudioBufferList *out)
{
    lock_audio();
    render_sound(out->mBuffers[0].mData, (int)count, RATE);
    unlock_audio();
    return noErr;
}

static AudioUnit open_speaker(void)
{
    AudioUnit unit = NULL;
    AudioComponentDescription d = {.componentType = kAudioUnitType_Output,
                                   .componentSubType = kAudioUnitSubType_DefaultOutput,
                                   .componentManufacturer = kAudioUnitManufacturer_Apple};
    AudioStreamBasicDescription f = {.mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM,
                                     .mFormatFlags = kAudioFormatFlagsNativeFloatPacked,
                                     .mFramesPerPacket = 1, .mChannelsPerFrame = 1, .mBitsPerChannel = 32,
                                     .mBytesPerFrame = sizeof(float), .mBytesPerPacket = sizeof(float)};
    AURenderCallbackStruct c = {.inputProc = fill_sound};
    AudioComponent component = AudioComponentFindNext(NULL, &d);
    if (!component || AudioComponentInstanceNew(component, &unit) != noErr) return NULL;
    if (AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) == noErr
        && AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &c, sizeof c) == noErr
        && AudioUnitInitialize(unit) == noErr) return unit;
    AudioComponentInstanceDispose(unit);
    return NULL;
}

/* Starting can take a while, so it has a queue of its own. The sound card is not
 * touched unless sound is switched on. */
static void switch_speaker(bool on)
{
    static dispatch_queue_t queue;
    static AudioUnit speaker;               /* these two belong to the queue */
    static bool speaker_on;
    if (!queue) queue = dispatch_queue_create("snakebyte.speaker", DISPATCH_QUEUE_SERIAL);
    lock_audio();
    audio = on;                             /* whether play() keeps any sound */
    if (!on) play_pos = playing.count = playing.tail = 0, play_left = 0;
    unlock_audio();
    dispatch_async(queue, ^{
        if (on == speaker_on) return;
        if (on && !speaker) speaker = open_speaker();
        if (!speaker) { NSLog(@"Snake Byte: no sound"); return; }
        speaker_on = on;
        if (on) AudioOutputUnitStart(speaker);
        else AudioOutputUnitStop(speaker);
    });
}

/* ------------------------------------------------------------------ */
/* The game's thread                                                   */

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_changed = PTHREAD_COND_INITIALIZER;
static bool running, held, fresh;           /* guarded by `gate`, as are these: */
static int wanted_view, skips;
static jmp_buf from_start;

/* The last picture, for the main thread */
static os_unfair_lock shot_lock = OS_UNFAIR_LOCK_INIT;
static uint32_t shot_dots[LINES][DOTS], shot_halo[GLOW_H][GLOW_W];
static int shot_view;
static bool shot_taken, shot_announced;

static void draw_views(void);

static void present(void)
{
    dirty = false;
    draw_dots();
    if (view & CRT) {
        draw_glow();
        memset(beam_old, false, sizeof beam_old);
    }
    os_unfair_lock_lock(&shot_lock);
    memcpy(shot_dots, rgb, sizeof rgb);
    memcpy(shot_halo, halo, sizeof halo);
    shot_view = view;
    shot_taken = true;
    bool announce = !shot_announced;
    shot_announced = true;
    os_unfair_lock_unlock(&shot_lock);
    if (announce) dispatch_async(dispatch_get_main_queue(), ^{ draw_views(); });
}

/* Wait up to `ms` for a key. May return early without one. This is where the game
 * is whenever it is not working, so here it also stops and starts again. */
static bool front_key(double ms, Key *k)
{
    double end = now_ms() + ms;
    bool pressed = false;
    pthread_mutex_lock(&gate);
    for (;;) {
        while (running && held && !fresh) pthread_cond_wait(&gate_changed, &gate);
        if (!running || fresh) {
            pthread_mutex_unlock(&gate);
            longjmp(from_start, 1);
        }
        if (view != wanted_view) {
            view = wanted_view;
            dirty = true;
            break;
        }
        if (skips) {
            skips--;
            *k = (Key){.sym = SDLK_n};
            pressed = true;
            break;
        }
        double left = end - now_ms();
        if (left <= 0) break;
        left = fmin(left, 1000);
        struct timespec t = {0, (long)(left * 1e6)};
        if (left >= 1000) t = (struct timespec){1, 0};
        pthread_cond_timedwait_relative_np(&gate_changed, &gate, &t);
    }
    pthread_mutex_unlock(&gate);
    return pressed;
}

static bool in_background(void) { return false; }

/* The high score of the desktop version. The game only reads it. In the sandbox of
 * the screen saver, NSHomeDirectory() would be another folder. */
static void settings_path(char *path, size_t size)
{
    struct passwd *user = getpwuid(getuid());
    snprintf(path, size, "%s/Library/Application Support/snakebyte/highscore", user ? user->pw_dir : "");
}

static void *play_game(void *unused)
{
    pthread_setname_np("Snake Byte");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    unpack_title();
    setjmp(from_start);                     /* front_key() comes back here for a new game */
    pthread_mutex_lock(&gate);
    while (!running) pthread_cond_wait(&gate_changed, &gate);
    fresh = false;
    skips = 0;
    int look = wanted_view;
    pthread_mutex_unlock(&gate);

    load_settings();
    view = look;
    demo_muted = false;                     /* see switch_speaker() */
    asking = ASK_NOTHING;
    turn_click = 0;
    rnd = (int)(time(NULL) % (time_t)(sizeof random_table - 1));
    play_forever();
    return NULL;
}

/* Tell the game what is wanted. Called on the main thread. */
static void direct_game(bool run, bool hold, int look)
{
    static bool started;
    pthread_mutex_lock(&gate);
    if (run && !running) {
        fresh = true;
        os_unfair_lock_lock(&shot_lock);
        shot_taken = false;
        os_unfair_lock_unlock(&shot_lock);
    }
    running = run;
    held = hold;
    wanted_view = look;
    pthread_cond_signal(&gate_changed);
    pthread_mutex_unlock(&gate);
    if (run && !started) {
        pthread_t thread;
        started = pthread_create(&thread, NULL, play_game, NULL) == 0;
        if (started) pthread_detach(thread);
    }
}

static void skip_to_next_level(void)
{
    pthread_mutex_lock(&gate);
    skips++;
    pthread_cond_signal(&gate_changed);
    pthread_mutex_unlock(&gate);
}

/* ------------------------------------------------------------------ */
/* Picture: the dots are a small texture, and the graphics chip does the */
/* rest. The shaders are those of the Mac version of the game.          */

static NSString *const shaders = @
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"constant float2 DOTS = float2(560, 192);\n"
"struct Column { int dot; uint weight[3]; };\n"
"vertex float4 corner(uint i [[vertex_id]]) {\n"
"    return float4(i == 1 ? 3 : -1, i == 2 ? 3 : -1, 0, 1);\n"
"}\n"
/* Exact dots; pixels that lie across an edge mix both sides by area. */
"fragment float4 plain(float4 at [[position]], texture2d<float> dots [[texture(0)]],\n"
"                      constant int2 &size [[buffer(0)]]) {\n"
"    constexpr sampler smooth(filter::linear, address::clamp_to_edge);\n"
"    float2 scale = float2(size) / DOTS, p = at.xy / scale, edge = floor(p + 0.5);\n"
"    return dots.sample(smooth, (edge + clamp((p - edge) * scale, -0.5, 0.5)) / DOTS);\n"
"}\n"
/* The same steps, with the same rounding, as draw_beam() and draw_crt(). */
"fragment float4 crt(float4 at [[position]], texture2d<float> dots [[texture(0)]],\n"
"                    texture2d<float> glow [[texture(1)]], constant int2 &size [[buffer(0)]],\n"
"                    constant Column *columns [[buffer(1)]], constant uchar *rows [[buffer(2)]]) {\n"
"    constexpr sampler smooth(filter::linear, address::clamp_to_edge);\n"
"    uint2 p = uint2(at.xy);\n"
"    constant Column &c = columns[p.x];\n"
"    uint y = (2 * p.y + 1) * 192 / (2 * uint(size.y));\n"
"    uint3 b = uint3(dots.read(uint2(c.dot, y)).rgb * 255 + 0.5), a = 0, d = 0;\n"
"    if (c.dot > 0) a = uint3(dots.read(uint2(c.dot - 1, y)).rgb * 255 + 0.5);\n"
"    if (c.dot < 559) d = uint3(dots.read(uint2(c.dot + 1, y)).rgb * 255 + 0.5);\n"
"    uint3 beam = all(a == b) && all(b == d) ? b\n"
"               : (a * c.weight[0] + b * c.weight[1] + d * c.weight[2]) >> 8;\n"
"    float3 lit = round(float3(beam) * rows[p.y] / 255) / 255;\n"
"    return float4(lit + glow.sample(smooth, at.xy / float2(size)).rgb, 1);\n"
"}\n";

static id<MTLDevice> gpu;
static id<MTLCommandQueue> gpu_queue;
static id<MTLRenderPipelineState> plain_look, crt_look;

static void open_gpu(void)
{
    if (gpu) return;
    NSError *error = nil;
    gpu = MTLCreateSystemDefaultDevice();
    gpu_queue = [gpu newCommandQueue];
    id<MTLLibrary> library = [gpu newLibraryWithSource:shaders options:nil error:&error];
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    d.vertexFunction = [library newFunctionWithName:@"corner"];
    d.fragmentFunction = [library newFunctionWithName:@"plain"];
    if (library) plain_look = [gpu newRenderPipelineStateWithDescriptor:d error:&error];
    d.fragmentFunction = [library newFunctionWithName:@"crt"];
    if (library) crt_look = [gpu newRenderPipelineStateWithDescriptor:d error:&error];
    if (!plain_look || !crt_look) NSLog(@"Snake Byte: cannot use Metal: %@", error);
}

static id<MTLTexture> small_texture(int w, int h)
{
    return [gpu newTextureWithDescriptor:
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:(NSUInteger)w height:(NSUInteger)h mipmapped:NO]];
}

/* ------------------------------------------------------------------ */
/* Settings                                                            */

static NSString *const VIEW = @"view", *const EXACT = @"exact", *const SOUND = @"sound", *const BLANK = @"blank";

static ScreenSaverDefaults *settings(void)
{
    static ScreenSaverDefaults *all;
    if (!all) {
        all = [ScreenSaverDefaults defaultsForModuleWithName:@"io.github.marian8090.snakebyte.saver"];
        [all registerDefaults:@{VIEW: @0, EXACT: @YES, SOUND: @NO, BLANK: @NO}];
    }
    return all;
}

/* ------------------------------------------------------------------ */
/* The view                                                            */

@interface SnakeByteSaverView : ScreenSaverView
@end

static NSHashTable<SnakeByteSaverView *> *active_views;     /* those that show the game */
static bool screens_asleep;

/* Follow the settings and the views there are. */
static void update_game(void);

@implementation SnakeByteSaverView {
    CAMetalLayer *picture;                  /* only as large as the picture */
    id<MTLTexture> dots_texture, glow_texture;
    id<MTLBuffer> crt_columns, crt_rows;
    id<MTLCommandBuffer> last_frame;
    int crt_w, crt_h;
    NSWindow *sheet;
    NSPopUpButton *view_menu;
    NSButton *exact_box, *sound_box, *blank_box;
}

- (instancetype)initWithFrame:(NSRect)frame isPreview:(BOOL)isPreview
{
    if (!(self = [super initWithFrame:frame isPreview:isPreview])) return nil;
    self.animationTimeInterval = 3600;      /* the game has its own clock */
    open_gpu();
    if (!active_views) active_views = [NSHashTable weakObjectsHashTable];

    picture = [CAMetalLayer layer];
    picture.device = gpu;
    picture.pixelFormat = MTLPixelFormatBGRA8Unorm;
    picture.maximumDrawableCount = 2;
    picture.opaque = YES;
    picture.hidden = YES;
    CGColorSpaceRef srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    picture.colorspace = srgb;
    CGColorSpaceRelease(srgb);
    CALayer *back = [CALayer layer];
    back.backgroundColor = NSColor.blackColor.CGColor;
    self.layer = back;
    self.wantsLayer = YES;
    [back addSublayer:picture];
    dots_texture = small_texture(DOTS, LINES);
    glow_texture = small_texture(GLOW_W, GLOW_H);

    /* Since macOS 14 the process often outlives the screen saver, and nobody calls
     * stopAnimation. Without this the game would go on unseen. */
    [NSDistributedNotificationCenter.defaultCenter addObserver:self selector:@selector(saverWillStop:)
                                                          name:@"com.apple.screensaver.willstop" object:nil];
    NSNotificationCenter *power = NSWorkspace.sharedWorkspace.notificationCenter;
    [power addObserver:self selector:@selector(screensDidSleep:) name:NSWorkspaceScreensDidSleepNotification object:nil];
    [power addObserver:self selector:@selector(screensDidWake:) name:NSWorkspaceScreensDidWakeNotification object:nil];
    return self;
}

/* The small one in System Settings. `isPreview` alone is not reliable: some versions
 * of macOS set it for the real screen saver as well. */
- (bool)small { return self.isPreview && self.bounds.size.width < 600; }

- (void)show
{
    [active_views addObject:self];
    update_game();
}

- (void)hide
{
    [active_views removeObject:self];
    update_game();
}

- (void)startAnimation
{
    [super startAnimation];
    screens_asleep = false;
    [settings() synchronize];               /* perhaps changed by System Settings */
    [self show];
}

- (void)stopAnimation
{
    [super stopAnimation];
    [self hide];
}

- (void)animateOneFrame {}

- (void)saverWillStop:(NSNotification *)n { if (!self.small) [self hide]; }
- (void)screensDidSleep:(NSNotification *)n { screens_asleep = true; update_game(); }
- (void)screensDidWake:(NSNotification *)n { screens_asleep = false; update_game(); }

- (void)viewDidMoveToWindow
{
    [super viewDidMoveToWindow];
    if (!self.window) [self hide];
    else if (self.animating) [self show];
}

- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    [self drawPicture];
}

- (void)viewDidChangeBackingProperties
{
    [super viewDidChangeBackingProperties];
    [self drawPicture];
}

/* V and N, as in the Omarchy version, if macOS lets them through. */
- (void)keyDown:(NSEvent *)e
{
    static const int next[4] = {CRT, COLOR | CRT, COLOR, 0};
    NSString *key = e.charactersIgnoringModifiers.lowercaseString;
    bool v = [key isEqualToString:@"v"], n = [key isEqualToString:@"n"];
    if (!(v || n) || e.modifierFlags & (NSEventModifierFlagCommand | NSEventModifierFlagControl)) {
        [super keyDown:e];
    } else if (n && !e.ARepeat) {
        skip_to_next_level();
    } else if (v && !e.ARepeat) {
        [settings() setInteger:next[[settings() integerForKey:VIEW] & 3] forKey:VIEW];
        [settings() synchronize];
        update_game();
    }
}

/* ----- drawing */

- (bool)blackedOut
{
    if (self.small || ![settings() boolForKey:BLANK]) return false;
    NSScreen *here = self.window.screen;
    return here && !NSEqualRects(here.frame, NSScreen.screens.firstObject.frame);
}

- (void)drawPicture
{
    os_unfair_lock_lock(&shot_lock);
    bool ready = shot_taken;
    os_unfair_lock_unlock(&shot_lock);
    NSSize all = [self convertSizeToBacking:self.bounds.size];
    double scale = self.window.backingScaleFactor ?: 1;
    SDL_Rect r = picture_rect((int)all.width, (int)all.height, !self.small && [settings() boolForKey:EXACT]);
    bool show = ready && plain_look && crt_look && r.w > 0 && r.h > 0
        && [active_views containsObject:self] && !self.blackedOut;

    [CATransaction begin];
    CATransaction.disableActions = YES;
    picture.hidden = !show;
    if (show) {
        CGRect place = CGRectMake(r.x / scale, (all.height - r.y - r.h) / scale, r.w / scale, r.h / scale);
        if (!CGRectEqualToRect(picture.frame, place) || picture.contentsScale != scale) {
            picture.contentsScale = scale;
            picture.frame = place;
            picture.drawableSize = CGSizeMake(r.w, r.h);
        }
        @autoreleasepool {
            id<CAMetalDrawable> drawable = [picture nextDrawable];
            if (drawable) {
                id<MTLCommandBuffer> frame = [self drawInto:drawable.texture];
                [frame presentDrawable:drawable];
                [frame commit];
            }
        }
    }
    [CATransaction commit];
}

/* Draw the last picture, filling `target`. */
- (id<MTLCommandBuffer>)drawInto:(id<MTLTexture>)target
{
    int size[2] = {(int)target.width, (int)target.height};
    [last_frame waitUntilCompleted];        /* it reads the same textures; long done as a rule */
    os_unfair_lock_lock(&shot_lock);
    bool crt = (shot_view & CRT) && size[0] >= DOTS && size[0] <= MAX_W && size[1] >= LINES;
    [dots_texture replaceRegion:MTLRegionMake2D(0, 0, DOTS, LINES) mipmapLevel:0
                      withBytes:shot_dots bytesPerRow:sizeof shot_dots[0]];
    if (crt) [glow_texture replaceRegion:MTLRegionMake2D(0, 0, GLOW_W, GLOW_H) mipmapLevel:0
                               withBytes:shot_halo bytesPerRow:sizeof shot_halo[0]];
    os_unfair_lock_unlock(&shot_lock);
    if (crt && (crt_w != size[0] || crt_h != size[1])) {
        crt_w = size[0];
        crt_h = size[1];
        mix_columns(crt_w);
        crt_columns = [gpu newBufferWithBytes:column length:sizeof column[0] * (size_t)crt_w options:0];
        crt_rows = [gpu newBufferWithLength:(NSUInteger)crt_h options:0];
        for (int y = 0; y < crt_h; y++) ((uint8_t *)crt_rows.contents)[y] = (uint8_t)(255 * beam_light(y, crt_h));
    }

    MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLCommandBuffer> frame = [gpu_queue commandBuffer];
    id<MTLRenderCommandEncoder> e = [frame renderCommandEncoderWithDescriptor:pass];
    [e setRenderPipelineState:crt ? crt_look : plain_look];
    [e setFragmentTexture:dots_texture atIndex:0];
    [e setFragmentBytes:size length:sizeof size atIndex:0];
    if (crt) {
        [e setFragmentTexture:glow_texture atIndex:1];
        [e setFragmentBuffer:crt_columns offset:0 atIndex:1];
        [e setFragmentBuffer:crt_rows offset:0 atIndex:2];
    }
    [e drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [e endEncoding];
    return last_frame = frame;
}

/* ----- the Options sheet */

- (BOOL)hasConfigureSheet { return YES; }

- (NSWindow *)configureSheet
{
    if (!sheet) {
        view_menu = [NSPopUpButton new];
        NSArray *names = @[@"Green", @"Green CRT", @"Color", @"Color CRT"];
        const int views[4] = {0, CRT, COLOR, COLOR | CRT};
        for (int i = 0; i < 4; i++) {
            [view_menu addItemWithTitle:names[(NSUInteger)i]];
            view_menu.lastItem.tag = views[i];
        }
        exact_box = [NSButton checkboxWithTitle:@"Pixel-perfect scaling (off: larger, exactly 5:4, smoothed)" target:nil action:nil];
        sound_box = [NSButton checkboxWithTitle:@"Sound" target:nil action:nil];
        blank_box = [NSButton checkboxWithTitle:@"Play on the main display only, black out the others" target:nil action:nil];
        NSStackView *mode = [NSStackView stackViewWithViews:@[[NSTextField labelWithString:@"Video mode:"], view_menu]];
        NSButton *cancel = [NSButton buttonWithTitle:@"Cancel" target:self action:@selector(closeSheet:)];
        NSButton *ok = [NSButton buttonWithTitle:@"OK" target:self action:@selector(saveSheet:)];
        cancel.keyEquivalent = @"\e";
        ok.keyEquivalent = @"\r";
        NSStackView *buttons = [NSStackView stackViewWithViews:@[[NSView new], cancel, ok]];    /* pushed to the right */
        NSStackView *form = [NSStackView stackViewWithViews:@[mode, exact_box, sound_box, blank_box, buttons]];
        form.orientation = NSUserInterfaceLayoutOrientationVertical;
        form.alignment = NSLayoutAttributeLeading;
        form.spacing = 10;
        [form setCustomSpacing:20 afterView:blank_box];
        form.translatesAutoresizingMaskIntoConstraints = NO;
        NSView *content = [NSView new];
        [content addSubview:form];
        [NSLayoutConstraint activateConstraints:@[
            [buttons.widthAnchor constraintEqualToAnchor:form.widthAnchor],
            [form.widthAnchor constraintGreaterThanOrEqualToAnchor:exact_box.widthAnchor],
            [form.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:20],
            [form.trailingAnchor constraintEqualToAnchor:content.trailingAnchor constant:-20],
            [form.topAnchor constraintEqualToAnchor:content.topAnchor constant:20],
            [form.bottomAnchor constraintEqualToAnchor:content.bottomAnchor constant:-20]]];
        sheet = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 100, 100) styleMask:NSWindowStyleMaskTitled
                                              backing:NSBackingStoreBuffered defer:YES];
        sheet.releasedWhenClosed = NO;
        sheet.title = @"Snake Byte";
        sheet.contentView = content;
        [sheet setContentSize:content.fittingSize];
    }
    [settings() synchronize];
    [view_menu selectItemWithTag:[settings() integerForKey:VIEW] & 3];
    exact_box.state = [settings() boolForKey:EXACT];
    sound_box.state = [settings() boolForKey:SOUND];
    blank_box.state = [settings() boolForKey:BLANK];
    return sheet;
}

- (void)saveSheet:(id)sender
{
    [settings() setInteger:view_menu.selectedTag forKey:VIEW];
    [settings() setBool:exact_box.state forKey:EXACT];
    [settings() setBool:sound_box.state forKey:SOUND];
    [settings() setBool:blank_box.state forKey:BLANK];
    [settings() synchronize];
    [self closeSheet:sender];
    update_game();
}

- (void)closeSheet:(id)sender
{
    if (sheet.sheetParent) [sheet.sheetParent endSheet:sheet];
    else [sheet close];
}
@end

static void draw_views(void)
{
    os_unfair_lock_lock(&shot_lock);
    shot_announced = false;
    os_unfair_lock_unlock(&shot_lock);
    for (SnakeByteSaverView *v in active_views.allObjects) [v drawPicture];
}

static void update_game(void)
{
    bool run = false, loud = false;
    for (SnakeByteSaverView *v in active_views.allObjects) {
        run = true;
        loud |= !v.small;                   /* the preview is silent */
    }
    direct_game(run, screens_asleep, (int)[settings() integerForKey:VIEW] & 3);
    switch_speaker(run && loud && !screens_asleep && [settings() boolForKey:SOUND]);
    for (SnakeByteSaverView *v in active_views.allObjects) [v drawPicture];
}
