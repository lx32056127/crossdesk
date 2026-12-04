#include "file_trash.h"
#import <Foundation/Foundation.h>

namespace crossdesk {
bool MoveFileToTrash(const std::filesystem::path& path) {
  @autoreleasepool {
    NSString* value = [NSString stringWithUTF8String:path.c_str()];
    if (!value) return false;
    NSURL* url = [NSURL fileURLWithPath:value];
    return [[NSFileManager defaultManager] trashItemAtURL:url
        resultingItemURL:nil error:nil];
  }
}
}
