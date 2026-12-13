/*
   CGUITTFont FreeType class for Irrlicht
   Copyright (c) 2009-2010 John Norman
   Copyright (c) 2016 Nathanaëlle Courant

   This software is provided 'as-is', without any express or implied
   warranty. In no event will the authors be held liable for any
   damages arising from the use of this software.

   Permission is granted to anyone to use this software for any
   purpose, including commercial applications, and to alter it and
   redistribute it freely, subject to the following restrictions:

   1. The origin of this software must not be misrepresented; you
      must not claim that you wrote the original software. If you use
      this software in a product, an acknowledgment in the product
      documentation would be appreciated but is not required.

   2. Altered source versions must be plainly marked as such, and
      must not be misrepresented as being the original software.

   3. This notice may not be removed or altered from any source
      distribution.

   The original version of this class can be located at:
   http://irrlicht.suckerfreegames.com/

   John Norman
   john@suckerfreegames.com
*/

#pragma once

#include <irrlicht.h>
#include <ft2build.h>
#include <vector>
#include <map>
#include <map>
#ifdef __APPLE__
#include <functional>
#include <set>
#endif
#include "util/container.h"
#include "util/enriched_string.h"
#include "util/basic_macros.h"
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_GLYPH_H
#include FT_STROKER_H

#include <harfbuzz/hb.h>
#include <harfbuzz/hb-ft.h>
#include <SheenBidi/SheenBidi.h>
#ifdef USE_HARFBUZZ_RASTER
#include <harfbuzz/hb-raster.h>
#endif

namespace irr
{
namespace gui
{
	struct SGUITTFace;
	class CGUITTFont;

	struct BidiRun
	{
		u32 start;
		u32 length;
		SBLevel level;
		bool is_rtl;
	};

	struct ShapedGlyph
	{
		u32 glyph_index;
		u32 cluster;
		s32 x_offset;
		s32 y_offset;
		s32 x_advance;
		s32 y_advance;
		size_t face_index;
	};

	struct ShapedRun
	{
		std::vector<ShapedGlyph> glyphs;
		size_t face_index;
		u32 start_char;
		u32 end_char;
		bool is_rtl;
	};

	struct TextRun
	{
		size_t face_index;
		u32 start;
		u32 length;
	};

	//! Structure representing a single TrueType glyph.
	struct SGUITTGlyph
	{
		//! Constructor.
		SGUITTGlyph() {}

		//! Destructor.
		~SGUITTGlyph() { unload(); }

		//! Preload the glyph.
		//!	The preload process occurs when the program tries to cache the glyph from FT_Library.
		//! However, it simply defines the SGUITTGlyph's properties and will only create the page
		//! textures if necessary.  The actual creation of the textures should only occur right
		//! before the batch draw call.
		void preload(u32 char_index, FT_Face face, video::IVideoDriver* driver,
				u32 font_size, const FT_Int32 loadFlags, bool bold,
				bool italic, u16 outline, u8 outline_type);

		//! Unloads the glyph.
		void unload();

		//! Creates the IImage object from the FT_Bitmap.
		video::IImage* createGlyphImage(const FT_Face& face, const FT_Bitmap& bits, video::IVideoDriver* driver, video::SColor color) const;

		//! If true, the glyph has been loaded.
		bool isLoaded = false;

		//! True when no atlas page can ever hold this glyph.
		bool tooLarge = false;

		//! If true, the glyph has been loaded from color font.
		bool isColor = false;

		//! The page the glyph is on.
		u32 glyph_page = 0;

		//! Index of best size for bitmap fonts
		u32 best_fixed_size_index = 0;

		//! The source rectangle for the glyph.
		core::recti source_rect;

		//! The offset of glyph when drawn.
		core::vector2di offset;

		//! This is just the temporary image holder.  After this glyph is paged,
		//! it will be dropped.
		mutable video::IImage* surface = nullptr;

		//! The pointer pointing to the parent (CGUITTFont)
		CGUITTFont* parent = nullptr;
	};

	//! Holds a sheet of glyphs.
	class CGUITTGlyphPage
	{
		public:
			CGUITTGlyphPage(video::IVideoDriver* Driver, const io::path& texture_name) : driver(Driver), name(texture_name) {}
			~CGUITTGlyphPage()
			{
				if (texture)
				{
					if (driver)
						driver->removeTexture(texture);
					else texture->drop();
				}
			}

			//! Create the actual page texture,
			bool createPageTexture(const u8& pixel_mode, const core::dimension2du& texture_size)
			{
				if( texture )
					return false;

				bool flgmip = driver->getTextureCreationFlag(video::ETCF_CREATE_MIP_MAPS);
				driver->setTextureCreationFlag(video::ETCF_CREATE_MIP_MAPS, false);
#if IRRLICHT_VERSION_MAJOR == 1 && IRRLICHT_VERSION_MINOR > 8
				bool flgcpy = driver->getTextureCreationFlag(video::ETCF_ALLOW_MEMORY_COPY);
				driver->setTextureCreationFlag(video::ETCF_ALLOW_MEMORY_COPY, true);
#endif

				// Set the texture color format.
				switch (pixel_mode)
				{
					case FT_PIXEL_MODE_MONO:
						texture = driver->addTexture(texture_size, name, video::ECF_A1R5G5B5);
						break;
					case FT_PIXEL_MODE_GRAY:
					default:
						texture = driver->addTexture(texture_size, name, video::ECF_A8R8G8B8);
						break;
				}

				// Restore our texture creation flags.
				driver->setTextureCreationFlag(video::ETCF_CREATE_MIP_MAPS, flgmip);
#if IRRLICHT_VERSION_MAJOR == 1 && IRRLICHT_VERSION_MINOR > 8
				driver->setTextureCreationFlag(video::ETCF_ALLOW_MEMORY_COPY, flgcpy);
#endif
				return texture ? true : false;
			}

			//! Add the glyph to a list of glyphs to be paged.
			//! This collection will be cleared after updateTexture is called.
			void pushGlyphToBePaged(const SGUITTGlyph* glyph)
			{
				glyph_to_be_paged.push_back(glyph);
			}

			//! Updates the texture atlas with new glyphs.
			void updateTexture()
			{
				if (!dirty) return;

				void* ptr = texture->lock();
				video::ECOLOR_FORMAT format = texture->getColorFormat();
				core::dimension2du size = texture->getOriginalSize();
				video::IImage* pageholder = driver->createImageFromData(format, size, ptr, true, false);

				for (u32 i = 0; i < glyph_to_be_paged.size(); ++i)
				{
					const SGUITTGlyph* glyph = glyph_to_be_paged[i];
					if (glyph && glyph->isLoaded)
					{
						if (glyph->surface)
						{
							glyph->surface->copyTo(pageholder, glyph->source_rect.UpperLeftCorner);
							glyph->surface->drop();
							glyph->surface = 0;
						}
						else
						{
							; // TODO: add error message?
							//currently, if we failed to create the image, just ignore this operation.
						}
					}
				}

				pageholder->drop();
				texture->unlock();
				glyph_to_be_paged.clear();
				dirty = false;
			}

			video::ITexture* texture = nullptr;
			u32 used_width = 0;
			u32 used_height = 0;
			u32 line_height = 0;
			bool dirty = false;

			core::array<core::vector2di> render_positions;
			core::array<core::recti> render_source_rects;
			core::array<video::SColor> render_colors;
			core::array<core::vector2di> shadow_positions;
			core::array<core::recti> shadow_source_rects;

		private:
			core::array<const SGUITTGlyph*> glyph_to_be_paged;
			video::IVideoDriver* driver = nullptr;
			io::path name;
	};

	//! Class representing a TrueType font.
	class CGUITTFont : public IGUIFont
	{
		public:
			struct FontSettings
			{
				bool use_monochrome = false;
				bool use_transparency = true;
				bool bold = false;
				bool italic = false;
				u16 outline = 0;
				u8 outline_type = 0;
				s8 character_spacing = 0;
				u32 shadow_offset = 0;
				u32 shadow_alpha = 255;
				f32 density = 1.0f;
			};

			//! Creates a new TrueType font and returns a pointer to it.  The pointer must be drop()'ed when finished.
			//! \param env The IGUIEnvironment the font loads out of.
			//! \param filename The filename of the font.
			//! \param size The size of the font glyphs in pixels.  Since this is the size of the individual glyphs, the true height of the font may change depending on the characters used.
			//! \param font_settings Various additional font settings
			//! \return Returns a pointer to a CGUITTFont.  Will return 0 if the font failed to load.
			static CGUITTFont* createTTFont(IGUIEnvironment *env,
					const io::path& filename, const u32 size,
					const FontSettings& font_settings);

			//! Destructor
			virtual ~CGUITTFont();

			//! Sets the amount of glyphs to batch load.
			virtual void setBatchLoadSize(u32 batch_size) { batch_load_size = batch_size; }

			//! Sets the maximum texture size for a page of glyphs.
			virtual void setMaxPageTextureSize(const core::dimension2du& texture_size) { max_page_texture_size = texture_size; }

			//! Get the font size.
			virtual u32 getFontSize() const { return size; }

			//! Check the font's transparency.
			virtual bool isTransparent() const { return use_transparency; }

			//! Check if the font auto-hinting is enabled.
			//! Auto-hinting is FreeType's built-in font hinting engine.
			virtual bool useAutoHinting() const { return use_auto_hinting; }

			//! Check if the font hinting is enabled.
			virtual bool useHinting()	 const { return use_hinting; }

			//! Check if the font is being loaded as a monochrome font.
			//! The font can either be a 256 color grayscale font, or a 2 color monochrome font.
			virtual bool useMonochrome()  const { return use_monochrome; }

			//! Tells the font to allow transparency when rendering.
			//! Default: true.
			//! \param flag If true, the font draws using transparency.
			virtual void setTransparency(const bool flag);

			//! Tells the font to use monochrome rendering.
			//! Default: false.
			//! \param flag If true, the font draws using a monochrome image.  If false, the font uses a grayscale image.
			virtual void setMonochrome(const bool flag);

			//! Enables or disables font hinting.
			//! Default: Hinting and auto-hinting true.
			//! \param enable If false, font hinting is turned off. If true, font hinting is turned on.
			//! \param enable_auto_hinting If true, FreeType uses its own auto-hinting algorithm.  If false, it tries to use the algorithm specified by the font.
			virtual void setFontHinting(const bool enable, const bool enable_auto_hinting = true);

			//! Draws some text and clips it to the specified rectangle if wanted.
			virtual void draw(const core::stringw& text, const core::rect<s32>& position,
				video::SColor color, bool hcenter=false, bool vcenter=false,
				const core::rect<s32>* clip=0, bool use_rtl = true);

			virtual void draw(const EnrichedString& text, const core::rect<s32>& position,
				bool hcenter=false, bool vcenter=false,
				const core::rect<s32>* clip=0, bool use_rtl = true);

			//! Returns the dimension of a character produced by this font.
			virtual core::dimension2d<u32> getCharDimension(const wchar_t ch) const;

			//! Returns the dimension of a text string.
			virtual core::dimension2d<u32> getDimension(const wchar_t* text, bool use_rtl = true) const;
			virtual core::dimension2d<u32> getDimension(const core::stringw& text, bool use_rtl = true) const;

			//! Returns the dimension of a text string with keep in mind that italic/bold text is slightly longer.
			virtual core::dimension2d<u32> getTotalDimension(const wchar_t* text) const;
			virtual core::dimension2d<u32> getTotalDimension(const core::stringw& text) const;

			//! Sets global kerning width for the font.
			virtual void setKerningWidth(s32 kerning);

			//! Sets global kerning height for the font.
			virtual void setKerningHeight(s32 kerning);

			//! Gets kerning values (distance between letters) for the font. If no parameters are provided,
			virtual s32 getKerningWidth(const wchar_t* thisLetter=0, const wchar_t* previousLetter=0) const;
			virtual s32 getKerningWidth(const uint32_t thisLetter=0, const uint32_t previousLetter=0) const;

			//! Returns the distance between letters
			virtual s32 getKerningHeight() const;

			//! Define which characters should not be drawn by the font.
			virtual void setInvisibleCharacters(const wchar_t *s);
			virtual void setInvisibleCharacters(const core::stringw& s);

			//! Get the last glyph page if there's still available slots.
			//! If not, it will return zero.
			CGUITTGlyphPage* getLastGlyphPage() const;

			//! Create a new glyph page texture.
			//! \param pixel_mode the pixel mode defined by FT_Pixel_Mode
			//should be better typed. fix later.
			CGUITTGlyphPage* createGlyphPage(const u8& pixel_mode,
					const core::dimension2du& needed = core::dimension2du(0, 0));

			//! Get the last glyph page's index.
			u32 getLastGlyphPageIndex() const { return Glyph_Pages.size() - 1; }

			//! Create corresponding character's software image copy from the font,
			//! so you can use this data just like any ordinary video::IImage.
			//! \param ch The character you need
			virtual video::IImage* createTextureFromChar(const uint32_t& ch);

			//! Where a character's ink lies from the top left of its line, empty without a glyph
			core::recti getCharInk(const uint32_t ch);

			//! This function is for debugging mostly. If the page doesn't exist it returns zero.
			//! \param page_index Simply return the texture handle of a given page index.
			virtual video::ITexture* getPageTextureByIndex(const u32& page_index) const;

			//! Add a list of scene nodes generated by putting font textures on the 3D planes.
			virtual core::array<scene::ISceneNode*> addTextSceneNode
				(const wchar_t* text, scene::ISceneManager* smgr, scene::ISceneNode* parent = 0,
				 const video::SColor& color = video::SColor(255, 0, 0, 0), bool center = false );

			virtual s32 getPrevClusterPos(const core::stringw& text, s32 pos);
			virtual s32 getNextClusterPos(const core::stringw& text, s32 pos);

			//! Calculates the index of the character in the text which is on a specific position.
			virtual s32 getCharacterFromPos(const wchar_t* text, s32 pixel_x) const;
			virtual s32 getCharacterFromPos(const core::stringw& text, s32 pixel_x) const;

			virtual s32 getCursorPosition(const core::stringw& text, u32 logical_pos) const;

			virtual std::vector<core::recti> getSelectionRects(const core::stringw& text,
					u32 start_pos, u32 end_pos) const;

			virtual bool isRTL(const core::stringw& text) const;

			virtual f32 getDisplayDensity() const { return density; }

			inline s32 getAscender() const { return font_metrics.ascender; }

			FT_Stroker getStroker() { return stroker; }

			float getColorEmojiOffset() const { return color_emoji_offset; }
			float getColorEmojiScale() const { return color_emoji_scale; }
			u32 getColorEmojiTargetHeight() const { return color_emoji_target_height; }

			bool loadAdditionalFont(const io::path& filename, bool is_emoji_font = false);
			//! A bitmap emoji in PNG, which FreeType built without libpng leaves to the game's
			//! decoder: BGRA with the colours multiplied by alpha, as FreeType gives them
			bool loadPngGlyph(FT_Face face, FT_UInt glyph, std::vector<u8> &pixels,
					u32 &width, u32 &height, s32 &left) const;
			//! The HarfBuzz face of a loaded font file, shared by all sizes
			hb_face_t *getHbFace(FT_Face face) const;
#ifdef __APPLE__
			bool loadSystemEmojiFont();
			//! The system emoji font, whose emjc images FreeType can't decode: Core Text draws them
			FT_Face getAppleEmojiFace() const { return apple_emoji_face; }
#endif

		protected:
			bool use_monochrome = false;
			bool use_transparency = true;
			bool use_hinting = true;
			bool use_auto_hinting = true;
			u32 size = 0;
			u32 batch_load_size = 1;
			core::dimension2du max_page_texture_size;

		private:
			// Manages the FreeType library.
			static FT_Library c_library;
			static std::map<io::path, SGUITTFace*> c_faces;
			static FT_Stroker stroker;
			static bool c_libraryLoaded;
			static scene::IMesh* shared_plane_ptr_;
			static scene::SMesh  shared_plane_;

			CGUITTFont(IGUIEnvironment *env);
			bool load(const io::path& filename, const u32 size);
			void reset_images();
			void update_glyph_pages() const;
			void update_load_flags()
			{
				// Set up our loading flags.
				load_flags = FT_LOAD_DEFAULT;
				if (!useHinting()) load_flags |= FT_LOAD_NO_HINTING;
				if (!useAutoHinting()) load_flags |= FT_LOAD_NO_AUTOHINT;
				if (useMonochrome()) load_flags |= FT_LOAD_MONOCHROME | FT_LOAD_TARGET_MONO;
				else load_flags |= FT_LOAD_TARGET_NORMAL;
			}
			s32 getFaceIndexByChar(uint32_t c) const;
#ifdef __APPLE__
			s32 pickSystemFace(uint32_t c);
			s32 addSystemFace(uint32_t c, const std::string &key_utf8,
					const std::function<FT_Face()> &open);
			s32 loadSystemFace(uint32_t c);
			s32 querySystemFace(uint32_t c);
			//! Recent answers of the system, -1 if no face has the character
			LRUCache<uint32_t, s32> system_face_answers{1024,
					[](void *font, const uint32_t &c, s32 *index) {
						*index = static_cast<CGUITTFont *>(font)->querySystemFace(c);
					}, this};
			std::set<std::string> system_face_unreadable;
			//! For each system face index: whether the system uses it for a script
			std::map<size_t, std::map<hb_script_t, bool>> system_face_scripts;
			//! A face was added, the shaped texts must be cleared
			mutable bool shaped_stale = false;
#endif
			core::dimension2d<u32> getDimensionUntilEndOfLine(const wchar_t* p) const;

			void createSharedPlane();

			bool testEmojiFont(const io::path& filename);
			void calculateColorEmojiParams(FT_Face face);
			void calculateMaxFontHeight();


			std::vector<ShapedRun> shapeText(const core::stringw& text,
				bool use_rtl = true) const;
			std::vector<ShapedRun> shapeUncached(const core::stringw& text, bool use_rtl) const;
			std::vector<BidiRun> getBidiRuns(
					const core::stringw& text) const;
			std::vector<TextRun> splitIntoFontRuns(
					const core::stringw& text) const;
			ShapedRun shapeRun(const TextRun& run,
					const core::stringw& text, bool is_rtl) const;
			void loadGlyphsForShapedText(const std::vector<ShapedRun>& runs);
			u64 makeGlyphKey(u32 face_index, u32 glyph_index);

			irr::IrrlichtDevice* Device = nullptr;
			gui::IGUIEnvironment* Environment = nullptr;
			video::IVideoDriver* Driver = nullptr;
			std::vector<io::path> filenames;
			std::vector<FT_Face> tt_faces;
			//! HarfBuzz fonts of the faces, made when a face is first shaped
			mutable std::vector<hb_font_t*> hb_fonts;

			//! Recently shaped texts, without and with bidi reordering
			mutable LRUCache<core::stringw, std::vector<ShapedRun>> shaped_cache[2] = {
				{1024, [](void* font, const core::stringw& text, std::vector<ShapedRun>* runs) {
					*runs = static_cast<CGUITTFont*>(font)->shapeUncached(text, false);
				}, this},
				{1024, [](void* font, const core::stringw& text, std::vector<ShapedRun>* runs) {
					*runs = static_cast<CGUITTFont*>(font)->shapeUncached(text, true);
				}, this}};
			std::vector<int> tt_offsets;
			FT_Size_Metrics font_metrics;
			FT_Int32 load_flags = 0;

			mutable core::array<CGUITTGlyphPage*> Glyph_Pages;
			std::map<u64, SGUITTGlyph*> Glyphs;

			s32 GlobalKerningWidth = 0;
			s32 GlobalKerningHeight = 0;
			core::stringw Invisible;
			u32 shadow_offset = 0;
			u32 shadow_alpha = 0;
			bool bold = false;
			bool italic = false;
			u16 outline = 0;
			u8 outline_type = 0;
			s8 character_spacing = 0;
			float color_emoji_scale = 1.0f;
			u32 color_emoji_target_height = 0;
			u32 color_emoji_offset = 0;
#ifdef __APPLE__
			io::path apple_emoji_path;
			FT_Face apple_emoji_face = nullptr;
#endif
			u32 max_font_height = 0;
			f32 density = 1.0f;
	};

//! Same as CGUITTFont::getTotalDimension(), for a font of any type
inline core::dimension2d<u32> getTotalDimension(IGUIFont *font, const wchar_t *text)
{
	if (font && font->getType() == EGFT_CUSTOM)
		return static_cast<CGUITTFont *>(font)->getTotalDimension(text);
	return font ? font->getDimension(text) : core::dimension2d<u32>();
}

} // end namespace gui
} // end namespace irr
