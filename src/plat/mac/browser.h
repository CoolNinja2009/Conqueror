#import <Cocoa/Cocoa.h>
#include "ui_commands.h"

@interface CQBrowser : NSObject
@property(nonatomic,readonly) NSString *path;
@property(nonatomic,readonly) NSArray<NSString *> *items;
@property(nonatomic,readonly) NSString *message;
@property(nonatomic,readonly) BOOL hidden;
@property(nonatomic,copy) NSArray<NSString *> *selection;
@property(nonatomic,copy) void (^changed)(void);
@property(nonatomic,copy) BOOL (^tabAction)(UiCmd);
@property(nonatomic,strong) NSPasteboard *dropBoard;
- (BOOL)navigate:(NSString *)path;
- (BOOL)submit:(NSString *)text;
- (BOOL)ui_cmd:(UiCmd)command argument:(NSString *)argument;
- (BOOL)isFolder:(NSString *)item;
- (NSString *)detail:(NSString *)item;
@end

@interface CQTabs : NSObject
@property(nonatomic,readonly) NSArray<CQBrowser *> *all;
@property(nonatomic,readonly) CQBrowser *current;
@property(nonatomic,copy) void (^changed)(void);
@property(nonatomic,copy) void (^closed)(void);
- (instancetype)initWithBrowser:(CQBrowser *)browser;
- (void)select:(NSUInteger)index;
@end

NSArray<NSString *> *cqSearch(NSString *root, NSString *text, BOOL contents, BOOL hidden, NSError **error);
BOOL cqRunTool(UiCmd command, NSArray<NSString *> *paths, NSError **error);
int cqNative(CQBrowser *browser);
NSString *cqVersionMessage(NSData *data, NSString *installed);
