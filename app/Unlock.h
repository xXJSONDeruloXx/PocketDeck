// Unlocking the app without StikDebug, on iOS 27 and later: Unlock.m, with the helper in unlock/.
#import <UIKit/UIKit.h>
#include "../unlock/unlock.h"
bool in_livecontainer(void);
bool unlock_possible(void);  // this iOS can do it, and the helper came along when the app was installed
bool unlock_paired(void);
void unlock_forget(void);
// said comes on the main thread, with an UNLOCK_ number or -1 while the developer image is being downloaded
void unlock_ask(void (^said)(int outcome));
// Mobile data is this iPhone's connection. iOS then lets nothing reach its debug service, not even through the VPN, because the VPN counts as mobile data
// too. Wi-Fi does, and so does the VPN alone, if it was on before mobile data went.
bool unlock_mobile_data(void);
bool unlock_vpn(void);  // Clash Mi is connected, with whatever profile
// Whether the VPN leads to this iPhone's debug service and that knows the pairing: UNLOCK_DONE, or what is wrong
void unlock_look(void (^said)(int outcome));
// Announces the app as a computer that this iPhone can pair with: ready once that is so, and done after pairing (nil) or when it can't be done.
void pair_begin(void (^ready)(void), void (^done)(NSString *problem));
