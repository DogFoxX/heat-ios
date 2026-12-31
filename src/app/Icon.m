#import "Icon.h"
#include "../runtime/core/log.h"

typedef struct {
    const char *at;
    CGPoint now;
    BOOL relative;
} Reader;

static BOOL Number(Reader *r, double *value) {
    while (*r->at && strchr(" ,\n\t\r", *r->at)) r->at++;
    char *end = NULL;
    *value = strtod(r->at, &end);
    if (end == r->at) return NO;
    r->at = end;
    return YES;
}

static BOOL Points(Reader *r, CGPoint *points, int count) {
    for (int i = 0; i < count; i++) {
        double x, y;
        if (!Number(r, &x) || !Number(r, &y)) return NO;
        points[i] = r->relative ? CGPointMake(r->now.x + x, r->now.y + y) : CGPointMake(x, y);
    }
    return YES;
}

// What the icons use: M L H V C S Q Z. Stops at anything else.
static UIBezierPath *Path(NSString *text) {
    UIBezierPath *path = [UIBezierPath bezierPath];
    Reader r = {text.UTF8String, CGPointZero, NO};
    CGPoint start = CGPointZero, control = CGPointZero, p[3];
    for (char command = 0, before = 0;; before = command) {
        while (*r.at && strchr(" ,\n\t\r", *r.at)) r.at++;
        if (!*r.at) break;
        if (isalpha((unsigned char)*r.at)) {
            r.relative = islower((unsigned char)*r.at) != 0;
            command = (char)toupper((unsigned char)*r.at++);
        } else if (command == 'M') {
            command = 'L'; // more points after the first are lines
        }
        if (command == 'Z') {
            [path closePath];
            r.now = start;
        } else if (command == 'M' && Points(&r, p, 1)) {
            [path moveToPoint:start = r.now = p[0]];
        } else if (command == 'L' && Points(&r, p, 1)) {
            [path addLineToPoint:r.now = p[0]];
        } else if (command == 'H' || command == 'V') {
            double value;
            if (!Number(&r, &value)) break;
            if (command == 'H') r.now.x = r.relative ? r.now.x + value : value;
            else r.now.y = r.relative ? r.now.y + value : value;
            [path addLineToPoint:r.now];
        } else if (command == 'C' && Points(&r, p, 3)) {
            [path addCurveToPoint:r.now = p[2] controlPoint1:p[0] controlPoint2:control = p[1]];
        } else if (command == 'S' && Points(&r, p, 2)) {
            const CGPoint first = before == 'C' || before == 'S'
                ? CGPointMake(2 * r.now.x - control.x, 2 * r.now.y - control.y) : r.now;
            [path addCurveToPoint:p[1] controlPoint1:first controlPoint2:p[0]];
            control = p[0], r.now = p[1];
        } else if (command == 'Q' && Points(&r, p, 2)) {
            [path addQuadCurveToPoint:r.now = p[1] controlPoint:p[0]];
        } else {
            break;
        }
    }
    return path;
}

static NSArray<NSString *> *Found(NSString *pattern, NSString *text) {
    NSRegularExpression *search = [NSRegularExpression regularExpressionWithPattern:pattern options:0 error:nil];
    NSMutableArray<NSString *> *all = [NSMutableArray array];
    for (NSTextCheckingResult *m in [search matchesInString:text options:0 range:NSMakeRange(0, text.length)])
        [all addObject:[text substringWithRange:[m rangeAtIndex:1]]];
    return all;
}

UIImage *HeatIcon(NSString *name, CGFloat height) {
    NSString *file = [NSBundle.mainBundle pathForResource:name ofType:@"svg"];
    NSString *svg = file ? [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:nil] : nil;
    NSArray<NSString *> *box = [Found(@"\\sviewBox=\"([^\"]*)\"", svg ?: @"").firstObject componentsSeparatedByString:@" "];
    if (box.count != 4 || box[3].doubleValue <= 0) {
        HeatLog("app", "the icon %s can't be read", name.UTF8String);
        return nil;
    }
    const CGFloat scale = height / box[3].doubleValue;
    UIGraphicsImageRenderer *image = [[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(box[2].doubleValue * scale, height)];
    return [[image imageWithActions:^(UIGraphicsImageRendererContext *context) {
        CGContextScaleCTM(context.CGContext, scale, scale);
        CGContextTranslateCTM(context.CGContext, -box[0].doubleValue, -box[1].doubleValue);
        [UIColor.whiteColor setFill];
        for (NSString *tag in Found(@"(<path\\b[^>]*>)", svg)) {
            UIBezierPath *path = Path(Found(@"\\sd=\"([^\"]*)\"", tag).firstObject ?: @"");
            path.usesEvenOddFillRule = [tag containsString:@"fill-rule=\"evenodd\""];
            [path fill];
        }
    }] imageWithRenderingMode:UIImageRenderingModeAlwaysTemplate];
}
