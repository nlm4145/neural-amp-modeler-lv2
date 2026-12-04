#import "rig_theme.h"

#include <cmath>

// ---- NAM Rig-style theme (neutral charcoal + electric blue accent) ----
NSColor* rigBG(void)        { return [NSColor colorWithSRGBRed:0.043 green:0.047 blue:0.055 alpha:1.0]; }
NSColor* rigPanelBG(void)   { return [NSColor colorWithSRGBRed:0.085 green:0.091 blue:0.105 alpha:1.0]; }
NSColor* rigPanelTop(void)  { return [NSColor colorWithSRGBRed:0.105 green:0.112 blue:0.128 alpha:1.0]; }
NSColor* rigPanelBottom(void){ return [NSColor colorWithSRGBRed:0.073 green:0.078 blue:0.090 alpha:1.0]; }
NSColor* rigPanelBorder(void){ return [NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.07]; }
NSColor* rigRaised(void)    { return [NSColor colorWithSRGBRed:0.125 green:0.134 blue:0.150 alpha:1.0]; }
NSColor* rigText(void)      { return [NSColor colorWithSRGBRed:0.94 green:0.95 blue:0.96 alpha:1.0]; }
NSColor* rigDimText(void)   { return [NSColor colorWithSRGBRed:0.68 green:0.70 blue:0.74 alpha:1.0]; }
NSColor* rigAccent(void)    { return [NSColor colorWithSRGBRed:0.30 green:0.62 blue:1.00 alpha:1.0]; } // NAM Rig blue
NSColor* rigAccentDim(void) { return [NSColor colorWithSRGBRed:0.17 green:0.36 blue:0.60 alpha:1.0]; }
NSColor* rigOrange(void)    { return [NSColor colorWithSRGBRed:0.98 green:0.61 blue:0.28 alpha:1.0]; } // Tone3000 brand
NSColor* rigGreen(void)     { return [NSColor colorWithSRGBRed:0.35 green:0.84 blue:0.50 alpha:1.0]; }

NSString* rigKnobValueText(uint32_t port, float value) {
  switch (port) {
    case 4:  return [NSString stringWithFormat:@"%+.1f dB", value];
    case 5:  return value <= -19.95f ? @"OFF" : [NSString stringWithFormat:@"%+.1f dB", value];
    case 12: return [NSString stringWithFormat:@"%+.1f dB", value];
    case 13: return [NSString stringWithFormat:@"%+.1f dB", value];
    case 14: return [NSString stringWithFormat:@"%+.1f dB", value];
    case 15: return value < -79.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f dB", value];
    case 22: return [NSString stringWithFormat:@"%+.1f dB", value];
    case 23: return [NSString stringWithFormat:@"%.0f ms", value];
    case 25: return value <= -23.95f ? @"OFF" : [NSString stringWithFormat:@"%+.1f dB", value];
    case 26: return value < 1.0f ? @"OFF" : [NSString stringWithFormat:@"%.0f Hz", value];
    case 27: return value > 19990.0f ? @"OFF" : [NSString stringWithFormat:@"%.0f Hz", value];
    case 28: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 32: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 33: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 34: return [NSString stringWithFormat:@"%+.1f dB", value];
    case 35: return [NSString stringWithFormat:@"%+.1f dB", value];
    case 36: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 37: return [NSString stringWithFormat:@"%+.0f%%", value];
    case 38: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 39: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 40: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 41: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 43: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 44: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 45: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 46: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 48: return value <= -23.95f ? @"OFF" : [NSString stringWithFormat:@"%+.1f dB", value];
    case 49: return std::fabs(value) < 0.005f ? @"OFF" : [NSString stringWithFormat:@"%+.2f ms", value];
    case 50: return [NSString stringWithFormat:@"%.0f ms", value];
    case 51: return [NSString stringWithFormat:@"%.0f%%", value];
    case 52: return [NSString stringWithFormat:@"%.0f%%", value];
    case 53: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 54: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 55: return [NSString stringWithFormat:@"%.0f%%", value];
    case 56: return [NSString stringWithFormat:@"%.0f%%", value];
    case 57: return [NSString stringWithFormat:@"%.0f%%", value];
    case 58: return [NSString stringWithFormat:@"%.0f ms", value];
    case 81: return [NSString stringWithFormat:@"%.0f%%", value];
    case 82: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 179: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 180: return [NSString stringWithFormat:@"%.0f%%", value];
    case 181: return [NSString stringWithFormat:@"%+.1f dB", value];
    case 182: return [NSString stringWithFormat:@"%.1f ms", value];
    case 183: return [NSString stringWithFormat:@"%.0f ms", value];
    case 186: return value < 0.5f ? @"OFF" : [NSString stringWithFormat:@"%.0f%%", value];
    case 187: return [NSString stringWithFormat:@"%.1f ms", value];
    case 188: return [NSString stringWithFormat:@"%.0f ms", value];
    case 190: return [NSString stringWithFormat:@"%.0f Hz", value];
    case 195: return value >= 0.0f ? @"OFF" : [NSString stringWithFormat:@"%.1f dB", value];
    case 196: return value == 0.0f ? @"CENTER" : [NSString stringWithFormat:@"%+.0f%%", value];
    case 229:
    case 230: return [NSString stringWithFormat:@"%.0f%%", value];
    case 231: return [NSString stringWithFormat:@"%.0f Hz", value];
    case 233: return [NSString stringWithFormat:@"%.2f dB", value];
    default: return @"";
  }
}
