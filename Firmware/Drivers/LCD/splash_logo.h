#ifndef __SPLASH_LOGO_H
#define __SPLASH_LOGO_H

#include <stdint.h>

#define SPLASH_LOGO_W 126U
#define SPLASH_LOGO_H 120U

/* Unpacks the logo in 8-row strips (2 KB of stack) and draws it at x, y. */
void SplashLogo_Draw(uint16_t x, uint16_t y);

#endif
