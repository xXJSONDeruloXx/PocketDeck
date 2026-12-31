"""Exercise the actual Setup callbacks with controlled completion order and no IO."""
import sys,pathlib
s=pathlib.Path('app/Setup.m').read_text()
def method(name):
 a=s.index('- (void)'+name)
 return s[a:s.index('\n}',a)+2]
code=r'''
#import <Foundation/Foundation.h>
#include "unlock/unlock.h"
static int forgotten,checked;
static long long storage_free(void) { return 0; }
static bool shell_standalone(void) { return false; }
static bool paired=true, active=true,own=true;
static bool unlock_vpn(void) { return false; }
static void (^callback)(int);
static void unlock_look(void (^answer)(int)){checked++;callback=answer;}
static void unlock_forget(void){paired=false;forgotten++;}
static bool unlock_paired(void){return paired;}
#define UIApplicationStateActive 1
@interface Status : NSObject
@property BOOL applicationState;
@end
@implementation Status
@end
static Status *state;
#define NOT_PAIRED @"expired"
enum {HOME};
#define SAVED prefs
static NSMutableDictionary *prefs;
@interface NSMutableDictionary (Testing)
-(void)setBool:(BOOL)v forKey:(NSString*)key;
@end
@implementation NSMutableDictionary (Testing)
-(void)setBool:(BOOL)v forKey:(NSString*)key{self[key]=@(v);}
@end
@interface Setup : NSObject
@property NSString *problem;
@property int vpn;
@property long long space;
@property bool looking,started,starting,asking,signedStart,downloadingSigned,waiting,connecting;
@property int asked;
'''
code+='\n'.join(line for line in s.splitlines() if line.startswith('@property') and 'Generation' in line)
code+='''
@end
@implementation Setup
-(bool)own {return prefs[@"unlockItself"]?[prefs[@"unlockItself"] boolValue]:own;}
-(void)refresh {} -(int)page {return HOME;}
-(void)stop:(NSString*)s {abort();} -(void)added {} -(void)wayFailed:(NSString*)s {abort();}
-(void)go:(bool)starting {self.starting=starting;} -(void)ask {self.asked++;}
'''
for m in ('look {','again {','reset:','useOwn:'):
 code+=method(m).replace('[SAVED setBool:own forKey:@"unlockItself"];','[prefs setBool:own forKey:@"unlockItself"];').replace('UIApplication.sharedApplication','state').replace('if (steam) valve_forget();','if (steam) abort();')+'\n'
code+=r'''
@end
int main(void){ @autoreleasepool {
 state=[Status new];state.applicationState=active;
 int n=0,bad=0;
 for(int scenario=0;scenario<10;scenario++)for(int outcome=0;outcome<=2;outcome++){
    own=true;paired=true;forgotten=checked=0;state.applicationState=true;
    prefs=[NSMutableDictionary new];Setup *s=[Setup new];s.vpn=-1;
    [s look]; if(checked!=1)abort();
    if(scenario==1)[s again];
    if(scenario==2){[s reset:false];paired=true;}
    if(scenario==3)state.applicationState=false;
    if(scenario==4)s.starting=true;
    if(scenario==5)[s useOwn:false];
    if(scenario==6){[s useOwn:false];[s useOwn:true];}
    if(scenario==7){[s again];[s again];[s again];}
    if(scenario==8)s.started=true;
    if(scenario==9)s.waiting=true;
    callback(outcome);
    bool ok=scenario==0?(s.vpn==(outcome==UNLOCK_DONE)&&forgotten==(outcome==UNLOCK_NOT_PAIRED)):
      (!forgotten&&s.vpn==-1&&!prefs[@"setUp"]&&!s.problem);
    if(scenario==9){bool done=outcome==UNLOCK_DONE;ok=s.vpn==done&&s.asked==done&&s.starting==done&&s.waiting==!done&&forgotten==(outcome==UNLOCK_NOT_PAIRED);}
    else ok=ok&&!s.asked;
    if(scenario==2)ok=forgotten==1&&paired&&s.vpn==-1&&!prefs[@"setUp"]&&!s.problem;
    if(scenario==1||scenario==6||scenario==7){ok=ok&&checked==2;if(checked==2){callback(UNLOCK_NOT_REACHED);ok=ok&&s.vpn==0&&!s.looking;}}
    if(!ok)bad++;
    n++;
 }
 printf("scenarios=%d outcomes=3 checks=%d failed=%d\n",10,n,bad);
 return bad>0;
}}
'''
pathlib.Path(sys.argv[1]).write_text(code)
