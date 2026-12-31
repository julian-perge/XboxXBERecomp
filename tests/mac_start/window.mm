#import <AppKit/AppKit.h>

#include <csignal>
#include <cstdio>

static NSWindow* g_window;

int main() {
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    NSRect primary = NSScreen.screens.firstObject.frame;
    NSRect place = NSMakeRect(40, primary.size.height - 60 - 200, 320, 200);
    g_window = [[NSWindow alloc] initWithContentRect:place styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    g_window.animationBehavior = NSWindowAnimationBehaviorNone;
    [g_window orderBack:nil];
    std::signal(SIGUSR1, SIG_IGN);
    dispatch_source_t hide = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGUSR1, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(hide, ^{
      [g_window orderOut:nil];
      std::puts("hidden");
      std::fflush(stdout);
    });
    dispatch_resume(hide);
    std::puts("shown");
    std::fflush(stdout);
    [NSApp run];
}
