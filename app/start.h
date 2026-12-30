#import <UIKit/UIKit.h>
/* LiveContainer loads the app into its own process, beside its frameworks and tweaks: plain class names (App, Screen, Image...) could be
 * taken there, and then NSClassFromString and UIKit find the other class. Each class goes by "Droidmony" + its name at run time. */
#ifndef DROIDMONY_CLASS
#define DROIDMONY_CLASS(n) __attribute__((objc_runtime_name("Droidmony" #n)))
#endif
/* The start animation (start.m). It begins when it gets a window; over: it has come to rest. */
DROIDMONY_CLASS(Splash) @interface Splash : UIView
- (bool)over;
@end
