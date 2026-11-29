#import <AppKit/AppKit.h>
#import <ApplicationServices/ApplicationServices.h>
#import <CoreMIDI/CoreMIDI.h>
#include "keyboard_core.h"
#include <string.h>

static NSString *const ViewerID = @"com.inmusicbrands.remotescreenviewer";
static NSString *const DestinationName = @"Akai Network - MIDI";

@interface KeyboardApp : NSObject <NSApplicationDelegate, NSWindowDelegate> {
    TBKeys keys;
    MIDIClientRef midiClient;
    MIDIPortRef midiPort;
    CFMachPortRef eventTap;
    CFRunLoopSourceRef eventSource;
    BOOL armed;
    BOOL wasViewerFront;
}
@property (strong) NSWindow *window;
@property (strong) NSTextField *statusLabel;
@property (strong) NSButton *toggleButton;
@property (strong) NSStatusItem *statusItem;
@property (strong) NSMenuItem *toggleItem;
- (BOOL)sendBytes:(const uint8_t *)bytes count:(int)count;
- (void)editingCommand:(int)command;
- (void)syncShift:(CGEventFlags)flags viewer:(BOOL)front;
- (void)updateStatus;
- (void)disableKeyboard;
@end

static int sendMIDI(void *ctx, const uint8_t *bytes, int count) {
    return [(__bridge KeyboardApp *)ctx sendBytes:bytes count:count] ? 1 : 0;
}
static BOOL viewerIsFront(void) {
    NSString *front = NSWorkspace.sharedWorkspace.frontmostApplication.bundleIdentifier;
    return [front isEqualToString:ViewerID];
}
static CGEventRef keyboardEvent(CGEventTapProxy proxy, CGEventType type, CGEventRef event, void *ctx) {
    (void)proxy;
    KeyboardApp *app = (__bridge KeyboardApp *)ctx;
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        [app disableKeyboard];
        return event;
    }
    if (type == kCGEventFlagsChanged) {
        [app syncShift:CGEventGetFlags(event) viewer:viewerIsFront()];
        return event;
    }
    if (type != kCGEventKeyDown && type != kCGEventKeyUp) return event;
    /* Pass key releases through even after focus changes, so held notes end. */
    int code = (int)CGEventGetIntegerValueField(event, kCGKeyboardEventKeycode);
    int repeated = (int)CGEventGetIntegerValueField(event, kCGKeyboardEventAutorepeat);
    CGEventFlags flags = CGEventGetFlags(event);
    BOOL modifiers = (flags & (kCGEventFlagMaskCommand | kCGEventFlagMaskControl | kCGEventFlagMaskAlternate)) != 0;
    BOOL command = (flags & kCGEventFlagMaskCommand) && !(flags & (kCGEventFlagMaskControl | kCGEventFlagMaskAlternate));
    BOOL shift = (flags & kCGEventFlagMaskShift) != 0;
    if (viewerIsFront() && type == kCGEventKeyDown && !repeated && command) {
        if (code == 6) [app editingCommand:shift ? TB_REMOTE_REDO : TB_REMOTE_UNDO];
        else if (!shift && code == 8) [app editingCommand:TB_REMOTE_COPY];
        else if (!shift && code == 9) [app editingCommand:TB_REMOTE_PASTE];
        else if (!shift && code == 0) [app editingCommand:TB_REMOTE_SELECT_ALL];
        else if (!shift && code == 7) [app editingCommand:TB_REMOTE_CUT];
    } else if (viewerIsFront() && type == kCGEventKeyDown &&
               (flags & kCGEventFlagMaskAlternate) && !command && !shift &&
               !(flags & (kCGEventFlagMaskCommand | kCGEventFlagMaskControl))) {
        if (code == 126) [app editingCommand:TB_REMOTE_TRANSPOSE_UP];
        else if (code == 125) [app editingCommand:TB_REMOTE_TRANSPOSE_DOWN];
    }
    extern void tb_keyboard_dispatch(KeyboardApp *, int, int, int, int);
    tb_keyboard_dispatch(app, code, type == kCGEventKeyDown, repeated, viewerIsFront() && !modifiers);
    return event; /* listen only: normal Remote Viewer keyboard behavior is unchanged */
}

@implementation KeyboardApp
- (BOOL)sendBytes:(const uint8_t *)bytes count:(int)count {
    if (!midiPort || count != 3) return NO;
    MIDIEndpointRef destination = 0;
    int matches = 0;
    for (ItemCount i = 0; i < MIDIGetNumberOfDestinations(); ++i) {
        MIDIEndpointRef candidate = MIDIGetDestination(i); CFStringRef name = NULL;
        if (MIDIObjectGetStringProperty(candidate, kMIDIPropertyDisplayName, &name) == noErr && name) {
            if ([(__bridge NSString *)name isEqualToString:DestinationName]) { destination = candidate; ++matches; }
            CFRelease(name);
        }
    }
    if (matches != 1) { self.statusLabel.stringValue = @"Akai Network - MIDI is unavailable or ambiguous."; return NO; }
    union { MIDIPacketList list; uint8_t bytes[256]; } data;
    MIDIPacket *packet = MIDIPacketListInit(&data.list);
    if (!MIDIPacketListAdd(&data.list, sizeof data, packet, 0, (UInt16)count, bytes)) return NO;
    OSStatus result = MIDISend(midiPort, destination, &data.list);
    if (result != noErr) { self.statusLabel.stringValue = @"MIDI send failed; check the Akai network connection."; return NO; }
    return YES;
}
- (void)dispatchCode:(int)code down:(int)down repeated:(int)repeated allowed:(int)allowed {
    int before = keys.base;
    tbkeys_key(&keys, code, down, repeated, armed && allowed, sendMIDI, (__bridge void *)self);
    if (before != keys.base) [self updateStatus];
}
- (void)editingCommand:(int)command {
    if (armed) tbkeys_command(command, sendMIDI, (__bridge void *)self);
}
- (void)syncShift:(CGEventFlags)flags viewer:(BOOL)front {
    CGEventFlags others = kCGEventFlagMaskCommand | kCGEventFlagMaskControl | kCGEventFlagMaskAlternate;
    BOOL held = armed && front && (flags & kCGEventFlagMaskShift) && !(flags & others);
    tbkeys_shift(&keys, held, sendMIDI, (__bridge void *)self);
    BOOL toggle = armed && front && (flags & kCGEventFlagMaskCommand) &&
        !(flags & (kCGEventFlagMaskShift | kCGEventFlagMaskControl | kCGEventFlagMaskAlternate));
    tbkeys_toggle(&keys, toggle, sendMIDI, (__bridge void *)self);
}
- (void)updateStatus {
    NSString *octave = [NSString stringWithFormat:@"C%d", keys.base / 12 - 2];
    self.toggleItem.title = armed ? @"Disable Keyboard" : @"Enable Keyboard";
    self.toggleButton.title = armed ? @"Disable Keyboard" : @"Enable Keyboard";
    self.statusItem.button.title = armed ? [@"TB " stringByAppendingString:octave] : @"TB OFF";
    if (armed) self.statusLabel.stringValue = [NSString stringWithFormat:@"Enabled · %@ at A · works while Remote Screen Viewer is frontmost.", octave];
    else self.statusLabel.stringValue = @"Off · no keys are sent. Enable when TrackerBoy is visible.";
}
- (void)disableKeyboard {
    armed = NO;
    tbkeys_release(&keys, sendMIDI, (__bridge void *)self);
    if (eventTap) CGEventTapEnable(eventTap, false);
    [self updateStatus];
}
- (void)toggleKeyboard:(id)sender {
    (void)sender;
    if (armed) { [self disableKeyboard]; return; }
    if (!CGPreflightListenEventAccess()) {
        (void)CGRequestListenEventAccess();
        self.statusLabel.stringValue = @"Allow Input Monitoring in macOS Settings, then reopen this app.";
        return;
    }
    if (!eventTap) {
        CGEventMask mask = CGEventMaskBit(kCGEventKeyDown) | CGEventMaskBit(kCGEventKeyUp) |
                           CGEventMaskBit(kCGEventFlagsChanged);
        eventTap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap, kCGEventTapOptionListenOnly, mask, keyboardEvent, (__bridge void *)self);
        if (!eventTap) { self.statusLabel.stringValue = @"Keyboard access unavailable; check Input Monitoring."; return; }
        eventSource = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, eventTap, 0);
        CFRunLoopAddSource(CFRunLoopGetMain(), eventSource, kCFRunLoopCommonModes);
    }
    CGEventTapEnable(eventTap, true);
    armed = YES;
    wasViewerFront = viewerIsFront();
    [self updateStatus];
}
- (void)checkFocus:(NSTimer *)timer {
    (void)timer;
    BOOL front = viewerIsFront();
    if (!front && wasViewerFront) tbkeys_release(&keys, sendMIDI, (__bridge void *)self);
    if (!front || !armed) tbkeys_release(&keys, sendMIDI, (__bridge void *)self); /* retry a failed release */
    else [self syncShift:CGEventSourceFlagsState(kCGEventSourceStateCombinedSessionState) viewer:YES];
    wasViewerFront = front;
}
- (void)showControls:(id)sender { (void)sender; [self.window makeKeyAndOrderFront:nil]; [NSApp activateIgnoringOtherApps:YES]; }
- (void)quitApp:(id)sender { (void)sender; [NSApp terminate:nil]; }
- (void)windowWillClose:(NSNotification *)notification { (void)notification; [self disableKeyboard]; }
- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    tbkeys_init(&keys);
    if (MIDIClientCreate(CFSTR("TrackerBoy Keyboard"), NULL, NULL, &midiClient) != noErr ||
        MIDIOutputPortCreate(midiClient, CFSTR("Keyboard"), &midiPort) != noErr) {
        NSAlert *a=[NSAlert new]; a.messageText=@"Could not open MIDI"; a.informativeText=@"Check the Mac MIDI service and try again."; [a runModal]; [NSApp terminate:nil]; return;
    }
    self.statusItem = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
    NSMenu *menu = [NSMenu new];
    [menu addItemWithTitle:@"Show Controls" action:@selector(showControls:) keyEquivalent:@""];
    self.toggleItem = [menu addItemWithTitle:@"Enable Keyboard" action:@selector(toggleKeyboard:) keyEquivalent:@""];
    [menu addItem:NSMenuItem.separatorItem];
    [menu addItemWithTitle:@"Quit TrackerBoy Keyboard" action:@selector(quitApp:) keyEquivalent:@""];
    for (NSMenuItem *item in menu.itemArray) if (item.action) item.target = self;
    self.statusItem.menu = menu;
    self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0,0,560,348)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable|NSWindowStyleMaskMiniaturizable
        backing:NSBackingStoreBuffered defer:NO];
    self.window.title = @"TrackerBoy Keyboard"; self.window.delegate = self; [self.window center];
    NSView *view = self.window.contentView;
    NSTextField *title=[NSTextField labelWithString:@"Computer keys for TrackerBoy"];
    title.font=[NSFont boldSystemFontOfSize:20]; title.frame=NSMakeRect(24,298,510,26); [view addSubview:title];
    NSTextField *body=[NSTextField wrappingLabelWithString:
        @"1. Select REMOTE as the TrackerBoy MPC track’s MIDI input.\n2. Enable here, then bring Remote Screen Viewer to the front.\n3. AWSEDFTGYHUJKOL play notes; Z/X change octave.\n   Shift-arrows/Shift-click select ranges; ⌘-click toggles steps.\n   Option-Up/Down transposes; Enter opens; Esc closes.\n   Delete clears; ⌘A selects all; ⌘X cuts; ⌘C/⌘V copy/paste.\n   ⌘Z/⇧⌘Z undo/redo in MIDI mode.\n\nEnable only while editing TrackerBoy: keys remain visible to the viewer."];
    body.frame=NSMakeRect(24,105,512,178); body.font=[NSFont systemFontOfSize:14]; [view addSubview:body];
    self.statusLabel=[NSTextField wrappingLabelWithString:@""]; self.statusLabel.frame=NSMakeRect(24,64,512,32); self.statusLabel.font=[NSFont systemFontOfSize:12]; [view addSubview:self.statusLabel];
    self.toggleButton=[NSButton buttonWithTitle:@"Enable Keyboard" target:self action:@selector(toggleKeyboard:)];
    self.toggleButton.frame=NSMakeRect(24,20,165,32); self.toggleButton.bezelStyle=NSBezelStyleRounded; [view addSubview:self.toggleButton];
    NSTextField *privacy=[NSTextField labelWithString:@"Requires macOS Input Monitoring permission."];
    privacy.frame=NSMakeRect(203,27,325,18); privacy.font=[NSFont systemFontOfSize:11]; [view addSubview:privacy];
    [NSTimer scheduledTimerWithTimeInterval:0.2 target:self selector:@selector(checkFocus:) userInfo:nil repeats:YES];
    [self updateStatus]; [self showControls:nil];
}
- (void)applicationWillTerminate:(NSNotification *)notification {
    (void)notification;
    [self disableKeyboard];
    if (eventSource) { CFRunLoopRemoveSource(CFRunLoopGetMain(), eventSource, kCFRunLoopCommonModes); CFRelease(eventSource); }
    if (eventTap) CFRelease(eventTap);
    if (midiPort) MIDIPortDispose(midiPort);
    if (midiClient) MIDIClientDispose(midiClient);
}
@end

void tb_keyboard_dispatch(KeyboardApp *app, int code, int down, int repeated, int allowed) {
    [app dispatchCode:code down:down repeated:repeated allowed:allowed];
}
int main(void) { @autoreleasepool { NSApplication *app=[NSApplication sharedApplication]; KeyboardApp *delegate=[KeyboardApp new]; app.delegate=delegate; [app setActivationPolicy:NSApplicationActivationPolicyRegular]; [app run]; } return 0; }
