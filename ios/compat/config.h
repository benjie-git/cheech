/*
 *  Copyright (C) 2005-2026 Ben Levitt
 *  SPDX-License-Identifier: MIT
 *
 *  Stand-in for the autotools-generated config.h for the iOS build.
 *
 *  The game core includes "config.h" but only relies on it for build metadata;
 *  the iOS target supplies its own values here rather than running configure.
 */

#ifndef CHEECH_COMPAT_CONFIG_H
#define CHEECH_COMPAT_CONFIG_H

#define VERSION          "1.5"
#define PACKAGE          "cheech"
#define PACKAGE_NAME     "cheech"
#define PACKAGE_VERSION  VERSION
#define PACKAGE_STRING   "cheech v" VERSION
#define PACKAGE_TARNAME  "cheech"
#define PACKAGE_BUGREPORT "https://github.com/benjie-git/cheech"
#define PACKAGE_URL      "https://github.com/benjie-git/cheech"
#define GETTEXT_PACKAGE  "cheech"

#define CHEECH_IOS 1

#endif /* CHEECH_COMPAT_CONFIG_H */
