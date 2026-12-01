/*
Minetest
Copyright (C) 2013 celeron55, Perttu Ahola <celeron55@gmail.com>

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU Lesser General Public License as published by
the Free Software Foundation; either version 3.0 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU Lesser General Public License for more details.

You should have received a copy of the GNU Lesser General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

#include <iostream>

#include "convert_json.h"
#include "util/string.h"

std::string fastWriteJson(const Json::Value &value, const char *indentation)
{
	Json::StreamWriterBuilder builder;
	builder["indentation"] = indentation;
	builder["emitUTF8"] = true;
	std::string out = Json::writeString(builder, value);
	// jsoncpp copies broken UTF-8 as is, and a chat message with it turns into an error: such text
	// goes as \u escapes with U+FFFD in place of the broken bytes
	if (!is_valid_utf8(out)) {
		builder["emitUTF8"] = false;
		out = Json::writeString(builder, value);
	}
	return out;
}

void fastWriteJson(const Json::Value &value, std::ostream &to)
{
	to << fastWriteJson(value);
}
