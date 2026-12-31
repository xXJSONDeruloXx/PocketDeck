// The compositor for a game's picture (Gamescope.m). Its numbers are gamescope's.
#import <QuartzCore/CAMetalLayer.h>
typedef struct {
    int fps;        // the most pictures a second, 0 for no limit
    int filter;     // 0 linear, 1 nearest, 5 SGSR with RCAS ("Sharp")
    int scaler;     // 0 auto, 1 integer, 2 fit, 3 fill, 4 stretch
    int sharpness;  // 0 the most, 20 the least
} GamescopeWants;
extern GamescopeWants gamescope_wants;
@interface GameLayer : CAMetalLayer
@end
void gamescope_output(int w, int h);
void gamescope_shown(void);  // a game shows a picture
extern _Atomic int gamescope_unfiltered;  // how many surfaces of MoltenVK's there are, which shows its pictures itself, without the filters
void gamescope_vblank(double at, int hz);
