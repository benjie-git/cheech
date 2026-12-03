/*
 *   Miscellaneous utility functions and extensions in the
 *   std namespace.
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA 02111-1307, USA.
 *
 *  Gnome Chinese Checkers
 *  Copyright (C) 1999-2003 Loban Rahman
 *  Copyright (C) 2005-2026 Ben Levitt
 */

#ifndef INCL_UTILITY_HH
#define INCL_UTILITY_HH

#include <sstream>
#include <locale>
#include <type_traits>
#include <glibmm/ustring.h>


namespace util {
	template <typename T> Glib::ustring to_str(const T& value);
	template <typename T> bool from_str(const Glib::ustring& str, T& value);
	template <typename T> T from_str(const Glib::ustring& str);

	Glib::ustring& ltrim(Glib::ustring& str);
	Glib::ustring& rtrim(Glib::ustring& str);
	Glib::ustring& trim(Glib::ustring& str);

	bool even(int number);
	bool even(unsigned int number);
	bool odd(int number);
	bool odd(unsigned int number);

	void delay_ms(int ms);
	void delay_us(int us);

	int hex_decode(char hex);
	bool url_decode(const Glib::ustring& encoded, Glib::ustring& out);

	void print_banner(const char *tool);
}


template <typename T>
Glib::ustring
util::to_str(const T& value)
{
	std::ostringstream stream;
	stream.imbue(std::locale::classic());
	stream << value;
	return stream.str();
}


template <typename T>
bool util::from_str(const Glib::ustring& str, T& value)
{
	if constexpr (std::is_unsigned_v<T>)
	{
		const auto first = str.find_first_not_of(" \t");
		if (first != Glib::ustring::npos && str[first] == '-')
			return false;
	}

	std::istringstream stream(str);
	stream.imbue(std::locale::classic());
	value = T{};
	stream >> value;
	if (stream.fail())
		return false;

	// Extraction sets eofbit when the value ends at end-of-string; only
	// consume trailing whitespace when there is more input to inspect.
	if (stream.eof())
		return true;

	stream >> std::ws;
	return stream.eof();
}


// Convenience wrapper for non-security-sensitive parsing (preferences and
// UI fields).  Network input must use the checked form above.
template <typename T>
T util::from_str(const Glib::ustring& str)
{
	T value{};
	from_str(str, value);
	return value;
}

#endif	//#ifndef INCL_UTILITY_HH
