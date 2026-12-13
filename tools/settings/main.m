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
        [self label:@"экспериментальный"
                 at:NSMakeRect(430, y + 3, 180, 18)
               font:[NSFont systemFontOfSize:11 weight:NSFontWeightSemibold]
              color:[NSColor systemOrangeColor]];
    }
    return check;
}

- (void)buildUI {
    [self label:@"Папка игры Hearts of Iron IV (hoi4.app):"
             at:NSMakeRect(24, 20, 500, 20)
           font:[NSFont systemFontOfSize:13 weight:NSFontWeightSemibold]
          color:[NSColor labelColor]];

    self.gameField = [[NSTextField alloc] initWithFrame:NSMakeRect(24, 44, 520, 24)];
    self.gameField.font = [NSFont systemFontOfSize:13];
    self.gameField.placeholderString = @"/Applications/hoi4.app";
    [self addSubview:self.gameField];

    NSButton *choose = [[NSButton alloc] initWithFrame:NSMakeRect(552, 42, 130, 28)];
    choose.title = @"Выбрать…";
    choose.bezelStyle = NSBezelStyleRounded;
    choose.target = self;
    choose.action = @selector(chooseGame:);
    [self addSubview:choose];

    [self label:@"Путь к игре. Сохраняется как GAME_APP."
             at:NSMakeRect(24, 72, 600, 18)
           font:[NSFont systemFontOfSize:11]
          color:[NSColor secondaryLabelColor]];

    [self label:@"Патчи"
             at:NSMakeRect(24, 100, 300, 20)
           font:[NSFont systemFontOfSize:15 weight:NSFontWeightSemibold]
          color:[NSColor labelColor]];

    CGFloat y = 128;
    const CGFloat step = 54;

    [self toggleForKey:@"HOI4_SHIM_PATCH_WORKER"
                 title:@"Ускорение рабочих потоков"
           explanation:@"Убирает лишние блокировки между потоками — игра ровнее использует несколько ядер."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_PATCH_XCHG"
                 title:@"Быстрые атомарные операции"
           explanation:@"Заменяет медленные атомарные операции на быстрые — меньше простоев."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_ZLIB"
                 title:@"Быстрая распаковка (zlib-ng)"
           explanation:@"Быстрее распаковывает файлы игры (карты, сохранения)."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_MIMALLOC"
                 title:@"Быстрый менеджер памяти"
           explanation:@"Быстрее выделяет память — меньше рывков при загрузке."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_STAT"
                 title:@"Кэш проверок файлов"
           explanation:@"Запоминает проверки файлов игры — быстрее загрузка."
          experimental:NO
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_PATCH_RENDER"
                 title:@"Пропуск лишних кадров"
           explanation:@"Пропускает лишние кадры на высокой скорости — меньше нагрузки на видеочип."
          experimental:YES
                     y:y];
    y += step;
    [self toggleForKey:@"HOI4_SHIM_PATCH_PEACE"
                 title:@"Ускорение мирных конференций"
           explanation:@"Ускоряет мирные конференции, собирая данные за один проход."
          experimental:YES
                     y:y];

    [self label:@"Ядра процессора для игры"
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

    [self label:@"По умолчанию — число производительных ядер. Меньше ядер: тише и холоднее; больше: может не дать прироста."
             at:NSMakeRect(24, 562, 660, 18)
           font:[NSFont systemFontOfSize:11]
          color:[NSColor secondaryLabelColor]];

    NSButton *cancel = [[NSButton alloc] initWithFrame:NSMakeRect(470, 600, 100, 32)];
    cancel.title = @"Отмена";
    cancel.bezelStyle = NSBezelStyleRounded;
    cancel.target = self;
    cancel.action = @selector(cancel:);
    cancel.keyEquivalent = @"\033";
    [self addSubview:cancel];

    NSButton *save = [[NSButton alloc] initWithFrame:NSMakeRect(580, 600, 116, 32)];
    save.title = @"Сохранить";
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
    panel.message = @"Выберите hoi4.app";
    panel.prompt = @"Выбрать";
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
        alert.messageText = @"Не удалось сохранить настройки";
        alert.informativeText = error.localizedDescription ?: @"Неизвестная ошибка.";
        [alert runModal];
        return;
    }

    NSAlert *alert = [[NSAlert alloc] init];
    alert.alertStyle = NSAlertStyleInformational;
    alert.messageText = @"Настройки сохранены";
    alert.informativeText =
        @"Изменения применятся при следующем запуске игры через HOI4 Shim.";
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
    [appMenu addItemWithTitle:@"О программе HOI4 Shim Settings"
                      action:@selector(orderFrontStandardAboutPanel:)
               keyEquivalent:@""];
    [appMenu addItem:[NSMenuItem separatorItem]];
    [appMenu addItemWithTitle:@"Выйти" action:@selector(terminate:) keyEquivalent:@"q"];
    appMenuItem.submenu = appMenu;
    [NSApp setMainMenu:mainMenu];

    NSString *templatePath = [[NSBundle mainBundle] pathForResource:@"config" ofType:@"template"];
    HOI4Config *config = [[HOI4Config alloc] initWithPath:[HOI4Config defaultConfigPath]
                                            templatePath:templatePath];
    NSError *error = nil;
    if (![config load:&error]) {
        NSAlert *alert = [[NSAlert alloc] init];
        alert.alertStyle = NSAlertStyleWarning;
        alert.messageText = @"Не удалось открыть настройки";
        alert.informativeText = error.localizedDescription ?: @"Показаны значения по умолчанию.";
        [alert runModal];
    }

    self.window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, 720, 650)
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    self.window.title = @"Настройки HOI4 Shim";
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
