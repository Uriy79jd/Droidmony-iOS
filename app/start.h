#import <UIKit/UIKit.h>
/* LiveContainer loads the app into its own process, beside its frameworks and tweaks: plain class names (App, Screen, Image...) could be
 * taken there, and then NSClassFromString and UIKit find the other class. Each class goes by "Droidmony" + its name at run time. */
#ifndef DROIDMONY_CLASS
#define DROIDMONY_CLASS(n) __attribute__((objc_runtime_name("Droidmony" #n)))
#endif
/* The start animation (start.m): "Harbor". It begins when it gets a window and stays until HarmonyOS draws its own boot animation;
 * over: its opening has played. progress: the install's step, share (0..1, or -1) and numbers under the word. */
DROIDMONY_CLASS(Splash) @interface Splash : UIView
- (bool)over;
- (void)progress:(NSString *)title share:(double)share detail:(NSString *)detail;
- (void)progressDone;
@end
