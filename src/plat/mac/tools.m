/* Child processes get an argument array. Paths and search text never enter a shell. */
#import "browser.h"
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

static NSString *tool(NSString *name) {
    NSFileManager *fm = NSFileManager.defaultManager;
    for (NSString *base in @[NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent,
                            @"/opt/homebrew/bin", @"/usr/local/bin", @"/usr/bin", @"/Applications/mpv.app/Contents/MacOS"]) {
        NSString *path = [base stringByAppendingPathComponent:name];
        if ([fm isExecutableFileAtPath:path]) return path;
    }
    return nil;
}
static NSError *failure(NSString *text) {
    return [NSError errorWithDomain:@"Conqueror" code:1 userInfo:@{NSLocalizedDescriptionKey:text}];
}
static NSTask *launch(NSString *exe, NSArray *args, NSPipe *output, NSError **error) {
    NSTask *task = [NSTask new];
    task.executableURL = [NSURL fileURLWithPath:exe];
    task.arguments = args;
    task.standardInput = NSFileHandle.fileHandleWithNullDevice;
    task.standardOutput = output ?: NSFileHandle.fileHandleWithNullDevice;
    task.standardError = NSFileHandle.fileHandleWithNullDevice;
    return [task launchAndReturnError:error] ? task : nil;
}

NSArray *cqSearch(NSString *root, NSString *text, BOOL contents, BOOL hidden, NSError **error) {
    NSMutableOrderedSet *results = [NSMutableOrderedSet orderedSet];
    NSString *exe = tool(contents ? @"rg" : @"mdfind");
    if (contents && !exe) {
        *error = failure(@"Install ripgrep to search inside files.");
        return nil;
    }
    if (exe) {
        NSMutableArray *args = contents ? [@[@"--no-config", @"--fixed-strings", @"-il0", @"--no-ignore"] mutableCopy]
                                        : [@[@"-0", @"-onlyin", root, @"-name"] mutableCopy];
        if (contents) {
            if (hidden) [args addObject:@"--hidden"];
            [args addObjectsFromArray:@[@"--", text, root]];
        } else [args addObject:text];
        NSPipe *pipe = [NSPipe pipe];
        NSError *problem = nil;
        NSTask *task = [text hasPrefix:@"-"] && !contents ? nil : launch(exe, args, pipe, &problem);
        if (task) {
            NSData *data = [pipe.fileHandleForReading readDataToEndOfFile];
            [task waitUntilExit];
            NSString *list = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
            NSString *prefix = [root isEqual:@"/"] ? root : [root stringByAppendingString:@"/"];
            for (NSString *path in [list componentsSeparatedByString:@"\0"]) {
                if (![path hasPrefix:prefix] || (!hidden && [path containsString:@"/."])) continue;
                if (contents || [path.lastPathComponent localizedCaseInsensitiveContainsString:text])
                    [results addObject:path];
            }
            if (contents && task.terminationStatus > 1) problem = failure(@"Cannot search all the files in this folder.");
        }
        if (contents && problem) { *error = problem; return nil; }
    }
    /* Spotlight can omit files on an unindexed volume or in a new folder. */
    if (!contents) {
        NSDirectoryEnumerationOptions opts = hidden ? 0 : NSDirectoryEnumerationSkipsHiddenFiles;
        NSDirectoryEnumerator *walk = [NSFileManager.defaultManager enumeratorAtURL:[NSURL fileURLWithPath:root]
            includingPropertiesForKeys:@[] options:opts errorHandler:^BOOL(NSURL *url, NSError *e) { return YES; }];
        for (NSURL *u in walk)
            if ([u.lastPathComponent localizedCaseInsensitiveContainsString:text]) [results addObject:u.path];
    }
    return results.array;
}

static BOOL play(NSString *path, NSError **error) {
    NSString *mpv = [NSUserDefaults.standardUserDefaults boolForKey:@"UseVLC"] ? nil : tool(@"mpv");
    if (!mpv) {
        NSString *vlc = @"/Applications/VLC.app/Contents/MacOS/VLC";
        if (![NSFileManager.defaultManager isExecutableFileAtPath:vlc]) {
            *error = failure(@"Install mpv or VLC to play this file.");
            return NO;
        }
        NSString *helper = [NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent
                            stringByAppendingPathComponent:@"ConquerorVLC"];
        if ([NSFileManager.defaultManager isExecutableFileAtPath:helper]) {
            NSTask *task = launch(helper, @[path], nil, error);
            if (!task) return NO;
            [task waitUntilExit];
            if (task.terminationStatus != 3) return !task.terminationStatus;
        }
        return launch(vlc, @[@"--", path], nil, error) != nil;
    }
    char temp[] = "/tmp/conqueror-mpv.XXXXXX";
    if (!mkdtemp(temp)) { *error = failure(@"Cannot make a private folder for mpv."); return NO; }
    NSString *socketPath = [@(temp) stringByAppendingPathComponent:@"ipc"];
    NSTask *task = launch(mpv, @[[@"--input-ipc-server=" stringByAppendingString:socketPath],
        @"--save-position-on-quit", @"--", path], nil, error);
    if (task) {
        struct sockaddr_un address = {.sun_len = sizeof address, .sun_family = AF_UNIX};
        strlcpy(address.sun_path, socketPath.fileSystemRepresentation, sizeof address.sun_path);
        for (int i = 0; i < 100 && task.running; i++) {
            int fd = socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd < 0) break;
            if (!connect(fd, (struct sockaddr *)&address, sizeof address)) {
                int on = 1;
                setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
                const char request[] = "{\"command\":[\"observe_property\",1,\"time-pos\"]}\n";
                if (write(fd, request, sizeof request-1) == sizeof request-1) {
                    FILE *stream = fdopen(fd, "r");
                    if (stream) {
                        char line[4096];
                        while (fgets(line, sizeof line, stream)) @autoreleasepool {
                            NSData *data = [NSData dataWithBytes:line length:strlen(line)];
                            NSDictionary *event = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
                            if ([event isKindOfClass:NSDictionary.class] && [event[@"name"] isEqual:@"time-pos"] &&
                                [event[@"data"] isKindOfClass:NSNumber.class])
                                [NSNotificationCenter.defaultCenter postNotificationName:@"CQPosition" object:path
                                    userInfo:@{@"seconds":event[@"data"]}];
                        }
                        fclose(stream);
                        break;
                    }
                }
                close(fd);
                break;
            }
            close(fd);
            usleep(50000);
        }
        [task waitUntilExit];
    }
    unlink(socketPath.fileSystemRepresentation);
    rmdir(temp);
    return task && !task.terminationStatus;
}

BOOL cqRunTool(UiCmd cmd, NSArray<NSString *> *paths, NSError **error) {
    if (cmd == UC_PLAY) return play(paths.firstObject, error);
    BOOL quick = cmd == UC_QUICK;
    NSString *exe = tool(quick ? @"qlmanage" : @"7zz");
    if (!exe) { *error = failure(quick ? @"Cannot find Quick Look." : @"Install 7zz to test an archive."); return NO; }
    if (cmd == UC_ARC_ZIP || cmd == UC_ARC_7Z) {
        NSString *ext = cmd == UC_ARC_ZIP ? @"zip" : @"7z";
        NSString *target = [paths.firstObject stringByAppendingPathExtension:ext];
        NSString *folder = target.stringByDeletingLastPathComponent;
        for (NSString *p in paths) {
            if (![p.stringByDeletingLastPathComponent isEqual:folder]) {
                *error = failure(@"Select items in one folder.");
                return NO;
            }
        }
        NSString *work = [folder stringByAppendingPathComponent:[@".conqueror-" stringByAppendingString:NSUUID.UUID.UUIDString]];
        if (mkdir(work.fileSystemRepresentation,0700)) {
            *error = failure(@"Cannot make a temporary folder here.");
            return NO;
        }
        NSString *archive = [work stringByAppendingPathComponent:[@"archive" stringByAppendingPathExtension:ext]];
        NSArray *args = [@[@"a", @"-snl", @"-y", @"--", archive] arrayByAddingObjectsFromArray:paths];
        NSTask *task = launch(exe,args,nil,error);
        [task waitUntilExit];
        BOOL ok = task && !task.terminationStatus &&
                  renamex_np(archive.fileSystemRepresentation,target.fileSystemRepresentation,RENAME_EXCL) == 0;
        if (!ok && task) *error = failure(@"Cannot create the archive. Check the name and available space.");
        unlink(archive.fileSystemRepresentation);
        rmdir(work.fileSystemRepresentation);
        return ok;
    }
    for (NSString *path in paths) {
        NSTask *task = launch(exe, quick ? @[@"-p", path] : @[@"t", @"-p", @"--", path], nil, error);
        if (!task) return NO;
        [task waitUntilExit];
        if (task.terminationStatus) {
            *error = failure(quick ? @"Cannot preview this item." : @"Cannot verify the archive. Check its password and contents.");
            return NO;
        }
    }
    return YES;
}
