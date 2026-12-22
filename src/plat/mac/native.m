/* AppKit window for Mac guests without a Metal device. */
#import "browser.h"
#import <QuickLookThumbnailing/QuickLookThumbnailing.h>
#include "../plat_file.h"

@interface CQWindow : NSObject <NSApplicationDelegate, NSTableViewDataSource, NSTableViewDelegate, NSWindowDelegate>
@property(nonatomic,strong) CQBrowser *browser;
@property(nonatomic,strong) NSWindow *window;
@property(nonatomic,strong) NSTableView *list;
@property(nonatomic,strong) NSTextField *address, *status;
@property(nonatomic,strong) NSSearchField *search;
@property(nonatomic,copy) NSString *shown;
@property(nonatomic) BOOL updating;
@property(nonatomic,strong) CQTabs *tabs;
@property(nonatomic,strong) NSSegmentedControl *strip;
@property(nonatomic,strong) NSCache<NSString *,NSImage *> *thumbs;
@end

@implementation CQWindow
- (void)selectTab:(NSSegmentedControl *)sender {
    if (sender.selectedSegment < 0) return;
    [_tabs select:sender.selectedSegment];
}
- (void)refresh {
    _updating = YES;
    if (_browser != _tabs.current) {
        self.browser = _tabs.current;
        self.shown = nil;
    }
    NSArray<CQBrowser *> *tabs = _tabs.all;
    _strip.segmentCount = tabs.count;
    for (NSUInteger i = 0; i < tabs.count; i++) {
        [_strip setLabel:tabs[i].path.lastPathComponent forSegment:i];
        [_strip setToolTip:tabs[i].path forSegment:i];
    }
    _strip.selectedSegment = [tabs indexOfObject:_browser];
    if (![_shown isEqual:_browser.path]) {
        _shown = _browser.path;
        _address.stringValue = _shown ?: @"";
        _search.stringValue = @"";
        [_list scrollPoint:NSZeroPoint];
    }
    _status.stringValue = _browser.message;
    [_list reloadData];
    NSMutableIndexSet *indexes = [NSMutableIndexSet indexSet];
    for (NSString *s in _browser.selection) {
        NSUInteger i = [_browser.items indexOfObject:s];
        if (i != NSNotFound) [indexes addIndex:i];
    }
    [_list selectRowIndexes:indexes byExtendingSelection:NO];
    _updating = NO;
}
- (void)addressEntered:(id)sender {
    if ([_browser submit:_address.stringValue]) _address.stringValue = _browser.path;
}
- (void)searchEntered:(id)sender {
    [_browser ui_cmd:UC_FIND argument:_search.stringValue];
}
- (void)invoke:(NSControl *)sender {
    UiCmd cmd = (UiCmd)sender.tag;
    if ([_window.firstResponder isKindOfClass:NSTextView.class]) {
        NSTextView *editor = (NSTextView *)_window.firstResponder;
        if (cmd == UC_COPY) { [editor copy:nil]; return; }
        if (cmd == UC_PASTE) { [editor paste:nil]; return; }
        if (cmd == UC_SELECT_ALL) { [editor selectAll:nil]; return; }
    }
    if (cmd == UC_ADDRESS) { [_address selectText:nil]; return; }
    if (cmd == UC_FIND) { [_search selectText:nil]; return; }
    NSString *arg = nil;
    if (cmd == UC_GO_TO) arg = sender.identifier;
    if (cmd == UC_CONTENTS) arg = _search.stringValue;
    if (cmd == UC_NEW_FOLDER || cmd == UC_RENAME) {
        NSAlert *sheet = [NSAlert new];
        sheet.messageText = @(ui_command_def(cmd)->label);
        NSTextField *field = [[NSTextField alloc] initWithFrame:NSMakeRect(0,0,300,24)];
        if (cmd == UC_RENAME) field.stringValue = _browser.selection.firstObject.lastPathComponent ?: @"";
        sheet.accessoryView = field;
        sheet.window.initialFirstResponder = field;
        [sheet addButtonWithTitle:@"OK"];
        [sheet addButtonWithTitle:@"Cancel"];
        if (sheet.runModal != NSAlertFirstButtonReturn) return;
        arg = field.stringValue;
    }
    [_browser ui_cmd:cmd argument:arg];
}
- (void)openRow:(id)sender {
    if (_list.clickedRow >= 0) [_browser ui_cmd:UC_OPEN argument:nil];
}
- (NSButton *)button:(UiCmd)cmd symbol:(NSString *)symbol label:(NSString *)label {
    NSString *name = label ?: @(ui_command_def(cmd)->label);
    NSImage *img = [NSImage imageWithSystemSymbolName:symbol accessibilityDescription:name];
    NSButton *b = [NSButton buttonWithTitle:label ?: @"" image:img target:self action:@selector(invoke:)];
    b.tag = cmd;
    b.toolTip = name;
    b.bordered = NO;
    b.imagePosition = label ? NSImageLeading : NSImageOnly;
    b.contentTintColor = label ? NSColor.controlAccentColor : NSColor.labelColor;
    [b.widthAnchor constraintEqualToConstant:label ? 150 : 28].active = YES;
    [b.heightAnchor constraintEqualToConstant:30].active = YES;
    b.alignment = label ? NSTextAlignmentLeft : NSTextAlignmentCenter;
    return b;
}
- (void)menu:(NSString *)title commands:(NSArray *)ids keys:(NSArray *)keys {
    NSMenuItem *parent = [NSApp.mainMenu addItemWithTitle:title action:nil keyEquivalent:@""];
    NSMenu *menu = [[NSMenu alloc] initWithTitle:title];
    parent.submenu = menu;
    for (NSUInteger i = 0; i < ids.count; i++) {
        UiCmd cmd = [ids[i] intValue];
        NSMenuItem *item = [menu addItemWithTitle:@(ui_command_def(cmd)->label) action:@selector(invoke:) keyEquivalent:keys[i]];
        item.target = self;
        item.tag = cmd;
    }
}
- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    _thumbs = [NSCache new];
    _thumbs.countLimit = 256;
    NSApp.mainMenu = [NSMenu new];
    NSMenuItem *app = [NSApp.mainMenu addItemWithTitle:@"Conqueror" action:nil keyEquivalent:@""];
    app.submenu = [NSMenu new];
    NSMenuItem *update = [app.submenu addItemWithTitle:@(ui_command_def(UC_MAC_UPDATE)->label) action:@selector(invoke:) keyEquivalent:@""];
    update.target = self;
    update.tag = UC_MAC_UPDATE;
    [app.submenu addItemWithTitle:@"Quit Conqueror" action:@selector(terminate:) keyEquivalent:@"q"];
    [self menu:@"File" commands:@[@(UC_TAB_NEW),@(UC_TAB_CLOSE),@(UC_OPEN),@(UC_OPEN_WITH),@(UC_NEW_FOLDER),@(UC_RENAME),@(UC_DELETE),@(UC_QUICK),@(UC_PLAY),@(UC_ARC_TEST)]
        keys:@[@"t",@"w",@"o",@"",@"N",@"",@"\177",@"y",@"",@""]];
    [self menu:@"Edit" commands:@[@(UC_COPY),@(UC_PASTE),@(UC_COPY_PATH),@(UC_FIND),@(UC_CONTENTS),@(UC_SELECT_ALL)]
        keys:@[@"c",@"v",@"C",@"f",@"",@"a"]];
    [self menu:@"Go" commands:@[@(UC_GO_BACK),@(UC_GO_FORWARD),@(UC_GO_UP),@(UC_GO_HOME),@(UC_ADDRESS)]
        keys:@[@"[",@"]",@"\uF700",@"H",@"l"]];
    [self menu:@"View" commands:@[@(UC_REFRESH),@(UC_SHOW_HIDDEN),@(UC_SORT_NAME),@(UC_SORT_TYPE),@(UC_SORT_SIZE)]
        keys:@[@"r",@">",@"",@"",@""]];
    [self menu:@"Tools" commands:@[@(UC_ARC_ZIP),@(UC_ARC_7Z),@(UC_PLAYER_MPV),@(UC_PLAYER_VLC)]
        keys:@[@"",@"",@"",@""]];
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,1020,650)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable|NSWindowStyleMaskResizable
        backing:NSBackingStoreBuffered defer:NO];
    _window.title = @"Conqueror";
    _window.releasedWhenClosed = NO;
    _window.minSize = NSMakeSize(780,400);
    _window.delegate = self;
    NSView *v = _window.contentView;
    NSVisualEffectView *rail = [NSVisualEffectView new];
    rail.material = NSVisualEffectMaterialSidebar;
    rail.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    NSTextField *heading = [NSTextField labelWithString:@"Favorites"];
    heading.font = [NSFont boldSystemFontOfSize:12];
    heading.textColor = NSColor.secondaryLabelColor;
    NSStackView *places = [NSStackView stackViewWithViews:@[heading]];
    places.orientation = NSUserInterfaceLayoutOrientationVertical;
    places.alignment = NSLayoutAttributeLeading;
    places.spacing = 4;
    for (NSArray *p in @[@[@"Home",@"house",@"~"],@[@"Desktop",@"desktopcomputer",@"~/Desktop"],
            @[@"Documents",@"doc",@"~/Documents"],@[@"Downloads",@"arrow.down.circle",@"~/Downloads"],
            @[@"Pictures",@"photo",@"~/Pictures"],@[@"Music",@"music.note",@"~/Music"],
            @[@"Movies",@"film",@"~/Movies"],@[@"Applications",@"square.grid.2x2",@"/Applications"],
            @[@"Volumes",@"externaldrive",@"/Volumes"]]) {
        NSButton *b = [self button:UC_GO_TO symbol:p[1] label:p[0]];
        b.identifier = p[2];
        [places addArrangedSubview:b];
    }
    [rail addSubview:places];
    _address = [NSTextField textFieldWithString:@""];
    _address.bezelStyle = NSTextFieldRoundedBezel;
    _address.target = self;
    _address.action = @selector(addressEntered:);
    _address.cell.sendsActionOnEndEditing = NO;
    _address.cell.lineBreakMode = NSLineBreakByTruncatingHead;
    _search = [NSSearchField new];
    _search.placeholderString = @"Search this folder";
    _search.sendsWholeSearchString = YES;
    _search.target = self;
    _search.action = @selector(searchEntered:);
    NSStackView *bar = [NSStackView stackViewWithViews:@[[self button:UC_GO_BACK symbol:@"chevron.left" label:nil],
        [self button:UC_GO_FORWARD symbol:@"chevron.right" label:nil],[self button:UC_GO_UP symbol:@"arrow.up" label:nil],
        _address,[self button:UC_REFRESH symbol:@"arrow.clockwise" label:nil],_search]];
    [bar setHuggingPriority:NSLayoutPriorityDefaultLow forOrientation:NSLayoutConstraintOrientationHorizontal];
    [_search.widthAnchor constraintEqualToConstant:190].active = YES;
    [_address setContentCompressionResistancePriority:200 forOrientation:NSLayoutConstraintOrientationHorizontal];
    _list = [NSTableView new];
    _list.rowHeight = 30;
    _list.usesAlternatingRowBackgroundColors = YES;
    _list.allowsMultipleSelection = YES;
    _list.style = NSTableViewStyleInset;
    _list.delegate = self;
    _list.dataSource = self;
    _list.target = self;
    _list.doubleAction = @selector(openRow:);
    [_list registerForDraggedTypes:[NSFilePromiseReceiver.readableDraggedTypes arrayByAddingObject:NSPasteboardTypeFileURL]];
    [_list setDraggingSourceOperationMask:NSDragOperationCopy forLocal:NO];
    for (NSString *name in @[@"Name",@"Size"]) {
        NSTableColumn *col = [[NSTableColumn alloc] initWithIdentifier:name];
        col.title = name;
        col.width = [name isEqual:@"Size"] ? 130 : 640;
        [_list addTableColumn:col];
    }
    _list.columnAutoresizingStyle = NSTableViewFirstColumnOnlyAutoresizingStyle;
    NSScrollView *scroll = [NSScrollView new];
    scroll.documentView = _list;
    scroll.hasVerticalScroller = YES;
    _status = [NSTextField labelWithString:@""];
    _status.font = [NSFont systemFontOfSize:12];
    _status.textColor = NSColor.secondaryLabelColor;
    _tabs = [[CQTabs alloc] initWithBrowser:_browser];
    _strip = [NSSegmentedControl segmentedControlWithLabels:@[@"Home"] trackingMode:NSSegmentSwitchTrackingSelectOne
        target:self action:@selector(selectTab:)];
    _strip.segmentDistribution = NSSegmentDistributionFillEqually;
    _strip.segmentStyle = NSSegmentStyleRounded;
    NSStackView *tabs = [NSStackView stackViewWithViews:@[_strip,[self button:UC_TAB_NEW symbol:@"plus" label:nil],
        [self button:UC_TAB_CLOSE symbol:@"xmark" label:nil]]];
    [_strip setContentCompressionResistancePriority:150 forOrientation:NSLayoutConstraintOrientationHorizontal];
    for (NSView *view in @[rail,bar,tabs,scroll,_status]) {
        [v addSubview:view];
        view.translatesAutoresizingMaskIntoConstraints = NO;
    }
    places.translatesAutoresizingMaskIntoConstraints = NO;
    [NSLayoutConstraint activateConstraints:@[
        [rail.leadingAnchor constraintEqualToAnchor:v.leadingAnchor],[rail.topAnchor constraintEqualToAnchor:v.topAnchor],
        [rail.bottomAnchor constraintEqualToAnchor:v.bottomAnchor],[rail.widthAnchor constraintEqualToConstant:184],
        [places.leadingAnchor constraintEqualToAnchor:rail.leadingAnchor constant:16],
        [places.topAnchor constraintEqualToAnchor:rail.topAnchor constant:23],
        [bar.leadingAnchor constraintEqualToAnchor:rail.trailingAnchor constant:12],
        [bar.trailingAnchor constraintEqualToAnchor:v.trailingAnchor constant:-16],
        [bar.topAnchor constraintEqualToAnchor:v.topAnchor constant:12],
        [scroll.leadingAnchor constraintEqualToAnchor:rail.trailingAnchor],
        [scroll.trailingAnchor constraintEqualToAnchor:v.trailingAnchor],
        [tabs.leadingAnchor constraintEqualToAnchor:bar.leadingAnchor],
        [tabs.trailingAnchor constraintEqualToAnchor:bar.trailingAnchor],
        [tabs.topAnchor constraintEqualToAnchor:bar.bottomAnchor constant:9],
        [scroll.topAnchor constraintEqualToAnchor:tabs.bottomAnchor constant:8],
        [scroll.bottomAnchor constraintEqualToAnchor:v.bottomAnchor constant:-32],
        [_status.leadingAnchor constraintEqualToAnchor:rail.trailingAnchor constant:18],
        [_status.bottomAnchor constraintEqualToAnchor:v.bottomAnchor constant:-9]]];
    __weak CQWindow *weakSelf = self;
    _tabs.changed = ^{ [weakSelf refresh]; };
    _tabs.closed = ^{ [weakSelf.window performClose:nil]; };
    [self refresh];
    [_window center];
    [_window makeKeyAndOrderFront:nil];
    [_window makeFirstResponder:_list];
    [NSApp activate];
}
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender { return YES; }
- (NSInteger)numberOfRowsInTableView:(NSTableView *)table { return _browser.items.count; }
- (void)tableViewSelectionDidChange:(NSNotification *)n {
    if (!_updating) _browser.selection = [_browser.items objectsAtIndexes:_list.selectedRowIndexes];
}
- (id<NSPasteboardWriting>)tableView:(NSTableView *)table pasteboardWriterForRow:(NSInteger)row {
    return [NSURL fileURLWithPath:_browser.items[row]];
}
- (NSDragOperation)tableView:(NSTableView *)table validateDrop:(id<NSDraggingInfo>)drag
                 proposedRow:(NSInteger)row proposedDropOperation:(NSTableViewDropOperation)operation {
    if (drag.draggingSource == table) return NSDragOperationNone;
    [table setDropRow:-1 dropOperation:NSTableViewDropOn];
    return NSDragOperationCopy;
}
- (BOOL)tableView:(NSTableView *)table acceptDrop:(id<NSDraggingInfo>)drag row:(NSInteger)row
    dropOperation:(NSTableViewDropOperation)operation {
    _browser.dropBoard = drag.draggingPasteboard;
    BOOL ok = [_browser ui_cmd:UC_PASTE argument:nil];
    _browser.dropBoard = nil;
    return ok;
}
- (void)tableView:(NSTableView *)table didClickTableColumn:(NSTableColumn *)column {
    [_browser ui_cmd:[column.identifier isEqual:@"Size"] ? UC_SORT_SIZE : UC_SORT_NAME argument:nil];
}
- (NSView *)tableView:(NSTableView *)table viewForTableColumn:(NSTableColumn *)column row:(NSInteger)row {
    NSString *path = _browser.items[row];
    BOOL name = [column.identifier isEqual:@"Name"];
    NSTableCellView *cell = [table makeViewWithIdentifier:column.identifier owner:self];
    if (!cell) {
        cell = [[NSTableCellView alloc] initWithFrame:NSMakeRect(0,0,column.width,30)];
        cell.identifier = column.identifier;
        NSTextField *label = [NSTextField labelWithString:@""];
        label.frame = NSMakeRect(name ? 30 : 4,6,column.width-36,18);
        label.autoresizingMask = NSViewWidthSizable;
        label.lineBreakMode = NSLineBreakByTruncatingMiddle;
        [cell addSubview:label];
        cell.textField = label;
        if (name) {
            NSImageView *image = [[NSImageView alloc] initWithFrame:NSMakeRect(2,4,22,22)];
            [cell addSubview:image];
            cell.imageView = image;
        }
    }
    cell.textField.stringValue = name ? path.lastPathComponent : [_browser detail:path];
    cell.toolTip = path;
    if (name) [self iconFor:path cell:cell];
    return cell;
}
- (void)iconFor:(NSString *)path cell:(NSTableCellView *)cell {
    cell.imageView.image = [NSWorkspace.sharedWorkspace iconForFile:path];
    if (![@[@"jpg",@"jpeg",@"png",@"heic",@"mp4",@"mov",@"m4v",@"webp",@"pdf"] containsObject:path.pathExtension.lowercaseString]) return;
    PlatStat st;
    if (!plat_stat(path.fileSystemRepresentation,&st) || (st.attrs & PLAT_ATTR_REPARSE_POINT)) return;
    NSString *key = [NSString stringWithFormat:@"%@/%llu",path,st.written];
    NSImage *image = [_thumbs objectForKey:key];
    if (image) { cell.imageView.image = image; return; }
    QLThumbnailGenerationRequest *request = [[QLThumbnailGenerationRequest alloc]
        initWithFileAtURL:[NSURL fileURLWithPath:path] size:CGSizeMake(44,44)
        scale:_window.backingScaleFactor representationTypes:QLThumbnailGenerationRequestRepresentationTypeThumbnail];
    __weak NSTableCellView *weak = cell;
    [QLThumbnailGenerator.sharedGenerator generateBestRepresentationForRequest:request
        completionHandler:^(QLThumbnailRepresentation *thumb, NSError *error) {
            if (!thumb) return;
            dispatch_async(dispatch_get_main_queue(), ^{
                [self.thumbs setObject:thumb.NSImage forKey:key];
                if ([weak.toolTip isEqual:path]) weak.imageView.image = thumb.NSImage;
            });
        }];
}
@end

int cqNative(CQBrowser *browser) {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    __attribute__((objc_precise_lifetime)) CQWindow *controller = [CQWindow new];
    controller.browser = browser;
    NSApp.delegate = controller;
    [NSApp run];
    return 0;
}
