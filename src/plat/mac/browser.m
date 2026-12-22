/* The Mac window and the Bare window use one navigation history and one command dispatcher. */
#import "browser.h"
#import <CoreServices/CoreServices.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include "../plat_file.h"
#include <copyfile.h>
#include <stdio.h>

@implementation CQTabs {
    NSMutableArray<CQBrowser *> *_tabs;
}
- (instancetype)initWithBrowser:(CQBrowser *)browser {
    if ((self = [super init])) {
        _current = browser;
        _tabs = [NSMutableArray arrayWithObject:browser];
        __weak CQTabs *weak = self;
        browser.changed = ^{ CQTabs *tabs = weak; if (tabs.changed) tabs.changed(); };
        browser.tabAction = ^BOOL(UiCmd cmd){ return [weak performTab:cmd]; };
    }
    return self;
}
- (NSArray *)all { return [_tabs copy]; }
- (void)select:(NSUInteger)index {
    if (index >= _tabs.count) return;
    _current = _tabs[index];
    if (_changed) _changed();
}
- (BOOL)performTab:(UiCmd)cmd {
    if (cmd == UC_TAB_NEW) {
        CQBrowser *next = [CQBrowser new];
        if (![next navigate:_current.path]) return NO;
        next.changed = _current.changed;
        next.tabAction = _current.tabAction;
        [_tabs addObject:next];
        [self select:_tabs.count-1];
    } else if (_tabs.count == 1) {
        if (_closed) _closed();
    } else {
        NSUInteger i = [_tabs indexOfObject:_current];
        [_tabs removeObjectAtIndex:i];
        [self select:MIN(i,_tabs.count-1)];
    }
    return YES;
}
@end

NSString *cqVersionMessage(NSData *data, NSString *installed) {
    id manifest = data && data.length < 16384 ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
    NSString *version = [manifest isKindOfClass:NSDictionary.class] ? manifest[@"version"] : nil;
    if (![version isKindOfClass:NSString.class] || !installed.length || !version.length ||
        [version rangeOfString:@"^[0-9]{1,8}\\.[0-9]{1,8}\\.[0-9]{1,8}$" options:NSRegularExpressionSearch].location == NSNotFound)
        return @"Cannot check for updates. Try again later.";
    if ([version compare:installed options:NSNumericSearch] == NSOrderedDescending)
        return [NSString stringWithFormat:@"Conqueror %@ is available.",version];
    return @"Conqueror is up to date.";
}

@interface CQBrowser ()
@property(nonatomic,copy) NSString *path, *message;
@property(nonatomic,copy) NSArray<NSString *> *items;
@property(nonatomic) BOOL hidden;
@end

@implementation CQBrowser {
    NSMutableArray<NSString *> *_back, *_forward;
    NSDictionary<NSString *, NSNumber *> *_sizes;
    FSEventStreamRef _watch;
    UiCmd _sort;
    BOOL _reverse;
    NSUInteger _generation;
    NSString *_query;
    BOOL _contents;
}
- (instancetype)init {
    if ((self = [super init])) {
        _back = [NSMutableArray array];
        _forward = [NSMutableArray array];
        _items = @[];
        _selection = @[];
        _message = @"";
        _sort = UC_SORT_NAME;
    }
    return self;
}
- (void)stopWatch {
    if (!_watch) return;
    FSEventStreamStop(_watch);
    FSEventStreamInvalidate(_watch);
    FSEventStreamRelease(_watch);
    _watch = NULL;
}
- (void)dealloc { [self stopWatch]; }

static void changed(ConstFSEventStreamRef stream, void *info, size_t n, void *paths,
                    const FSEventStreamEventFlags flags[], const FSEventStreamEventId ids[]) {
    CQBrowser *browser = (__bridge CQBrowser *)info;
    if (!browser->_query) [browser ui_cmd:UC_REFRESH argument:nil];
}
- (void)watch {
    [self stopWatch];
    FSEventStreamContext ctx = {0, (__bridge void *)self, NULL, NULL, NULL};
    _watch = FSEventStreamCreate(NULL, changed, &ctx, (__bridge CFArrayRef)@[_path],
        kFSEventStreamEventIdSinceNow, 0.35, kFSEventStreamCreateFlagWatchRoot);
    if (_watch) {
        FSEventStreamSetDispatchQueue(_watch, dispatch_get_main_queue());
        if (!FSEventStreamStart(_watch)) [self stopWatch];
    }
}
- (BOOL)fail:(NSString *)text {
    self.message = text;
    if (_changed) _changed();
    return NO;
}
- (BOOL)isFolder:(NSString *)item {
    return [_sizes[item] longLongValue] == -1;
}
- (NSString *)detail:(NSString *)item {
    if ([self isFolder:item]) return @"Folder";
    return [NSByteCountFormatter stringFromByteCount:[_sizes[item] longLongValue] countStyle:NSByteCountFormatterCountStyleFile];
}
- (void)present:(NSDictionary *)sizes {
    _sizes = sizes;
    self.items = [sizes.allKeys sortedArrayUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {
        BOOL ad = [self isFolder:a], bd = [self isFolder:b];
        if (ad != bd) return ad ? NSOrderedAscending : NSOrderedDescending;
        NSComparisonResult r = NSOrderedSame;
        if (self->_sort == UC_SORT_SIZE) r = [sizes[a] compare:sizes[b]];
        if (self->_sort == UC_SORT_TYPE) r = [a.pathExtension localizedStandardCompare:b.pathExtension];
        if (!r) r = [a.lastPathComponent localizedStandardCompare:b.lastPathComponent];
        return self->_reverse ? -r : r;
    }];
    self.selection = [_selection filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(NSString *s, NSDictionary *b) {
        return sizes[s] != nil;
    }]];
    self.message = [NSString stringWithFormat:@"%lu items", (unsigned long)_items.count];
    if (_changed) _changed();
}
- (BOOL)load:(NSString *)path {
    if (!path.length) return [self fail:@"Enter a folder path."];
    NSString *full = path.stringByExpandingTildeInPath;
    if (!full.isAbsolutePath) full = [(_path ?: NSFileManager.defaultManager.currentDirectoryPath) stringByAppendingPathComponent:full];
    char *resolved = realpath(full.fileSystemRepresentation, NULL);
    if (!resolved) return [self fail:@"Cannot find this folder. Check the path."];
    full = [NSFileManager.defaultManager stringWithFileSystemRepresentation:resolved length:strlen(resolved)];
    free(resolved);
    PlatDir *d = plat_dir_open(full.fileSystemRepresentation, PLAT_DIR_LARGE_FETCH);
    if (!d) return [self fail:@"Cannot open this folder. Check access and try again."];
    NSMutableDictionary *sizes = [NSMutableDictionary dictionary];
    PlatDirEntry e;
    while (plat_dir_next(d, &e)) {
        if (!_hidden && (e.attrs & PLAT_ATTR_HIDDEN)) continue;
        NSString *name = [NSString stringWithUTF8String:e.name];
        if (!name || [name isEqual:@"."] || [name isEqual:@".."]) continue;
        NSString *item = [full stringByAppendingPathComponent:name];
        sizes[item] = (e.attrs & PLAT_ATTR_DIRECTORY) ? @(-1) : @(e.size);
    }
    BOOL ok = plat_last_error() == PLAT_ERR_NO_MORE_FILES;
    plat_dir_close(d);
    if (!ok) return [self fail:@"Cannot read this folder. Try again."];
    _generation++;
    _query = nil;
    if (![full isEqual:_path]) {
        self.path = full;
        [self watch];
    }
    [self present:sizes];
    return YES;
}
- (BOOL)navigate:(NSString *)path {
    NSString *old = _path;
    if (![self load:path]) return NO;
    if (old && ![old isEqual:_path]) {
        [_back addObject:old];
        [_forward removeAllObjects];
    }
    return YES;
}
- (BOOL)submit:(NSString *)text {
    if (![text hasPrefix:@":"]) return [self ui_cmd:UC_GO_TO argument:text];
    NSString *line = [text substringFromIndex:1];
    if ([line hasPrefix:@"go "]) {
        UiCmd id = ui_command_id(line.UTF8String);
        if (!id) return [self ui_cmd:UC_GO_TO argument:[line substringFromIndex:3]];
    }
    return [self ui_cmd:ui_command_id(line.UTF8String) argument:nil];
}
- (BOOL)search:(NSString *)term contents:(BOOL)contents {
    if (!term.length) return [self load:_path];
    NSString *root = _path;
    BOOL hidden = _hidden;
    NSUInteger token = ++_generation;
    _query = [term copy];
    _contents = contents;
    self.message = @"Searching…";
    if (_changed) _changed();
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
        NSError *error = nil;
        NSArray *paths = cqSearch(root, term, contents, hidden, &error);
        NSMutableDictionary *sizes = [NSMutableDictionary dictionary];
        for (NSString *p in paths) {
            PlatStat s;
            if (plat_stat(p.fileSystemRepresentation, &s))
                sizes[p] = (s.attrs & PLAT_ATTR_DIRECTORY) ? @(-1) : @(s.size);
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            if (token != self->_generation) return;
            if (error) [self fail:error.localizedDescription];
            else [self present:sizes];
        });
    });
    return YES;
}
- (BOOL)ui_cmd:(UiCmd)cmd argument:(NSString *)arg {
    NSFileManager *fm = NSFileManager.defaultManager;
    NSString *item = _selection.firstObject;
    NSError *error = nil;
    NSPasteboard *pb;
    switch (cmd) {
    case UC_LIQUID: case UC_NORMAL:
        [NSUserDefaults.standardUserDefaults setBool:cmd == UC_NORMAL forKey:@"UseNativeWindow"];
        self.message = @"Restart Conqueror to use this appearance. Liquid requires Metal.";
        if (_changed) _changed();
        return YES;
    case UC_MAC_UPDATE: {
#ifdef CQ_UPDATE_URL
        NSURL *url = [NSURL URLWithString:@CQ_UPDATE_URL];
        NSURLRequest *request = [NSURLRequest requestWithURL:url cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:15];
        [[NSURLSession.sharedSession dataTaskWithRequest:request completionHandler:^(NSData *data, NSURLResponse *response, NSError *e) {
            BOOL ok = !e && [response.URL.scheme isEqual:@"https"] && [response isKindOfClass:NSHTTPURLResponse.class] &&
                      ((NSHTTPURLResponse *)response).statusCode == 200;
            NSString *version = [NSBundle.mainBundle objectForInfoDictionaryKey:@"CFBundleShortVersionString"];
            NSString *message = cqVersionMessage(ok ? data : nil,version);
            dispatch_async(dispatch_get_main_queue(), ^{
                self.message = message;
                if (self.changed) self.changed();
            });
        }] resume];
        return YES;
#else
        return [self fail:@"This build has no update service."];
#endif
    }
    case UC_TAB_NEW: case UC_TAB_CLOSE:
        return _tabAction ? _tabAction(cmd) : [self fail:@"Tabs are not available in this window."];
    case UC_SELECT_ALL:
        self.selection = _items;
        if (_changed) _changed();
        return YES;
    case UC_GO_HOME: return [self navigate:NSHomeDirectory()];
    case UC_GO_TO: return [self navigate:arg];
    case UC_GO_UP: return [self navigate:_path.stringByDeletingLastPathComponent];
    case UC_GO_BACK: case UC_GO_FORWARD: {
        if (_query && cmd == UC_GO_BACK) return [self load:_path];
        NSMutableArray *src = cmd == UC_GO_BACK ? _back : _forward;
        NSMutableArray *dst = cmd == UC_GO_BACK ? _forward : _back;
        NSString *old = _path;
        if (!src.count || ![self load:src.lastObject]) return NO;
        [dst addObject:old];
        [src removeLastObject];
        return YES;
    }
    case UC_REFRESH: return _query ? [self search:_query contents:_contents] : [self load:_path];
    case UC_FIND: case UC_CONTENTS: return [self search:arg contents:cmd == UC_CONTENTS];
    case UC_SHOW_HIDDEN: _hidden = !_hidden; return [self ui_cmd:UC_REFRESH argument:nil];
    case UC_SORT_NAME: case UC_SORT_TYPE: case UC_SORT_SIZE:
        _reverse = (_sort == cmd && !_reverse);
        _sort = cmd;
        [self present:_sizes];
        return YES;
    case UC_OPEN: {
        if (!item) break;
        BOOL dir = NO;
        if ([fm fileExistsAtPath:item isDirectory:&dir] && dir && ![item.pathExtension.lowercaseString isEqual:@"app"])
            return [self navigate:item];
        if ([NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:item]]) return YES;
        return [self fail:@"Cannot open this item. Check its default app."];
    }
    case UC_LOCATE:
        if (!item) break;
        return [self navigate:item.stringByDeletingLastPathComponent];
    case UC_OPEN_WITH: {
        if (!item) break;
        NSOpenPanel *panel = [NSOpenPanel openPanel];
        panel.allowedContentTypes = @[UTTypeApplicationBundle];
        panel.directoryURL = [NSURL fileURLWithPath:@"/Applications"];
        panel.prompt = @"Open with";
        if (panel.runModal != NSModalResponseOK) return NO;
        [NSWorkspace.sharedWorkspace openURLs:@[[NSURL fileURLWithPath:item]] withApplicationAtURL:panel.URL
            configuration:NSWorkspaceOpenConfiguration.configuration completionHandler:^(NSRunningApplication *app, NSError *e) {
                if (e) dispatch_async(dispatch_get_main_queue(), ^{ [self fail:e.localizedDescription]; });
            }];
        return YES;
    }
    case UC_COPY: case UC_COPY_PATH: {
        if (!item) break;
        pb = NSPasteboard.generalPasteboard;
        [pb clearContents];
        if (cmd == UC_COPY_PATH) return [pb setString:[_selection componentsJoinedByString:@"\n"] forType:NSPasteboardTypeString];
        NSMutableArray *urls = [NSMutableArray array];
        for (NSString *s in _selection) [urls addObject:[NSURL fileURLWithPath:s]];
        return [pb writeObjects:urls];
    }
    case UC_PASTE: {
        NSPasteboard *source = _dropBoard ?: NSPasteboard.generalPasteboard;
        NSArray *urls = [source readObjectsForClasses:@[NSURL.class]
            options:@{NSPasteboardURLReadingFileURLsOnlyKey:@YES}];
        if (!urls.count && _dropBoard) {
            NSArray *promises = [source readObjectsForClasses:@[NSFilePromiseReceiver.class] options:nil];
            NSURL *destination = [NSURL fileURLWithPath:_path isDirectory:YES];
            for (NSFilePromiseReceiver *promise in promises) {
                [promise receivePromisedFilesAtDestination:destination options:@{} operationQueue:NSOperationQueue.mainQueue
                    reader:^(NSURL *url, NSError *e) {
                        if (e) [self fail:e.localizedDescription];
                        else [self ui_cmd:UC_REFRESH argument:nil];
                    }];
            }
            if (promises.count) return YES;
        }
        if (!urls.count) return [self fail:@"Copy a file or folder first."];
        for (NSURL *url in urls) {
            NSString *dest = [_path stringByAppendingPathComponent:url.lastPathComponent];
            if (!url.isFileURL || !url.lastPathComponent.length || [url.lastPathComponent isEqual:@"/"]) return NO;
            PlatStat s;
            if (!plat_stat(url.fileSystemRepresentation, &s)) return [self fail:@"Cannot read the source item."];
            if (s.attrs & PLAT_ATTR_DIRECTORY) {
                NSURLRelationship relation;
                if (![fm getRelationship:&relation ofDirectoryAtURL:url toItemAtURL:[NSURL fileURLWithPath:_path] error:&error] ||
                    relation != NSURLRelationshipOther)
                    return [self fail:@"Choose a destination outside the source folder."];
            }
            if (s.attrs & (PLAT_ATTR_DIRECTORY | PLAT_ATTR_REPARSE_POINT)) {
                if (![fm copyItemAtPath:url.path toPath:dest error:&error]) return [self fail:error.localizedDescription];
            } else if (copyfile(url.fileSystemRepresentation, dest.fileSystemRepresentation, NULL,
                        COPYFILE_ALL | COPYFILE_CLONE | COPYFILE_EXCL | COPYFILE_NOFOLLOW)) {
                return [self fail:[NSString stringWithUTF8String:strerror(errno)]];
            }
        }
        return [self load:_path];
    }
    case UC_NEW_FOLDER: case UC_RENAME: {
        if (!arg.length || [arg containsString:@"/"] || [arg isEqual:@"."] || [arg isEqual:@".."])
            return [self fail:@"Enter one name without a slash."];
        if (cmd == UC_RENAME && _selection.count != 1) break;
        NSString *dest = [(cmd == UC_RENAME ? item.stringByDeletingLastPathComponent : _path) stringByAppendingPathComponent:arg];
        if (cmd == UC_NEW_FOLDER) {
            if (![fm createDirectoryAtPath:dest withIntermediateDirectories:NO attributes:nil error:&error])
                return [self fail:error.localizedDescription];
        } else if (renamex_np(item.fileSystemRepresentation, dest.fileSystemRepresentation, RENAME_EXCL))
            return [self fail:[NSString stringWithUTF8String:strerror(errno)]];
        self.selection = @[dest];
        return [self load:_path];
    }
    case UC_DELETE: {
        if (!item) break;
        NSArray *targets = _selection;
        NSAlert *ask = [NSAlert new];
        ask.messageText = [NSString stringWithFormat:@"Move %lu selected items to the Trash?", (unsigned long)_selection.count];
        [ask addButtonWithTitle:@"Cancel"];
        [ask addButtonWithTitle:@"Move to Trash"];
        if (ask.runModal != NSAlertSecondButtonReturn) return NO;
        for (NSString *s in targets)
            if (![fm trashItemAtURL:[NSURL fileURLWithPath:s] resultingItemURL:NULL error:&error])
                return [self fail:error.localizedDescription];
        return [self load:_path];
    }
    case UC_PLAYER_MPV: case UC_PLAYER_VLC:
        [NSUserDefaults.standardUserDefaults setBool:cmd == UC_PLAYER_VLC forKey:@"UseVLC"];
        return YES;
    case UC_QUICK: case UC_PLAY: case UC_ARC_TEST: case UC_ARC_ZIP: case UC_ARC_7Z: {
        if (!item) break;
        if (cmd == UC_ARC_ZIP || cmd == UC_ARC_7Z) {
            NSAlert *ask = [NSAlert new];
            ask.messageText = [NSString stringWithFormat:@"Create %@ from %lu items?",
                [item.lastPathComponent stringByAppendingPathExtension:cmd == UC_ARC_ZIP ? @"zip" : @"7z"],
                (unsigned long)_selection.count];
            [ask addButtonWithTitle:@"Create"];
            [ask addButtonWithTitle:@"Cancel"];
            if (ask.runModal != NSAlertFirstButtonReturn) return NO;
        }
        NSArray<NSString *> *paths = _selection;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0), ^{
            NSError *err = nil;
            id observer = nil;
            if (cmd == UC_PLAY) {
                __block NSInteger last = -1;
                observer = [NSNotificationCenter.defaultCenter addObserverForName:@"CQPosition" object:paths.firstObject
                    queue:nil usingBlock:^(NSNotification *event) {
                        NSInteger seconds = [event.userInfo[@"seconds"] integerValue];
                        if (seconds < 0 || seconds == last) return;
                        last = seconds;
                        dispatch_async(dispatch_get_main_queue(), ^{
                            if (![self.selection containsObject:paths.firstObject]) return;
                            self.message = [NSString stringWithFormat:@"%@   %ld:%02ld",paths.firstObject.lastPathComponent,
                                (long)seconds/60,(long)seconds%60];
                            if (self.changed) self.changed();
                        });
                    }];
            }
            BOOL ok = cqRunTool(cmd, paths, &err);
            if (observer) [NSNotificationCenter.defaultCenter removeObserver:observer];
            dispatch_async(dispatch_get_main_queue(), ^{
                if (!ok) [self fail:err.localizedDescription ?: @"Cannot open this item."];
                else if (cmd == UC_ARC_TEST) {
                    self.message = @"Archive test passed.";
                    if (self.changed) self.changed();
                }
            });
        });
        return YES;
    }
    default: return [self fail:@"This command is not available on this Mac."];
    }
    return [self fail:@"Select an item first."];
}
@end
