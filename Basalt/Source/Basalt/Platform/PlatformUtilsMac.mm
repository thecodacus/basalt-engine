// The Objective-C++ half of PlatformUtils, docs/design/03-CoreSystems.md
// section 3.14. Compiled only on macOS, where the Cocoa file manager is the only
// supported way to move an item into the Trash: it keeps the item's metadata and
// lets Finder put it back where it came from.
//
// Platform #ifdefs and platform frameworks are confined to Platform/ (14 section
// 14.5), which is why the Trash call lives here and not in PlatformUtils.cpp.

#include "Basalt/Platform/PlatformUtils.h"

#import <Foundation/Foundation.h>
#import <AppKit/AppKit.h>

#include <string>

namespace Basalt::PlatformMac
{
	// Moves `path` into the Trash and answers with an empty Result, or with the
	// file manager's own message.
	Result<void> MoveToTrash(const std::filesystem::path& path)
	{
		NSError* error = nullptr;
		// Not `const NSString*`: fileURLWithPath: takes an NSString*, and in
		// Objective-C++ dropping the qualifier on the way in is an error, not a
		// warning (-Werror turns the diagnostic into the build stopping).
		NSString* const source = [NSString stringWithUTF8String:path.string().c_str()]; // check-allow: string()
		NSURL* resultingUrl = nil;
		const BOOL moved = [[NSFileManager defaultManager] trashItemAtURL:[NSURL fileURLWithPath:source]
													  resultingItemURL:&resultingUrl
																 error:&error];
		if (!moved)
		{
			const std::string message = error != nullptr ? std::string{ error.localizedDescription.UTF8String } : std::string{};
			return MakeError(ErrorCode::IoError, "MoveToTrash: {}", message.empty() ? "the Trash refused the item" : message);
		}
		return {};
	}
} // namespace Basalt::PlatformMac
