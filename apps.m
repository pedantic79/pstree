/*
 * apps.m - which processes are regular apps, for --hide-apple
 *
 * A regular app is one in the Dock and the Command-Tab switcher: the apps
 * people open, as opposed to menu bar items (UIElement) and background
 * agents (BackgroundOnly). The type is what LaunchServices reports for
 * the running process, not the app's Info.plist, because apps such as
 * Mail can run in the background until their window is opened.
 *
 * Without a login session (ssh, launchd jobs) the list may be empty.
 */

#import <AppKit/AppKit.h>

#include <stdio.h>
#include <stdlib.h>

#include "apps.h"

static pid_t *apps = NULL;
static size_t napps = 0;
static int loaded = 0;

static void load_apps(void)
{
    @autoreleasepool {
        NSArray<NSRunningApplication *> *running =
            NSWorkspace.sharedWorkspace.runningApplications;

        if (!(apps = malloc((running.count + 1) * sizeof *apps))) {
            perror("malloc");
            exit(1);
        }
        for (NSRunningApplication *app in running)
            if (app.activationPolicy == NSApplicationActivationPolicyRegular)
                apps[napps++] = app.processIdentifier;
    }
    loaded = 1;
}

int is_regular_app(pid_t pid)
{
    size_t i;

    if (!loaded)
        load_apps();

    for (i = 0; i < napps; i++)
        if (apps[i] == pid)
            return 1;
    return 0;
}
