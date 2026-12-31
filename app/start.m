/* What is there until HarmonyOS draws its own boot animation: the word "Harbor", its letters rising softly into place one after another,
 * a hairline drawn out beneath it, then a slow band of light passing over the word every few seconds while a faint blue glow breathes behind
 * it. Under it, while HarmonyOS is installed, the step, a thin progress bar and the numbers. All of it is handed to Core Animation at once
 * and played by iOS, since the processor is busy (downloading, converting, starting a system). With Reduce Motion it only fades in. */
#import <CoreText/CoreText.h>
#import <UIKit/UIKit.h>
#import "start.h"

static const double RISE = 0.9, STAGGER = 0.085, LINE = 0.95, SWEEP = 1.7, AGAIN = 3.6;

static CAMediaTimingFunction *ease_out(void) { return [CAMediaTimingFunction functionWithControlPoints:0.16 :1 :0.3 :1]; }
static CAMediaTimingFunction *ease(void) { return [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionEaseInEaseOut]; }
static CABasicAnimation *from_to(NSString *key, id a, id b, double at, double length, CAMediaTimingFunction *f) {
    CABasicAnimation *x = [CABasicAnimation animationWithKeyPath:key];
    x.fromValue = a, x.toValue = b, x.beginTime = at, x.duration = length, x.timingFunction = f;
    x.fillMode = kCAFillModeBoth, x.removedOnCompletion = NO;
    return x;
}
static CGPathRef letter(CTFontRef f, unichar c, CGFloat *wide) CF_RETURNS_RETAINED;
static CGPathRef letter(CTFontRef f, unichar c, CGFloat *wide) {           /* with y going down, on the line y = 0 */
    CGGlyph g = 0; CGSize s = CGSizeZero; CGAffineTransform over = CGAffineTransformMakeScale(1, -1);
    CTFontGetGlyphsForCharacters(f, &c, &g, 1);
    CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, &g, &s, 1);
    *wide = s.width;
    CGPathRef p = CTFontCreatePathForGlyph(f, g, &over);
    return p ?: CGPathCreateMutable();
}
static UIImage *glow(CGFloat size, UIColor *color) {
    return [[[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(size, size)] imageWithActions:^(UIGraphicsImageRendererContext *r) {
        CGColorSpaceRef s = CGColorSpaceCreateDeviceRGB();
        const CGFloat at[3] = { 0, 0.45, 1 };
        NSArray *c = @[ (id)color.CGColor, (id)[color colorWithAlphaComponent:CGColorGetAlpha(color.CGColor) * 0.35].CGColor, (id)[color colorWithAlphaComponent:0].CGColor ];
        CGGradientRef g = CGGradientCreateWithColors(s, (__bridge CFArrayRef)c, at);
        CGContextDrawRadialGradient(r.CGContext, g, CGPointMake(size / 2, size / 2), 0, CGPointMake(size / 2, size / 2), size / 2, 0);
        CGGradientRelease(g), CGColorSpaceRelease(s);
    }];
}

@implementation Splash { CALayer *all; CGSize made; CFTimeInterval began; UILabel *step, *numbers; CALayer *track, *bar; double share; }
- (instancetype)initWithFrame:(CGRect)r {
    if (!(self = [super initWithFrame:r])) return nil;
    self.backgroundColor = UIColor.blackColor, self.userInteractionEnabled = NO, self.clipsToBounds = YES;
    self.isAccessibilityElement = YES, self.accessibilityLabel = @"Harbor is starting";
    step = [UILabel new], numbers = [UILabel new];
    step.font = [UIFont systemFontOfSize:15 weight:UIFontWeightMedium], step.textColor = [UIColor colorWithWhite:0.86 alpha:1];
    numbers.font = [UIFont monospacedDigitSystemFontOfSize:12 weight:UIFontWeightRegular], numbers.textColor = [UIColor colorWithWhite:0.55 alpha:1];
    for (UILabel *l in @[ step, numbers ]) l.textAlignment = NSTextAlignmentCenter, l.numberOfLines = 0, l.alpha = 0, [self addSubview:l];
    track = [CALayer new], bar = [CALayer new];
    track.backgroundColor = [UIColor colorWithWhite:1 alpha:0.12].CGColor, track.cornerRadius = 1.5, track.opacity = 0;
    bar.backgroundColor = [UIColor colorWithRed:0.42 green:0.66 blue:1 alpha:1].CGColor, bar.cornerRadius = 1.5, bar.anchorPoint = CGPointZero;
    [track addSublayer:bar];
    share = -1;
    return self;
}
- (bool)over { return began && CACurrentMediaTime() - began > LINE + 0.8; }
- (void)progress:(NSString *)title share:(double)s detail:(NSString *)detail {
    bool first = step.alpha == 0;
    step.text = title, numbers.text = detail, share = s;
    self.accessibilityValue = [NSString stringWithFormat:@"%@. %@", title ?: @"", detail ?: @""];
    if (first) [UIView animateWithDuration:0.6 animations:^{ self->step.alpha = 1, self->numbers.alpha = 1; }];
    track.opacity = s >= 0 ? 1 : 0;
    [self setNeedsLayout];
}
- (void)progressDone { [UIView animateWithDuration:0.4 animations:^{ self->step.alpha = 0, self->numbers.alpha = 0; }]; track.opacity = 0; }
- (void)layoutSubviews {
    [super layoutSubviews];
    CGSize b = self.bounds.size;
    CGFloat w = MIN(b.width - 48, 340), y = b.height * 0.47 + MIN(b.width, b.height) * 0.16;
    step.frame = CGRectMake((b.width - w) / 2, y, w, 22);
    track.frame = CGRectMake((b.width - w * 0.7) / 2, y + 32, w * 0.7, 3);
    [CATransaction begin]; [CATransaction setAnimationDuration:0.35];
    bar.bounds = CGRectMake(0, 0, track.bounds.size.width * MAX(0, MIN(1, share)), 3);
    [CATransaction commit];
    CGSize n = [numbers sizeThatFits:CGSizeMake(w, 200)];
    numbers.frame = CGRectMake((b.width - w) / 2, y + 46, w, n.height);
    if (!self.window || CGSizeEqualToSize(made, b) || b.width < 1) return;
    made = b;
    if (!began) began = CACurrentMediaTime();
    [all removeFromSuperlayer];
    all = [CALayer new], all.frame = self.bounds, all.beginTime = [self.layer convertTime:began fromLayer:nil], all.fillMode = kCAFillModeBoth;   /* a new size goes on where it was */
    [self.layer insertSublayer:all atIndex:0];
    if (!track.superlayer) [self.layer addSublayer:track];
    [self word:CGPointMake(b.width / 2, b.height * 0.47)];
}

- (void)word:(CGPoint)middle {
    static const char text[] = "Harbor";
    enum { N = sizeof text - 1 };
    bool calm = UIAccessibilityIsReduceMotionEnabled();
    UIFont *font = [UIFont systemFontOfSize:100 weight:UIFontWeightSemibold];
    UIFontDescriptor *round = [font.fontDescriptor fontDescriptorWithDesign:UIFontDescriptorSystemDesignDefault];
    CTFontRef f = (__bridge_retained CTFontRef)[UIFont fontWithDescriptor:round ?: font.fontDescriptor size:100];
    CGFloat track_ = 2.5, wide[N], sum = 0; CGPathRef p[N];
    for (int i = 0; i < N; i++) p[i] = letter(f, text[i], &wide[i]), sum += wide[i] + (i + 1 < N ? track_ : 0);
    CGFloat w = MIN(made.width, made.height) * 0.56, scale = w / sum, cap = CTFontGetCapHeight(f) * scale, left = middle.x - w / 2, base = middle.y + cap / 2;
    CGAffineTransform small = CGAffineTransformMakeScale(scale, scale);

    /* a faint blue glow behind the word, breathing slowly */
    CALayer *halo = [CALayer new];
    halo.contents = (id)glow(256, [UIColor colorWithRed:0.16 green:0.36 blue:1 alpha:0.42]).CGImage;
    halo.bounds = CGRectMake(0, 0, w * 1.9, w * 1.15), halo.position = CGPointMake(middle.x, middle.y), halo.opacity = 0;
    [halo addAnimation:from_to(@"opacity", @0, @0.55, 0.2, 1.6, ease()) forKey:@"come"];
    if (!calm) {
        CABasicAnimation *breathe = from_to(@"opacity", @0.55, @0.3, 1.8, 2.6, ease());
        breathe.autoreverses = YES, breathe.repeatCount = HUGE_VALF;
        [halo addAnimation:breathe forKey:@"breathe"];
    }
    [all addSublayer:halo];

    /* the letters: in a soft white, each rising a little into place */
    CALayer *word = [CALayer new]; word.frame = all.bounds;
    CALayer *shine = [CALayer new]; shine.frame = all.bounds;          /* the same letters in full white, seen only where the light passes */
    CGFloat x = left;
    for (int i = 0; i < N; i++) {
        CGPathRef q = CGPathCreateCopyByTransformingPath(p[i], &small);
        for (int k = 0; k < 2; k++) {
            CAShapeLayer *s = [CAShapeLayer new];
            s.path = q, s.position = CGPointMake(x, base);
            s.fillColor = k ? UIColor.whiteColor.CGColor : [UIColor colorWithRed:0.86 green:0.89 blue:0.96 alpha:1].CGColor;
            double at = 0.25 + STAGGER * i;
            [s addAnimation:from_to(@"opacity", @0, @1, at, RISE * 0.8, ease()) forKey:@"come"];
            if (!calm) {
                [s addAnimation:from_to(@"transform.translation.y", @(cap * 0.16), @0, at, RISE, ease_out()) forKey:@"rise"];
                [s addAnimation:from_to(@"transform.scale", @0.94, @1, at, RISE, ease_out()) forKey:@"grow"];
            }
            [(k ? shine : word) addSublayer:s];
        }
        CGPathRelease(q), CGPathRelease(p[i]);
        x += (wide[i] + track_) * scale;
    }
    CFRelease(f);
    [all addSublayer:word];

    /* the hairline under it, drawn out from the middle */
    CAGradientLayer *line = [CAGradientLayer new];
    line.bounds = CGRectMake(0, 0, w * 0.86, 1), line.position = CGPointMake(middle.x, base + cap * 0.42);
    line.startPoint = CGPointMake(0, 0.5), line.endPoint = CGPointMake(1, 0.5);
    UIColor *blue = [UIColor colorWithRed:0.45 green:0.68 blue:1 alpha:1];
    line.colors = @[ (id)[blue colorWithAlphaComponent:0].CGColor, (id)blue.CGColor, (id)[blue colorWithAlphaComponent:0].CGColor ];
    [line addAnimation:from_to(@"opacity", @0, @1, LINE, 0.6, ease()) forKey:@"come"];
    if (!calm) [line addAnimation:from_to(@"transform.scale.x", @0.05, @1, LINE, 1.1, ease_out()) forKey:@"draw"];
    [all addSublayer:line];

    if (calm) return;
    /* the light: a soft band crossing the word now and then, in white over the softer letters */
    CAGradientLayer *band = [CAGradientLayer new];
    band.frame = all.bounds, band.startPoint = CGPointMake(0, 0.35), band.endPoint = CGPointMake(1, 0.65);
    band.colors = @[ (id)UIColor.clearColor.CGColor, (id)UIColor.whiteColor.CGColor, (id)UIColor.clearColor.CGColor ];
    CGFloat from = (left - w * 0.25) / made.width, to = (left + w * 1.25) / made.width, half = w * 0.16 / made.width;
    CAKeyframeAnimation *pass = [CAKeyframeAnimation animationWithKeyPath:@"locations"];
    pass.values = @[ @[ @(from - half), @(from), @(from + half) ], @[ @(to - half), @(to), @(to + half) ], @[ @(to - half), @(to), @(to + half) ] ];
    pass.keyTimes = @[ @0, @(SWEEP / (SWEEP + AGAIN)), @1 ], pass.timingFunctions = @[ ease(), ease() ];
    pass.beginTime = LINE + 0.5, pass.duration = SWEEP + AGAIN, pass.repeatCount = HUGE_VALF, pass.fillMode = kCAFillModeBoth, pass.removedOnCompletion = NO;
    band.locations = @[ @(from - half), @(from), @(from + half) ];
    [band addAnimation:pass forKey:@"pass"];
    shine.mask = band;
    [all addSublayer:shine];
    /* and a glint where the light leaves the word */
    CALayer *glint = [CALayer new];
    glint.contents = (id)glow(64, [UIColor colorWithRed:0.75 green:0.85 blue:1 alpha:0.9]).CGImage;
    glint.bounds = CGRectMake(0, 0, cap * 0.9, cap * 0.9), glint.position = CGPointMake(left + w, base - cap), glint.opacity = 0;
    CAKeyframeAnimation *flash = [CAKeyframeAnimation animationWithKeyPath:@"opacity"];
    flash.values = @[ @0, @0, @0.8, @0, @0 ], flash.keyTimes = @[ @0, @(SWEEP * 0.7 / (SWEEP + AGAIN)), @(SWEEP * 0.95 / (SWEEP + AGAIN)), @((SWEEP + 0.5) / (SWEEP + AGAIN)), @1 ];
    flash.beginTime = LINE + 0.5, flash.duration = SWEEP + AGAIN, flash.repeatCount = HUGE_VALF, flash.fillMode = kCAFillModeBoth, flash.removedOnCompletion = NO;
    [glint addAnimation:flash forKey:@"flash"];
    [all addSublayer:glint];
}
@end
