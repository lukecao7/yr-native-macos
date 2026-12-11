// SPDX-License-Identifier: GPL-3.0-only
#include <cstdio>

#define main coastal_host_main_for_menu_test
#include "../native/macos_host/application.mm"
#undef main

static bool has_one_shortcut(NSMenu* menu, NSApplication* application, NSString* key, SEL action) {
    NSUInteger matches = 0;
    for (NSMenuItem* item in menu.itemArray) {
        if (![item.keyEquivalent isEqualToString:key]) continue;
        if (item.action != action || item.target != application ||
            item.keyEquivalentModifierMask != NSEventModifierFlagCommand) return false;
        ++matches;
    }
    return matches == 1;
}

int main() {
    @autoreleasepool {
        NSApplication* application = NSApplication.sharedApplication;
        install_app_menu(application);
        NSMenu* menu = [application.mainMenu itemAtIndex:0].submenu;
        // AppKit validates enabled state when a window is active. This test checks registration.
        if (!has_one_shortcut(menu, application, @"q", @selector(terminate:))) {
            std::fputs("Expected one Command-Q bound to this application.\n", stderr);
            return 1;
        }
        if (!has_one_shortcut(menu, application, @"h", @selector(hide:))) {
            std::fputs("Expected one Command-H bound to this application.\n", stderr);
            return 1;
        }
        if ([application.mainMenu itemWithTitle:@"File"]) {
            std::fputs("Expected the startup menu to omit session-specific save commands.\n", stderr);
            return 1;
        }
        CoastalAppDelegate* target = [CoastalAppDelegate new];
        NSMenuItem* file = install_file_menu(application, target, @selector(saveCopy:), @selector(loadSavedProgress:));
        NSMenuItem* save = [file.submenu itemWithTitle:@"Save a Copy…"];
        NSMenuItem* load = [file.submenu itemWithTitle:@"Load Saved Progress…"];
        if (file != [application.mainMenu itemWithTitle:@"File"] || file.submenu.numberOfItems != 2 ||
            save.target != target || save.action != @selector(saveCopy:) || save.keyEquivalent.length ||
            load.target != target || load.action != @selector(loadSavedProgress:) || load.keyEquivalent.length) {
            std::fputs("Expected File to register one action each for saving a copy and loading a file.\n", stderr);
            return 1;
        }
        return 0;
    }
}
