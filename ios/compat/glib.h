/*
 *  Copyright (C) 2005-2026 Ben Levitt
 *  SPDX-License-Identifier: MIT
 *
 *  Minimal GLib type shim for the iOS build of cheech.
 *
 *  The game core only needs a handful of GLib scalar typedefs; this header
 *  provides them without pulling in the real GLib.  It is only used when
 *  building with -DCHEECH_IOS, via the include path pointing at ios/compat.
 */

#ifndef CHEECH_COMPAT_GLIB_H
#define CHEECH_COMPAT_GLIB_H

#include <cstddef>
#include <cstdint>

typedef char                gchar;
typedef unsigned char       guchar;
typedef int                 gint;
typedef unsigned int        guint;
typedef short               gshort;
typedef unsigned short      gushort;
typedef long                glong;
typedef unsigned long       gulong;
typedef int                 gboolean;
typedef void*               gpointer;
typedef const void*         gconstpointer;
typedef std::size_t         gsize;
typedef std::ptrdiff_t      gssize;
typedef std::int8_t         gint8;
typedef std::uint8_t        guint8;
typedef std::int16_t        gint16;
typedef std::uint16_t       guint16;
typedef std::int32_t        gint32;
typedef std::uint32_t       guint32;
typedef std::int64_t        gint64;
typedef std::uint64_t       guint64;
typedef float               gfloat;
typedef double              gdouble;

#ifndef TRUE
#define TRUE  1
#endif
#ifndef FALSE
#define FALSE 0
#endif


// Minimal UTF-8 validator used by the network layer on mobile builds.  The
// real GLib provides this on desktop.
static inline gboolean g_utf8_validate(const char *str, gssize max_len,
									   const char **end)
{
	const unsigned char *p = reinterpret_cast<const unsigned char*>(str);
	const unsigned char *limit = (max_len < 0) ? NULL : p + max_len;

	while (limit ? (p < limit) : (*p != '\0'))
	{
		unsigned char c = *p;
		unsigned int cp;
		int extra;

		if (c < 0x80)
		{
			++p;
			continue;
		}
		else if ((c & 0xE0) == 0xC0)
		{
			extra = 1;
			cp = c & 0x1F;
		}
		else if ((c & 0xF0) == 0xE0)
		{
			extra = 2;
			cp = c & 0x0F;
		}
		else if ((c & 0xF8) == 0xF0)
		{
			extra = 3;
			cp = c & 0x07;
		}
		else
			goto invalid;

		if (limit && (p + extra >= limit))
			goto invalid;

		for (int i = 1; i <= extra; ++i)
		{
			unsigned char cc = p[i];
			if ((cc & 0xC0) != 0x80)
				goto invalid;
			cp = (cp << 6) | (cc & 0x3F);
		}

		if ((extra == 1 && cp < 0x80) ||
			(extra == 2 && cp < 0x800) ||
			(extra == 3 && cp < 0x10000) ||
			(cp >= 0xD800 && cp <= 0xDFFF) ||
			cp > 0x10FFFF)
			goto invalid;

		p += extra + 1;
	}

	if (end)
		*end = reinterpret_cast<const char*>(p);
	return TRUE;

invalid:
	if (end)
		*end = reinterpret_cast<const char*>(p);
	return FALSE;
}

#endif /* CHEECH_COMPAT_GLIB_H */
