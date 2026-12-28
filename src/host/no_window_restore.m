#import <Foundation/Foundation.h>

// Has macOS bring back no windows from the last run, for this process alone
// and before AppKit starts. After a run that crashed it would otherwise stop
// the next at a "reopen its windows?" prompt, over nothing: the game keeps no
// window state.
void ghc_no_window_restore(void)
{
    @autoreleasepool
    {
        [[NSUserDefaults standardUserDefaults] registerDefaults:@{@"ApplePersistenceIgnoreState" : @YES}];
    }
}
