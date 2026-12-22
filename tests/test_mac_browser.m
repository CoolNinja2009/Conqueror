#import "plat/mac/browser.h"
#include "test.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* The test runs a second copy as a small mpv server. */
static int player(const char *path) {
    struct sockaddr_un addr = {.sun_family = AF_UNIX, .sun_len = sizeof addr};
    if (strlcpy(addr.sun_path,path,sizeof addr.sun_path) >= sizeof addr.sun_path) return 1;
    int fd = socket(AF_UNIX,SOCK_STREAM,0);
    if (fd < 0 || bind(fd,(struct sockaddr *)&addr,sizeof addr) || listen(fd,1)) return 1;
    alarm(10);
    int client = accept(fd,NULL,NULL);
    char request[256] = {0};
    if (client < 0 || read(client,request,sizeof request-1) <= 0 || !strstr(request,"observe_property")) return 1;
    const char reply[] = "{\"event\":\"property-change\",\"name\":\"time-pos\",\"data\":12.5}\n";
    if (write(client,reply,sizeof reply-1) != sizeof reply-1) return 1;
    close(client);
    close(fd);
    return 0;
}

static int checkTools(NSString *root) {
    NSError *error = nil;
    NSString *path = [root stringByAppendingPathComponent:@"file name 雪.txt"];
    CHECK([@"unique needle" writeToFile:path atomically:YES encoding:NSUTF8StringEncoding error:&error]);
    NSArray *matches = cqSearch(root,@"unique needle",YES,NO,&error);
    CHECK(matches.count == 1 && [matches.firstObject isEqual:path]);
    __block double position = 0;
    id observer = [NSNotificationCenter.defaultCenter addObserverForName:@"CQPosition" object:path queue:nil
        usingBlock:^(NSNotification *event) { position = [event.userInfo[@"seconds"] doubleValue]; }];
    CHECK(cqRunTool(UC_PLAY,@[path],&error));
    CHECK(position == 12.5);
    [NSNotificationCenter.defaultCenter removeObserver:observer];
    for (NSString *ext in @[@"zip",@"7z"]) {
        UiCmd cmd = [ext isEqual:@"zip"] ? UC_ARC_ZIP : UC_ARC_7Z;
        NSString *archive = [path stringByAppendingPathExtension:ext];
        CHECK(cqRunTool(cmd,@[path],&error));
        NSData *before = [NSData dataWithContentsOfFile:archive];
        CHECK(before.length > 0);
        CHECK(cqRunTool(UC_ARC_TEST,@[archive],&error));
        CHECK(!cqRunTool(cmd,@[path],&error));
        CHECK([before isEqual:[NSData dataWithContentsOfFile:archive]]);
    }
    return TEST_EXIT();
}

int main(int argc, char **argv) {
    @autoreleasepool {
        const char prefix[] = "--input-ipc-server=";
        if (argc > 1 && !strncmp(argv[1],prefix,sizeof prefix-1)) return player(argv[1]+sizeof prefix-1);
        if (argc == 3 && !strcmp(argv[1],"--helpers")) return checkTools(@(argv[2]));
        char root[] = "navigation.XXXXXX";
        if (!mkdtemp(root)) return 1;
        CQBrowser *b = [CQBrowser new];
        NSData *manifest = [@"{\"version\":\"1.10.0\"}" dataUsingEncoding:NSUTF8StringEncoding];
        CHECK([cqVersionMessage(manifest,@"1.9.0") containsString:@"available"]);
        CHECK([cqVersionMessage(manifest,@"1.10.0") containsString:@"up to date"]);
        CHECK([cqVersionMessage(nil,@"1.0.0") containsString:@"Cannot"]);
        CHECK([b navigate:@(root)]);
        NSString *base = b.path;
        CHECK(base && !b.items.count);
        CHECK([b ui_cmd:UC_NEW_FOLDER argument:@"one"]);
        CQTabs *tabs = [[CQTabs alloc] initWithBrowser:b];
        CHECK([b submit:@":tab new"] && tabs.all.count == 2);
        CHECK([tabs.current submit:@"one"] && [b.path isEqual:base]);
        [tabs select:0];
        CHECK(tabs.current == b && [tabs.current.path isEqual:base]);
        [tabs select:1];
        CHECK([tabs.current submit:@":tab close"] && tabs.current == b);
        tabs = nil;
        CHECK(![b ui_cmd:UC_NEW_FOLDER argument:@"../outside"]);
        CHECK([b submit:@"one"]);
        CHECK([b ui_cmd:UC_NEW_FOLDER argument:@"two"]);
        CHECK([b submit:@":go two"]);
        NSString *nested = b.path;
        CHECK(![b submit:@"missing"] && [nested isEqual:b.path]);
        CHECK([b submit:@":go up"] && [b.path.lastPathComponent isEqual:@"one"]);
        CHECK([b submit:@":go back"] && [b.path isEqual:nested]);
        CHECK([b submit:@":go forward"] && [b.path.lastPathComponent isEqual:@"one"]);
        CHECK(![b submit:@":go ba"] && [b.path.lastPathComponent isEqual:@"one"]);
        CHECK([b ui_cmd:UC_GO_UP argument:nil] && [base isEqual:b.path]);
        CHECK([b ui_cmd:UC_NEW_FOLDER argument:@"three"]);
        b.selection = @[[base stringByAppendingPathComponent:@"one"]];
        CHECK(![b ui_cmd:UC_RENAME argument:@"three"]);
        CHECK([b ui_cmd:UC_RENAME argument:@"Folder10"]);
        CHECK([b ui_cmd:UC_NEW_FOLDER argument:@"Folder2"]);
        CHECK([b.items.firstObject.lastPathComponent isEqual:@"Folder2"]);
        NSError *err = nil;
        NSArray *hits = cqSearch(base, @"TWO", NO, NO, &err);
        CHECK(hits.count == 1 && [hits.firstObject isEqual:[base stringByAppendingPathComponent:@"Folder10/two"]]);
        CHECK(ui_command_def(UC_REFRESH)->id == UC_REFRESH);
        CHECK(ui_command_id("refresh extra") == UC_NONE);
        NSString *newItem = [base stringByAppendingPathComponent:@"live"];
        CHECK([NSFileManager.defaultManager createFileAtPath:newItem contents:nil attributes:nil]);
        NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:10];
        while (limit.timeIntervalSinceNow > 0 && ![b.items containsObject:newItem])
            [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
        CHECK([b.items containsObject:newItem]);
        NSPasteboard *board = [NSPasteboard pasteboardWithUniqueName];
        CHECK([board writeObjects:@[[NSURL fileURLWithPath:newItem]]]);
        b.dropBoard = board;
        CHECK([b navigate:@"Folder2"]);
        CHECK([b ui_cmd:UC_PASTE argument:nil]);
        CHECK(![b ui_cmd:UC_PASTE argument:nil]);
        CHECK([b.items.firstObject.lastPathComponent isEqual:@"live"]);
        [board clearContents];
        CHECK([board writeObjects:@[[NSURL fileURLWithPath:base]]]);
        CHECK(![b ui_cmd:UC_PASTE argument:nil]);
        b.dropBoard = nil;
        [board releaseGlobally];
        b = nil;
        CHECK([NSFileManager.defaultManager removeItemAtPath:@(root) error:&err]);
        return TEST_EXIT();
    }
}
