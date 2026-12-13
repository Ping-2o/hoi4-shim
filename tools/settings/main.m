//
//  main.m
//  HOI4 Shim Settings
//
//  A small AppKit settings window for the hoi4-shim launcher config.
//  It never launches the game and never touches the game bundle.
//

#import <Cocoa/Cocoa.h>

#import "HOI4Config.h"

#pragma mark - Flipped container

// Top-down coordinates make the manual layout below easy to read.
@interface FlippedView : NSView
@end

@implementation FlippedView
- (BOOL)isFlipped {
    return YES;
}
@end

#pragma mark - Settings view

@interface SettingsView : FlippedView

@property (nonatomic, strong) HOI4Config *config;
@property (nonatomic, strong) NSTextField *gameField;
@property (nonatomic, strong) NSTextField *cpusField;
@property (nonatomic, strong) NSStepper *cpusStepper;
@property (nonatomic, strong) NSMutableDictionary<NSString *, NSButton *> *checks;

- (instancetype)initWithConfig:(HOI4Config *)config;
- (void)applyToConfig;

@end

@implementation SettingsView

- (instancetype)initWithConfig:(HOI4Config *)config {
    self = [super initWithFrame:NSMakeRect(0, 0, 720, 650)];
    if (self) {
        _config = config;
        _checks = [NSMutableDictionary dictionary];
        [self buildUI];
        [self loadValues];
    }
    return self;
}

- (NSTextField *)label:(NSString *)text
                    at:(NSRect)frame
                  font:(NSFont *)font
                 color:(NSColor *)color {
    NSTextField *field = [NSTextField labelWithString:text];
    field.frame = frame;
    field.font = font;
    field.textColor = color;
    field.lineBreakMode = NSLineBreakByTruncatingTail;
    [self addSubview:field];
    return field;
}

- (NSButton *)toggleForKey:(NSString *)key
                     title:(NSString *)title
               explanation:(NSString *)explanation
              experimental:(BOOL)experimental
                         y:(CGFloat)y {
    NSButton *check = [[NSButton alloc] initWithFrame:NSMakeRect(24, y, 400, 24)];
    [check setButtonType:NSButtonTypeSwitch];
    check.title = title;
    check.font = [NSFont systemFontOfSize:14];
    check.target = self;
    check.action = @selector(toggleChanged:);
    [self addSubview:check];
    self.checks[key] = check;

    [self label:explanation
             at:NSMakeRect(44, y + 26, 640, 18)
           font:[NSFont systemFontOfSize:11]
          color:[NSColor secondaryLabelColor]];

    if (experimental) {
        [self label:@"experimental"
                 at:NSMakeRect(430, y + 3, 180, 18)
               font:[NSFont systemFontOfSize:11 weight:NSFontWeightSemibold]
              color:[NSColor systemOrangeColor]];
    }
    return check;
}

- (void)buildUI {
    [self label:@"Hearts of Iron IV game folder (hoi4.app):"
             at:NSMakeRect(24, 20, 500, 20)
           font:[NSFont systemFontOfSize:13 weight:NSFontWeightSemibold]
          color:[NSColor labelColor]];

    self.gameField = [[NSTextField alloc] initWithFrame:NSMakeRect(24, 44, 520, 24)];
    self.gameField.font = [NSFont systemFontOfSize:13];
    self.gameField.placeholderString = @"/Applications/hoi4.app";
    [self addSubview:self.gameField];

    NSButton *choose = [[NSButton alloc] initWithFrame:NSMakeRect(552, 42, 130, 28)];
    choose.title = @"Choose…";
    choose.bezelStyle = NSBezelStyleRounded;
    choose.target = self;
    choose.action = @selector(chooseGame:);
    [self addSubview:choose];

    [self label:@"Path to the game. Saved as GAME_APP."
             at:NSMakeRect(24, 72, 600, 18)
           font:[NSFont systemFontOfSize:11]
          color:[NSColor secondaryLabelColor]];

    [self label:@"Patches"
             at:NSMakeRect(24, 100, 300, 20)
           font:[NSFont systemFontOfSize:15 weight:NSFontWeightSemibold]
          color:[NSColor labelColor]];

    CGFloat y = 128;
    const CGFloat step = 54;

    [self toggleForKey:@"HOI4_SHIM_PATCH_WORKER"
                 title:@"Worker thread speedup"
           explanation:@"Removes extra locks between threads - the game uses several cores more evenly."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_PATCH_XCHG"
                 title:@"Fast atomic operations"
           explanation:@"Replaces slow atomic operations with fast ones - less waiting."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_ZLIB"
                 title:@"Fast unpacking (zlib-ng)"
           explanation:@"Unpacks game files (maps, saves) faster."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_MIMALLOC"
                 title:@"Fast memory manager"
           explanation:@"Allocates memory faster - fewer stutters while loading."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_STAT"
                 title:@"File check cache"
           explanation:@"Remembers game file checks - faster loading."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_PATCH_RENDER"
                 title:@"Skip extra frames"
           explanation:@"Skips extra frames at high speed - less load on the graphics chip."
          experimental:YES
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_PATCH_PEACE"
                 title:@"Peace conference speedup"
           explanation:@"Speeds up peace conferences by gathering data in one pass."
          experimental:YES
                     y:y];

    [self label:@"CPU cores for the game"
             at:NSMakeRect(24, 510, 400, 20)
           font:[NSFont systemFontOfSize:13 weight:NSFontWeightSemibold]
          color:[NSColor labelColor]];

    NSNumberFormatter *formatter = [[NSNumberFormatter alloc] init];
    formatter.allowsFloats = NO;
    formatter.minimum = @1;
    formatter.maximum = @([HOI4Config maximumCPUCount]);

    self.cpusField = [[NSTextField alloc] initWithFrame:NSMakeRect(24, 534, 60, 24)];
    self.cpusField.alignment = NSTextAlignmentRight;
    self.cpusField.font = [NSFont systemFontOfSize:13];
    self.cpusField.formatter = formatter;
    self.cpusField.target = self;
    self.cpusField.action = @selector(cpuFieldChanged:);
    [self addSubview:self.cpusField];

    self.cpusStepper = [[NSStepper alloc] initWithFrame:NSMakeRect(90, 534, 20, 24)];
    self.cpusStepper.minValue = 1;
    self.cpusStepper.maxValue = [HOI4Config maximumCPUCount];
    self.cpusStepper.increment = 1;
    self.cpusStepper.valueWraps = NO;
    self.cpusStepper.target = self;
    self.cpusStepper.action = @selector(cpuStepperChanged:);
    [self addSubview:self.cpusStepper];

    [self label:@"Default: the number of performance cores. Fewer cores: quieter and cooler; more: may not help."
             at:NSMakeRect(24, 562, 660, 18)
           font:[NSFont systemFontOfSize:11]
          color:[NSColor secondaryLabelColor]];

    NSButton *cancel = [[NSButton alloc] initWithFrame:NSMakeRect(470, 600, 100, 32)];
    cancel.title = @"Cancel";
    cancel.bezelStyle = NSBezelStyleRounded;
    cancel.target = self;
    cancel.action = @selector(cancel:);
    cancel.keyEquivalent = @"\033";
    [self addSubview:cancel];

    NSButton *save = [[NSButton alloc] initWithFrame:NSMakeRect(580, 600, 116, 32)];
    save.title = @"Save";
    save.bezelStyle = NSBezelStyleRounded;
    save.target = self;
    save.action = @selector(save:);
    save.keyEquivalent = @"\r";
    [self addSubview:save];
}

- (void)loadValues {
    self.gameField.stringValue = self.config.gameApp ?: @"";
    self.cpusField.integerValue = self.config.cpus;
    self.cpusStepper.integerValue = self.config.cpus;

    self.checks[@"HOI4_SHIM_PATCH_WORKER"].state =
        self.config.worker ? NSControlStateValueOn : NSControlStateValueOff;
    self.checks[@"HOI4_SHIM_PATCH_XCHG"].state =
        self.config.xchg ? NSControlStateValueOn : NSControlStateValueOff;
    self.checks[@"HOI4_SHIM_ZLIB"].state =
        self.config.zlib ? NSControlStateValueOn : NSControlStateValueOff;
    self.checks[@"HOI4_SHIM_MIMALLOC"].state =
        self.config.mimalloc ? NSControlStateValueOn : NSControlStateValueOff;
    self.checks[@"HOI4_SHIM_STAT"].state =
        self.config.stat ? NSControlStateValueOn : NSControlStateValueOff;
    self.checks[@"HOI4_SHIM_PATCH_RENDER"].state =
        self.config.render ? NSControlStateValueOn : NSControlStateValueOff;
    self.checks[@"HOI4_SHIM_PATCH_PEACE"].state =
        self.config.peace ? NSControlStateValueOn : NSControlStateValueOff;
}

- (BOOL)isOn:(NSString *)key {
    return self.checks[key].state == NSControlStateValueOn;
}

- (void)applyToConfig {
    self.config.gameApp = [self.gameField.stringValue
        stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    self.config.worker = [self isOn:@"HOI4_SHIM_PATCH_WORKER"];
    self.config.xchg = [self isOn:@"HOI4_SHIM_PATCH_XCHG"];
    self.config.zlib = [self isOn:@"HOI4_SHIM_ZLIB"];
    self.config.mimalloc = [self isOn:@"HOI4_SHIM_MIMALLOC"];
    self.config.stat = [self isOn:@"HOI4_SHIM_STAT"];
    self.config.render = [self isOn:@"HOI4_SHIM_PATCH_RENDER"];
    self.config.peace = [self isOn:@"HOI4_SHIM_PATCH_PEACE"];
    self.config.cpus = MAX(1, self.cpusField.integerValue);
}

- (void)toggleChanged:(id)sender {
    // Nothing to do: values are read when the user saves.
    (void)sender;
}

- (void)cpuStepperChanged:(id)sender {
    self.cpusField.integerValue = self.cpusStepper.integerValue;
}

- (void)cpuFieldChanged:(id)sender {
    NSInteger value = self.cpusField.integerValue;
    value = MAX(1, MIN(value, [HOI4Config maximumCPUCount]));
    self.cpusField.integerValue = value;
    self.cpusStepper.integerValue = value;
}

- (void)chooseGame:(id)sender {
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = YES;
    panel.allowsMultipleSelection = NO;
    panel.treatsFilePackagesAsDirectories = NO;
    panel.message = @"Choose hoi4.app";
    panel.prompt = @"Choose";
    if ([panel runModal] == NSModalResponseOK && panel.URL)
        self.gameField.stringValue = panel.URL.path;
}

- (void)save:(id)sender {
    [self.window endEditingFor:nil];
    [self applyToConfig];

    NSError *error = nil;
    if (![self.config save:&error]) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.alertStyle = NSAlertStyleCritical;
        alert.messageText = @"Could not save settings";
        alert.informativeText = error.localizedDescription ?: @"Unknown error.";
        [alert runModal];
        return;
    }

    NSAlert *alert = [[NSAlert alloc] init];
    alert.alertStyle = NSAlertStyleInformational;
    alert.messageText = @"Settings saved";
    alert.informativeText =
        @"Changes apply the next time you launch the game through HOI4 Shim.";
    [alert runModal];
    [NSApp terminate:nil];
}

- (void)cancel:(id)sender {
    [NSApp terminate:nil];
}

@end

#pragma mark - App delegate

@interface AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@property (nonatomic, strong) NSWindow *window;
@end

@implementation AppDelegate

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    NSMenu *mainMenu = [[NSMenu alloc] init];
    NSMenuItem *appMenuItem = [[NSMenuItem alloc] init];
    [mainMenu addItem:appMenuItem];
    NSMenu *appMenu = [[NSMenu alloc] init];
    [appMenu addItemWithTitle:@"About HOI4 Shim Settings"
                      action:@selector(orderFrontStandardAboutPanel:)
               keyEquivalent:@""];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
    appMenuItem.submenu = appMenu;
    [NSApp setMainMenu:mainMenu];

    NSString *templatePath = [[NSBundle mainBundle] pathForResource:@"config" ofType:@"template"];
    HOI4Config *config = [[HOI4Config alloc] initWithPath:[HOI4Config defaultConfigPath]
                                            templatePath:templatePath];
    NSError *error = nil;
    if (![config load:&error]) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.alertStyle = NSAlertStyleWarning;
        alert.messageText = @"Could not open settings";
        alert.informativeText = error.localizedDescription ?: @"Showing default values.";
        [alert runModal];
    }

    self.window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 720, 650)
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    self.window.title = @"HOI4 Shim Settings";
    self.window.contentView = [[SettingsView alloc] initWithConfig:config];
    self.window.delegate = self;
    [self.window center];
    [self.window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
    return YES;
}

- (void)windowWillClose:(NSNotification *)notification {
    [NSApp terminate:nil];
}

@end

#pragma mark - main

int main(int argc, const char *argv[]) {
    (void)argc;
    (void)argv;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        AppDelegate *delegate = [[AppDelegate alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
