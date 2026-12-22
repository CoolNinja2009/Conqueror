/* Use Bare on Metal. The VMware display can lack a GPU device. */
#import "browser.h"
#import <Metal/Metal.h>
#include "bare.h"

static void action(CQBrowser *b, UiCmd id) {
    if (bare_button(ui_command_def(id)->label, .id = BARE_IDI("command", id)).clicked)
        [b ui_cmd:id argument:nil];
}
static int liquid(CQBrowser *b) {
    if (!bare_window(1080, 680, "Conqueror")) return 1;
    static char address[4096], query[512];
    NSString *previous = nil;
    CQTabs *tabs = [[CQTabs alloc] initWithBrowser:b];
    __block BOOL done = NO;
    tabs.closed = ^{ done = YES; };
    while (!done && bare_frame()) @autoreleasepool {
        if (b != tabs.current) { b = tabs.current; previous = nil; }
        if (![previous isEqual:b.path]) {
            previous = b.path;
            strlcpy(address, previous.UTF8String, sizeof address);
            query[0] = 0;
        }
        if (bare_key_down(BARE_KEY_SUPER)) {
            if (bare_key_pressed(BARE_KEY_T)) [b ui_cmd:UC_TAB_NEW argument:nil];
            if (bare_key_pressed(BARE_KEY_W)) [b ui_cmd:UC_TAB_CLOSE argument:nil];
            if (bare_key_pressed(BARE_KEY_LEFT_BRACKET)) [b ui_cmd:UC_GO_BACK argument:nil];
            if (bare_key_pressed(BARE_KEY_RIGHT_BRACKET)) [b ui_cmd:UC_GO_FORWARD argument:nil];
            if (bare_key_pressed(BARE_KEY_UP)) [b ui_cmd:UC_GO_UP argument:nil];
            if (bare_key_pressed(BARE_KEY_R)) [b ui_cmd:UC_REFRESH argument:nil];
            if (bare_key_pressed(BARE_KEY_L)) bare_focus(BARE_ID("path"));
            if (bare_key_pressed(BARE_KEY_F)) bare_focus(BARE_ID("query"));
        }
        bare_row(.width=BARE_GROW,.height=BARE_GROW,.color=BARE_RGB(24,27,35)) {
            bare_column(.width=188,.height=BARE_GROW,.padding=16,.gap=10,.color=BARE_RGB(34,39,50)) {
                bare_text("Favorites",.size=13,.color=BARE_RGB(161,172,191));
                int i = 0;
                for (NSString *path in @[@"~",@"~/Desktop",@"~/Documents",@"~/Downloads",@"~/Pictures",
                                         @"~/Music",@"~/Movies",@"/Applications",@"/Volumes"]) {
                    NSString *label = [path isEqual:@"~"] ? @"Home" : path.lastPathComponent;
                    if (bare_button(label.UTF8String,.id=BARE_IDI("place",i),.width=BARE_GROW).clicked)
                        [b ui_cmd:UC_GO_TO argument:path];
                    i++;
                }
            }
            bare_column(.width=BARE_GROW,.height=BARE_GROW,.padding=18,.gap=12) {
                bare_row(.width=BARE_GROW,.gap=6,.align=BARE_CENTER,.scroll=BARE_SCROLL_X) {
                    int index = 0;
                    for (CQBrowser *tab in tabs.all) {
                        if (bare_button(tab.path.lastPathComponent.UTF8String,.id=BARE_IDI("tab",index),
                            .style=tab == b ? &bare_theme()->primary : NULL).clicked) [tabs select:index];
                        index++;
                    }
                    action(b,UC_TAB_NEW);
                    action(b,UC_TAB_CLOSE);
                }
                bare_row(.width=BARE_GROW,.gap=8,.align=BARE_CENTER) {
                    action(b,UC_GO_BACK);
                    action(b,UC_GO_FORWARD);
                    action(b,UC_GO_UP);
                    if (bare_input(address,sizeof address,.id=BARE_ID("path"),.width=BARE_GROW,.label="Address").submitted &&
                        [b submit:@(address)]) strlcpy(address,b.path.UTF8String,sizeof address);
                    action(b,UC_REFRESH);
                }
                bare_row(.width=BARE_GROW,.gap=8,.align=BARE_CENTER) {
                    if (bare_input(query,sizeof query,.id=BARE_ID("query"),.width=BARE_GROW,.placeholder="Search this folder").submitted)
                        [b ui_cmd:UC_FIND argument:@(query)];
                    action(b,UC_SORT_NAME);
                    action(b,UC_SORT_SIZE);
                    action(b,UC_QUICK);
                    action(b,UC_COPY);
                    action(b,UC_PASTE);
                }
                NSArray<NSString *> *rows = b.items;
                NSString *open = nil;
                bare_column(.id=BARE_ID("items"),.width=BARE_GROW,.height=BARE_GROW,.scroll=BARE_SCROLL_Y) {
                    bare_visible(i,(int)rows.count,36) {
                        NSString *path = rows[i];
                        BOOL selected = [b.selection containsObject:path];
                        bare_row(.id=BARE_IDI("file",i),.height=36,.width=BARE_GROW,.align=BARE_CENTER,
                                 .padding=8,.gap=10,.radius=6,.cursor=BARE_CURSOR_HAND,
                                 .color=selected ? BARE_RGB(34,92,173) : BARE_RGB(29,33,42),
                                 .hover={.color=BARE_RGB(46,62,85)}) {
                            bare_box(.width=16,.height=13,.radius=3,
                                .color=[b isFolder:path] ? BARE_RGB(94,182,249) : BARE_RGB(194,202,215));
                            bare_text(path.lastPathComponent.UTF8String,.size=15);
                            bare_box(.width=BARE_GROW);
                            bare_text([b detail:path].UTF8String,.size=13,.color=BARE_RGB(185,201,222));
                            BareState state = bare_this();
                            if (state.clicked) b.selection = @[path];
                            if (state.double_clicked) open = path;
                        }
                    }
                }
                if (open) [b ui_cmd:UC_OPEN argument:nil];
                bare_text(b.message.UTF8String,.size=13,.color=BARE_RGB(178,192,213));
            }
        }
    }
    bare_quit();
    return 0;
}
int main(int argc, char **argv) {
    @autoreleasepool {
        CQBrowser *b = [CQBrowser new];
        NSString *start = argc > 1 && argv[1][0] != '-' ? @(argv[1]) : NSHomeDirectory();
        if (![b navigate:start] && ![b navigate:NSHomeDirectory()]) return 1;
        if (MTLCreateSystemDefaultDevice() && !getenv("CONQUEROR_NATIVE") &&
            ![NSUserDefaults.standardUserDefaults boolForKey:@"UseNativeWindow"]) return liquid(b);
        return cqNative(b);
    }
}
