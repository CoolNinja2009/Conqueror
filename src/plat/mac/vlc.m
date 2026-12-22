/* The optional VLC 3 installation supplies libvlc and the codecs. */
#import <Cocoa/Cocoa.h>
#import <Metal/Metal.h>
#include <dlfcn.h>

typedef unsigned (*VideoFormat)(void **, char *, unsigned *, unsigned *, unsigned *, unsigned *);
typedef void *(*VideoLock)(void *, void **);
typedef void (*VideoUnlock)(void *, void *, void *const *);
typedef void (*VideoDisplay)(void *, void *);

#define VLC_FUNCTIONS(X) \
    X(const char *,get_version,(void)) \
    X(void *,new,(int,const char *const *)) \
    X(void,release,(void *)) \
    X(void *,media_new_path,(void *,const char *)) \
    X(void,media_release,(void *)) \
    X(void *,media_player_new_from_media,(void *)) \
    X(void,media_player_set_nsobject,(void *,void *)) \
    X(void,video_set_callbacks,(void *,VideoLock,VideoUnlock,VideoDisplay,void *)) \
    X(void,video_set_format_callbacks,(void *,VideoFormat,void (*)(void *))) \
    X(int,media_player_play,(void *)) \
    X(void,media_player_pause,(void *)) \
    X(void,media_player_stop,(void *)) \
    X(int,media_player_get_state,(void *)) \
    X(int64_t,media_player_get_time,(void *)) \
    X(void,media_player_set_time,(void *,int64_t)) \
    X(void,media_player_release,(void *))

#define DECLARE(type,name,args) static type (*vlc_##name) args;
VLC_FUNCTIONS(DECLARE)

@interface CQVideo : NSView <NSWindowDelegate>
@property(nonatomic) void *player;
@property(nonatomic) NSUInteger width,height,pitch;
@property(nonatomic) void *pixels;
@property(atomic,strong) NSImage *frameImage;
@end

/* LibVLC's normal macOS output requires OpenGL. Use an aligned software buffer on a VM. */
static unsigned format(void **opaque, char *chroma, unsigned *w, unsigned *h, unsigned *pitch, unsigned *lines) {
    if (!*w || !*h || *w > 16384 || *h > 16384) return 0;
    CQVideo *view = (__bridge CQVideo *)*opaque;
    double scale = MIN(1.0,MIN(1920.0 / *w,1080.0 / *h));
    view.width = *w = MAX(1,(unsigned)(*w * scale));
    view.height = *h = MAX(1,(unsigned)(*h * scale));
    memcpy(chroma,"RV32",4);
    *pitch = (*w * 4 + 31) & ~31u;
    *lines = *h;
    void *pixels = NULL;
    if (posix_memalign(&pixels,32,(size_t)*pitch * *h)) return 0;
    free(view.pixels);
    view.pixels = pixels;
    view.pitch = *pitch;
    return 1;
}
static void *lockFrame(void *opaque, void **planes) {
    CQVideo *view = (__bridge CQVideo *)opaque;
    return *planes = view.pixels;
}
static void unlockFrame(void *opaque, void *picture, void *const *planes) {
    @autoreleasepool {
        CQVideo *view = (__bridge CQVideo *)opaque;
        size_t width = view.width, height = view.height;
        NSData *data = [NSData dataWithBytes:picture length:view.pitch*height];
        CGDataProviderRef provider = CGDataProviderCreateWithCFData((__bridge CFDataRef)data);
        CGColorSpaceRef color = CGColorSpaceCreateDeviceRGB();
        CGImageRef image = CGImageCreate(width,height,8,32,view.pitch,color,
            kCGBitmapByteOrder32Little | kCGImageAlphaNoneSkipFirst,provider,NULL,false,kCGRenderingIntentDefault);
        if (image) {
            view.frameImage = [[NSImage alloc] initWithCGImage:image size:NSMakeSize(width,height)];
            CGImageRelease(image);
        }
        CGColorSpaceRelease(color);
        CGDataProviderRelease(provider);
    }
}
static void displayFrame(void *opaque, void *picture) {
    CQVideo *view = (__bridge CQVideo *)opaque;
    dispatch_async(dispatch_get_main_queue(), ^{ view.needsDisplay = YES; });
}
@implementation CQVideo
- (void)dealloc { free(_pixels); }
- (void)drawRect:(NSRect)dirty {
    [NSColor.blackColor setFill];
    NSRectFill(self.bounds);
    NSImage *image = self.frameImage;
    if (!image) return;
    CGFloat scale = MIN(NSWidth(self.bounds)/image.size.width,NSHeight(self.bounds)/image.size.height);
    CGFloat w = image.size.width*scale, h = image.size.height*scale;
    [image drawInRect:NSMakeRect(NSMidX(self.bounds)-w/2,NSMidY(self.bounds)-h/2,w,h)];
}
- (BOOL)acceptsFirstResponder { return YES; }
- (void)windowWillClose:(NSNotification *)note {
    [NSApp stop:nil];
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined location:NSZeroPoint modifierFlags:0
        timestamp:0 windowNumber:0 context:nil subtype:0 data1:0 data2:0] atStart:NO];
}
- (void)keyDown:(NSEvent *)event {
    switch (event.keyCode) {
    case 49: vlc_media_player_pause(_player); break;
    case 123: case 124: {
        int64_t pos = vlc_media_player_get_time(_player) + (event.keyCode == 123 ? -5000 : 5000);
        vlc_media_player_set_time(_player, MAX(pos,0));
        break;
    }
    case 53: [self.window performClose:nil]; break;
    case 3: [self.window toggleFullScreen:nil]; break;
    default: [super keyDown:event]; break;
    }
}
@end

int main(int argc, const char **argv) {
    @autoreleasepool {
        if (argc != 2) return 2;
#ifndef CQ_VLC_LIBRARY
#define CQ_VLC_LIBRARY "/Applications/VLC.app/Contents/MacOS/lib/libvlc.dylib"
#endif
        void *lib = dlopen(CQ_VLC_LIBRARY, RTLD_NOW | RTLD_LOCAL);
        if (!lib) { fprintf(stderr,"VLC: %s\n",dlerror()); return 3; }
#define LOAD(type,name,args) if (!(vlc_##name = dlsym(lib, "libvlc_" #name))) return 3;
        VLC_FUNCTIONS(LOAD)
        if (strncmp(vlc_get_version(),"3.",2)) return 3;
        if (!strcmp(argv[1], "--version")) { puts(vlc_get_version()); return 0; }
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSString *plugins = [@CQ_VLC_LIBRARY.stringByDeletingLastPathComponent.stringByDeletingLastPathComponent
            stringByAppendingPathComponent:@"plugins"];
        setenv("VLC_PLUGIN_PATH",plugins.fileSystemRepresentation,1);
        const char *opts[] = {"--no-video-title-show", "--no-media-library"};
        void *instance = vlc_new(2,opts);
        if (!instance) return 4;
        void *media = vlc_media_new_path(instance,argv[1]);
        if (!media) { vlc_release(instance); return 4; }
        void *player = vlc_media_player_new_from_media(media);
        vlc_media_release(media);
        if (!player) { vlc_release(instance); return 4; }
        NSWindow *window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,960,540)
            styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskResizable|NSWindowStyleMaskMiniaturizable
            backing:NSBackingStoreBuffered defer:NO];
        window.releasedWhenClosed = NO;
        window.title = @(argv[1]).lastPathComponent;
        window.backgroundColor = NSColor.blackColor;
        CQVideo *view = [[CQVideo alloc] initWithFrame:window.contentView.bounds];
        view.player = player;
        window.contentView = view;
        window.delegate = view;
        [window center];
        [window makeKeyAndOrderFront:nil];
        [window makeFirstResponder:view];
        [NSApp activate];
        if (MTLCreateSystemDefaultDevice()) vlc_media_player_set_nsobject(player, (__bridge void *)view);
        else {
            vlc_video_set_callbacks(player,lockFrame,unlockFrame,displayFrame,(__bridge void *)view);
            vlc_video_set_format_callbacks(player,format,NULL);
        }
        int result = vlc_media_player_play(player);
        if (!result) {
            NSTimer *timer = [NSTimer scheduledTimerWithTimeInterval:0.5 repeats:YES block:^(NSTimer *t) {
                int state = vlc_media_player_get_state(player);
                if (state == 6 || state == 7) [window close];
                else {
                    long long seconds = MAX(0,vlc_media_player_get_time(player)/1000);
                    window.title = [NSString stringWithFormat:@"%@   %lld:%02lld", @(argv[1]).lastPathComponent, seconds/60, seconds%60];
                }
            }];
            [NSApp run];
            [timer invalidate];
            result = vlc_media_player_get_state(player) == 7;
        }
        vlc_media_player_stop(player);
        vlc_media_player_release(player);
        vlc_release(instance);
        return result ? 5 : 0;
    }
}
