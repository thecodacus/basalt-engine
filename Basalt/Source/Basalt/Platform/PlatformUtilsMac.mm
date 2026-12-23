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

#include <spawn.h>
#include <string>
#include <vector>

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

	// Hands `path` to Launch Services. `open` is the supported programmatic route and
	// works for both files and directories; the Cocoa alternatives (NSWorkspace in a
	// run loop, LSSharedFileList) either need an event loop or are deprecated.
	Result<void> OpenWithDefaultApplication(const std::filesystem::path& path)
	{
		const std::string target = path.string(); // check-allow: string()
		std::vector<char*> arguments;
		std::string program = "open";
		arguments.push_back(program.data());
		arguments.push_back(const_cast<char*>(target.c_str()));
		arguments.push_back(nullptr);

		pid_t child = 0;
		const int status = ::posix_spawnp(&child, program.c_str(), nullptr, nullptr, arguments.data(), nullptr);
		if (status != 0)
		{
			return MakeError(ErrorCode::IoError, "OpenWithDefaultApplication: could not start open for '{}'", target);
		}
		return {};
	}
} // namespace Basalt::PlatformMac
