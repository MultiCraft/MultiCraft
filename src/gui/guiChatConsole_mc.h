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

#pragma once

#include "irrlichttypes_extrabloated.h"
#include "modalMenu.h"
#include "chat.h"
#include "guiScrollBar.h"
#include "scrollSwipe.h"
#include <map>
#include <memory>
#include <tuple>
#include <unordered_map>

class Client;

class GUIChatConsole : public gui::IGUIElement
{
public:
	GUIChatConsole(gui::IGUIEnvironment *env, gui::IGUIElement *parent, s32 id,
			ChatBackend *backend, Client *client, IMenuManager *menumgr);
	~GUIChatConsole() override;

	void openConsole(f32 scale);
	bool isOpen() const { return m_open; }
	//! Check if the console should not be opened at the moment
	//! This is to avoid reopening the console immediately after closing
	bool isOpenInhibited() const { return m_open_inhibited > 0; }
	void closeConsole();
	void setCloseOnEnter(bool close) { m_close_on_enter = close; }
#if defined(__ANDROID__) || defined(__IOS__)
	static bool usesConsoleField();
#endif
	//! Puts line in the prompt, the unsent one is dropped
	void replaceAndAddToHistory(const std::wstring &line);

	void draw() override;
	bool OnEvent(const SEvent &event) override;
	void setVisible(bool visible) override;
	bool hasFocus();
	bool preprocessEvent(SEvent event);

	void onLinesModified();
	void onPromptModified();

	static GUIChatConsole *getChatConsole() { return m_chat_console; }

private:
	//! Formatted row from the buffer's first, fragment and character
	struct Spot
	{
		s32 row = 0;
		u32 fragment = 0;
		u32 character = 0;
		//! Right of the row's text, where no name is
		bool past_text = false;

		bool operator==(const Spot &other) const
		{
			return std::tie(row, fragment, character) ==
					std::tie(other.row, other.fragment, other.character);
		}
		bool operator<(const Spot &other) const
		{
			return std::tie(row, fragment, character) <
					std::tie(other.row, other.fragment, other.character);
		}
	};

	enum class Marked { NOTHING, HISTORY, PROMPT };

#if defined(__ANDROID__) || defined(__IOS__)
	void hideConsoleField();
	bool isTyping() const;
#endif
	//! The corner's button: it closes the console, on a phone while typing it hides the keyboard
	core::rect<s32> getCornerRect() const;
	void updateConnected();
	void updateChips();
	void drawChips();
	//! The local player wrote to name with "/msg" before
	bool wroteInPrivate(const std::wstring &name) const;
	//! Up to 5 online players the local player wrote to, else who joined or wrote last
	std::vector<std::wstring> getRecentPlayers() const;
	std::wstring getFittingText(const std::wstring &text, s32 width) const;
	std::wstring getInputLine() const;
	//! Puts line in place of old, the input line read before
	void replaceInputLine(const std::wstring &old, const std::wstring &line);
	void putCommand(const std::wstring &command);
	//! The player of a private line, or the online one its "name: " answers
	std::wstring getLineReplyName() const;
	core::rect<s32> getPrivateRect() const;
	void updatePrivateButton();
	void togglePrivate();
	//! The line as it is sent: on a private line "/msg name line" unless it is a command
	std::wstring withPrivate(const std::wstring &line) const;
	void updateFont();
	void updateScreenSize();
	void reformatConsole();
	void recalculateConsolePosition();
	void animate(u32 msec);

	s32 getHistoryLeft() const;
	s32 getHistoryRight() const;
	s32 getRowTop(s32 row) const;
	//! Top of the history's room, the first row may start above it and is cut
	s32 getHistoryTop() const;
	//! The chips row and its gap, and how much of it is above the input line
	s32 getChipsBlock() const;
	s32 getChipsAbove() const;
	s32 getRowLeft(s32 row) const;
	s32 getTimeWidth() const;
	core::rect<s32> getPromptBoxRect() const;
	core::rect<s32> getPromptFrameRect() const;
	core::rect<s32> getPromptTextRect() const;
	//! Prompt line with line breaks as spaces
	std::wstring getPromptLine() const;
	//! White, box-filtered to size [pixels]
	video::ITexture *getIcon(const std::string &name, u32 size);
	void clearIcons();
	void drawIcon(const std::string &name, const core::rect<s32> &box, video::SColor color,
			const core::rect<s32> *clip);
	void drawIcon(const std::string &name, v2s32 center, s32 size, video::SColor color,
			const core::rect<s32> *clip);
	//! A box with the corners of a texture, outlined when line is given
	void drawRoundedBox(const core::rect<s32> &box, video::SColor fill,
			const core::rect<s32> *clip, video::SColor line = video::SColor(0));

	void drawHistory();
	void drawNewButton();
	void drawMessageButtons();
	//! The server's commands and those sent before for "/" at the start
	void updateCompletions();
	void drawCompletions();
	//! Puts text and a space in place of the command at the start of the line
	void completeWith(const std::wstring &text);
	//! [pixels], the choice stays among the items shown in full
	void scrollCompletions(s32 scroll);
	//! false without the list
	bool onCompletionKey(const SEvent::SKeyInput &key);
	void drawButtons();
	void drawPrompt();
	void calculatePromptScrollPos();
	//! The local player's line, also one a server sends back after "name: "
	bool isOwnLine(const ChatLine &line) const;
	bool isMention(const ChatLine &line);
	std::vector<std::wstring> getSentCommands() const;
	ChatBuffer &getBuffer() const;
#if defined(__APPLE__)
	void translateLines();
	//! Shows a foreign line's translation or original, or asks for its translation
	void toggleTranslation(int index);
	//! Swaps the text of a line of the chat, the view keeps its rows
	bool swapLineText(int index, EnrichedString &text);
	//! Where the message of a line without a name starts after "[tag] name: ", 0 without one
	size_t getSenderEnd(const ChatLine &line) const;
	//! The line with its colors, "(n)" before a part with only a player's name, as before ": "
	std::wstring markPlayerNames(const EnrichedString &line) const;
#endif

	Spot getHistorySpot(s32 x, s32 y) const;
	s32 getPromptSpot(s32 x) const;
	bool getMarkedChars(s32 row, u32 i, u32 size, u32 &from, u32 &to) const;
#if defined(__ANDROID__) || defined(__IOS__)
	core::rect<s32> getMarkedRect() const;
#endif
	bool hasMarkedText() const;
	std::string getMarkedText() const;
	void clearMarks();
	//! The history marks would move onto other text, a finger down keeps its own
	void dropHistoryMarks();
	void deleteMarkedPrompt();
	//! Marks from the old cursor position with shift held, otherwise clears the prompt marks
	void markCursorMove(s32 old_cursor, bool shift);

	//! The "/" button: beside the system field, and always on the Mac
	bool hasCommandButton() const;
	//! The game draws the input line, not the system field
	bool hasGameLine() const;
	const ChatLine *getMessageAt(s32 row) const;
	const ChatLine *getLineByIndex(int line_index) const;
	//! A name to tap: "<name> " or a connected player's
	struct NameSpan
	{
		u32 fragment = 0;
		u32 begin = 0;
		u32 end = 0;
		std::wstring name;
	};
	std::vector<NameSpan> getNameSpans(s32 row);
	//! The next player online text names from begin on, strictly in the name's case;
	//! begin and end mark the name, empty without one
	std::wstring findPlayer(const std::wstring &text, size_t &begin, size_t &end) const;
	NameSpan getNameAt(const Spot &spot);
	//! The sender of "<name> text", else the first player online the line names
	std::wstring getReplyName(const ChatLine &line) const;
	bool canReplyTo(const std::wstring &name) const;
	//! Starts the line with "name: ", or makes it private to one written to in private before
	void replyTo(const std::wstring &name);
	//! Replies to the name pressed, or to the sender left of a row under the text; false without
	//! one online
	bool replyAtPress(s32 x);
	//! A reply to the name tapped, else a finger is offered to copy the message
	void tapHistory(s32 x, bool touch);
#if defined(__ANDROID__) || defined(__IOS__)
	//! The system's "Copy" beside the marks
	void showCopyMenu();
#endif
	void markMessage(const Spot &spot);
	//! Sends the input line; Enter also closes the console the game opened for one line
	void sendLine(bool enter);
	void onPress(s32 x, s32 y, bool shift, bool touch);
	void onDrag(s32 x, s32 y, bool touch);
	void onRelease(s32 x, s32 y, bool shift, bool touch);
	//! Gives a swipe the finger as the mouse, as a form gets it
	bool sendSwipe(ScrollSwipe &swipe, EMOUSE_INPUT_EVENT event, s32 x, s32 y);
	bool onKey(const SEvent::SKeyInput &key);
	void openWeblink(s32 x, s32 y);

	void createVScrollBar();
	void updateVScrollBar(bool force_update = false, bool move_bottom = false);

	static GUIChatConsole *m_chat_console;

	ChatBackend *m_chat_backend;
	Client *m_client;
	IMenuManager *m_menumgr;

	v2u32 m_screensize;
	u16 m_round_screen_offset = 0;
	u64 m_animate_time_old;

	bool m_open = false;
	bool m_close_on_enter = false;
	bool m_commands_asked = false;
#if defined(__ANDROID__) || defined(__IOS__)
	bool m_console_field = false;
	//! Top of the on-screen keyboard [pixels], 0 without one
	s32 m_keyboard_top = 0;
	//! The player hid the keyboard to read
	bool m_reading = false;
	//! Box last given to the system field, and its unsent line while it is hidden
	core::rect<s32> m_field_box;
	std::string m_field_text;
	core::rect<s32> m_expand_rect;
#endif
	//! The whole box, and how much of it is open [pixels]
	core::rect<s32> m_box;
	s32 m_height = 0;
	//! How far down the box may reach [screen height fraction]
	f32 m_desired_height_fraction = 0.0f;
	s32 m_prompt_height = 0;
	s32 m_history_height = 0;
	//! If nonzero, opening the console is inhibited [milliseconds]
	u32 m_open_inhibited = 0;

	//! Cursor blink frame (16-bit value), on in its upper half
	u32 m_cursor_blink = 0;
	video::SColor m_background_color;
	std::wstring m_hint;

	gui::IGUIFont *m_font = nullptr;
	v2u32 m_fontsize;

	Marked m_marked = Marked::NOTHING;
	Spot m_history_from, m_history_to;
	s32 m_prompt_from = 0, m_prompt_to = 0;
	bool m_marking = false;
	bool m_long_press = false;
	Marked m_press_in = Marked::NOTHING;
	Spot m_press_spot;
	s32 m_press_char = 0;
	//! The history and the list scroll and glide as the lists of a form
	ScrollSwipe m_history_swipe;
	ScrollSwipe m_list_swipe;
	//! The one a finger went down on, which takes its moves and release
	ScrollSwipe *m_swiping = nullptr;

	u32 m_scrollbar_width = 0;
	GUIScrollBar *m_vscrollbar = nullptr;
	GUIScrollBar *m_list_scrollbar = nullptr;
	s32 m_bottom_scroll_pos = 0;
	s32 m_hscroll_pos = 0;

	//! The local player's name in lower case
	std::wstring m_player_name;
	//! Connected players by their names in lower case
	std::unordered_map<std::wstring, std::wstring> m_connected;
	int m_seen_line_index = -1;
	u32 m_unseen = 0;
	core::rect<s32> m_new_rect;
	core::rect<s32> m_send_rect;
	core::rect<s32> m_command_rect;
	std::vector<std::wstring> m_chip_texts;
	std::vector<core::rect<s32>> m_chip_rects;
	s32 m_chips_height = 0;
	core::rect<s32> m_close_rect;
	std::vector<std::wstring> m_completions;
	std::vector<std::wstring> m_completion_hints;
	u32 m_word_end = 0;
	std::vector<core::rect<s32>> m_completion_rects;
	core::rect<s32> m_completion_box;
	//! Width of the widest completion, -1 until it is measured [pixels]
	s32 m_completion_width = -1;
	size_t m_completion_choice = 0;
	std::wstring m_completion_chosen;
	size_t m_completion_first = 0;
	//! [pixels]
	s32 m_completion_scroll = 0;
	s32 m_completion_rows = 0;
	int m_completion_followed = -1;
#if defined(__APPLE__)
	struct ForeignLine
	{
		//! The text not shown, empty until translated
		EnrichedString other;
		bool translated = false;
		bool asked = false;
		//! Where the message asked for starts, only it goes to the translator
		size_t sender = 0;
	};
	int m_translated_index = -1;
	std::unordered_map<int, ForeignLine> m_foreign;
	std::vector<std::pair<core::rect<s32>, int>> m_translate_rects;
	//! The globe a finger went down on, -1 without one
	int m_globe_press = -1;
	s32 m_globe_y = 0;
	//! The ink of a digit from the top of its row, where the globe beside the time stands
	core::rect<s32> m_digit_ink;
#endif
	std::wstring m_completion_word;
	//! The line Esc or the history closed the list for, it opens again once the line changes
	std::wstring m_completions_closed_line;
	core::vector2di m_mouse{-1, -1};
	int m_hover_line = -1;
	core::rect<s32> m_copy_rect;
	std::map<std::pair<std::string, u32>, video::ITexture *> m_icons;
	//! The box, its inside and its ring
	video::ITexture *m_box_textures[3] = {};
#if defined(__MACH__) && defined(__APPLE__) && !defined(__IOS__)
	core::rect<s32> m_emoji_rect;
	bool m_emoji_hovered = false;
	//! Switch between the opened height and console_height, and the other one; 0 without it
	core::rect<s32> m_resize_rect;
	f32 m_other_height_fraction = 0.0f;
#endif
	//! The player the input line goes to in private, empty for the chat
	std::wstring m_private_name;
	std::wstring m_private_label;
	s32 m_private_width = 0;

	bool m_cache_clickable_chat_weblinks;
};
