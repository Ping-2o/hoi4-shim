//
//  test_config.m
//  Round-trip test for the settings config reader/writer.
//
//  Run from the repository root: build/test_settings_config
//

#import <Foundation/Foundation.h>

#import "HOI4Config.h"

static int gFailures;

#define CHECK(cond, message)                                                     \
    do {                                                                         \
        if (cond) {                                                              \
            printf("ok: %s\n", message);                                          \
        } else {                                                                 \
            fprintf(stderr, "FAIL: %s (line %d)\n", message, __LINE__);           \
            gFailures++;                                                         \
        }                                                                        \
    } while (0)

static BOOL Contains(NSString *text, NSString *needle) {
    return [text rangeOfString:needle].location != NSNotFound;
}

int main(void) {
    @autoreleasepool {
        NSFileManager *fm = [NSFileManager defaultManager];
        NSString *tmp = [NSTemporaryDirectory()
            stringByAppendingPathComponent:[NSString stringWithFormat:@"hoi4-config-test-%@",
                                                                     [[NSUUID UUID] UUIDString]]];
        NSError *error = nil;
        if (![fm createDirectoryAtPath:tmp withIntermediateDirectories:YES attributes:nil error:&error]) {
            fprintf(stderr, "FAIL: cannot create temp dir: %s\n",
                    error.localizedDescription.UTF8String);
            return 1;
        }

        NSString *cfgPath = [tmp stringByAppendingPathComponent:@"config"];
        NSString *original =
            @"# top comment\n"
             "GAME_APP=\"/Applications/Hearts of Iron IV/hoi4.app\"\n"
             "UNKNOWN_KEY=keep-me\n"
             "\n"
             "# a comment between\n"
             "HOI4_SHIM_PATCH_WORKER=1\n"
             "HOI4_SHIM_CPUS=8   # my note\n"
             "HOI4_SHIM_PATCH_RENDER=0\n"
             "# HOI4_SHIM_ZLIB=0\n"
             "HOI4_SHIM_ZLIB=0\n"
             "HOI4_SHIM_FOO=9\n";
        CHECK([original writeToFile:cfgPath atomically:YES encoding:NSUTF8StringEncoding error:&error],
              "write sample config");

        HOI4Config *cfg = [[HOI4Config alloc] initWithPath:cfgPath];
        CHECK([cfg load:&error], "load sample config");
        CHECK([cfg.gameApp isEqualToString:@"/Applications/Hearts of Iron IV/hoi4.app"],
              "quoted GAME_APP is unquoted");
        CHECK(cfg.worker == YES, "worker=1 -> on");
        CHECK(cfg.zlib == NO, "zlib=0 -> off");
        CHECK(cfg.render == NO, "render=0 -> off");
        CHECK(cfg.stat == YES, "missing STAT keeps the default (on)");
        CHECK(cfg.cpus == 8, "CPUS parses with an inline comment");
        CHECK(cfg.cpus >= 1, "CPU default is positive");

        cfg.gameApp = @"/Volumes/Games/Hearts of Iron IV/hoi4.app";
        cfg.worker = NO;
        cfg.zlib = YES;
        cfg.render = YES;
        cfg.cpus = 4;
        CHECK([cfg save:&error], "save modified config");

        NSString *saved = [NSString stringWithContentsOfFile:cfgPath
                                                   encoding:NSUTF8StringEncoding
                                                      error:NULL];
        CHECK(Contains(saved, @"# top comment"), "top comment preserved");
        CHECK(Contains(saved, @"# a comment between"), "middle comment preserved");
        CHECK(Contains(saved, @"# HOI4_SHIM_ZLIB=0"), "commented key preserved as a comment");
        CHECK(Contains(saved, @"UNKNOWN_KEY=keep-me"), "unknown key preserved");
        CHECK(Contains(saved, @"HOI4_SHIM_FOO=9"), "unknown HOI4_SHIM key preserved");
        CHECK(Contains(saved, @"GAME_APP=/Volumes/Games/Hearts of Iron IV/hoi4.app"),
              "GAME_APP updated");
        CHECK(Contains(saved, @"HOI4_SHIM_PATCH_WORKER=0"), "worker updated to 0");
        CHECK(Contains(saved, @"HOI4_SHIM_ZLIB=1"), "zlib updated to 1");
        CHECK(Contains(saved, @"HOI4_SHIM_PATCH_RENDER=1"), "render updated to 1");
        CHECK(Contains(saved, @"HOI4_SHIM_CPUS=4   # my note"),
              "CPUS updated and its inline comment kept");

        HOI4Config *reread = [[HOI4Config alloc] initWithPath:cfgPath];
        CHECK([reread load:&error], "re-read saved config");
        CHECK([reread.gameApp isEqualToString:@"/Volumes/Games/Hearts of Iron IV/hoi4.app"],
              "re-read GAME_APP");
        CHECK(reread.worker == NO && reread.zlib == YES && reread.render == YES,
              "re-read toggles");
        CHECK(reread.cpus == 4, "re-read CPUS");
        CHECK(reread.stat == YES && reread.mimalloc == YES && reread.xchg == YES,
              "untouched keys keep their values");

        NSString *backupPath = [cfgPath stringByAppendingString:@".bak"];
        NSString *backup = [NSString stringWithContentsOfFile:backupPath
                                                     encoding:NSUTF8StringEncoding
                                                        error:NULL];
        CHECK([backup isEqualToString:original], ".bak holds the original file");

        // Missing config: created from the shipped template.
        NSString *freshDir = [tmp stringByAppendingPathComponent:@"fresh"];
        NSString *freshPath = [freshDir stringByAppendingPathComponent:@"config"];
        HOI4Config *fresh = [[HOI4Config alloc] initWithPath:freshPath
                                                templatePath:@"packaging/config"];
        CHECK([fresh load:&error], "load missing config from template");
        CHECK([fresh.gameApp isEqualToString:@"/Applications/hoi4.app"],
              "template GAME_APP parsed");
        CHECK(fresh.worker == YES && fresh.zlib == YES && fresh.stat == YES,
              "template defaults are on");
        CHECK(fresh.render == NO && fresh.peace == NO, "experimental defaults are off");
        fresh.render = YES;
        CHECK([fresh save:&error], "create config from template");
        CHECK([fm fileExistsAtPath:freshPath], "config file created");
        NSString *freshText = [NSString stringWithContentsOfFile:freshPath
                                                        encoding:NSUTF8StringEncoding
                                                           error:NULL];
        CHECK(Contains(freshText, @"# hoi4-shim launcher configuration"),
              "template comments kept");
        CHECK(Contains(freshText, @"HOI4_SHIM_PATCH_RENDER=1"),
              "new value written when the key was only a comment");
        CHECK(![fm fileExistsAtPath:[freshPath stringByAppendingString:@".bak"]],
              "no .bak for a first-time create");

        // CRLF files keep their line endings.
        NSString *crlfPath = [tmp stringByAppendingPathComponent:@"crlf-config"];
        NSString *crlf = @"# crlf\r\nUNKNOWN=yes\r\nHOI4_SHIM_STAT=0\r\n";
        CHECK([crlf writeToFile:crlfPath atomically:YES encoding:NSUTF8StringEncoding error:&error],
              "write CRLF config");
        HOI4Config *crlfCfg = [[HOI4Config alloc] initWithPath:crlfPath];
        CHECK([crlfCfg load:&error] && crlfCfg.stat == NO, "CRLF config loads");
        crlfCfg.stat = YES;
        CHECK([crlfCfg save:&error], "save CRLF config");
        NSString *crlfSaved = [NSString stringWithContentsOfFile:crlfPath
                                                       encoding:NSUTF8StringEncoding
                                                          error:NULL];
        CHECK(Contains(crlfSaved, @"\r\n") && Contains(crlfSaved, @"HOI4_SHIM_STAT=1"),
              "CRLF line endings kept");

        [fm removeItemAtPath:tmp error:NULL];
    }

    if (gFailures) {
        fprintf(stderr, "%d check(s) failed\n", gFailures);
        return 1;
    }
    printf("all config checks passed\n");
    return 0;
}
