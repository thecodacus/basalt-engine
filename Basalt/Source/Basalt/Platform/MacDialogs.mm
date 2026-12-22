// The Objective-C++ half of NativeDialog, docs/design/12-Export.md section
// 12.5.2: an NSAlert is the only dialog a macOS app may show, and it has to run
// on the main thread with a running event loop.
//
// Platform #ifdefs and platform frameworks are confined to Platform/ (14 section
// 14.5).

#include "Basalt/Platform/NativeDialog.h"

#import <AppKit/AppKit.h>

#include <string>

namespace Basalt::PlatformMac
{
	void ShowAlert(const std::string& title, const std::string& message)
	{
		NSString* const alertTitle = [NSString stringWithUTF8String:title.c_str()];
		NSString* const alertMessage = [NSString stringWithUTF8String:message.c_str()];

		@autoreleasepool
		{
			NSAlert* alert = [[NSAlert alloc] init];
			[alert setMessageText:alertTitle];
			[alert setInformativeText:alertMessage];
			[alert addButtonWithTitle:@"OK"];
			[alert setAlertStyle:NSAlertStyleCritical];
			// A game started from Finder has no key window yet, so the alert is run
			// modally rather than through beginSheetModalForWindow:.
			[alert runModal];
		}
	}
} // namespace Basalt::PlatformMac