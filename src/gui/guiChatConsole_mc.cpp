/*
Copyright (C) 2014-2026 Maksim Gamarnik [MoNTE48] Maksym48@pm.me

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

#include "guiChatConsole_mc.h"
#include "client/client.h"
#include "client/fontengine.h"
#include "client/keycode.h"
#include "client/localplayer.h"
#include "client/renderingengine.h"
#include "client/guiscalingfilter.h"
#include "client/tile.h"
#include "gettext.h"
#include "irrlicht_changes/CGUITTFont.h"
#include "log.h"
#include "porting.h"
#include "settings.h"
#include "util/numeric.h"
#include "util/string.h"
#include <algorithm>
#include <cmath>
#include <ctime>
#include <cwctype>
#include <sstream>
#include <unordered_set>
#ifdef HAVE_TOUCHSCREENGUI
#include "touchscreengui_mc.h"
#endif

// Open and close speed [screen heights / second]
static constexpr f32 SLIDE_SPEED = 5.0f;
// Cursor blink speed [on/off toggles / second]
static constexpr f32 CURSOR_BLINK_SPEED = 2.0f;
// The blue of the scroll bar textures
static const video::SColor BUTTON_COLOR(255, 59, 101, 212);
static const video::SColor PRIVATE_COLOR(255, 197, 138, 249);

inline u32 clamp_u8(s32 value)
{
	return std::clamp(value, 0, 255);
}

static size_t findWord(const std::wstring &text, const std::wstring &name, size_t pos = 0)
{
	for (pos = text.find(name, pos); pos != std::wstring::npos; pos = text.find(name, pos + 1)) {
		const size_t end = pos + name.size();
		if ((pos == 0 || !isPlayerNameChar(text[pos - 1])) &&
				(end == text.size() || !isPlayerNameChar(text[end])))
			return pos;
	}
	return std::wstring::npos;
}

// Length of the "name: " a line starts with, 0 without one
static size_t replyPrefixEnd(const std::wstring &line)
{
	size_t end = 0;
	while (end < line.size() && isPlayerNameChar(line[end]))
		++end;
	return end > 0 && line.compare(end, 2, L": ") == 0 ? end + 2 : 0;
}

// A reply to name: "/msg name " in private, "name: " in the chat, at the end of a command
static std::wstring withReply(std::wstring line, const std::wstring &name, bool pm)
{
	// A lone "/" gives way to the reply
	if (line == L"/")
		line.clear();
	if (str_starts_with(line, L"/msg ")) {
		const size_t end = line.find_first_of(L" \t", 5);
		return L"/msg " + name + (end == std::wstring::npos ? L" " : line.substr(end));
	}
	if (!line.empty() && line[0] == L'/')
		return line.erase(line.find_last_not_of(L" \t") + 1) + L" " + name + L" ";
	line.erase(0, replyPrefixEnd(line));
	if (pm)
		return L"/msg " + name + L" " + line;
	return name + L": " + line;
}

// "/" keeps one at the start, another command drops the words of the one before
static std::wstring withCommand(const std::wstring &line, const std::wstring &command)
{
	const bool command_line = !line.empty() && line[0] == L'/';
	if (command == L"/")
		return command_line ? line : L"/" + line;
	if (command_line)
		return command + L" ";
	return command + L" " + line;
}
GUIChatConsole *GUIChatConsole::m_chat_console = nullptr;

GUIChatConsole::GUIChatConsole(gui::IGUIEnvironment *env, gui::IGUIElement *parent, s32 id,
		ChatBackend *backend, Client *client, IMenuManager *menumgr) :
	IGUIElement(gui::EGUIET_ELEMENT, env, parent, id, core::rect<s32>(0, 0, 100, 100)),
	m_chat_backend(backend),
	m_client(client),
	m_menumgr(menumgr),
	m_animate_time_old(porting::getTimeMs()),
	m_history_swipe(env, this, ScrollSwipe::VERTICAL),
	m_list_swipe(env, this, ScrollSwipe::VERTICAL)
{
	m_chat_console = this;

	const v3f color = g_settings->getV3F("console_color");
	m_background_color = video::SColor(clamp_u8(g_settings->getS32("console_alpha")),
			clamp_u8(myround(color.X)), clamp_u8(myround(color.Y)),
			clamp_u8(myround(color.Z)));

	updateFont();
	m_hint = utf8_to_wide(trim(std::string(gettext("Enter "))));
	if (LocalPlayer *player = client->getEnv().getLocalPlayer())
		m_player_name = lowercase(utf8_to_wide(player->getName()));
	m_round_screen_offset = g_settings->getU16("round_screen");
	m_cache_clickable_chat_weblinks = g_settings->getBool("clickable_chat_weblinks");

	createVScrollBar();
	m_history_swipe.setScrollBar(m_vscrollbar);
	m_list_swipe.setScrollBar(m_list_scrollbar);
	m_list_swipe.setScrollFactor(-1.0f);
}

GUIChatConsole::~GUIChatConsole()
{
	m_chat_console = nullptr;
#if defined(__APPLE__)
	// The chat outlives the console, so its lines get their originals back
	for (auto &[index, line] : m_foreign) {
		if (line.translated)
			m_chat_backend->getConsoleBuffer().swapLineText(index, line.other);
	}
#endif

	// The GUI environment may still hold them as the hovered element
	for (GUIScrollBar *bar : {m_vscrollbar, m_list_scrollbar}) {
		removeChild(bar);
		bar->drop();
	}

	RenderingEngine::stopTextInput();

	if (m_font)
		m_font->drop();
	clearIcons();
}

void GUIChatConsole::openConsole(f32 scale)
{
	assert(scale > 0.0f && scale <= 1.0f);

	m_open = true;
	m_desired_height_fraction = scale;
#if defined(__MACH__) && defined(__APPLE__) && !defined(__IOS__)
	// A console opened lower than console_height gets a button to switch to it and back
	const f32 tall = core::clamp(g_settings->getFloat("console_height"), 0.1f, 1.0f);
	m_other_height_fraction = scale < tall ? tall : 0.0f;
#endif
	m_completions_closed_line.clear();
	// Ask the server once for the commands the player may use, its builtin answers
	if (!m_commands_asked) {
		m_client->requestChatCommands();
		m_commands_asked = true;
	}
	// Mods may register commands at any time, the list comes from them once per opening
	m_client->updateLocalChatCommands();
#if defined(__ANDROID__) || defined(__IOS__)
	m_console_field = usesConsoleField();
#endif
	updateScreenSize();
	reformatConsole();
	// The newest lines show again, also when the bottom stayed where it was
	updateVScrollBar(true, true);
	m_animate_time_old = porting::getTimeMs();
	IGUIElement::setVisible(true);
	m_vscrollbar->setVisible(true);
	Environment->setFocus(this);
	m_menumgr->createdMenu(this);

	RenderingEngine::startTextInput();
}

void GUIChatConsole::closeConsole()
{
	m_open = false;
	m_mouse = core::vector2di(-1, -1);
	Environment->removeFocus(this);
	m_menumgr->deletingMenu(this);

	RenderingEngine::stopTextInput();
#if defined(__ANDROID__) || defined(__IOS__)
	hideConsoleField();
#endif

#ifdef HAVE_TOUCHSCREENGUI
	if (g_touchscreengui && g_touchscreengui->isActive())
		g_touchscreengui->show();
#endif
}

#if defined(__ANDROID__) || defined(__IOS__)
bool GUIChatConsole::usesConsoleField()
{
	return !porting::hasRealKeyboard() && g_settings->getFloat("console_message_height") > 0.0f;
}

void GUIChatConsole::hideConsoleField()
{
	// The unsent line comes back in the next field
	if (m_field_box.getArea() > 0)
		m_field_text = porting::getConsoleFieldText();
	porting::hideConsoleField();
	m_field_box = core::rect<s32>();
	m_keyboard_top = 0;
	m_reading = false;
}
#endif

void GUIChatConsole::replaceAndAddToHistory(const std::wstring &line)
{
	ChatPrompt &prompt = m_chat_backend->getPrompt();
	// Moves the history position back to its end, an empty line is not added
	prompt.addToHistory(L"");
	prompt.replace(line);
}

void GUIChatConsole::updateFont()
{
	if (m_font)
		m_font->drop();
	clearIcons();

	const u16 chat_font_size = g_settings->getU16("chat_font_size");
	m_font = g_fontengine->getFont(chat_font_size != 0 ?
			chat_font_size : FONT_SIZE_UNSPECIFIED, FM_Mono);

	if (!m_font) {
		errorstream << "GUIChatConsole: Unable to load mono font" << std::endl;
	} else {
		const core::dimension2d<u32> dim = m_font->getDimension(L"M");
		m_fontsize = v2u32(dim.Width, dim.Height);
		m_font->grab();
	}
	m_fontsize.X = std::max<u32>(m_fontsize.X, 1);
	m_fontsize.Y = std::max<u32>(m_fontsize.Y, 1);
	// A row of the history per row height the finger moves
	m_history_swipe.setScrollFactor(-(f32)m_fontsize.Y);
	m_completion_width = -1;
	if (!m_font)
		return;
#if defined(__APPLE__)
	m_digit_ink = m_font->getType() == gui::EGFT_CUSTOM ?
			static_cast<gui::CGUITTFont *>(m_font)->getCharInk(L'0') : core::rect<s32>();
#endif

	// Characters wrap by their width in this font, measured once each
	m_font->grab();
	std::shared_ptr<gui::IGUIFont> font(m_font, [](gui::IGUIFont *font) { font->drop(); });
	auto widths = std::make_shared<std::unordered_map<wchar_t, u32>>();
	auto width = [font, widths](wchar_t c) {
		auto known = widths->find(c);
		if (known == widths->end()) {
			const wchar_t text[] = {c, 0};
			known = widths->emplace(c, font->getDimension(text).Width).first;
		}
		return known->second;
	};
	m_chat_backend->getConsoleBuffer().setCharWidth(width, m_fontsize.X);
}

void GUIChatConsole::updateScreenSize()
{
	const v2u32 screensize = Environment->getVideoDriver()->getScreenSize();
	bool changed = screensize != m_screensize;
#ifdef __IOS__
	const u16 round_screen = m_client->getRoundScreen();
	changed |= round_screen != m_round_screen_offset;
	m_round_screen_offset = round_screen;
#endif
	if (!changed)
		return;

	const bool all_out = m_height > 0 && m_height == m_box.getHeight();
	m_screensize = screensize;
#ifdef __IOS__
	updateFont();
#endif
	reformatConsole();
	if (all_out) {
		m_height = m_box.getHeight();
		recalculateConsolePosition();
	}
}

void GUIChatConsole::draw()
{
	if (!IsVisible)
		return;

#if defined(__ANDROID__) || defined(__IOS__)
	// Switch between the system field and the keyboard as a keyboard is attached or removed
	if (m_open && usesConsoleField() != m_console_field) {
		hideConsoleField();
		m_console_field = !m_console_field;
		reformatConsole();
		if (!m_console_field)
			RenderingEngine::startTextInput();
	}
#endif
	updateScreenSize();
	updateVScrollBar();

	const u64 now = porting::getTimeMs();
	animate(now - m_animate_time_old);
	m_animate_time_old = now;

#if defined(__ANDROID__) || defined(__IOS__)
	if (m_open && m_console_field) {
		const s32 keyboard_top = porting::getKeyboardTop();
		if (keyboard_top != m_keyboard_top) {
			m_reading = keyboard_top == 0;
			m_keyboard_top = keyboard_top;
			reformatConsole();
		}
	}
#endif
#if defined(__APPLE__)
	translateLines();
#endif

	if (m_height > 0) {
		updateConnected();

		const bool had_chips = !m_chip_texts.empty();
		updateChips();
		if (had_chips != !m_chip_texts.empty())
			reformatConsole();
#if defined(__ANDROID__) || defined(__IOS__)
		if (porting::takeConsoleFieldSend() && !porting::getConsoleFieldText().empty()) {
			sendLine(false);
			closeConsole();
		}
#endif
		updatePrivateButton();
		drawRoundedBox(AbsoluteRect, m_background_color, &AbsoluteClippingRect,
				video::SColor(31, 255, 255, 255));
		drawHistory();
		drawMessageButtons();
		drawNewButton();
		drawCompletions();
		drawButtons();
		drawChips();
#if defined(__ANDROID__) || defined(__IOS__)
		if (m_console_field) {
			if (m_open && getPromptBoxRect() != m_field_box) {
				m_field_box = getPromptBoxRect();
				porting::showConsoleField(m_field_box, m_fontsize.Y, wide_to_utf8(m_hint),
						m_field_text);
			}
		} else
#endif
		drawPrompt();
	}

	gui::IGUIElement::draw();
}

void GUIChatConsole::reformatConsole()
{
	const s32 line = m_fontsize.Y;
	const s32 pad = line / 2;
	s32 bottom = (s32)(m_desired_height_fraction * m_screensize.Y);
	m_prompt_height = line * 3 / 2;
#if defined(__ANDROID__) || defined(__IOS__)
	if (m_console_field) {
		// Fill the space above the keyboard, or all the screen to read once it is hidden
		if (m_keyboard_top > 0)
			bottom = m_keyboard_top - pad;
		else if (m_reading)
			bottom = m_screensize.Y - pad;
		m_prompt_height = std::max<s32>(m_prompt_height, porting::getConsoleFieldHeight(line));
	}
#endif

	const s32 left = m_round_screen_offset + pad;
	s32 width = std::max<s32>(m_screensize.X * 3 / 5, 40 * m_fontsize.X);
#ifdef HAVE_TOUCHSCREENGUI
	if (!RenderingEngine::isTablet())
		width = m_screensize.X;
#endif
	width = std::max(0, std::min<s32>(width, m_screensize.X - left * 2));
	s32 cols = (width - pad * 5 / 2 - (s32)m_scrollbar_width - getTimeWidth()) /
			(s32)m_fontsize.X;
	m_chips_height = 0;
	if (!m_chip_texts.empty())
		m_chips_height = m_prompt_height * 4 / 5;
	// At least 5 rows unless the screen or the keyboard leaves less, a cut row at the top
	s32 chrome = pad * 7 / 2 + getChipsBlock() + m_prompt_height;
	s32 limit = m_screensize.Y - pad;
#if defined(__ANDROID__) || defined(__IOS__)
	if (isTyping())
		limit = bottom;
#endif
	m_history_height = std::max(line, std::max(bottom, std::min(chrome + 5 * line, limit)) -
			chrome);
	s32 rows = (m_history_height + line - 1) / line;
	if (cols <= 0)
		cols = rows = 0;
	m_box = core::rect<s32>(left, pad, left + width, chrome + m_history_height);
	m_height = std::min(m_height, m_box.getHeight());

	// Marks stay valid while the line wrapping stays the same
	if ((u32)cols != getBuffer().getColsCount())
		clearMarks();
	m_chat_backend->reformat(cols, rows);
	recalculateConsolePosition();
	// The buffer forgets where it was scrolled to when only its rows change
	updateVScrollBar(true);
}

void GUIChatConsole::recalculateConsolePosition()
{
	core::rect<s32> rect = m_box;
	rect.LowerRightCorner.Y = m_box.UpperLeftCorner.Y + m_height;
	DesiredRect = rect;
	recalculateAbsolutePosition(true);

	// Along the history, under the corner's buttons and along their middle
	s32 top = getHistoryTop() - m_box.UpperLeftCorner.Y;
	const core::rect<s32> corner = getCornerRect() - m_box.UpperLeftCorner;
	const s32 right = corner.getCenter().X + m_scrollbar_width / 2;
	s32 buttons_bottom = corner.LowerRightCorner.Y;
#if defined(__MACH__) && defined(__APPLE__) && !defined(__IOS__)
	if (m_other_height_fraction > 0.0f)
		buttons_bottom += corner.getHeight() + m_fontsize.Y / 8;
#endif
	const s32 below = buttons_bottom + m_fontsize.Y / 8 - top;
	top += below;
	const s32 height = std::max(0, m_history_height - below);
	m_vscrollbar->setRelativePosition(core::rect<s32>(right - m_scrollbar_width, top, right,
			top + height));
}

void GUIChatConsole::animate(u32 msec)
{
	const s32 goal = m_open ? m_box.getHeight() : 0;

	// animate() stops once hidden, so hide only after the open inhibit time
	if (!m_open && m_height == 0 && m_open_inhibited == 0) {
		m_vscrollbar->setVisible(false);
		IGUIElement::setVisible(false);
	}

	if (m_height != goal) {
		const s32 step = std::max(1, (s32)(msec * m_screensize.Y * SLIDE_SPEED / 1000));
		m_height = m_height < goal ? std::min(m_height + step, goal) :
				std::max(m_height - step, goal);
		recalculateConsolePosition();
	}

	m_cursor_blink = (m_cursor_blink +
			std::max(1u, (u32)(0x10000 * msec * CURSOR_BLINK_SPEED / 1000))) & 0xffff;

	m_history_swipe.updateScrollCoasting();
	m_list_swipe.updateScrollCoasting();

	m_open_inhibited = m_open_inhibited > msec ? m_open_inhibited - msec : 0;
}

s32 GUIChatConsole::getHistoryLeft() const
{
	return m_box.UpperLeftCorner.X + m_fontsize.Y / 2;
}

s32 GUIChatConsole::getHistoryRight() const
{
	const s32 pad = m_fontsize.Y / 2;
	return m_box.LowerRightCorner.X - pad - m_scrollbar_width - pad / 2;
}

s32 GUIChatConsole::getRowLeft(s32 row) const
{
	ChatBuffer &buf = getBuffer();
	const ChatFormattedLine &line = buf.getFormattedLine(row);
	const s32 left = getHistoryLeft();
	if (line.fragments.empty() || line.fragments[0].column == 0 || !m_font)
		return left;
	// A row under the text starts where the text after "<name> " does on the first row
	const ChatLine *message = getLineByIndex(line.line_index);
	if (message) {
		const std::wstring sender = L"<" + message->name.getString() + L"> ";
		if (buf.getColumns(sender) == line.fragments[0].column)
			return left + m_font->getDimension(L"<").Width +
					m_font->getDimension(message->name.c_str()).Width +
					m_font->getDimension(L"> ").Width;
	}
	return left + line.fragments[0].column * m_fontsize.X;
}

s32 GUIChatConsole::getHistoryTop() const
{
	return getPromptBoxRect().UpperLeftCorner.Y - m_fontsize.Y / 4 - getChipsAbove() -
			m_history_height;
}

s32 GUIChatConsole::getChipsBlock() const
{
	if (m_chips_height <= 0)
		return 0;
	return m_chips_height + m_fontsize.Y / 2;
}

s32 GUIChatConsole::getChipsAbove() const
{
	// Under the game's line, above the system field and its keyboard
	return hasGameLine() ? 0 : getChipsBlock();
}

s32 GUIChatConsole::getTimeWidth() const
{
	if (!m_font)
		return 0;
	s32 width = m_font->getDimension(L"00:00:00").Width + m_fontsize.Y / 4;
#if defined(__APPLE__)
	// Room for the globe of a foreign line
	if (porting::hasChatTranslation())
		width += m_fontsize.Y;
#endif
	return width;
}

s32 GUIChatConsole::getRowTop(s32 row) const
{
	const s32 rows = getBuffer().getRows();
	return getPromptBoxRect().UpperLeftCorner.Y - m_fontsize.Y / 4 - getChipsAbove() -
			(rows - row) * (s32)m_fontsize.Y;
}

core::rect<s32> GUIChatConsole::getPromptBoxRect() const
{
	const s32 pad = m_fontsize.Y / 2;
	s32 bottom = m_box.UpperLeftCorner.Y + m_height - pad;
	if (hasGameLine())
		bottom -= getChipsBlock();
	core::rect<s32> box(m_box.UpperLeftCorner.X + pad, bottom - m_prompt_height,
			m_box.LowerRightCorner.X - pad - m_prompt_height - pad / 2, bottom);
	if (hasCommandButton())
		box.UpperLeftCorner.X += m_prompt_height + pad / 2;
#if defined(__ANDROID__) || defined(__IOS__)
	if (m_console_field && m_private_width > 0)
		box.UpperLeftCorner.X += m_private_width + pad / 2;
#endif
	return box;
}

core::rect<s32> GUIChatConsole::getPromptFrameRect() const
{
	core::rect<s32> frame = getPromptBoxRect();
	const s32 margin = frame.getHeight() / 3;
	frame.UpperLeftCorner.X += margin;
	frame.LowerRightCorner.X -= margin;
#if defined(__MACH__) && defined(__APPLE__) && !defined(__IOS__)
	frame.LowerRightCorner.X -= frame.getHeight();
#endif
	// After the private button and the name of the player a private line goes to
	if (hasGameLine() && m_private_width > 0)
		frame.UpperLeftCorner.X += m_private_width - margin;
	return frame;
}

core::rect<s32> GUIChatConsole::getPromptTextRect() const
{
	if (!m_font)
		return core::rect<s32>();

	core::dimension2du size = m_font->getDimension(getPromptLine().c_str());
	size.Height += m_font->getKerningHeight();
	const core::rect<s32> frame = getPromptFrameRect();
	const s32 x = frame.UpperLeftCorner.X - m_hscroll_pos;
	const s32 y = frame.UpperLeftCorner.Y + (frame.getHeight() - (s32)size.Height) / 2;
	return core::rect<s32>(x, y, x + size.Width, y + size.Height);
}

std::wstring GUIChatConsole::getPromptLine() const
{
	std::wstring text = m_chat_backend->getPrompt().getLine();
	std::replace_if(text.begin(), text.end(),
			[](wchar_t c) { return c == L'\n' || c == L'\r'; }, L' ');
	return text;
}

video::ITexture *GUIChatConsole::getIcon(const std::string &name, u32 size)
{
	const auto [entry, added] = m_icons.try_emplace({name, size}, nullptr);
	video::ITexture *&icon = entry->second;
	if (!added || size == 0)
		return icon;
	video::IVideoDriver *driver = Environment->getVideoDriver();
	video::IImage *source = driver->createImageFromFile(getTexturePath(name).c_str());
	if (!source)
		return nullptr;
	video::IImage *image = driver->createImage(video::ECF_A8R8G8B8, core::dimension2du(size, size));
	source->copyToScalingBoxFilter(image);
	source->drop();
	// White under clear pixels too, so the scaled edges stay white
	u32 *pixels = (u32 *)image->getData();
	for (u32 i = 0; i < size * size; ++i)
		pixels[i] |= 0x00ffffff;
	icon = driver->addTexture((name + "_" + std::to_string(size)).c_str(), image);
	image->drop();
	return icon;
}

void GUIChatConsole::clearIcons()
{
	for (const auto &icon : m_icons) {
		if (icon.second)
			Environment->getVideoDriver()->removeTexture(icon.second);
	}
	m_icons.clear();
}

void GUIChatConsole::drawIcon(const std::string &name, const core::rect<s32> &box,
		video::SColor color, const core::rect<s32> *clip)
{
	video::ITexture *icon = getIcon(name, box.getWidth());
	if (icon)
		Environment->getVideoDriver()->draw2DImage(icon, box.UpperLeftCorner,
				core::rect<s32>(0, 0, box.getWidth(), box.getHeight()), clip, color, true);
}

void GUIChatConsole::drawIcon(const std::string &name, v2s32 center, s32 size,
		video::SColor color, const core::rect<s32> *clip)
{
	const v2s32 corner(center.X - size / 2, center.Y - size / 2);
	drawIcon(name, core::rect<s32>(corner, corner + v2s32(size, size)), color, clip);
}

void GUIChatConsole::drawRoundedBox(const core::rect<s32> &box, video::SColor fill,
		const core::rect<s32> *clip, video::SColor line)
{
	video::IVideoDriver *driver = Environment->getVideoDriver();
	static const char *const names[] = {"chat_box.png", "chat_box_inner.png", "chat_box_ring.png"};
	for (u32 i = 0; i < 3; ++i) {
		if (!m_box_textures[i])
			m_box_textures[i] = driver->getTexture(getTexturePath(names[i]).c_str());
	}
	auto slice = [&](video::ITexture *texture, video::SColor color) {
		const video::SColor colors[] = {color, color, color, color};
		draw2DImage9Slice(driver, texture, box, core::rect<s32>(0, 0, 32, 32),
				core::rect<s32>(12, 12, 20, 20), clip, colors);
	};
	const bool outlined = line.getAlpha() > 0;
	slice(m_box_textures[outlined ? 1 : 0], fill);
	if (outlined)
		slice(m_box_textures[2], line);
}

#if defined(__ANDROID__) || defined(__IOS__)
bool GUIChatConsole::isTyping() const
{
	return m_console_field && m_keyboard_top > 0;
}
#endif

core::rect<s32> GUIChatConsole::getCornerRect() const
{
	const s32 gap = m_fontsize.Y / 8, right = m_box.LowerRightCorner.X - gap;
	const s32 size = std::min<s32>(m_fontsize.Y * 5 / 4, right - gap - getHistoryRight());
	const s32 top = m_box.UpperLeftCorner.Y + gap;
	return core::rect<s32>(right - size, top, right, top + size);
}

void GUIChatConsole::updateConnected()
{
	m_connected.clear();
	for (const std::string &name : m_client->getConnectedPlayerNames())
		m_connected.emplace(lowercase(utf8_to_wide(name)), utf8_to_wide(name));
}

void GUIChatConsole::updateChips()
{
	m_chip_texts.clear();
#if defined(__ANDROID__) || defined(__IOS__)
	// Above the system field only on tablets, where they fit beside the keyboard
	if (!hasGameLine() && (!isTyping() || !RenderingEngine::isTablet()))
		return;
#endif
	m_chip_texts = getRecentPlayers();
	const std::vector<std::wstring> commands = getSentCommands();
	m_chip_texts.insert(m_chip_texts.end(), commands.begin(), commands.end());
}

void GUIChatConsole::drawChips()
{
	m_chip_rects.clear();
	if (m_chips_height == 0 || !m_font)
		return;

	const s32 gap = m_fontsize.Y / 4;
	s32 bottom = getPromptBoxRect().UpperLeftCorner.Y - gap * 2;
	if (hasGameLine())
		bottom = getPromptBoxRect().LowerRightCorner.Y + gap * 2 + m_chips_height;
	const s32 longest = m_box.getWidth() / 4;
	s32 x = m_box.UpperLeftCorner.X + gap * 2;
	for (const std::wstring &text : m_chip_texts) {
		const std::wstring label = getFittingText(text, longest);
		const s32 width = m_font->getDimension(label.c_str()).Width + m_fontsize.Y;
		if (x + width > m_box.LowerRightCorner.X - gap * 2)
			break;
		const core::rect<s32> rect(x, bottom - m_chips_height, x + width, bottom);
		drawRoundedBox(rect, video::SColor(140, 0, 0, 0), &AbsoluteClippingRect,
				video::SColor(77, 255, 255, 255));
		m_font->draw(label.c_str(), rect, video::SColor(255, 255, 255, 255), true, true,
				&AbsoluteClippingRect);
		m_chip_rects.push_back(rect);
		x += width + gap * 2;
	}
}

bool GUIChatConsole::wroteInPrivate(const std::wstring &name) const
{
	const std::wstring command = L"/msg " + name + L" ";
	for (const std::wstring &sent : m_chat_backend->getPrompt().getHistory()) {
		if (str_starts_with(sent, command))
			return true;
	}
	return false;
}

std::vector<std::wstring> GUIChatConsole::getRecentPlayers() const
{
	std::vector<std::wstring> names;
	std::unordered_set<std::wstring> seen;
	auto add = [&](const std::wstring &name) {
		if (!canReplyTo(name))
			return;
		const std::wstring &player = m_connected.at(lowercase(name));
		if (seen.insert(player).second)
			names.push_back(player);
	};
	// Whom the sent lines answer, "/msg name text" or "name: text"
	const std::vector<std::wstring> &sent = m_chat_backend->getPrompt().getHistory();
	for (auto line = sent.rbegin(); line != sent.rend() && names.size() < 5; ++line) {
		if (str_starts_with(*line, L"/msg "))
			add(line->substr(5, line->find_first_of(L" \t", 5) - 5));
		else if (const size_t end = replyPrefixEnd(*line))
			add(line->substr(0, end - 2));
	}
	if (!names.empty())
		return names;
	const ChatBuffer &lines = m_chat_backend->getConsoleBuffer();
	for (u32 i = lines.getLineCount(); i > 0 && lines.getLineCount() - i < 100 &&
			names.size() < 5; --i)
		add(getReplyName(lines.getLine(i - 1)));
	return names;
}

std::wstring GUIChatConsole::getFittingText(const std::wstring &text, s32 width) const
{
	if (!m_font || (s32)m_font->getDimension(text.c_str()).Width <= width)
		return text;
	const s32 fit = m_font->getCharacterFromPos(text.c_str(),
			width - (s32)m_font->getDimension(L"…").Width);
	return text.substr(0, std::clamp<s32>(fit, 1, text.size())) + L"…";
}

std::wstring GUIChatConsole::getInputLine() const
{
#if defined(__ANDROID__) || defined(__IOS__)
	if (m_console_field)
		return utf8_to_wide(porting::getConsoleFieldText());
#endif
	return m_chat_backend->getPrompt().getLine();
}

void GUIChatConsole::replaceInputLine(const std::wstring &old, const std::wstring &line)
{
	if (line == old)
		return;
#if defined(__ANDROID__) || defined(__IOS__)
	if (m_console_field) {
		porting::replaceConsoleFieldText(wide_to_utf8(old), wide_to_utf8(line));
		return;
	}
#endif
	m_chat_backend->getPrompt().replace(line);
}

void GUIChatConsole::putCommand(const std::wstring &command)
{
	const std::wstring line = getInputLine();
	replaceInputLine(line, withCommand(line, command));
}

std::wstring GUIChatConsole::getLineReplyName() const
{
	if (!m_private_name.empty())
		return m_private_name;
	const std::wstring line = getInputLine();
	const size_t end = replyPrefixEnd(line);
	if (end == 0 || !canReplyTo(line.substr(0, end - 2)))
		return L"";
	return m_connected.at(lowercase(line.substr(0, end - 2)));
}

void GUIChatConsole::updatePrivateButton()
{
	m_private_label = getFittingText(m_private_name, m_box.getWidth() / 4);
	m_private_width = 0;
	if (!getLineReplyName().empty())
		m_private_width = m_prompt_height;
	if (!m_private_label.empty() && m_font)
		m_private_width += m_prompt_height / 3 +
				(s32)m_font->getDimension(m_private_label.c_str()).Width;
}

core::rect<s32> GUIChatConsole::getPrivateRect() const
{
	if (m_private_width == 0)
		return core::rect<s32>();
	const core::rect<s32> box = getPromptBoxRect();
	s32 left = box.UpperLeftCorner.X;
#if defined(__ANDROID__) || defined(__IOS__)
	if (m_console_field)
		left -= m_private_width + m_fontsize.Y / 4;
#endif
	return core::rect<s32>(left, box.UpperLeftCorner.Y, left + m_private_width,
			box.LowerRightCorner.Y);
}

void GUIChatConsole::togglePrivate()
{
	const std::wstring line = getInputLine();
	if (m_private_name.empty()) {
		m_private_name = getLineReplyName();
		replaceInputLine(line, line.substr(replyPrefixEnd(line)));
	} else {
		if (line.empty() || line[0] != L'/')
			replaceInputLine(line, m_private_name + L": " + line);
		m_private_name.clear();
	}
	updatePrivateButton();
}

std::wstring GUIChatConsole::withPrivate(const std::wstring &line) const
{
	// A command stays a command, one of client mods too, which ".." does not start
	if (m_private_name.empty() || line.empty() || line[0] == L'/' ||
			(line[0] == L'.' && !str_starts_with(line, L"..") && m_client->modsLoaded()))
		return line;
	return L"/msg " + m_private_name + L" " + line;
}

std::vector<std::wstring> GUIChatConsole::getSentCommands() const
{
	std::vector<std::wstring> commands;
	std::unordered_set<std::wstring> seen;
	const std::vector<std::wstring> &history = m_chat_backend->getPrompt().getHistory();
	for (auto line = history.rbegin(); line != history.rend(); ++line) {
		const std::wstring command = line->substr(0, line->find(L' '));
		if (command.size() > 1 && command[0] == L'/' && command != L"/msg" &&
				seen.insert(command).second)
			commands.push_back(command);
	}
	return commands;
}

void GUIChatConsole::drawHistory()
{
	if (!m_font)
		return;

	video::IVideoDriver *driver = Environment->getVideoDriver();
	const video::SColor highlight = Environment->getSkin()->getColor(gui::EGDC_HIGH_LIGHT);
	ChatBuffer &buf = getBuffer();
	const s32 line_height = m_fontsize.Y;

	// Rows stay in the history's room, a cut first row too
	core::rect<s32> room = AbsoluteClippingRect;
	room.UpperLeftCorner.Y = std::max(room.UpperLeftCorner.Y, getHistoryTop());

	// The message under the mouse, not under the list
	m_hover_line = -1;
	if (m_mouse.X >= getHistoryLeft() && m_mouse.X < getHistoryRight() &&
			m_mouse.Y >= getHistoryTop() && m_mouse.Y < getRowTop(buf.getRows()) &&
			!m_completion_box.isPointInside(m_mouse)) {
		const ChatLine *hovered = getMessageAt(buf.getScrollPos() +
				(m_mouse.Y - getRowTop(0)) / line_height);
		if (hovered)
			m_hover_line = hovered->line_index;
	}

	const video::SColor mention_tint(41, 255, 214, 107);
	const video::SColor hover_tint(20, 255, 255, 255);
	const s32 bleed = line_height / 4;
	for (u32 row = 0; row < buf.getRows();) {
		const u32 first = row;
		if (buf.getFormattedLine(row++).fragments.empty())
			continue;
		while (row < buf.getRows() && !buf.getFormattedLine(row).fragments.empty() &&
				!buf.getFormattedLine(row).first)
			++row;
		const ChatLine *message = getMessageAt(buf.getScrollPos() + first);
		if (!message)
			continue;
		video::SColor tint;
		if (isMention(*message))
			tint = mention_tint;
		else if (message->line_index == m_hover_line)
			tint = hover_tint;
		else
			continue;
		drawRoundedBox(core::rect<s32>(getHistoryLeft() - bleed, getRowTop(first),
				getHistoryRight() + bleed, getRowTop(row)), tint, &room);
	}

	const video::SColor time_color(255, 174, 183, 190);
#if defined(__APPLE__)
	m_translate_rects.clear();
#endif
	for (u32 row = 0; row < buf.getRows(); ++row) {
		const ChatFormattedLine &line = buf.getFormattedLine(row);
		const ChatLine *message = getMessageAt(buf.getScrollPos() + row);
		if (!line.first || !message)
			continue;
		std::tm local;
		localtime_r(&message->time, &local);
		char time[12];
		std::strftime(time, sizeof(time), "%H:%M:%S", &local);
		const std::wstring text = utf8_to_wide(time);
		const s32 right = getHistoryRight();
		const s32 y = getRowTop(row);
		const s32 time_left = right - m_font->getDimension(text.c_str()).Width;
		m_font->draw(text.c_str(), core::rect<s32>(time_left, y, right, y + line_height),
				time_color, false, false, &room);
#if defined(__APPLE__)
		const auto foreign = m_foreign.find(message->line_index);
		if (foreign != m_foreign.end()) {
			// As tall as the digits of the time and level with them
			const s32 size = m_digit_ink.getHeight(), x = time_left - line_height / 8 - size;
			const s32 top = y + m_digit_ink.UpperLeftCorner.Y;
			const core::rect<s32> icon(x, top, x + size, top + size);
			drawIcon("chat_translate.png", icon, foreign->second.translated ?
					video::SColor(255, 100, 181, 246) : time_color, &room);
			// Room for a finger, within the row
			m_translate_rects.emplace_back(core::rect<s32>(x - size / 2, y, x + size * 3 / 2,
					y + line_height), message->line_index);
		}
#endif
	}

	for (u32 row = 0; row < buf.getRows(); ++row) {
		const ChatFormattedLine &line = buf.getFormattedLine(row);
		const s32 y = getRowTop(row);
		if (line.fragments.empty() || y + line_height < AbsoluteRect.UpperLeftCorner.Y)
			continue;

		const s32 abs_row = buf.getScrollPos() + row;
		const s32 left = getRowLeft(row);
		const std::vector<NameSpan> names = getNameSpans(abs_row);
		const s32 underline = std::max(1, line_height / 16);
		for (int pass = 0; pass < 2; ++pass) {
			s32 x = left;
			for (u32 i = 0; i < line.fragments.size(); ++i) {
				const ChatFormattedFragment &fragment = line.fragments[i];
				const s32 width = m_font->getDimension(fragment.text.c_str()).Width;
				u32 from, to;
				if (pass == 0 && getMarkedChars(abs_row, i, fragment.text.size(), from, to)) {
					for (const core::recti &mark : m_font->getSelectionRects(
							fragment.text.c_str(), from, to))
						driver->draw2DRectangle(highlight, core::rect<s32>(
								x + mark.UpperLeftCorner.X, y,
								x + mark.LowerRightCorner.X, y + line_height),
								&room);
				} else if (pass == 1) {
					const core::rect<s32> dest(x, y, x + width, y + line_height);
					if (m_font->getType() == gui::EGFT_CUSTOM) {
						// Draw colored text if possible
						static_cast<gui::CGUITTFont *>(m_font)->draw(fragment.text, dest,
								false, false, &room);
					} else {
						m_font->draw(fragment.text.c_str(), dest,
								video::SColor(255, 255, 255, 255), false, false,
								&room);
					}
					for (const NameSpan &name : names) {
						if (name.fragment != i || name.begin >= fragment.text.getColors().size())
							continue;
						const video::SColor color = fragment.text.getColors()[name.begin];
						for (const core::recti &mark : m_font->getSelectionRects(
								fragment.text.c_str(), name.begin, name.end))
							driver->draw2DRectangle(color, core::rect<s32>(
									x + mark.UpperLeftCorner.X, y + line_height - underline * 2,
									x + mark.LowerRightCorner.X, y + line_height - underline),
									&room);
					}
				}
				x += width;
			}
		}
	}
}

void GUIChatConsole::drawNewButton()
{
	m_new_rect = core::rect<s32>();
	if (m_unseen == 0 || !m_font)
		return;

	const std::wstring count = std::to_wstring(m_unseen);
	const s32 height = m_fontsize.Y * 4 / 3;
	const s32 arrow = height / 2;
	const s32 width = height / 2 + arrow + height / 4 +
			m_font->getDimension(count.c_str()).Width + height / 2;
	const s32 left = (getHistoryLeft() + getHistoryRight() - width) / 2;
	const s32 bottom = getPromptBoxRect().UpperLeftCorner.Y - m_fontsize.Y / 4 - getChipsAbove();
	m_new_rect = core::rect<s32>(left, bottom - height, left + width, bottom);

	const video::SColor white(255, 255, 255, 255);
	drawRoundedBox(m_new_rect, BUTTON_COLOR, &AbsoluteClippingRect);

	const s32 arrow_top = m_new_rect.UpperLeftCorner.Y + height / 4;
	drawIcon("chat_arrow_down.png", core::rect<s32>(left + height / 2, arrow_top,
			left + height / 2 + arrow, arrow_top + arrow), white, &AbsoluteClippingRect);

	const s32 text_left = left + height / 2 + arrow + height / 4;
	m_font->draw(count.c_str(), core::rect<s32>(text_left, m_new_rect.UpperLeftCorner.Y,
			m_new_rect.LowerRightCorner.X, m_new_rect.LowerRightCorner.Y), white, false, true,
			&AbsoluteClippingRect);
}

void GUIChatConsole::drawMessageButtons()
{
	m_copy_rect = core::rect<s32>();
	if (m_hover_line < 0 || !m_font)
		return;
	ChatBuffer &buf = getBuffer();
	u32 row = 0;
	while (row < buf.getRows() && (buf.getFormattedLine(row).fragments.empty() ||
			buf.getFormattedLine(row).line_index != m_hover_line))
		++row;
	const ChatLine *message = getMessageAt(buf.getScrollPos() + row);
	if (row == buf.getRows() || !message)
		return;

	// Before the time of the message's first shown row, in the history's room
	core::rect<s32> room = AbsoluteClippingRect;
	room.UpperLeftCorner.Y = std::max(room.UpperLeftCorner.Y, getHistoryTop());
	const core::rect<s32> *clip = &room;
	const video::SColor white(255, 255, 255, 255);
	const s32 size = m_fontsize.Y;
	s32 right = getHistoryRight() - getTimeWidth();
#if defined(__APPLE__)
	// A line without a globe leaves its room to the button
	if (m_foreign.count(m_hover_line) == 0 && porting::hasChatTranslation())
		right += m_fontsize.Y;
#endif
	const s32 y = std::max(getRowTop(row), getHistoryTop());
	const video::SColor back(235, 40, 44, 52);
	m_copy_rect = core::rect<s32>(right - size, y, right, y + size);
	drawRoundedBox(m_copy_rect, back, clip);
	m_copy_rect.clipAgainst(room);
	drawIcon("chat_copy.png", m_copy_rect.getCenter(), size * 3 / 4, white, clip);
}

void GUIChatConsole::updateCompletions()
{
	// The game's input line at the cursor, or the system field's line at its end
	std::wstring line;
	u32 cursor = 0;
	if (hasGameLine()) {
		ChatPrompt &prompt = m_chat_backend->getPrompt();
		line = prompt.getLine();
		cursor = std::min<u32>(prompt.getCursorPos(), line.size());
	}
#if defined(__ANDROID__) || defined(__IOS__)
	// No list while the keyboard is hidden to read
	if (isTyping()) {
		line = utf8_to_wide(porting::getConsoleFieldText());
		cursor = line.size();
	}
#endif
	if (line != m_completions_closed_line)
		m_completions_closed_line.clear();
	u32 begin = cursor, end = cursor;
	while (begin > 0 && !iswspace(line[begin - 1]))
		--begin;
	while (end < line.size() && !iswspace(line[end]))
		++end;
	const std::wstring word = lowercase(line.substr(begin, end - begin));
	std::vector<std::wstring> completions;
	m_completion_hints.clear();
	// "/" at the start lists the server's commands with their syntax, then those sent before;
	// "." lists those of the client's mods
	const wchar_t prefix = word.empty() ? 0 : word[0];
	if (begin == 0 && (prefix == L'/' || prefix == L'.') && m_completions_closed_line.empty()) {
		m_word_end = end;
		std::unordered_set<std::wstring> seen;
		auto add = [&](const std::wstring &text, const std::wstring &hint) {
			if (str_starts_with(lowercase(text), word) && seen.insert(text).second) {
				completions.push_back(text);
				m_completion_hints.push_back(hint);
			}
		};
		for (const Client::ChatCommand &cmd : prefix == L'/' ? m_client->getChatCommands() :
				m_client->getLocalChatCommands()) {
			std::wstring hint = cmd.description;
			if (!cmd.params.empty())
				hint = cmd.params + L"  " + hint;
			add(prefix + cmd.name, hint);
		}
		for (const std::wstring &sent : getSentCommands())
			add(sent, L"");
	}
	if (completions != m_completions) {
		m_completions = std::move(completions);
		m_completion_width = -1;
	}
	// The same word typed again starts the list anew
	if (m_completions.empty()) {
		m_completion_word.clear();
		return;
	}

	// The choice stays on its item; a new word starts on the one it names in full, or the first
	auto chosen = std::find(m_completions.begin(), m_completions.end(), m_completion_chosen);
	if (word != m_completion_word) {
		m_completion_word = word;
		m_completion_scroll = 0;
		m_completion_followed = -1;
		chosen = std::find_if(m_completions.begin(), m_completions.end(),
				[&](const std::wstring &text) { return lowercase(text) == word; });
	}
	if (chosen == m_completions.end())
		chosen = m_completions.begin();
	m_completion_choice = chosen - m_completions.begin();
	m_completion_chosen = *chosen;
}

void GUIChatConsole::drawCompletions()
{
	m_completion_rects.clear();
	m_completion_box = core::rect<s32>();
	m_list_scrollbar->setVisible(false);
	updateCompletions();
	if (m_completions.empty() || !m_font)
		return;

	const s32 line = m_fontsize.Y, pad = line / 2;
	const size_t rows = std::min<size_t>(m_completions.size(),
			std::max<s32>(1, (s32)getBuffer().getRows() - 1));
	// The arrows' choice comes in sight once it or the list's height changes
	if ((int)m_completion_choice != m_completion_followed || (s32)rows != m_completion_rows) {
		m_completion_followed = m_completion_choice;
		const s32 choice = (s32)m_completion_choice * line;
		m_completion_scroll = std::clamp(m_completion_scroll, choice + line - (s32)rows * line,
				choice);
	}
	m_completion_rows = rows;
	const s32 count = m_completions.size();
	m_completion_scroll = std::clamp(m_completion_scroll, 0, (count - (s32)rows) * line);
	m_completion_first = m_completion_scroll / line;
	const core::rect<s32> prompt = getPromptBoxRect();
	const s32 left = prompt.UpperLeftCorner.X;
	const s32 bottom = prompt.UpperLeftCorner.Y - pad / 4 - getChipsAbove();
	const s32 top = bottom - (s32)rows * line - pad / 2;
	const core::rect<s32> list(left, top, prompt.LowerRightCorner.X, bottom);
	m_completion_box = list;
	core::rect<s32> clip = list;
	clip.clipAgainst(AbsoluteClippingRect);
	drawRoundedBox(list, video::SColor(250, 30, 32, 36), &clip,
			video::SColor(36, 255, 255, 255));
	if (m_completion_width < 0) {
		for (const std::wstring &text : m_completions)
			m_completion_width = std::max<s32>(m_completion_width,
					m_font->getDimension(text.c_str()).Width);
	}
	const s32 width = m_completion_width;
	core::rect<s32> rows_clip(list.UpperLeftCorner.X, top + pad / 4, list.LowerRightCorner.X,
			bottom - pad / 4);
	rows_clip.clipAgainst(clip);
	core::rect<s32> text_clip = rows_clip;
	text_clip.LowerRightCorner.X = std::min(rows_clip.LowerRightCorner.X,
			list.LowerRightCorner.X - pad);
	for (size_t i = m_completion_first; i < m_completions.size() &&
			i <= m_completion_first + rows; ++i) {
		const s32 y = top + pad / 4 + (s32)(i - m_completion_first) * line -
				m_completion_scroll % line;
		const core::rect<s32> rect(left + pad / 4, y, list.LowerRightCorner.X - pad / 4,
				y + line);
		if (i == m_completion_choice && hasGameLine())
			drawRoundedBox(rect, video::SColor(31, 255, 255, 255), &rows_clip);
		const s32 x = rect.UpperLeftCorner.X + pad * 3 / 4;
		m_font->draw(m_completions[i].c_str(), core::rect<s32>(x, y, x + width, y + line),
				video::SColor(255, 255, 255, 255), false, true, &text_clip);
		m_font->draw(m_completion_hints[i].c_str(), core::rect<s32>(x + width + pad, y,
				rect.LowerRightCorner.X, y + line), video::SColor(255, 174, 183, 190),
				false, true, &text_clip);
		core::rect<s32> shown = rect;
		shown.clipAgainst(rows_clip);
		m_completion_rects.push_back(shown);
	}

	if ((s32)rows < count) {
		const s32 track = (s32)rows * line;
		const s32 right = list.LowerRightCorner.X - pad * 3 / 8 - AbsoluteRect.UpperLeftCorner.X;
		const s32 from = top + pad / 4 - AbsoluteRect.UpperLeftCorner.Y;
		m_list_scrollbar->setRelativePosition(core::rect<s32>(right - pad / 4, from, right,
				from + track));
		m_list_scrollbar->setMax((count - (s32)rows) * line);
		// The thumb takes the list's share of the items, at least pad
		m_list_scrollbar->setPageSize(std::min(track * count / (s32)rows, track * track / pad));
		m_list_scrollbar->setPos(m_completion_scroll);
		m_list_scrollbar->setVisible(true);
	}
}

void GUIChatConsole::scrollCompletions(s32 scroll)
{
	const s32 line = m_fontsize.Y, rows = m_completion_rows, count = m_completions.size();
	if (rows <= 0 || count < rows)
		return;
	const s32 most = (count - rows) * line;
	m_completion_scroll = std::clamp(scroll, 0, most);
	const s32 first = (m_completion_scroll + line - 1) / line;
	const s32 last = std::max(first, (m_completion_scroll + rows * line) / line - 1);
	m_completion_choice = std::clamp<s32>(m_completion_choice, first, last);
	m_completion_followed = m_completion_choice;
	m_completion_chosen = m_completions[m_completion_choice];
}

void GUIChatConsole::completeWith(const std::wstring &text)
{
#if defined(__ANDROID__) || defined(__IOS__)
	if (m_console_field) {
		putCommand(text);
		return;
	}
#endif
	ChatPrompt &prompt = m_chat_backend->getPrompt();
	std::wstring line = prompt.getLine();
	if (m_word_end > line.size())
		return;
	line.replace(0, m_word_end, text + L" ");
	prompt.replace(line);
	prompt.setCursorPos(text.size() + 1);
}

void GUIChatConsole::drawButtons()
{
	const core::rect<s32> box = getPromptBoxRect();
	const s32 size = box.getHeight();
	const video::SColor white(255, 255, 255, 255);

	// Moved right to look centered
	const s32 right = m_box.LowerRightCorner.X - m_fontsize.Y / 2;
	m_send_rect = core::rect<s32>(right - size, box.UpperLeftCorner.Y, right,
			box.LowerRightCorner.Y);
	drawRoundedBox(m_send_rect, BUTTON_COLOR, &AbsoluteClippingRect);
	const s32 sign = size / 2;
	drawIcon("chat_send.png", m_send_rect.getCenter() + v2s32(sign / 12, 0), sign, white,
			&AbsoluteClippingRect);

	if (hasCommandButton()) {
		const s32 left = m_box.UpperLeftCorner.X + m_fontsize.Y / 2;
		m_command_rect = core::rect<s32>(left, box.UpperLeftCorner.Y, left + size,
				box.LowerRightCorner.Y);
		drawRoundedBox(m_command_rect, video::SColor(140, 0, 0, 0), &AbsoluteClippingRect,
				video::SColor(77, 255, 255, 255));
		drawIcon("chat_slash.png", m_command_rect.getCenter(), sign, white,
				&AbsoluteClippingRect);
	}

	const core::rect<s32> corner = getCornerRect();
	const video::SColor corner_fill(200, 0, 0, 0), corner_ring(77, 255, 255, 255);
#if defined(__ANDROID__) || defined(__IOS__)
	const bool typing = isTyping();
	m_expand_rect = typing ? corner : core::rect<s32>();
	m_close_rect = typing ? core::rect<s32>() : corner;
	drawRoundedBox(corner, corner_fill, &AbsoluteClippingRect, corner_ring);
	drawIcon(typing ? "chat_chevron_down.png" : "chat_close.png", corner.getCenter(),
			corner.getHeight() / 2, white, &AbsoluteClippingRect);
	if (!m_console_field)
		return;

	// The field's clear background shows the color of a private line under it
	const core::rect<s32> private_rect = getPrivateRect();
	if (private_rect.getWidth() > 0) {
		const video::SColor fill(140, PRIVATE_COLOR.getRed(), PRIVATE_COLOR.getGreen(),
				PRIVATE_COLOR.getBlue());
		const bool on = !m_private_name.empty();
		if (on)
			drawRoundedBox(box, fill, &AbsoluteClippingRect);
		drawRoundedBox(private_rect, on ? fill : video::SColor(140, 0, 0, 0),
				&AbsoluteClippingRect, video::SColor(77, 255, 255, 255));
		drawIcon("chat_private.png", v2s32(private_rect.UpperLeftCorner.X + size / 2,
				private_rect.getCenter().Y), sign, white, &AbsoluteClippingRect);
		if (on && m_font)
			m_font->draw(m_private_label.c_str(), core::rect<s32>(private_rect.UpperLeftCorner.X +
					size, box.UpperLeftCorner.Y, private_rect.LowerRightCorner.X,
					box.LowerRightCorner.Y), white, false, true, &AbsoluteClippingRect);
	}
#else
	m_close_rect = corner;
	drawRoundedBox(corner, corner_fill, &AbsoluteClippingRect, corner_ring);
	drawIcon("chat_close.png", corner.getCenter(), corner.getHeight() / 2, white,
			&AbsoluteClippingRect);
#if defined(__MACH__) && defined(__APPLE__) && !defined(__IOS__)
	// Under it the switch to the other height
	m_resize_rect = core::rect<s32>();
	if (m_other_height_fraction <= 0.0f)
		return;
	m_resize_rect = corner + v2s32(0, corner.getHeight() + m_fontsize.Y / 8);
	drawRoundedBox(m_resize_rect, corner_fill, &AbsoluteClippingRect, corner_ring);
	drawIcon(m_other_height_fraction < m_desired_height_fraction ? "chat_chevron_up.png" :
			"chat_chevron_down.png", m_resize_rect.getCenter(), corner.getHeight() / 2, white,
			&AbsoluteClippingRect);
#endif
#endif
}

bool GUIChatConsole::isOwnLine(const ChatLine &line) const
{
	if (!line.name.empty())
		return lowercase(line.name.getString()) == m_player_name;
	// The server sends back what the player sent after the player's name and ": "
	const std::wstring text = lowercase(line.text.getString());
	const std::vector<std::wstring> &sent = m_chat_backend->getPrompt().getHistory();
	for (size_t i = sent.size(); i > 0 && sent.size() - i < 10; --i) {
		if (str_ends_with(text, m_player_name + L": " + lowercase(sent[i - 1])))
			return true;
	}
	return false;
}

bool GUIChatConsole::isMention(const ChatLine &line)
{
	if (m_player_name.empty() || isOwnLine(line))
		return false;
	const std::wstring text = lowercase(line.text.getString());

	// A server line that starts with the player's name is about the player, like a join
	size_t first = 0;
	while (line.name.empty() && first < text.size() && !isPlayerNameChar(text[first]))
		++first;
	for (size_t pos = findWord(text, m_player_name); pos != std::wstring::npos;
			pos = findWord(text, m_player_name, pos + 1)) {
		if (!line.name.empty() || pos != first)
			return true;
	}
	return false;
}

ChatBuffer &GUIChatConsole::getBuffer() const
{
	return m_chat_backend->getConsoleBuffer();
}

#if defined(__APPLE__)
std::wstring GUIChatConsole::markPlayerNames(const EnrichedString &line) const
{
	const std::vector<video::SColor> &colors = line.getColors();
	std::wstring marked;
	for (size_t start = 0, next; start < line.size(); start = next) {
		next = start + 1;
		while (next < line.size() && colors[next] == colors[start])
			++next;
		const EnrichedString colored = line.substr(start, next - start);
		const std::wstring &part = colored.getString();
		std::wstring escaped = colored.getEscaped();
		size_t begin = 0, end = 0;
		if (!findPlayer(part, begin, end).empty() &&
				std::none_of(part.begin(), part.begin() + begin, isPlayerNameChar) &&
				std::none_of(part.begin() + end, part.end(), isPlayerNameChar))
			escaped.insert(escaped.size() - part.size(), L"\x1b(n)");
		marked += escaped;
	}
	return marked;
}

bool GUIChatConsole::swapLineText(int index, EnrichedString &text)
{
	ChatBuffer &chat = m_chat_backend->getConsoleBuffer();
	if (!chat.swapLineText(index, text))
		return false;
	dropHistoryMarks();
	// The scroll bar would take the view back to the rows it had before
	const s32 scroll = chat.getScrollPos();
	updateVScrollBar(true);
	m_vscrollbar->setPos(scroll);
	updateVScrollBar();
	return true;
}

void GUIChatConsole::translateLines()
{
	// Others' new lines, at most the last 50, go once to find their language
	ChatBuffer &chat = m_chat_backend->getConsoleBuffer();
	const u32 count = chat.getLineCount();
	const int sent = m_translated_index;
	// Senders are found among the players online, whom a closed console doesn't update
	if (count > 0 && chat.getLine(count - 1).line_index > m_translated_index)
		updateConnected();
	for (u32 i = std::max(count, 50u) - 50; i < count; ++i) {
		const ChatLine &line = chat.getLine(i);
		if (line.line_index <= m_translated_index)
			continue;
		m_translated_index = line.line_index;
		// The sender's tag and name would decide the language of a short message
		if (!isOwnLine(line))
			porting::translateChatLine(line.line_index,
					wide_to_utf8(markPlayerNames(line.text.substr(getSenderEnd(line)))));
	}
	if (m_translated_index != sent && count > 0) {
		const int oldest = chat.getLine(0).line_index;
		for (auto it = m_foreign.begin(); it != m_foreign.end();)
			it = it->first < oldest ? m_foreign.erase(it) : std::next(it);
	}

	int index;
	std::string text;
	while (porting::takeChatTranslation(index, text)) {
		const ChatLine *message = getLineByIndex(index);
		if (!message)
			continue;
		// A second answer to two taps keeps the original
		ForeignLine &line = m_foreign[index];
		if (!line.other.getString().empty())
			continue;
		EnrichedString translation = message->text.substr(0, line.sender) +
				EnrichedString(utf8_to_wide(text));
		if (swapLineText(index, translation))
			line = {translation, true};
	}
	// Also a line whose translation failed, so it may be asked for again
	while (porting::takeChatTranslatable(index))
		m_foreign[index].asked = false;
}

void GUIChatConsole::toggleTranslation(int index)
{
	const auto foreign = m_foreign.find(index);
	if (foreign == m_foreign.end())
		return;
	ForeignLine &line = foreign->second;
	if (!line.other.getString().empty()) {
		if (swapLineText(index, line.other))
			line.translated = !line.translated;
	} else if (const ChatLine *message = getLineByIndex(index); message && !line.asked) {
		// Once until the answer comes, which goes after the sender as it is now
		line.asked = true;
		line.sender = getSenderEnd(*message);
		porting::translateChatLine(index,
				wide_to_utf8(markPlayerNames(message->text.substr(line.sender))), true);
	}
}
#endif

void GUIChatConsole::calculatePromptScrollPos()
{
	if (!m_font)
		return;

	const std::wstring text = getPromptLine();
	const s32 cstart = m_font->getCursorPosition(text.c_str(),
			m_chat_backend->getPrompt().getCursorPos());
	const s32 cend = cstart + m_font->getDimension(L"|").Width;
	const core::rect<s32> frame = getPromptFrameRect();

	if ((s32)m_font->getDimension(text.c_str()).Width < frame.getWidth())
		m_hscroll_pos = 0;

	// Keep the cursor visible
	const s32 x = getPromptTextRect().UpperLeftCorner.X;
	if (x + cstart < frame.UpperLeftCorner.X)
		m_hscroll_pos -= frame.UpperLeftCorner.X - (x + cstart);
	else if (x + cend > frame.LowerRightCorner.X)
		m_hscroll_pos += x + cend - frame.LowerRightCorner.X;

	if (m_font->isRTL(text.c_str())) {
		const s32 rtl_offset = std::min<s32>(m_font->getDimension(L"X").Width * 10,
				frame.getWidth() / 4);
		if (cstart > frame.LowerRightCorner.X - x - rtl_offset)
			m_hscroll_pos = cstart - frame.getWidth() + rtl_offset;
	}
}

void GUIChatConsole::drawPrompt()
{
	if (!m_font)
		return;

	calculatePromptScrollPos();

	gui::IGUISkin *skin = Environment->getSkin();

	const core::rect<s32> box = getPromptBoxRect();
	drawRoundedBox(box, video::SColor(140, 0, 0, 0), &AbsoluteClippingRect,
			video::SColor(77, 255, 255, 255));

#if defined(__MACH__) && defined(__APPLE__) && !defined(__IOS__)
	m_emoji_rect = core::rect<s32>(box.LowerRightCorner.X - box.getHeight(), box.UpperLeftCorner.Y,
			box.LowerRightCorner.X, box.LowerRightCorner.Y);
	const v2s32 center = m_emoji_rect.getCenter();
	const s32 divider = box.getHeight() * 3 / 10;
	Environment->getVideoDriver()->draw2DRectangle(video::SColor(46, 255, 255, 255),
			core::rect<s32>(m_emoji_rect.UpperLeftCorner.X, center.Y - divider,
			m_emoji_rect.UpperLeftCorner.X + 2, center.Y + divider), &AbsoluteClippingRect);
	drawIcon("chat_emoji.png", center, box.getHeight() * 5 / 8,
			video::SColor(m_emoji_hovered ? 255 : 199, 255, 255, 255), &AbsoluteClippingRect);
#endif

	const core::rect<s32> private_rect = getPrivateRect();
	const s32 size = box.getHeight();
	if (!m_private_name.empty()) {
		drawRoundedBox(box, video::SColor(51, PRIVATE_COLOR.getRed(), PRIVATE_COLOR.getGreen(),
				PRIVATE_COLOR.getBlue()), &AbsoluteClippingRect);
		m_font->draw(m_private_label.c_str(), core::rect<s32>(private_rect.UpperLeftCorner.X +
				size, box.UpperLeftCorner.Y, private_rect.LowerRightCorner.X,
				box.LowerRightCorner.Y), PRIVATE_COLOR, false, true, &AbsoluteClippingRect);
	}
	if (private_rect.getWidth() > 0)
		drawIcon("chat_private.png", v2s32(private_rect.UpperLeftCorner.X + size / 2,
				private_rect.getCenter().Y), size / 2, m_private_name.empty() ?
				video::SColor(199, 255, 255, 255) : PRIVATE_COLOR, &AbsoluteClippingRect);

	core::rect<s32> clip = getPromptFrameRect();
	clip.clipAgainst(AbsoluteClippingRect);
	const std::wstring text = getPromptLine();
	const core::rect<s32> text_rect = getPromptTextRect();

	if (m_marked == Marked::PROMPT && m_prompt_from != m_prompt_to) {
		const auto [from, to] = std::minmax({m_prompt_from, m_prompt_to});
		for (const core::recti &mark : m_font->getSelectionRects(text.c_str(), from, to)) {
			core::rect<s32> rect = text_rect;
			rect.UpperLeftCorner.X += mark.UpperLeftCorner.X;
			rect.LowerRightCorner.X = rect.UpperLeftCorner.X + mark.getWidth();
			skin->draw2DRectangle(this, skin->getColor(gui::EGDC_HIGH_LIGHT), rect, &clip);
		}
	}
	if (text.empty())
		m_font->draw(m_hint.c_str(), getPromptFrameRect(), video::SColor(128, 255, 255, 255),
				false, true, &clip);
	else
		m_font->draw(text.c_str(), text_rect, video::SColor(255, 255, 255, 255), false, true,
				&clip);

	if (m_cursor_blink & 0x8000) {
		const s32 x = text_rect.UpperLeftCorner.X + m_font->getCursorPosition(text.c_str(),
				m_chat_backend->getPrompt().getCursorPos());
		const s32 width = std::max<s32>(1, m_font->getDisplayDensity());
		const s32 height = m_font->getDimension(L"|").Height;
		const s32 center_y = text_rect.getCenter().Y;
		skin->draw2DRectangle(this, video::SColor(255, 255, 255, 255), core::rect<s32>(
				x, center_y - height / 2, x + width, center_y + height / 2), &clip);
	}
}

GUIChatConsole::Spot GUIChatConsole::getHistorySpot(s32 x, s32 y) const
{
	Spot spot;
	ChatBuffer &buf = getBuffer();
	if (!m_font || buf.getRows() == 0)
		return spot;

	const s32 row = std::clamp<s32>((y - getRowTop(0)) / (s32)m_fontsize.Y, 0,
			buf.getRows() - 1);
	spot.row = buf.getScrollPos() + row;
	const ChatFormattedLine &line = buf.getFormattedLine(row);
	if (line.fragments.empty())
		return spot;

	// The last fragment takes the rest of the row
	s32 left = getRowLeft(row);
	for (u32 i = 0; i < line.fragments.size(); ++i) {
		const ChatFormattedFragment &fragment = line.fragments[i];
		const s32 width = m_font->getDimension(fragment.text.c_str()).Width;
		if (x >= left + width && i + 1 < line.fragments.size()) {
			left += width;
			continue;
		}
		const s32 index = m_font->getCharacterFromPos(fragment.text.c_str(),
				std::max(x - left, 0));
		spot.fragment = i;
		spot.character = index >= 0 ? (u32)index : (u32)fragment.text.size();
		spot.past_text = x >= left + width;
		break;
	}
	return spot;
}

s32 GUIChatConsole::getPromptSpot(s32 x) const
{
	if (!m_font)
		return 0;

	const std::wstring text = getPromptLine();
	const s32 index = m_font->getCharacterFromPos(text.c_str(),
			x - getPromptTextRect().UpperLeftCorner.X);
	return std::clamp<s32>(index, 0, text.size());
}

bool GUIChatConsole::getMarkedChars(s32 row, u32 i, u32 size, u32 &from, u32 &to) const
{
	if (m_marked != Marked::HISTORY)
		return false;

	const auto [begin, end] = std::minmax({m_history_from, m_history_to});
	const Spot first{row, i, 0}, last{row, i, size};
	if (!(begin < last) || !(first < end))
		return false;
	from = first < begin ? begin.character : 0;
	to = end < last ? end.character : size;
	return from < to;
}

#if defined(__ANDROID__) || defined(__IOS__)
core::rect<s32> GUIChatConsole::getMarkedRect() const
{
	if (m_marked == Marked::PROMPT)
		return getPromptBoxRect();
	const auto [from, to] = std::minmax({m_history_from, m_history_to});
	const s32 scroll = getBuffer().getScrollPos();
	const s32 top = std::max(getRowTop(from.row - scroll), getHistoryTop());
	const s32 bottom = std::min(getRowTop(to.row - scroll + 1), getRowTop(getBuffer().getRows()));
	return core::rect<s32>(getHistoryLeft(), top, getHistoryRight(), std::max(bottom, top + 1));
}
#endif

bool GUIChatConsole::hasMarkedText() const
{
	return (m_marked == Marked::PROMPT && m_prompt_from != m_prompt_to) ||
			(m_marked == Marked::HISTORY && !(m_history_from == m_history_to));
}

std::string GUIChatConsole::getMarkedText() const
{
	if (!hasMarkedText())
		return "";

	if (m_marked == Marked::PROMPT) {
		const std::wstring line = m_chat_backend->getPrompt().getLine();
		const auto [from, to] = std::minmax({m_prompt_from, m_prompt_to});
		if (to > (s32)line.size())
			return "";
		return wide_to_utf8(line.substr(from, to - from));
	}

	ChatBuffer &buf = getBuffer();
	const auto [begin, end] = std::minmax({m_history_from, m_history_to});
	std::wstring text;
	for (s32 row = begin.row; row <= end.row; ++row) {
		const ChatFormattedLine &line = buf.getFormattedLine(row - buf.getScrollPos());
		if (row > begin.row && line.first)
			text += L'\n';
		for (u32 i = 0; i < line.fragments.size(); ++i) {
			const std::wstring &fragment = line.fragments[i].text.getString();
			u32 from, to;
			if (getMarkedChars(row, i, fragment.size(), from, to))
				text += fragment.substr(from, to - from);
		}
	}
	return wide_to_utf8(text);
}

void GUIChatConsole::clearMarks()
{
	m_marked = Marked::NOTHING;
	m_marking = false;
	m_long_press = false;
	m_press_in = Marked::NOTHING;
}

void GUIChatConsole::dropHistoryMarks()
{
	if (m_marked != Marked::HISTORY)
		return;
	m_marked = Marked::NOTHING;
	// A finger still down marks again from where it went down once it moves
	m_marking = false;
}

void GUIChatConsole::deleteMarkedPrompt()
{
	if (m_marked != Marked::PROMPT || m_prompt_from == m_prompt_to)
		return;

	ChatPrompt &prompt = m_chat_backend->getPrompt();
	std::wstring line = prompt.getLine();
	const auto [from, to] = std::minmax({m_prompt_from, m_prompt_to});
	const s32 view = prompt.getViewPosition();
	line.erase(std::min<size_t>(from, line.size()), to - from);
	prompt.replace(line);
	prompt.setCursorPos(from);
	prompt.setViewPosition(view);
	clearMarks();
}

void GUIChatConsole::markCursorMove(s32 old_cursor, bool shift)
{
	if (shift) {
		if (m_marked != Marked::PROMPT) {
			m_marked = Marked::PROMPT;
			m_prompt_from = old_cursor;
		}
		m_prompt_to = m_chat_backend->getPrompt().getCursorPos();
	} else if (m_marked == Marked::PROMPT) {
		clearMarks();
	}
}

void GUIChatConsole::onPress(s32 x, s32 y, bool shift, bool touch)
{
	m_marking = false;
	m_long_press = false;
	m_press_in = Marked::NOTHING;
	m_swiping = nullptr;

	const core::vector2di point(x, y);
	if (m_close_rect.isPointInside(point)) {
		closeConsole();
		return;
	}
#if defined(__MACH__) && defined(__APPLE__) && !defined(__IOS__)
	if (m_resize_rect.isPointInside(point)) {
		std::swap(m_desired_height_fraction, m_other_height_fraction);
		reformatConsole();
		return;
	}
#endif
	if (getPrivateRect().isPointInside(point)) {
		togglePrivate();
		return;
	}
#if defined(__ANDROID__) || defined(__IOS__)
	if (m_expand_rect.isPointInside(point)) {
		porting::hideConsoleKeyboard();
		return;
	}
#endif
	// The list takes the taps on its frame too, a finger scrolls it
	if (m_completion_box.isPointInside(point)) {
		m_swiping = &m_list_swipe;
		sendSwipe(m_list_swipe, EMIE_LMOUSE_PRESSED_DOWN, x, y);
		return;
	}
	if (m_copy_rect.isPointInside(point)) {
		if (const ChatLine *message = getLineByIndex(m_hover_line))
			Environment->getOSOperator()->copyToClipboard(
					wide_to_utf8(message->text.getString()).c_str());
		return;
	}
	for (size_t i = 0; i < m_chip_rects.size(); ++i) {
		if (!m_chip_rects[i].isPointInside(point))
			continue;
		const std::wstring &chip = m_chip_texts[i];
		if (chip[0] != L'/')
			replyTo(chip);
		else
			putCommand(chip);
		return;
	}

	if (m_unseen > 0 && m_new_rect.isPointInside(point)) {
		m_vscrollbar->setPos(m_vscrollbar->getMax());
		updateVScrollBar();
		return;
	}
	if (m_send_rect.isPointInside(point)) {
		sendLine(false);
		return;
	}
#if defined(__APPLE__)
	// A globe acts on release, a finger moving from it scrolls the history
	m_globe_press = -1;
	for (const auto &[rect, index] : m_translate_rects) {
		if (rect.isPointInside(point)) {
			m_globe_press = index;
			m_globe_y = y;
		}
	}
#endif
	if (hasCommandButton() && m_command_rect.isPointInside(point)) {
		// A second press takes back a "/" with nothing after it
		const std::wstring line = getInputLine();
		if (line == L"/")
			replaceInputLine(line, L"");
		else
			putCommand(L"/");
		return;
	}

	if (y < getHistoryTop())
		return;
	ChatPrompt &prompt = m_chat_backend->getPrompt();
	if (y >= getPromptBoxRect().LowerRightCorner.Y)
		return;
	if (y >= getPromptBoxRect().UpperLeftCorner.Y) {
		const s32 spot = getPromptSpot(x);
		m_press_in = Marked::PROMPT;
		m_press_char = spot;
		const auto [from, to] = std::minmax({m_prompt_from, m_prompt_to});
		// Keep the marks under the finger for the long press menu
		if (touch && m_marked == Marked::PROMPT && spot >= from && spot <= to)
			return;
		if (!shift || m_marked != Marked::PROMPT) {
			m_marked = Marked::PROMPT;
			m_prompt_from = shift ? prompt.getCursorPos() : spot;
		}
		m_prompt_to = spot;
		if (!touch)
			prompt.setCursorPos(spot);
	} else if (touch && x >= getHistoryRight() - getTimeWidth()) {
		// A finger on the time scrolls the history instead of marking text
		m_swiping = &m_history_swipe;
		sendSwipe(m_history_swipe, EMIE_LMOUSE_PRESSED_DOWN, x, y);
		return;
	} else if (touch && sendSwipe(m_history_swipe, EMIE_LMOUSE_PRESSED_DOWN, x, y)) {
		// So does a finger that stops its glide
		m_swiping = &m_history_swipe;
		return;
	} else {
		const Spot spot = getHistorySpot(x, y);
		m_press_in = Marked::HISTORY;
		m_press_spot = spot;
		const auto [begin, end] = std::minmax({m_history_from, m_history_to});
		if (touch && m_marked == Marked::HISTORY && !(spot < begin) && !(end < spot))
			return;
		m_marked = Marked::HISTORY;
		m_history_from = m_history_to = spot;
	}
	m_marking = true;
}

void GUIChatConsole::onDrag(s32 x, s32 y, bool touch)
{
	if (m_swiping) {
		sendSwipe(*m_swiping, EMIE_MOUSE_MOVED, x, y);
		return;
	}
	// Start marking once the finger moves away from where it went down
	if (touch && !m_marking && !m_long_press) {
		if (m_press_in == Marked::PROMPT && getPromptSpot(x) != m_press_char) {
			m_marked = Marked::PROMPT;
			m_prompt_from = m_prompt_to = m_press_char;
			m_marking = true;
		} else if (m_press_in == Marked::HISTORY && !(getHistorySpot(x, y) == m_press_spot)) {
			m_marked = Marked::HISTORY;
			m_history_from = m_history_to = m_press_spot;
			m_marking = true;
		}
	}
	if (!m_marking)
		return;

	if (m_marked == Marked::PROMPT) {
		m_prompt_to = getPromptSpot(x);
		if (!touch)
			m_chat_backend->getPrompt().setCursorPos(m_prompt_to);
	} else if (m_marked == Marked::HISTORY) {
		m_history_to = getHistorySpot(x, y);
	}
}

void GUIChatConsole::onRelease(s32 x, s32 y, bool shift, bool touch)
{
	ScrollSwipe *swiping = std::exchange(m_swiping, nullptr);
	const bool swiped = swiping && sendSwipe(*swiping, EMIE_LMOUSE_LEFT_UP, x, y);
#if defined(__APPLE__)
	const int globe = m_globe_press;
	m_globe_press = -1;
	if (globe >= 0 && !swiped && std::abs(y - m_globe_y) < (s32)m_fontsize.Y / 2) {
		toggleTranslation(globe);
		clearMarks();
		return;
	}
#endif
	// A tap on the list, not a swipe, picks the item under it
	if (swiping == &m_list_swipe && !swiped) {
		for (size_t i = 0; i < m_completion_rects.size(); ++i) {
			if (m_completion_rects[i].isPointInside(v2s32(x, y)) &&
					m_completion_first + i < m_completions.size()) {
				completeWith(m_completions[m_completion_first + i]);
				break;
			}
		}
	}
	if (m_marking) {
		onDrag(x, y, touch);
		m_marking = false;
		// A tap or a click without shift clears the marks
		if (!hasMarkedText() && (touch ? !m_long_press : !shift)) {
			const Marked marked = m_marked;
			clearMarks();
			if (touch && marked == Marked::PROMPT)
				m_chat_backend->getPrompt().setCursorPos(m_press_char);
			else if (marked == Marked::HISTORY)
				tapHistory(x, touch);
		}
#if defined(__ANDROID__) || defined(__IOS__)
		else if (touch && !m_long_press && m_marked == Marked::HISTORY)
			showCopyMenu();
	} else if (touch && m_press_in == Marked::HISTORY && !m_long_press &&
			getHistorySpot(x, y) == m_press_spot) {
		// A tap on the marks offers them again, after new lines took them it is one on the text
		if (!hasMarkedText())
			tapHistory(x, touch);
		else if (replyAtPress(x))
			clearMarks();
		else
			showCopyMenu();
#endif
	}
	m_press_in = Marked::NOTHING;
	m_long_press = false;
}

bool GUIChatConsole::sendSwipe(ScrollSwipe &swipe, EMOUSE_INPUT_EVENT event, s32 x, s32 y)
{
	SEvent mouse = {};
	mouse.EventType = EET_MOUSE_INPUT_EVENT;
	mouse.MouseInput.Event = event;
	mouse.MouseInput.X = x;
	mouse.MouseInput.Y = y;
	return swipe.onEvent(mouse);
}

void GUIChatConsole::markMessage(const Spot &spot)
{
	ChatBuffer &buf = getBuffer();
	auto row_at = [&](s32 row) -> const ChatFormattedLine & {
		return buf.getFormattedLine(row - buf.getScrollPos());
	};
	s32 first = spot.row, last = spot.row;
	if (row_at(first).fragments.empty())
		return;
	while (!row_at(first).first && !row_at(first - 1).fragments.empty())
		--first;
	while (!row_at(last + 1).fragments.empty() && !row_at(last + 1).first)
		++last;

	// Skip the "<name> " fragments
	const ChatLine *message = getMessageAt(first);
	m_history_from = {first, 0, 0};
	if (message && !message->continued && !message->name.empty()) {
		if (row_at(first).fragments.size() > 3)
			m_history_from.fragment = 3;
		else
			m_history_from = {first + 1, 0, 0};
	}
	const ChatFormattedLine &end = row_at(last);
	m_marked = Marked::HISTORY;
	m_history_to = {last, (u32)end.fragments.size() - 1, (u32)end.fragments.back().text.size()};
}

void GUIChatConsole::sendLine(bool enter)
{
	ChatPrompt &prompt = m_chat_backend->getPrompt();
	std::wstring line;
#if defined(__ANDROID__) || defined(__IOS__)
	if (m_console_field) {
		const std::string field = porting::getConsoleFieldText();
		if (!field.empty())
			porting::replaceConsoleFieldText(field, "");
		line = utf8_to_wide(field);
	}
#endif
	if (hasGameLine())
		line = prompt.replace(L"");
	line = withPrivate(line);
	prompt.addToHistory(line);
	m_client->typeChatMessage(line);
	if (enter && m_close_on_enter) {
		closeConsole();
		m_close_on_enter = false;
	} else {
		updateVScrollBar(true, true);
	}
}

bool GUIChatConsole::hasCommandButton() const
{
#if defined(__ANDROID__) || defined(__IOS__)
	return m_console_field;
#else
	return true;
#endif
}

bool GUIChatConsole::hasGameLine() const
{
#if defined(__ANDROID__) || defined(__IOS__)
	return !m_console_field;
#else
	return true;
#endif
}

const ChatLine *GUIChatConsole::getMessageAt(s32 row) const
{
	ChatBuffer &buf = getBuffer();
	const ChatFormattedLine &line = buf.getFormattedLine(row - buf.getScrollPos());
	if (line.fragments.empty())
		return nullptr;
	return getLineByIndex(line.line_index);
}

const ChatLine *GUIChatConsole::getLineByIndex(int line_index) const
{
	ChatBuffer &buf = getBuffer();
	if (buf.getLineCount() == 0)
		return nullptr;
	const s32 index = line_index - buf.getLine(0).line_index;
	if (index < 0 || index >= (s32)buf.getLineCount())
		return nullptr;
	return &buf.getLine(index);
}

std::vector<GUIChatConsole::NameSpan> GUIChatConsole::getNameSpans(s32 row)
{
	std::vector<NameSpan> spans;
	ChatBuffer &buf = getBuffer();
	const ChatFormattedLine &line = buf.getFormattedLine(row - buf.getScrollPos());
	const ChatLine *message = getMessageAt(row);
	if (!message)
		return spans;

	auto add = [&](u32 fragment, size_t begin, size_t end, const std::wstring &name) {
		if (!canReplyTo(name))
			return;
		for (const NameSpan &span : spans) {
			if (span.fragment == fragment && span.begin < end && begin < span.end)
				return;
		}
		spans.push_back({fragment, (u32)begin, (u32)end, name});
	};

	// The "<name> " fragments at the start of the first row
	if (line.first && !message->continued && !message->name.empty() &&
			line.fragments.size() > 1)
		add(1, 0, line.fragments[1].text.size(), message->name.getString());

	// Connected players anywhere
	for (u32 i = 0; i < line.fragments.size(); ++i) {
		const std::wstring &words = line.fragments[i].text.getString();
		size_t b = 0, e;
		for (std::wstring name; !(name = findPlayer(words, b, e)).empty(); b = e)
			add(i, b, e, name);
	}
	return spans;
}

std::wstring GUIChatConsole::findPlayer(const std::wstring &text, size_t &begin, size_t &end) const
{
	for (; begin < text.size(); begin = end + 1) {
		end = begin;
		while (end < text.size() && isPlayerNameChar(text[end]))
			++end;
		if (end == begin)
			continue;
		const std::wstring word = text.substr(begin, end - begin);
		const auto connected = m_connected.find(lowercase(word));
		if (connected != m_connected.end() && connected->second == word)
			return word;
	}
	return L"";
}

bool GUIChatConsole::canReplyTo(const std::wstring &name) const
{
	const std::wstring lower = lowercase(name);
	return lower != m_player_name && m_connected.count(lower) > 0;
}

#if defined(__APPLE__)
size_t GUIChatConsole::getSenderEnd(const ChatLine &line) const
{
	if (!line.name.empty())
		return 0;
	const std::wstring &text = line.text.getString();
	size_t begin = 0, end = 0;
	if (findPlayer(text, begin, end).empty() || text.compare(end, 2, L": ") != 0)
		return 0;
	return end + 2;
}
#endif

std::wstring GUIChatConsole::getReplyName(const ChatLine &line) const
{
	if (!line.name.empty())
		return line.name.getString();
	// As one who joined or wrote "name: text"
	size_t begin = 0, end;
	return findPlayer(line.text.getString(), begin, end);
}

GUIChatConsole::NameSpan GUIChatConsole::getNameAt(const Spot &spot)
{
	if (spot.past_text)
		return {};
	for (const NameSpan &span : getNameSpans(spot.row)) {
		if (span.fragment == spot.fragment && spot.character >= span.begin &&
				spot.character <= span.end)
			return span;
	}
	return {};
}

bool GUIChatConsole::replyAtPress(s32 x)
{
	// Left of a row under the text, where the name would be
	const ChatLine *message = getMessageAt(m_press_spot.row);
	const std::wstring name =
			message && x < getRowLeft(m_press_spot.row - getBuffer().getScrollPos()) ?
			getReplyName(*message) : getNameAt(m_press_spot).name;
	if (!canReplyTo(name))
		return false;
	replyTo(name);
	return true;
}

#if defined(__ANDROID__) || defined(__IOS__)
// iOS 15 has no menu and copies at once, so only a long press copies there
void GUIChatConsole::showCopyMenu()
{
	if (porting::hasEditMenu())
		porting::showEditMenu(getMarkedRect(), getMarkedText());
}
#endif

void GUIChatConsole::tapHistory(s32 x, bool touch)
{
	if (replyAtPress(x) || !touch)
		return;
#if defined(__ANDROID__) || defined(__IOS__)
	if (porting::hasEditMenu() && getMessageAt(m_press_spot.row)) {
		markMessage(m_press_spot);
		porting::showEditMenu(getMarkedRect(), getMarkedText());
	}
#endif
}

void GUIChatConsole::replyTo(const std::wstring &name)
{
	if (!canReplyTo(name))
		return;

	// A private reply, or any on a private line, makes the line private to name
	const bool pm = wroteInPrivate(name);
	const std::wstring line = getInputLine();
	const std::wstring text = line == L"/" ? L"" : line;
	if ((pm || !m_private_name.empty()) && (text.empty() || text[0] != L'/')) {
		m_private_name = m_connected.at(lowercase(name));
		replaceInputLine(line, text.substr(replyPrefixEnd(text)));
		updatePrivateButton();
		return;
	}
	replaceInputLine(line, withReply(line, name, pm));
}

bool GUIChatConsole::onCompletionKey(const SEvent::SKeyInput &key)
{
	if (!hasGameLine())
		return false;
	updateCompletions();
	if (m_completions.empty())
		return false;

	const size_t count = m_completions.size();
	const std::wstring line = m_chat_backend->getPrompt().getLine();
	switch (key.Key) {
	case KEY_UP:
	case KEY_DOWN:
	case KEY_TAB:
		// Tab puts in the chosen one, Shift+Tab goes up; one item leaves the arrows to the history
		if (key.Key == KEY_TAB && !key.Shift) {
			completeWith(m_completion_chosen);
			return true;
		}
		if (count == 1 && key.Key != KEY_TAB)
			return false;
		m_completion_choice = (m_completion_choice + (key.Key == KEY_DOWN ? 1 : count - 1)) % count;
		m_completion_chosen = m_completions[m_completion_choice];
		return true;
	case KEY_RETURN:
		// The word typed in full, as it is written, is sent
		if (line.compare(0, m_word_end, m_completion_chosen) == 0)
			return false;
		completeWith(m_completion_chosen);
		return true;
	case KEY_ESCAPE:
	case KEY_CANCEL:
		m_completions_closed_line = line;
		return true;
	default:
		return false;
	}
}

bool GUIChatConsole::onKey(const SEvent::SKeyInput &key)
{
	ChatPrompt &prompt = m_chat_backend->getPrompt();
	if (KeyPress(key) == getKeySetting("keymap_console")) {
		closeConsole();
		// inhibit open so the_game doesn't reopen immediately
		m_open_inhibited = 50;
		m_close_on_enter = false;
		return true;
	}

	if (onCompletionKey(key))
		return true;

	auto cluster_size = [&](bool left) {
		if (!m_font)
			return 1;
		const core::stringw text = prompt.getLine().c_str();
		const s32 cursor = prompt.getCursorPos();
		return left ? cursor - m_font->getPrevClusterPos(text, cursor) :
				m_font->getNextClusterPos(text, cursor) - cursor;
	};

	switch (key.Key) {
	case KEY_ESCAPE:
	case KEY_CANCEL:
		closeConsole();
		m_close_on_enter = false;
		// so the ESCAPE button doesn't open the "pause menu"
		m_open_inhibited = 1;
		return true;
	case KEY_PRIOR:
	case KEY_NEXT: {
		const s32 rows = getBuffer().getRows();
		m_vscrollbar->setPos(m_vscrollbar->getPos() + (key.Key == KEY_PRIOR ? -rows : rows));
		updateVScrollBar();
		return true;
	}
	case KEY_RETURN:
		sendLine(true);
		return true;
	case KEY_UP:
	case KEY_DOWN:
		if (key.Key == KEY_UP)
			prompt.historyPrev();
		else
			prompt.historyNext();
		// On a private line the lines sent to its player come without the command
		if (!m_private_name.empty()) {
			const std::wstring command = L"/msg " + m_private_name + L" ";
			if (str_starts_with(prompt.getLine(), command))
				prompt.replace(prompt.getLine().substr(command.size()));
		}
		// A command from the history does not open the list, the next key goes on through it
		m_completions_closed_line = prompt.getLine();
		return true;
	case KEY_LEFT:
	case KEY_RIGHT:
	case KEY_HOME:
	case KEY_END: {
		const bool left = key.Key == KEY_LEFT || key.Key == KEY_HOME;
		const bool line = key.Key == KEY_HOME || key.Key == KEY_END;
		ChatPrompt::CursorOpScope scope = ChatPrompt::CURSOROP_SCOPE_CHARACTER;
		if (line)
			scope = ChatPrompt::CURSOROP_SCOPE_LINE;
		else if (key.Control)
			scope = ChatPrompt::CURSOROP_SCOPE_WORD;
		const s32 old_cursor = prompt.getCursorPos();
		prompt.cursorOperation(ChatPrompt::CURSOROP_MOVE,
				left ? ChatPrompt::CURSOROP_DIR_LEFT : ChatPrompt::CURSOROP_DIR_RIGHT, scope,
				line ? 1 : cluster_size(left));
		markCursorMove(old_cursor, key.Shift);
		return true;
	}
	case KEY_BACK:
	case KEY_DELETE: {
		if (m_marked == Marked::PROMPT && hasMarkedText()) {
			deleteMarkedPrompt();
			return true;
		}
		const bool left = key.Key == KEY_BACK;
		prompt.cursorOperation(ChatPrompt::CURSOROP_DELETE,
				left ? ChatPrompt::CURSOROP_DIR_LEFT : ChatPrompt::CURSOROP_DIR_RIGHT,
				key.Control ? ChatPrompt::CURSOROP_SCOPE_WORD :
				ChatPrompt::CURSOROP_SCOPE_CHARACTER, cluster_size(left));
		return true;
	}
	case KEY_TAB:
		// Names of connected players without the list
		prompt.nickCompletion(m_client->getConnectedPlayerNames(), key.Shift);
		return true;
	default:
		break;
	}

	if (key.Control) {
		IOSOperator *os_operator = Environment->getOSOperator();
		switch (key.Key) {
		case KEY_KEY_A:
			if (!prompt.getLine().empty()) {
				m_marked = Marked::PROMPT;
				m_prompt_from = 0;
				m_prompt_to = prompt.getLine().size();
				prompt.cursorOperation(ChatPrompt::CURSOROP_MOVE,
						ChatPrompt::CURSOROP_DIR_RIGHT, ChatPrompt::CURSOROP_SCOPE_LINE);
			}
			return true;
		case KEY_KEY_C:
			if (hasMarkedText())
				os_operator->copyToClipboard(getMarkedText().c_str());
			return true;
		case KEY_KEY_X:
			if (m_marked == Marked::PROMPT && hasMarkedText()) {
				os_operator->copyToClipboard(getMarkedText().c_str());
				deleteMarkedPrompt();
			}
			return true;
		case KEY_KEY_V:
			deleteMarkedPrompt();
			if (const c8 *text = os_operator->getTextFromClipboard())
				prompt.input(utf8_to_wide(text));
			return true;
		case KEY_KEY_U:
		case KEY_KEY_K:
			// kill line to left or right end
			prompt.cursorOperation(ChatPrompt::CURSOROP_DELETE, key.Key == KEY_KEY_U ?
					ChatPrompt::CURSOROP_DIR_LEFT : ChatPrompt::CURSOROP_DIR_RIGHT,
					ChatPrompt::CURSOROP_SCOPE_LINE);
			return true;
		default:
			return false;
		}
	}

	if (iswcntrl(key.Char))
		return false;
	deleteMarkedPrompt();
	prompt.input(key.Char);
	return true;
}

bool GUIChatConsole::OnEvent(const SEvent &event)
{
	if (event.EventType == EET_KEY_INPUT_EVENT && event.KeyInput.PressedDown) {
		if (onKey(event.KeyInput))
			return true;
	}
	else if (event.EventType == EET_SDL_TEXT_EVENT) {
		if (event.SDLTextEvent.Type == ESDLET_TEXTINPUT) {
			deleteMarkedPrompt();
			if (event.SDLTextEvent.Text)
				m_chat_backend->getPrompt().input(utf8_to_wide(event.SDLTextEvent.Text));
		}
		return true;
	}
	else if (event.EventType == EET_MOUSE_INPUT_EVENT) {
		const SEvent::SMouseInput &mouse = event.MouseInput;
		m_mouse = core::vector2di(mouse.X, mouse.Y);
#if defined(__MACH__) && defined(__APPLE__) && !defined(__IOS__)
		m_emoji_hovered = m_emoji_rect.isPointInside(core::vector2di(mouse.X, mouse.Y));
		if (mouse.Event == EMIE_LMOUSE_PRESSED_DOWN && m_emoji_hovered) {
			porting::showCharacterPalette(m_emoji_rect);
			return true;
		}
#endif
		// Middle click or ctrl-click opens weblink, if enabled in config
		const bool weblink = m_cache_clickable_chat_weblinks &&
				(mouse.Event == EMIE_MMOUSE_PRESSED_DOWN ||
				(mouse.Event == EMIE_LMOUSE_PRESSED_DOWN && mouse.Control));
		if (weblink) {
			if (mouse.Y < getPromptBoxRect().UpperLeftCorner.Y)
				openWeblink(mouse.X, mouse.Y);
		} else if (mouse.Event == EMIE_MOUSE_WHEEL) {
			const s32 rows = myround(-3.0f * mouse.Wheel);
			if (m_completion_box.isPointInside(v2s32(mouse.X, mouse.Y))) {
				scrollCompletions(m_completion_scroll + rows * (s32)m_fontsize.Y);
			} else {
				m_vscrollbar->setPos(m_vscrollbar->getPos() + rows);
				updateVScrollBar();
			}
		} else if (mouse.Event == EMIE_LMOUSE_PRESSED_DOWN) {
			onPress(mouse.X, mouse.Y, mouse.Shift, false);
		} else if (mouse.Event == EMIE_MOUSE_MOVED) {
			onDrag(mouse.X, mouse.Y, false);
		} else if (mouse.Event == EMIE_LMOUSE_LEFT_UP) {
			onRelease(mouse.X, mouse.Y, mouse.Shift, false);
		}
		return true;
	}
#ifdef HAVE_TOUCHSCREENGUI
	else if (event.EventType == EET_TOUCH_INPUT_EVENT) {
		const s32 x = event.TouchInput.X, y = event.TouchInput.Y;
		switch (event.TouchInput.Event) {
		case ETIE_PRESSED_DOWN:
			onPress(x, y, false, true);
			break;
		case ETIE_MOVED:
			onDrag(x, y, true);
			break;
		case ETIE_LEFT_UP:
			onRelease(x, y, false, true);
			break;
		case ETIE_PRESSED_LONG:
#if defined(__APPLE__)
			m_globe_press = -1;
#endif
			if (m_swiping)
				break;
			// Long press shows the edit menu for the marks under it, or for the whole message
			if (m_press_in == Marked::HISTORY && !hasMarkedText()) {
				markMessage(m_press_spot);
				m_marking = false;
			}
			if (!m_marking) {
				m_long_press = true;
#if defined(__ANDROID__) || defined(__IOS__)
				if (hasMarkedText())
					porting::showEditMenu(getMarkedRect(), getMarkedText());
#endif
			}
			break;
		default:
			break;
		}
		return true;
	}
#endif
	else if (event.EventType == EET_GUI_EVENT &&
			event.GUIEvent.EventType == gui::EGET_SCROLL_BAR_CHANGED) {
		if (event.GUIEvent.Caller == m_list_scrollbar)
			scrollCompletions(m_list_scrollbar->getPos());
		else
			updateVScrollBar();
	}

	return Parent ? Parent->OnEvent(event) : false;
}

void GUIChatConsole::setVisible(bool visible)
{
	m_open = visible;
	IGUIElement::setVisible(visible);
	m_vscrollbar->setVisible(visible);
	// Back from a menu over it, the console takes the focus again, or the game closes it
	if (visible) {
		Environment->setFocus(this);
		return;
	}
#if defined(__ANDROID__) || defined(__IOS__)
	// A menu over the console hides its field too
	hideConsoleField();
#endif
	m_height = 0;
	recalculateConsolePosition();
}

void GUIChatConsole::openWeblink(s32 x, s32 y)
{
	// Prevent accidental rapid clicking
	static u64 s_oldtime = 0;
	const u64 newtime = porting::getTimeMs();
	if (newtime - s_oldtime < 600)
		return;
	s_oldtime = newtime;

	const Spot spot = getHistorySpot(x, y);
	ChatBuffer &buf = getBuffer();
	const std::vector<ChatFormattedFragment> &fragments =
			buf.getFormattedLine(spot.row - buf.getScrollPos()).fragments;
	if (spot.fragment >= fragments.size())
		return;
	const std::string &weblink = fragments[spot.fragment].weblink;
	if (weblink.empty())
		return;

	std::ostringstream msg;
	msg << " * ";
	if (porting::open_url(weblink))
		msg << gettext("Opening webpage");
	else
		msg << gettext("Failed to open webpage");
	msg << " '" << weblink << "'";
	m_chat_backend->addUnparsedMessage(utf8_to_wide(msg.str()));
}

void GUIChatConsole::createVScrollBar()
{
	m_scrollbar_width = Environment->getSkin()->getSize(gui::EGDS_SCROLLBAR_SIZE);

	// The history's and the list's, a thin thumb only, as in the read-only text of the menu
	ITextureSource *tsrc = m_client->getTextureSource();
	for (GUIScrollBar **bar : {&m_vscrollbar, &m_list_scrollbar}) {
		*bar = new GUIScrollBar(Environment, getParent(), -1, core::rect<s32>(), false, true);
		(*bar)->setVisible(false);
		(*bar)->setMax(0);
		(*bar)->setPos(0);
		(*bar)->setPageSize(0);
		(*bar)->setSmallStep(1);
		(*bar)->setLargeStep(1);
		(*bar)->setArrowsVisible(GUIScrollBar::ArrowVisibility::HIDE);
		(*bar)->setTextures({
			nullptr,
			tsrc->getTexture("gui/scrollbar_thin_middle.png"),
			nullptr,
			nullptr,
			tsrc->getTexture("gui/scrollbar_thin_top.png"),
			tsrc->getTexture("gui/scrollbar_thin_bottom.png"),
		});

		addChild(*bar);
	}
}

void GUIChatConsole::updateVScrollBar(bool force_update, bool move_bottom)
{
	if (!m_vscrollbar)
		return;

	ChatBuffer &buf = getBuffer();
	if (m_bottom_scroll_pos != buf.getBottomScrollPos() || force_update) {
		const bool is_bottom = m_vscrollbar->getPos() == m_bottom_scroll_pos;
		m_bottom_scroll_pos = buf.getBottomScrollPos();
		if (m_bottom_scroll_pos > 0) {
			buf.scrollAbsolute(m_bottom_scroll_pos);
			m_vscrollbar->setMax(m_bottom_scroll_pos);
			if (is_bottom || move_bottom)
				m_vscrollbar->setPos(m_bottom_scroll_pos);
		} else {
			m_vscrollbar->setMax(0);
			m_vscrollbar->setPos(0);
		}
	}

	// Keep the thumb at least 2 rows long, or half of a short bar
	const s32 bar = m_vscrollbar->getRelativePosition().getHeight();
	const s32 thumb = std::min(2 * (s32)m_fontsize.Y, bar / 2);
	s32 page_size = (m_bottom_scroll_pos + buf.getRows() + 1) * m_fontsize.Y;
	if (thumb > 0)
		page_size = std::min(page_size, bar * bar / thumb);
	if (m_vscrollbar->getPageSize() != page_size)
		m_vscrollbar->setPageSize(page_size);

	if (const s32 deleted = buf.getDelFormatted()) {
		const s32 pos = m_vscrollbar->getPos() - deleted;
		if (m_vscrollbar->getPos() != m_bottom_scroll_pos && !move_bottom && pos >= 0) {
			m_vscrollbar->setPos(pos);
			// A finger or a glide on the history keeps its place too
			m_history_swipe.shiftPos(-deleted);
		}
		// The marks stay on their text, unless it is gone or starts in the oldest line, which
		// may wrap anew with its sender
		m_history_from.row -= deleted;
		m_history_to.row -= deleted;
		const ChatLine *message = getMessageAt(std::min(m_history_from, m_history_to).row);
		if (!message || message == &buf.getLine(0))
			dropHistoryMarks();
		m_press_spot.row -= deleted;
		buf.resetDelFormatted();
	}

	if (m_vscrollbar->getPos() != buf.getScrollPos() && buf.getScrollPos() >= 0)
		buf.scroll(m_vscrollbar->getPos() - buf.getScrollPos());

	// Count the messages that arrive while scrolled up
	const int newest = buf.getLineCount() > 0 ?
			buf.getLine(buf.getLineCount() - 1).line_index : -1;
	if (m_vscrollbar->getPos() >= m_vscrollbar->getMax())
		m_seen_line_index = newest;
	m_unseen = std::max(0, newest - m_seen_line_index);

	if (IsVisible) {
		if (m_vscrollbar->isVisible() && m_vscrollbar->getMax() == 0)
			m_vscrollbar->setVisible(false);
		else if (!m_vscrollbar->isVisible() && m_vscrollbar->getMax() > 0)
			m_vscrollbar->setVisible(true);
	}
}

void GUIChatConsole::onLinesModified()
{
	updateVScrollBar(true);
}

void GUIChatConsole::onPromptModified()
{
	if (m_marked == Marked::PROMPT)
		clearMarks();
	else if (m_press_in == Marked::PROMPT)
		m_press_in = Marked::NOTHING;
}

bool GUIChatConsole::hasFocus()
{
	return Environment->hasFocus(this) || isMyChild(Environment->getFocus());
}

bool GUIChatConsole::preprocessEvent(SEvent event)
{
	updateVScrollBar();

#ifdef HAVE_TOUCHSCREENGUI
	if (event.EventType != EET_TOUCH_INPUT_EVENT)
		return false;

	const core::position2di p(event.TouchInput.X, event.TouchInput.Y);
	if (m_vscrollbar->isPointInside(p) || !isPointInside(p)) {
		// Touches on the scroll bar or outside the box act as the mouse
		SEvent mouse;
		if (GUIModalMenu::convertToMouseEvent(mouse, event.TouchInput.Event, p))
			Environment->postEventFromUser(mouse);
	} else {
		OnEvent(event);
	}
	return true;
#else
	return false;
#endif
}
