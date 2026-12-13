//
//  HOI4Config.h
//  HOI4 Shim Settings
//
//  Reads and writes the launcher config used by packaging/launcher.sh:
//  ~/Library/Application Support/hoi4-shim/config
//
//  The file format is one KEY=VALUE per line; blank lines and lines starting
//  with '#' are comments.  Saving preserves every line the settings UI does
//  not own (unknown keys, comments, ordering) and keeps a .bak copy.
//

#import <Foundation/Foundation.h>

NS_ASSUME_NONNULL_BEGIN

extern NSString *const HOI4ConfigErrorDomain;

@interface HOI4Config : NSObject

/// ~/Library/Application Support/hoi4-shim/config
+ (NSString *)defaultConfigPath;

/// Best guess for the game bundle when GAME_APP is not set.
+ (NSString *)defaultGameAppPath;

/// Default worker limit: the performance-core count (same source as the shim).
+ (NSInteger)defaultCPUCount;

/// Upper bound for the CPU stepper: all logical CPUs on this Mac.
+ (NSInteger)maximumCPUCount;

@property (nonatomic, copy) NSString *path;

@property (nonatomic, copy) NSString *gameApp;
@property (nonatomic) BOOL render;
@property (nonatomic) BOOL peace;
@property (nonatomic) BOOL worker;
@property (nonatomic) BOOL xchg;
@property (nonatomic) BOOL zlib;
@property (nonatomic) BOOL mimalloc;
@property (nonatomic) BOOL stat;
@property (nonatomic) NSInteger cpus;

- (instancetype)initWithPath:(NSString *)path;
- (instancetype)initWithPath:(NSString *)path
                templatePath:(nullable NSString *)templatePath NS_DESIGNATED_INITIALIZER;
- (instancetype)init NS_UNAVAILABLE;

/// Reads the config, or the template when the config does not exist yet.
/// Missing keys keep the shim's built-in defaults.
- (BOOL)load:(NSError **)error;

/// Writes the values shown in the UI back, preserving all other lines.
/// The previous file is copied to <path>.bak first.
- (BOOL)save:(NSError **)error;

@end

NS_ASSUME_NONNULL_END
