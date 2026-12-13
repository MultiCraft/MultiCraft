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

#include <irrlicht.h>
#include <cstring>
#include "CGUITTFont.h"
#include <harfbuzz/hb-ot.h>
#include "debug.h"
#include "util/string.h"
#ifdef __APPLE__
#include <algorithm>
#include "gettext.h"
#include "porting.h"

static bool drawCoreTextEmoji(FT_UInt glyph, float size, std::vector<irr::u8> &pixels,
		irr::u32 &width, irr::u32 &height)
{
	width = height = 0;
	irr::u8 *drawn = MultiCraft::drawEmoji(glyph, size, &width, &height);
	pixels.assign(drawn, drawn + width * height * 4);
	free(drawn);
	return !pixels.empty();
}

static hb_script_t scriptOf(uint32_t c)
{
	hb_script_t script = hb_unicode_script(hb_unicode_funcs_get_default(), c);
	return script == HB_SCRIPT_INHERITED || script == HB_SCRIPT_UNKNOWN ? HB_SCRIPT_COMMON : script;
}
#endif


namespace irr
{
namespace gui
{

// Manages the FT_Face cache.
struct SGUITTFace : public virtual irr::IReferenceCounted
{
	SGUITTFace() : face_buffer(0), face_buffer_size(0)
	{
		memset((void*)&face, 0, sizeof(FT_Face));
	}

	~SGUITTFace()
	{
		hb_face_destroy(hb_face);
		FT_Done_Face(face);
		delete[] face_buffer;
	}

	FT_Face face;
	FT_Byte* face_buffer;
	FT_Long face_buffer_size;
	// HarfBuzz reads the color tables from the file mapped into memory: hb_ft would copy each
	// table whole, and the images of an emoji font take most of its megabytes
	hb_face_t *hb_face = nullptr;
};

// Static variables.
FT_Library CGUITTFont::c_library;
FT_Stroker CGUITTFont::stroker = nullptr;
std::map<io::path, SGUITTFace*> CGUITTFont::c_faces;
bool CGUITTFont::c_libraryLoaded = false;
scene::IMesh* CGUITTFont::shared_plane_ptr_ = 0;
scene::SMesh CGUITTFont::shared_plane_;

//

/** Checks that no dimension of the FT_BitMap object is negative.  If either is
 * negative, abort execution.
 */
inline void checkFontBitmapSize(const FT_Bitmap &bits)
{
	FATAL_ERROR_IF((s32)bits.rows < 0 || (s32)bits.width < 0,
			"Insane font glyph size");
}

// Smallest strike that still covers font_size, or the largest one when none does
u32 getBestFixedSizeIndex(FT_Face face, u32 font_size)
{
	u32 index = 0;
	u32 best_size = 0;

	for (u32 i = 0; i < (u32)(face->num_fixed_sizes); i++) {
		u32 current_size = face->available_sizes[i].height;
		bool current_covers = current_size >= font_size;
		bool best_covers = best_size >= font_size;

		if (best_size == 0 ||
				(current_covers && (!best_covers || current_size < best_size)) ||
				(!current_covers && !best_covers && current_size > best_size)) {
			best_size = current_size;
			index = i;
		}
	}

	return index;
}

// HarfBuzz with its own OpenType functions at the size FreeType is set to, in 1/64 of a pixel
// as hb_ft takes it
static hb_font_t *createSizedFont(hb_face_t *hb_face, FT_Face face)
{
	const FT_Size_Metrics &m = face->size->metrics;
	hb_font_t *font = hb_font_create(hb_face);
	hb_font_set_scale(font, ((u64)m.x_scale * face->units_per_EM + (1u << 15)) >> 16,
			((u64)m.y_scale * face->units_per_EM + (1u << 15)) >> 16);
	hb_font_set_ppem(font, m.x_ppem, m.y_ppem);
	return font;
}

#ifdef USE_HARFBUZZ_RASTER
// Paints a vector color glyph into a square of 1.5 sizes with the baseline at size from the top
static hb_raster_image_t *paintColorGlyph(hb_face_t *hb_face, FT_Face face, u32 char_index,
		u32 size)
{
	hb_raster_paint_t *paint = hb_raster_paint_create_or_fail();
	if (!paint)
		return nullptr;

	const u32 side = size * 1.5f;
	const hb_raster_extents_t extents = {0, (int)size - (int)side, side, side, 0};
	hb_raster_paint_set_extents(paint, &extents);
	// The font counts in 1/64 of a pixel
	hb_raster_paint_set_scale_factor(paint, 64, 64);

	hb_font_t *font = createSizedFont(hb_face, face);
	// A glyph without color paint comes out as its outline, a space as an empty image
	hb_raster_paint_glyph(paint, font, char_index);
	hb_raster_image_t *image = hb_raster_paint_render(paint);

	hb_font_destroy(font);
	hb_raster_paint_destroy(paint);
	return image;
}
#endif

video::IImage* SGUITTGlyph::createGlyphImage(const FT_Face& face, const FT_Bitmap& bits, video::IVideoDriver* driver, video::SColor color) const
{
	// Make sure our casts to s32 in the loops below will not cause problems
	checkFontBitmapSize(bits);

	// Determine what our texture size should be.
	// Add 1 because textures are inclusive-exclusive.
	core::dimension2du d(bits.width + 1, bits.rows + 1);
	core::dimension2du texture_size;
	//core::dimension2du texture_size(bits.width + 1, bits.rows + 1);

	// Create and load our image now.
	video::IImage* image = 0;
	switch (bits.pixel_mode)
	{
		case FT_PIXEL_MODE_MONO:
		{
			// Create a blank image and fill it with transparent pixels.
			texture_size = d.getOptimalSize(true, true);
			image = driver->createImage(video::ECF_A1R5G5B5, texture_size);
			image->fill(color);

			// Load the monochrome data in.
			const u32 image_pitch = image->getPitch() / sizeof(u16);
			u16* image_data = (u16*)image->getData();
			u8* glyph_data = bits.buffer;

			for (s32 y = 0; y < (s32)bits.rows; ++y)
			{
				u16* row = image_data;
				for (s32 x = 0; x < (s32)bits.width; ++x)
				{
					// Monochrome bitmaps store 8 pixels per byte.  The left-most pixel is the bit 0x80.
					// So, we go through the data each bit at a time.
					if ((glyph_data[y * bits.pitch + (x / 8)] & (0x80 >> (x % 8))) != 0)
						*row = 0xFFFF;
					++row;
				}
				image_data += image_pitch;
			}
			break;
		}

		case FT_PIXEL_MODE_GRAY:
		{
			// Create our blank image.
			texture_size = d.getOptimalSize(!driver->queryFeature(video::EVDF_TEXTURE_NPOT), !driver->queryFeature(video::EVDF_TEXTURE_NSQUARE), true, 0);
			image = driver->createImage(video::ECF_A8R8G8B8, texture_size);
			image->fill(color);

			// Load the grayscale data in.
			const float gray_count = static_cast<float>(bits.num_grays);
			const u32 image_pitch = image->getPitch() / sizeof(u32);
			u32* image_data = (u32*)image->getData();
			u8* glyph_data = bits.buffer;
			for (s32 y = 0; y < (s32)bits.rows; ++y)
			{
				u8* row = glyph_data;
				for (s32 x = 0; x < (s32)bits.width; ++x)
				{
					image_data[y * image_pitch + x] |= static_cast<u32>(255.0f * (static_cast<float>(*row++) / gray_count)) << 24;
					//data[y * image_pitch + x] |= ((u32)(*bitsdata++) << 24);
				}
				glyph_data += bits.pitch;
			}
			break;
		}
		case FT_PIXEL_MODE_BGRA:
		{
			float scale = parent->getColorEmojiScale();
			bool needs_scaling = (face->num_fixed_sizes > 0 && scale != 1.0f);

			if (needs_scaling)
				texture_size = d;
			else
				texture_size = d.getOptimalSize(!driver->queryFeature(video::EVDF_TEXTURE_NPOT), !driver->queryFeature(video::EVDF_TEXTURE_NSQUARE), true, 0);

			image = driver->createImage(video::ECF_A8R8G8B8, texture_size);
			image->fill(color);

			const u32 image_pitch = image->getPitch();
			u8* image_data = (u8*)image->getData();
			u8* glyph_data = bits.buffer;
			for (s32 y = 0; y < (s32)bits.rows; ++y)
			{
				std::memcpy((void*)(&image_data[y * image_pitch]), glyph_data, bits.width * 4);
				glyph_data += bits.pitch;
			}

			if (needs_scaling) {
				core::dimension2du d_new(bits.width * scale, bits.rows * scale);

				irr::video::IImage* scaled_img = driver->createImage(video::ECF_A8R8G8B8, d_new);
				image->copyToScalingBoxFilter(scaled_img);
				image->drop();
				image = scaled_img;
			}

			break;
		}
		default:
			// TODO: error message?
			return 0;
	}
	return image;
}

void SGUITTGlyph::preload(u32 char_index, FT_Face face,
		video::IVideoDriver* driver, u32 font_size, const FT_Int32 loadFlags,
		bool bold, bool italic, u16 outline, u8 outline_type)
{
	if (isLoaded) return;

	// an earlier attempt may have bailed out after taking a surface
	if (surface) {
		surface->drop();
		surface = 0;
	}

	float scale = 1.0f;

	// Set the size of the glyph.
	FT_Set_Pixel_Sizes(face, 0, font_size);

	if (FT_HAS_COLOR(face) && face->num_fixed_sizes > 0) {
		// the same target the scale was measured against, or the glyph comes out wrong
		u32 target = parent->getColorEmojiTargetHeight();
		best_fixed_size_index = getBestFixedSizeIndex(face, target ? target : font_size);
		FT_Select_Size(face, best_fixed_size_index);
		scale = parent->getColorEmojiScale();
	}

	std::vector<u8> png_pixels;
	u32 png_width, png_height;
	s32 png_left;
#ifdef USE_HARFBUZZ_RASTER
	// HarfBuzz paints a vector color glyph from the font's tables alone
	const bool painted = FT_HAS_COLOR(face) && face->num_fixed_sizes == 0;
#else
	const bool painted = false;
#endif
#ifdef __APPLE__
	const bool ct_emoji = face == parent->getAppleEmojiFace();
	std::vector<u8> ct_pixels;
	if (!ct_emoji)
#endif
	// Attempt to load the glyph.
	if (!painted && FT_Load_Glyph(face, char_index, loadFlags) != FT_Err_Ok &&
			!(FT_HAS_COLOR(face) && face->num_fixed_sizes > 0 &&
			parent->loadPngGlyph(face, char_index, png_pixels, png_width, png_height, png_left)))
		// TODO: error message?
		return;

	FT_Glyph glyph = nullptr;
	FT_Bitmap bits;
#ifdef USE_HARFBUZZ_RASTER
	hb_raster_image_t *color_image = nullptr;
#endif

	FT_GlyphSlot glyph_slot = face->glyph;
	if (!FT_HAS_COLOR(face)) {
		if (FT_Get_Glyph(glyph_slot, &glyph) != FT_Err_Ok)
			return;

		const bool outlined = glyph->format == FT_GLYPH_FORMAT_OUTLINE;
		FT_OutlineGlyph glyph_outline = (FT_OutlineGlyph)glyph;

		if (bold && outlined) {
			float embolden_amount = (float)font_size * 2.0f;
			FT_Outline_Embolden(&(glyph_outline->outline), embolden_amount);
		}

		if (italic && outlined) {
			FT_Matrix italic_matrix;
			float slant = 0.2;
			italic_matrix.xx = 0x10000;
			italic_matrix.xy = (FT_Fixed)(slant * 0x10000);
			italic_matrix.yx = 0;
			italic_matrix.yy = 0x10000;

			FT_Outline_Transform(&(glyph_outline->outline), &italic_matrix);
		}

		if (outline > 0) {
			FT_Pos outline_strength = outline * 64;

			FT_Stroker stroker = parent->getStroker();

			if (outline_type == 1) {
				FT_Stroker_Set(stroker, outline * 64,
						FT_STROKER_LINECAP_ROUND,
						FT_STROKER_LINEJOIN_BEVEL,
						0);
			} else if (outline_type == 2) {
				FT_Stroker_Set(stroker, outline_strength,
						FT_STROKER_LINECAP_BUTT,
						FT_STROKER_LINEJOIN_BEVEL,
						0);
			} else if (outline_type == 3) {
				FT_Stroker_Set(stroker, outline_strength,
						FT_STROKER_LINECAP_BUTT,
						FT_STROKER_LINEJOIN_MITER_VARIABLE,
						8 << 16);
			} else if (outline_type == 4) {
				FT_Stroker_Set(stroker, outline_strength,
						FT_STROKER_LINECAP_ROUND,
						FT_STROKER_LINEJOIN_MITER_FIXED,
						2 << 16);
			} else if (outline_type == 5) {
				FT_Stroker_Set(stroker, outline_strength,
						FT_STROKER_LINECAP_SQUARE,
						FT_STROKER_LINEJOIN_ROUND,
						0);
			} else {
				FT_Stroker_Set(stroker, outline_strength,
						FT_STROKER_LINECAP_BUTT,
						FT_STROKER_LINEJOIN_MITER_FIXED,
						2 << 16);
			}

			FT_Glyph_Stroke(&glyph, stroker, 1);
		}

		FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, nullptr, 1);
		FT_BitmapGlyph bitmap_glyph = (FT_BitmapGlyph)glyph;
		bits = bitmap_glyph->bitmap;
		offset = core::vector2di(glyph_slot->bitmap_left * scale,
				glyph_slot->bitmap_top * scale);

	} else if (face->num_fixed_sizes > 0) {
		bits = glyph_slot->bitmap;
		int bitmap_top = parent->getColorEmojiOffset();
		offset = core::vector2di(glyph_slot->bitmap_left * scale, bitmap_top);
		if (!png_pixels.empty()) {
			bits = FT_Bitmap();
			bits.rows = png_height;
			bits.width = png_width;
			bits.pitch = png_width * 4;
			bits.buffer = png_pixels.data();
			bits.num_grays = 256;
			bits.pixel_mode = FT_PIXEL_MODE_BGRA;
			offset = core::vector2di(png_left * scale, bitmap_top);
		}
#ifdef __APPLE__
		if (ct_emoji) {
			// An empty glyph still advances
			u32 width, height;
			bool drawn = drawCoreTextEmoji(char_index,
					face->available_sizes[best_fixed_size_index].y_ppem / 64.f, ct_pixels,
					width, height);
			bits = FT_Bitmap();
			bits.rows = height;
			bits.width = width;
			bits.pitch = width * 4;
			bits.buffer = ct_pixels.data();
			bits.num_grays = 256;
			bits.pixel_mode = drawn ? FT_PIXEL_MODE_BGRA : FT_PIXEL_MODE_GRAY;
			offset = core::vector2di(0, bitmap_top);
		}
#endif

	} else {
#ifdef USE_HARFBUZZ_RASTER
		hb_face_t *hb_face = parent->getHbFace(face);
		color_image = hb_face ? paintColorGlyph(hb_face, face, char_index, font_size) : nullptr;
		if (!color_image)
			return;

		hb_raster_extents_t extents;
		hb_raster_image_get_extents(color_image, &extents);

		// The image keeps its rows bottom up
		bits.width = extents.width;
		bits.rows = extents.height;
		bits.pitch = -(int)extents.stride;
		bits.pixel_mode = FT_PIXEL_MODE_BGRA;
		bits.buffer = (unsigned char *)hb_raster_image_get_buffer(color_image) +
				(extents.height - 1) * extents.stride;

		offset = core::vector2di(0, (int)(font_size));
#else
		FT_Render_Glyph(glyph_slot, FT_RENDER_MODE_NORMAL);
		bits = glyph_slot->bitmap;
 		offset = core::vector2di(glyph_slot->bitmap_left * scale,
		 		glyph_slot->bitmap_top * scale);
#endif
	}

	const u32 glyph_width = (u32)(bits.width * scale);
	const u32 glyph_height = (u32)(bits.rows * scale);

	// Try to get the last page with available slots.
	CGUITTGlyphPage* page = parent->getLastGlyphPage();

	if (page) {
		const core::dimension2du page_size = page->texture->getOriginalSize();

		if (page->used_width + glyph_width > page_size.Width) {
			page->used_width = 0;
			page->used_height += page->line_height;
			page->line_height = 0;
		}

		// The first page is deliberately small, a glyph too big for it needs a full one
		if (glyph_width > page_size.Width ||
				page->used_height + glyph_height > page_size.Height)
			page = 0;
	}

	// If we need to make a new page, do that now.
	if (!page)
	{
		page = parent->createGlyphPage(bits.pixel_mode,
				core::dimension2du(glyph_width, glyph_height));
		if (!page) {
			// Retrying it would take another page on every draw
			tooLarge = true;
#ifdef USE_HARFBUZZ_RASTER
			hb_raster_image_destroy(color_image);
#endif
			if (glyph)
				FT_Done_Glyph(glyph);
			return;
		}
	}

	glyph_page = parent->getLastGlyphPageIndex();

	core::vector2di page_position(page->used_width, page->used_height);
	source_rect.UpperLeftCorner = page_position;
	source_rect.LowerRightCorner = core::vector2di(page_position.X + glyph_width, page_position.Y + glyph_height);

	page->dirty = true;
	page->used_width += glyph_width;
	page->line_height = std::max(page->line_height, glyph_height);

	video::SColor color;
	if (outline > 0 && !FT_HAS_COLOR(face))
		color = video::SColor(0,0,0,0);
	else
		color = video::SColor(0,255,255,255);

	// We grab the glyph bitmap here so the data won't be removed when the next glyph is loaded.
	surface = createGlyphImage(face, bits, driver, color);

#ifdef USE_HARFBUZZ_RASTER
	hb_raster_image_destroy(color_image);
#endif

	if (glyph)
		FT_Done_Glyph(glyph);

	if (outline > 0 && !FT_HAS_COLOR(face) && surface) {
		FT_Glyph glyph;
		if (FT_Get_Glyph(glyph_slot, &glyph) != FT_Err_Ok)
			return;

		const bool outlined = glyph->format == FT_GLYPH_FORMAT_OUTLINE;
		FT_OutlineGlyph glyph_outline = (FT_OutlineGlyph)glyph;

		if (bold && outlined) {
			float embolden_amount = (float)font_size * 2.0f;
			FT_Outline_Embolden(&(glyph_outline->outline), embolden_amount);
		}

		if (italic && outlined) {
			FT_Matrix italic_matrix;
			float slant = 0.2;
			italic_matrix.xx = 0x10000;
			italic_matrix.xy = (FT_Fixed)(slant * 0x10000);
			italic_matrix.yx = 0;
			italic_matrix.yy = 0x10000;

			FT_Outline_Transform(&(glyph_outline->outline), &italic_matrix);
		}

		FT_Glyph_To_Bitmap(&glyph, FT_RENDER_MODE_NORMAL, nullptr, 1);
		FT_BitmapGlyph bitmap_glyph = (FT_BitmapGlyph)glyph;

		FT_Bitmap bits = bitmap_glyph->bitmap;
		video::IImage* image = createGlyphImage(face, bits, driver, video::SColor(0,255,255,255));
		if (image) {
			core::dimension2du surface_size = surface->getDimension();
			core::dimension2du image_size = image->getDimension();
			s32 pos_x = std::round(((float)(surface_size.Width - image_size.Width)) / 2);
			s32 pos_y = std::round(((float)(surface_size.Height - image_size.Height)) / 2);
			core::position2d<s32> pos = core::position2d<s32>(pos_x, pos_y);
			core::rect<s32> source_rect(core::position2d<s32>(0, 0), image->getDimension());
			video::SColor color = video::SColor(255,255,255,255);
			image->copyToWithAlpha(surface, pos, source_rect, color, nullptr, true);
			image->drop();
		}
		FT_Done_Glyph(glyph);
	}

	// Set our glyph as loaded.
	if (surface) {
		isColor = FT_HAS_COLOR(face);
		isLoaded = true;
	}
}

void SGUITTGlyph::unload()
{
	if (surface)
	{
		surface->drop();
		surface = 0;
	}
	glyph_page = 0;
	isLoaded = false;
	tooLarge = false;
}

//////////////////////

CGUITTFont* CGUITTFont::createTTFont(IGUIEnvironment *env,
		const io::path& filename, const u32 size,
		const FontSettings& font_settings)
{
	if (!c_libraryLoaded)
	{
		if (FT_Init_FreeType(&c_library))
			return 0;
		c_libraryLoaded = true;
	}

	if (!stroker)
		FT_Stroker_New(c_library, &stroker);

	CGUITTFont* font = new CGUITTFont(env);

	font->use_monochrome = font_settings.use_monochrome;
	font->use_transparency = font_settings.use_transparency;
	font->bold = font_settings.bold;
	font->italic = font_settings.italic;
	font->outline = font_settings.outline;
	font->outline_type = font_settings.outline_type;
	font->character_spacing = font_settings.character_spacing;
	font->shadow_offset = font_settings.shadow_offset;
	font->shadow_alpha = font_settings.shadow_alpha;
	font->density = font_settings.density;

	bool ret = font->load(filename, size);
	if (!ret)
	{
		font->drop();
		return 0;
	}

	return font;
}

//////////////////////

//! Constructor.
CGUITTFont::CGUITTFont(IGUIEnvironment *env) : Environment(env)
{
	#ifdef _DEBUG
	setDebugName("CGUITTFont");
	#endif

	if (Environment)
	{
		// don't grab environment, to avoid circular references
		Driver = Environment->getVideoDriver();
	}

	if (Driver)
		Driver->grab();

	setInvisibleCharacters(L" ");
}

CGUITTFont::~CGUITTFont()
{
	// Delete the glyphs and glyph pages.
	reset_images();

	for (auto& pair : Glyphs) {
		if (pair.second)
			delete pair.second;
	}

	for (hb_font_t* hb_font : hb_fonts)
		hb_font_destroy(hb_font);

	for (auto filename : filenames) {
		// We aren't using this face anymore.
		auto n = c_faces.find(filename);
		if (n != c_faces.end())
		{
			SGUITTFace* f = n->second;

			// Drop our face.  If this was the last face, the destructor will clean up.
			if (f->drop())
				c_faces.erase(filename);

			// If there are no more faces referenced by FreeType, clean up.
			if (c_faces.empty())
			{
				FT_Stroker_Done(stroker);
				stroker = nullptr;

				FT_Done_FreeType(c_library);
				c_libraryLoaded = false;
			}
		}
	}

	// Drop our driver now.
	if (Driver)
		Driver->drop();
}

bool CGUITTFont::load(const io::path& filename, const u32 size)
{
	// Some sanity checks.
	if (Environment == 0 || Driver == 0) return false;
	if (size == 0) return false;
	if (filename.size() == 0) return false;

	io::IFileSystem* filesystem = Environment->getFileSystem();
	irr::ILogger* logger = (Device != 0 ? Device->getLogger() : 0);
	this->size = size;

	update_load_flags();

	// Log.
	if (logger)
		logger->log(L"CGUITTFont", core::stringw(core::stringw(L"Creating new font: ") + core::stringw(filename) + L" " + core::stringc(size) + L"pt " + (!use_monochrome ? L"+antialias " : L"-antialias ") + (use_transparency ? L"+transparency" : L"-transparency")).c_str(), irr::ELL_INFORMATION);

	// Grab the face.
	SGUITTFace* face = 0;
	auto node = c_faces.find(filename);
	if (node == c_faces.end())
	{
		face = new SGUITTFace();
		c_faces.emplace(filename, face);

		if (filesystem)
		{
			// Read in the file data.
			io::IReadFile* file = filesystem->createAndOpenFile(filename);
			if (file == 0)
			{
				if (logger) logger->log(L"CGUITTFont", L"Failed to open the file.", irr::ELL_INFORMATION);

				c_faces.erase(filename);
				delete face;
				face = 0;
				return false;
			}

			// Map the file, copy it to memory only if there is no real file behind the path
			if (FT_New_Face(c_library, filename.c_str(), 0, &face->face))
			{
				const size_t fileSize = file->getSize();
				face->face_buffer = new FT_Byte[fileSize];
				file->read(face->face_buffer, fileSize);
				face->face_buffer_size = fileSize;

				// Create the face.
				if (FT_New_Memory_Face(c_library, face->face_buffer, face->face_buffer_size, 0, &face->face))
				{
					if (logger) logger->log(L"CGUITTFont", L"FT_New_Memory_Face failed.", irr::ELL_INFORMATION);

					file->drop();
					c_faces.erase(filename);
					delete face;
					face = 0;
					return false;
				}
			}

			file->drop();
		}

		if (!filesystem)
		{
			if (FT_New_Face(c_library, filename.c_str(), 0, &face->face))
			{
				if (logger) logger->log(L"CGUITTFont", L"FT_New_Face failed.", irr::ELL_INFORMATION);

				c_faces.erase(filename);
				delete face;
				face = 0;
				return false;
			}
		}
	}
	else
	{
		// Using another instance of this face.
		face = node->second;
		face->grab();
	}

	// Store our face.
	filenames.push_back(filename);
	tt_faces.push_back(face->face);
#ifdef __APPLE__
	if (filename == apple_emoji_path)
		apple_emoji_face = face->face;
#endif

	if (tt_faces.size() == 1) {
		// Store font metrics.
		FT_Set_Pixel_Sizes(face->face, size, 0);
		font_metrics = face->face->size->metrics;

		calculateMaxFontHeight();
	}

	return true;
}

bool CGUITTFont::loadAdditionalFont(const io::path& filename, bool is_emoji_font)
{
	shaped_cache[0].invalidate();
	shaped_cache[1].invalidate();

	bool success = load(filename, size);

	if (!success || !is_emoji_font)
		return success;

	success = testEmojiFont(filename);

	if (!success) {
		filenames.pop_back();
		tt_faces.pop_back();
		if (hb_fonts.size() > tt_faces.size()) {
			hb_font_destroy(hb_fonts.back());
			hb_fonts.pop_back();
		}

		auto node = c_faces.find(filename);
		if (node != c_faces.end()) {
			SGUITTFace *face = node->second;
			if (face->drop())
				c_faces.erase(filename);
		}

		return false;
	}

	FT_Face face = nullptr;

	for (size_t i = 0; i < filenames.size(); i++) {
		if (filenames[i] == filename) {
			face = tt_faces[i];
			break;
		}
	}

	if (face)
		calculateColorEmojiParams(face);

	return true;
}

#ifdef __APPLE__
bool CGUITTFont::loadSystemEmojiFont()
{
	char *path = MultiCraft::getSystemEmojiFont();
	apple_emoji_path = path;
	bool loaded = *path && loadAdditionalFont(path, true);
	free(path);
	if (!loaded)
		apple_emoji_face = nullptr;
	return loaded;
}
#endif

hb_face_t *CGUITTFont::getHbFace(FT_Face face) const
{
	for (size_t i = 0; i < tt_faces.size(); i++) {
		if (tt_faces[i] != face)
			continue;
		auto node = c_faces.find(filenames[i]);
		if (node == c_faces.end())
			return nullptr;
		SGUITTFace *f = node->second;
		if (!f->hb_face) {
			hb_blob_t *blob = f->face_buffer ?
					hb_blob_create((const char *)f->face_buffer, f->face_buffer_size,
							HB_MEMORY_MODE_READONLY, nullptr, nullptr) :
					hb_blob_create_from_file(filenames[i].c_str());
			f->hb_face = hb_face_create(blob, 0);
			hb_blob_destroy(blob);
		}
		return f->hb_face;
	}
	return nullptr;
}

bool CGUITTFont::loadPngGlyph(FT_Face face, FT_UInt glyph, std::vector<u8> &pixels,
		u32 &width, u32 &height, s32 &left) const
{
	hb_face_t *hb_face = getHbFace(face);
	if (!hb_face)
		return false;
	hb_font_t *font = createSizedFont(hb_face, face);
	hb_glyph_extents_t extents = {};
	hb_font_get_glyph_extents(font, glyph, &extents);
	hb_blob_t *blob = hb_ot_color_glyph_reference_png(font, glyph);
	hb_font_destroy(font);

	unsigned int size;
	const char *data = hb_blob_get_data(blob, &size);
	video::IImage *image = nullptr;
	if (size) {
		io::IReadFile *file = Environment->getFileSystem()->createMemoryReadFile(
				data, size, "emoji.png");
		image = Driver->createImageFromFile(file);
		file->drop();
	}
	hb_blob_destroy(blob);
	if (!image)
		return false;
	if (image->getColorFormat() != video::ECF_A8R8G8B8) {
		video::IImage *argb = Driver->createImage(video::ECF_A8R8G8B8, image->getDimension());
		image->copyTo(argb);
		image->drop();
		image = argb;
	}

	width = image->getDimension().Width;
	height = image->getDimension().Height;
	left = std::round(extents.x_bearing / 64.f);
	// BGRA in memory, the colours multiplied by alpha and rounded as FreeType's multiply_alpha
	pixels.resize(width * height * 4);
	const u8 *in = static_cast<const u8 *>(image->getData());
	// Through a plain pointer, so the compiler vectorizes the loop
	u8 *out = pixels.data();
	const size_t count = pixels.size();
	for (size_t i = 0; i < count; i += 4) {
		const u32 a = in[i + 3];
		for (size_t c = 0; c < 3; c++) {
			const u32 t = a * in[i + c] + 0x80;
			out[i + c] = (t + (t >> 8)) >> 8;
		}
		out[i + 3] = a;
	}
	image->drop();
	return true;
}

bool CGUITTFont::testEmojiFont(const io::path& filename)
{
	FT_Face face = nullptr;

	for (size_t i = 0; i < filenames.size(); i++) {
		if (filenames[i] == filename) {
			face = tt_faces[i];
			break;
		}
	}

	if (!face)
		return false;

	uint32_t emojis_to_test[] = { 0x1F600, 0x1F1FA, 0x1F3F4 };

	u32 char_index = 0;
	for (uint32_t emoji : emojis_to_test) {
		char_index = FT_Get_Char_Index(face, emoji);

		if (char_index != 0)
			break;
	}

	if (char_index == 0)
		return false;

#ifdef __APPLE__
	if (face == apple_emoji_face) {
		std::vector<u8> pixels;
		u32 width, height;
		return drawCoreTextEmoji(char_index, size, pixels, width, height);
	}
#endif
	if (FT_HAS_COLOR(face)) {
		// The color tables tell whether the emoji comes in color, without drawing it
		hb_face_t *hb_face = getHbFace(face);
		if (!hb_face)
			return false;
		bool color;
		if (face->num_fixed_sizes > 0) {
			hb_font_t *font = hb_font_create(hb_face);
			hb_blob_t *png = hb_ot_color_glyph_reference_png(font, char_index);
			color = hb_blob_get_length(png) > 0;
			hb_blob_destroy(png);
			hb_font_destroy(font);
		} else {
			// FreeType draws in color only the layers of COLR version 0
			color = hb_ot_color_glyph_get_layers(hb_face, char_index, 0, nullptr, nullptr) > 0;
#ifdef USE_HARFBUZZ_RASTER
			color = color || hb_ot_color_glyph_has_paint(hb_face, char_index);
#endif
		}
		return color;
	}

	FT_Set_Pixel_Sizes(face, 0, size);

	if (FT_Load_Glyph(face, char_index, load_flags | FT_LOAD_RENDER) != FT_Err_Ok)
		return false;

	FT_GlyphSlot glyph = face->glyph;
	FT_Bitmap bits = glyph->bitmap;

	if (bits.rows < 1 || bits.width < 1)
		return false;

	if (bits.pixel_mode != FT_PIXEL_MODE_MONO &&
			bits.pixel_mode != FT_PIXEL_MODE_GRAY)
		return false;

	return true;
}

void CGUITTFont::calculateColorEmojiParams(FT_Face face)
{
	if (!FT_HAS_COLOR(face) || face->num_fixed_sizes == 0)
		return;

	u32 height = std::round((float)(max_font_height) * 0.9f);
	float scale = 1.0f;
	u32 bitmap_top = height;

	color_emoji_target_height = height;

	if (FT_HAS_COLOR(face) && face->num_fixed_sizes > 0) {
		u32 best_index = getBestFixedSizeIndex(face, height);
		FT_Select_Size(face, best_index);
		scale = (float)height / face->available_sizes[best_index].height;

		FT_UInt glyph_index = FT_Get_Char_Index(face, 0x1F600); // smile
		if (glyph_index == 0)
			glyph_index = FT_Get_Char_Index(face, 'A');

#ifdef __APPLE__
		// Measure it as Core Text draws it, at the strike size
		std::vector<u8> pixels;
		u32 width, rows;
		if (face == apple_emoji_face) {
			if (drawCoreTextEmoji(glyph_index, face->available_sizes[best_index].y_ppem / 64.f,
					pixels, width, rows))
				scale = (float)height / rows;
		} else
#endif
		{
			// The height of its image at this strike, without drawing it
			hb_face_t *hb_face = getHbFace(face);
			hb_font_t *font = hb_face ? createSizedFont(hb_face, face) : nullptr;
			hb_glyph_extents_t extents;
			if (font && hb_font_get_glyph_extents(font, glyph_index, &extents) &&
					extents.height < 0)
				scale = (float)height / std::round(-extents.height / 64.f);
			hb_font_destroy(font);
		}
	}

	color_emoji_scale = scale;

	FT_UInt glyph_index = FT_Get_Char_Index(tt_faces[0], 'A');
	FT_Int32 flags = load_flags | FT_LOAD_DEFAULT;

	if (FT_Load_Glyph(tt_faces[0], glyph_index, flags) == FT_Err_Ok) {
		if (tt_faces[0]->glyph->bitmap_top > 0)
			bitmap_top = tt_faces[0]->glyph->bitmap_top +
					(height - tt_faces[0]->glyph->bitmap.rows) / 2;
	}

	color_emoji_offset = bitmap_top;
}

void CGUITTFont::calculateMaxFontHeight()
{
	// Probably better just
	//     return font_metrics.height / 64;
	// but for now keep it for compatibility

	core::stringw test_chars[] = {"g", "j", "_"};
	u32 max_height = font_metrics.height / 64;

	for (core::stringw c : test_chars) {
		std::vector<ShapedRun> shaped_runs = shapeText(c);
		loadGlyphsForShapedText(shaped_runs);

		if (!shaped_runs.empty() && !shaped_runs[0].glyphs.empty()) {
			const ShapedGlyph& shaped_glyph = shaped_runs[0].glyphs[0];
			u64 key = makeGlyphKey(
					shaped_glyph.face_index, shaped_glyph.glyph_index);
			SGUITTGlyph* glyph = Glyphs[key];

			if (glyph && glyph->isLoaded) {
				s32 height = (font_metrics.ascender / 64) - glyph->offset.Y +
						glyph->source_rect.getHeight();
				max_height = core::max_(max_height, (u32)height);
			}
		}
	}

	max_font_height = max_height + 1;
}

std::vector<ShapedRun> CGUITTFont::shapeText(const core::stringw& text,
		bool use_rtl) const
{
	const std::vector<ShapedRun> *runs = shaped_cache[use_rtl ? 1 : 0].lookupCache(text);
#ifdef __APPLE__
	// Shaping added a system face, which the texts shaped before may need too
	while (shaped_stale) {
		shaped_stale = false;
		shaped_cache[0].invalidate();
		shaped_cache[1].invalidate();
		runs = shaped_cache[use_rtl ? 1 : 0].lookupCache(text);
	}
#endif
	return *runs;
}

std::vector<ShapedRun> CGUITTFont::shapeUncached(const core::stringw& text,
		bool use_rtl) const
{
	std::vector<ShapedRun> runs;

	if (text.size() == 0)
		return runs;

	if (use_rtl) {
		std::vector<BidiRun> bidi_runs = getBidiRuns(text);

		for (const auto& bidi_run : bidi_runs) {
			core::stringw run_text = text.subString(bidi_run.start, bidi_run.length);
			std::vector<TextRun> font_runs = splitIntoFontRuns(run_text);

			std::vector<ShapedRun> bidi_shaped_runs;
			for (auto& font_run : font_runs) {
				font_run.start += bidi_run.start;
				ShapedRun shaped = shapeRun(font_run, text, bidi_run.is_rtl);

				if (bidi_run.is_rtl) {
					bidi_shaped_runs.insert(bidi_shaped_runs.begin(), shaped);
				} else {
					bidi_shaped_runs.push_back(shaped);
				}
			}

			runs.insert(runs.end(), bidi_shaped_runs.begin(), bidi_shaped_runs.end());
		}
	} else {
		std::vector<TextRun> font_runs = splitIntoFontRuns(text);

		for (auto& font_run : font_runs) {
			ShapedRun shaped = shapeRun(font_run, text, false);
			runs.push_back(shaped);
		}
	}

	return runs;
}

std::vector<BidiRun> CGUITTFont::getBidiRuns(
		const core::stringw& text) const
{
	std::vector<BidiRun> runs;

	if (text.empty())
		return runs;

	SBCodepointSequence codepointSequence;
#if defined(_WIN32) || defined(_WIN64)
	codepointSequence.stringEncoding = SBStringEncodingUTF16;
#else
	codepointSequence.stringEncoding = SBStringEncodingUTF32;
#endif
	codepointSequence.stringBuffer = (void*)text.c_str();
	codepointSequence.stringLength = text.size();

	SBAlgorithmRef bidiAlgorithm = SBAlgorithmCreate(&codepointSequence);

	if (!bidiAlgorithm)
		return runs;

	SBUInteger paragraph_offset = 0;

	while (paragraph_offset < text.size()) {
		SBParagraphRef paragraph = SBAlgorithmCreateParagraph(
				bidiAlgorithm, paragraph_offset, INT32_MAX, SBLevelDefaultLTR);

		if (!paragraph)
			break;

		SBUInteger paragraph_length = SBParagraphGetLength(paragraph);

		SBLineRef line = SBParagraphCreateLine(
				paragraph, paragraph_offset, paragraph_length);

		if (!line) {
			SBParagraphRelease(paragraph);
			break;
		}

		SBUInteger runCount = SBLineGetRunCount(line);
		const SBRun *visualRuns = SBLineGetRunsPtr(line);

		for (SBUInteger i = 0; i < runCount; i++) {
			BidiRun run;
			run.start = visualRuns[i].offset;
			run.length = visualRuns[i].length;
			run.level = visualRuns[i].level;
			run.is_rtl = (run.level % 2 != 0);
			runs.push_back(run);
		}

		SBLineRelease(line);
		SBParagraphRelease(paragraph);

		paragraph_offset += paragraph_length;
	}

	SBAlgorithmRelease(bidiAlgorithm);

	return runs;
}

std::vector<TextRun> CGUITTFont::splitIntoFontRuns(
		const core::stringw& text) const
{
	std::vector<TextRun> runs;

	u32 run_start = 0;
	size_t current_face = SIZE_MAX;

	for (u32 i = 0; i < text.size(); i++) {
		wchar_t ch = text[i];
		uint32_t codepoint = (uint32_t)ch;

#if defined(_WIN32) || defined(_WIN64)
		if (i + 1 < text.size() && isSurrogatePair(ch, text[i + 1])) {
			codepoint = 0x10000 + ((uint32_t)(ch - 0xD800) << 10) + (text[i + 1] - 0xDC00);
		} else if (isLowSurrogate(ch)) {
			continue;
		}
#endif

		bool is_zwj = (codepoint == 0x200D);
		bool is_variation_selector = (codepoint >= 0xFE00 && codepoint <= 0xFE0F) ||
				(codepoint >= 0xE0100 && codepoint <= 0xE01EF);
		bool is_emoji_modifier = (codepoint >= 0x1F3FB && codepoint <= 0x1F3FF);
		bool is_keycap = (codepoint == 0x20E3);

		if (is_zwj || is_variation_selector || is_emoji_modifier || is_keycap)
			continue;

		// A character the emoji selector or the keycap mark follows is drawn by the emoji font,
		// but ©, ® and ™ stay in the text font's color
		u32 next = i + (codepoint > 0xFFFF && sizeof(wchar_t) == 2 ? 2 : 1);
		s32 face_for_char = -1;
		if (next < text.size() && (text[next] == 0xFE0F || text[next] == 0x20E3) &&
				codepoint != 0xA9 && codepoint != 0xAE && codepoint != 0x2122)
			for (size_t f = 0; f < tt_faces.size() && face_for_char == -1; f++)
				if (FT_HAS_COLOR(tt_faces[f]) && FT_Get_Char_Index(tt_faces[f], codepoint))
					face_for_char = f;
		if (face_for_char == -1)
			face_for_char = getFaceIndexByChar(codepoint);
		if (face_for_char == -1)
			face_for_char = 0;

#ifdef __APPLE__
		// A combining mark stays with its letter, or the two are not composed
		if (current_face != SIZE_MAX && hb_unicode_general_category(hb_unicode_funcs_get_default(),
				codepoint) == HB_UNICODE_GENERAL_CATEGORY_NON_SPACING_MARK)
			continue;

		// Punctuation missing from the game fonts uses the system face of the text around it
		if (system_face_scripts.count(face_for_char) && system_face_scripts.count(current_face) &&
				scriptOf(codepoint) == HB_SCRIPT_COMMON &&
				FT_Get_Char_Index(tt_faces[current_face], codepoint))
			face_for_char = current_face;
#endif
		if ((size_t)face_for_char != current_face) {
			if (current_face != SIZE_MAX)
				runs.push_back({current_face, run_start, i - run_start});
			run_start = i;
			current_face = face_for_char;
		}
	}

	if (current_face != SIZE_MAX) {
		runs.push_back({current_face, run_start,
					   (u32)text.size() - run_start});
	}

	return runs;
}

ShapedRun CGUITTFont::shapeRun(const TextRun& run,
		const core::stringw& text, bool is_rtl) const
{
	ShapedRun result;
	result.face_index = run.face_index;
	result.start_char = run.start;
	result.end_char = run.start + run.length;
	result.is_rtl = is_rtl;

	FT_Face face = tt_faces[run.face_index];

	FT_Set_Pixel_Sizes(face, 0, size);

	if (FT_HAS_COLOR(face) && face->num_fixed_sizes > 0) {
		// advances must come from the strike the scale was measured against
		u32 best_index = getBestFixedSizeIndex(face,
				color_emoji_target_height ? color_emoji_target_height : size);
		FT_Select_Size(face, best_index);
	}

	// Each face keeps its HarfBuzz font and takes the size again, as fonts of other sizes share it
	if (hb_fonts.size() <= run.face_index)
		hb_fonts.resize(run.face_index + 1, nullptr);
	hb_font_t*& hb_font = hb_fonts[run.face_index];
	if (!hb_font)
		hb_font = hb_ft_font_create(face, nullptr);
	else
		hb_ft_font_changed(hb_font);
	hb_buffer_t* buf = hb_buffer_create();

#if defined(_WIN32) || defined(_WIN64)
	hb_buffer_add_utf16(buf, (const uint16_t*)text.c_str(), text.size(), run.start, run.length);
#else
	hb_buffer_add_utf32(buf, (const uint32_t*)text.c_str(), text.size(), run.start, run.length);
#endif

	hb_buffer_guess_segment_properties(buf);

	hb_buffer_set_direction(buf, is_rtl ? HB_DIRECTION_RTL : HB_DIRECTION_LTR);
	// Joiners and variation selectors keep their cluster, but no glyph is drawn for them
	hb_buffer_set_invisible_glyph(buf, (hb_codepoint_t)-1);

	float bold_offset = 0;
	if (bold) {
		float embolden_amount = (float)size * 2.0f;
		bold_offset = (embolden_amount * 2.0f) / 64.0f;
	}

	s32 spacing_offset = character_spacing + bold_offset;

	hb_feature_t features[] = {
		{ HB_TAG('l','i','g','a'), 0, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END },
		{ HB_TAG('c','l','i','g'), 0, HB_FEATURE_GLOBAL_START, HB_FEATURE_GLOBAL_END },
	};

	hb_shape(hb_font, buf, features, 2);

	unsigned int glyph_count;
	hb_glyph_info_t* glyph_info = hb_buffer_get_glyph_infos(buf, &glyph_count);
	hb_glyph_position_t* glyph_pos = hb_buffer_get_glyph_positions(buf, &glyph_count);

	for (unsigned int i = 0; i < glyph_count; i++) {
		s32 x_advance = glyph_pos[i].x_advance >> 6;
		s32 y_advance = glyph_pos[i].y_advance >> 6;

		if (FT_HAS_COLOR(face) && face->num_fixed_sizes > 0) {
			x_advance *= color_emoji_scale;
			y_advance *= color_emoji_scale;
		}

		ShapedGlyph glyph;
		const hb_codepoint_t codepoint = glyph_info[i].codepoint;
		glyph.glyph_index = codepoint == (hb_codepoint_t)-1 ? 0 : codepoint;
		glyph.cluster = glyph_info[i].cluster;
		glyph.x_offset = glyph_pos[i].x_offset >> 6;
		glyph.y_offset = glyph_pos[i].y_offset >> 6;
		// The spacing goes after the whole cluster, so marks stay over their letter
		const bool cluster_end = i + 1 == glyph_count ||
				glyph_info[i + 1].cluster != glyph_info[i].cluster;
		glyph.x_advance = cluster_end ? x_advance + spacing_offset : x_advance;
		glyph.y_advance = y_advance;
		glyph.face_index = run.face_index;

		result.glyphs.push_back(glyph);
	}

	hb_buffer_destroy(buf);

	return result;
}

void CGUITTFont::loadGlyphsForShapedText(const std::vector<ShapedRun>& runs)
{
	for (const auto& run : runs) {
		FT_Face face = tt_faces[run.face_index];

		for (const auto& shaped_glyph : run.glyphs) {
			u32 glyph_idx = shaped_glyph.glyph_index;

			if (glyph_idx < 1)
				continue;

			u64 key = makeGlyphKey(shaped_glyph.face_index, shaped_glyph.glyph_index);
			SGUITTGlyph* glyph = Glyphs[key];

			if (!glyph) {
				glyph = new SGUITTGlyph();
				glyph->isLoaded = false;
				glyph->isColor = false;
				glyph->glyph_page = 0;
				glyph->source_rect = core::recti();
				glyph->offset = core::vector2di();
				glyph->surface = 0;
				glyph->parent = this;
				Glyphs[key] = glyph;
			}

			if (!glyph->isLoaded && !glyph->tooLarge) {
				FT_Int32 flags = load_flags;
				if (FT_HAS_COLOR(face))
					flags |= FT_LOAD_COLOR;

				glyph->preload(glyph_idx, face, Driver, size, flags,
						bold, italic, outline, outline_type);

				if (glyph->isLoaded && glyph->glyph_page < Glyph_Pages.size())
					Glyph_Pages[glyph->glyph_page]->pushGlyphToBePaged(glyph);
			}
		}
	}
}

u64 CGUITTFont::makeGlyphKey(u32 face_index, u32 glyph_index)
{
	return ((u64)face_index << 32) | glyph_index;
}

s32 CGUITTFont::getPrevClusterPos(const core::stringw& text, s32 pos)
{
	if (pos <= 0)
		return 0;

	std::vector<ShapedRun> shaped_runs = shapeText(text);

	s32 prev_cluster = 0;

	for (const auto& run : shaped_runs) {
		for (const auto& glyph : run.glyphs) {
			if ((s32)glyph.cluster < pos && (s32)glyph.cluster > prev_cluster)
				prev_cluster = (s32)glyph.cluster;
		}
	}

	return prev_cluster;
}

s32 CGUITTFont::getNextClusterPos(const core::stringw& text, s32 pos)
{
	std::vector<ShapedRun> shaped_runs = shapeText(text);

	s32 next_cluster = (s32)text.size();

	for (const auto& run : shaped_runs) {
		for (const auto& glyph : run.glyphs) {
			if ((s32)glyph.cluster > pos && (s32)glyph.cluster < next_cluster)
				next_cluster = (s32)glyph.cluster;
		}
	}

	return next_cluster;
}

s32 CGUITTFont::getCursorPosition(const core::stringw& text, u32 logical_pos) const
{
	std::vector<ShapedRun> shaped_runs = shapeText(text.c_str());
	//loadGlyphsForShapedText(shaped_runs);

	bool is_rtl = false;
	s32 pos_x = 0;

	for (const auto& run : shaped_runs) {
		for (const auto& shaped_glyph : run.glyphs) {
			if (shaped_glyph.cluster == 0 && run.is_rtl)
				is_rtl = true;

			if (shaped_glyph.cluster == logical_pos) {
				if (run.is_rtl)
					return pos_x + shaped_glyph.x_advance;
				else
					return pos_x;
			}

			pos_x += shaped_glyph.x_advance;
		}
	}

	if (is_rtl)
		return 0;

	return pos_x;
}

s32 CGUITTFont::getCharacterFromPos(const wchar_t* text, s32 pixel_x) const
{
	return getCharacterFromPos(core::stringw(text), pixel_x);
}

s32 CGUITTFont::getCharacterFromPos(const core::stringw& text, s32 pixel_x) const
{
	std::vector<ShapedRun> shaped_runs = shapeText(text.c_str());
	//loadGlyphsForShapedText(shaped_runs);

	bool is_rtl = false;
	s32 pos_x = 0;

	for (const auto& run : shaped_runs) {
		for (const auto& shaped_glyph : run.glyphs) {
			s32 glyph_start = pos_x;
			s32 glyph_end = pos_x + shaped_glyph.x_advance;

			if (shaped_glyph.cluster == 0 && run.is_rtl)
				is_rtl = true;

			if (pixel_x < glyph_end) {
				bool clicked_left_half = pixel_x < (glyph_start + shaped_glyph.x_advance / 2);
				s32 next_cluster = const_cast<CGUITTFont*>(this)->getNextClusterPos(text, shaped_glyph.cluster);

				if (!run.is_rtl) {
					if (clicked_left_half)
						return shaped_glyph.cluster;
					else
						return next_cluster;
				} else {
					if (clicked_left_half)
						return next_cluster;
					else
						return shaped_glyph.cluster;
				}
			}

			pos_x = glyph_end;
		}
	}

	if (is_rtl)
		return 0;

	return text.size();
}

std::vector<core::recti> CGUITTFont::getSelectionRects(
		const core::stringw& text, u32 start_pos, u32 end_pos) const
{
	std::vector<core::recti> result;

	if (text.empty() || start_pos == end_pos)
		return result;

	if (start_pos > end_pos)
		std::swap(start_pos, end_pos);

	std::vector<ShapedRun> shaped_runs = shapeText(text);
	//const_cast<CGUITTFont*>(this)->loadGlyphsForShapedText(shaped_runs);

	s32 current_x = 0;
	s32 selection_start_x = -1;
	bool is_selection = false;

	for (const auto& run : shaped_runs) {
		for (const auto& glyph : run.glyphs) {
			u32 cluster = glyph.cluster;

			if (!is_selection && cluster >= start_pos && cluster < end_pos) {
				selection_start_x = current_x;
				is_selection = true;
			}

			if (is_selection && (cluster >= end_pos || cluster < start_pos)) {
				core::recti rect;
				rect.UpperLeftCorner.X = selection_start_x;
				rect.UpperLeftCorner.Y = 0;
				rect.LowerRightCorner.X = current_x;
				rect.LowerRightCorner.Y = max_font_height;
				result.push_back(rect);

				is_selection = false;
				selection_start_x = -1;
			}

			current_x += glyph.x_advance;
		}
	}

	if (is_selection && selection_start_x >= 0) {
		core::recti rect;
		rect.UpperLeftCorner.X = selection_start_x;
		rect.UpperLeftCorner.Y = 0;
		rect.LowerRightCorner.X = current_x;
		rect.LowerRightCorner.Y = max_font_height;
		result.push_back(rect);
	}

	return result;
}

bool CGUITTFont::isRTL(const core::stringw& text) const
{
	std::vector<ShapedRun> runs = shapeText(text.c_str());

	for (const auto& run : runs)
		if (!run.glyphs.empty())
			return run.is_rtl;

	return false;
}

void CGUITTFont::reset_images()
{
	// Delete the glyphs.
	for (auto& pair : Glyphs) {
		if (pair.second) {
			pair.second->unload();
		}
	}

	// Unload the glyph pages from video memory.
	for (u32 i = 0; i != Glyph_Pages.size(); ++i)
		delete Glyph_Pages[i];
	Glyph_Pages.clear();

	// Always update the internal FreeType loading flags after resetting.
	update_load_flags();
}

void CGUITTFont::update_glyph_pages() const
{
	for (u32 i = 0; i != Glyph_Pages.size(); ++i)
	{
		if (Glyph_Pages[i]->dirty)
			Glyph_Pages[i]->updateTexture();
	}
}

CGUITTGlyphPage* CGUITTFont::getLastGlyphPage() const
{
	if (Glyph_Pages.empty())
		return 0;
	else
		return Glyph_Pages[getLastGlyphPageIndex()];
}

CGUITTGlyphPage* CGUITTFont::createGlyphPage(const u8& pixel_mode,
		const core::dimension2du& needed)
{
	CGUITTGlyphPage* page = 0;

	// Name of our page.
	io::path name("TTFontGlyphPage_");
	name += tt_faces[0]->family_name;
	name += ".";
	name += tt_faces[0]->style_name;
	name += ".";
	name += size;
	name += "_";
	name += Glyph_Pages.size(); // The newly created page will be at the end of the collection.

	// Create the new page.
	page = new CGUITTGlyphPage(Driver, name);

	// Determine our maximum texture size.
	// If we keep getting 0, set it to 1024x1024, as that number is pretty safe.
	core::dimension2du max_texture_size = max_page_texture_size;
	if (max_texture_size.Width == 0 || max_texture_size.Height == 0)
		max_texture_size = Driver->getMaxTextureSize();
	if (max_texture_size.Width == 0 || max_texture_size.Height == 0)
		max_texture_size = core::dimension2du(1024, 1024);

	// We want to try to put at least 144 glyphs on a single texture.
	core::dimension2du page_texture_size;
	if (size <= 21) page_texture_size = core::dimension2du(256, 256);
	else if (size <= 42) page_texture_size = core::dimension2du(512, 512);
	// Past this a page buys little batching and costs 4 MB a piece
	else page_texture_size = core::dimension2du(1024, 1024);

	// The first page holds a handful of glyphs in sizes used once or twice,
	// so start small there and let later pages take the full atlas
	if (Glyph_Pages.empty()) {
		u32 dimension = 64;
		while (dimension < (size + 2) * 4 ||
				dimension < needed.Width || dimension < needed.Height)
			dimension <<= 1;

		page_texture_size = core::dimension2du(
				std::min(dimension, page_texture_size.Width),
				std::min(dimension, page_texture_size.Height));
	}

	if (page_texture_size.Width > max_texture_size.Width || page_texture_size.Height > max_texture_size.Height)
		page_texture_size = max_texture_size;

	if (needed.Width > page_texture_size.Width ||
			needed.Height > page_texture_size.Height) {
		delete page;
		return 0;
	}

	if (!page->createPageTexture(pixel_mode, page_texture_size)) {
		// TODO: add error message?
		delete page;
		return 0;
	}

	if (page)
	{
		Glyph_Pages.push_back(page);
	}
	return page;
}

void CGUITTFont::setTransparency(const bool flag)
{
	use_transparency = flag;
	reset_images();
}

void CGUITTFont::setMonochrome(const bool flag)
{
	use_monochrome = flag;
	reset_images();
}

void CGUITTFont::setFontHinting(const bool enable, const bool enable_auto_hinting)
{
	use_hinting = enable;
	use_auto_hinting = enable_auto_hinting;
	reset_images();
}

void CGUITTFont::draw(const core::stringw& text, const core::rect<s32>& position, video::SColor color, bool hcenter, bool vcenter, const core::rect<s32>* clip, bool use_rtl)
{
	draw(EnrichedString(std::wstring(text.c_str()), color), position, hcenter, vcenter, clip, use_rtl);
}

void CGUITTFont::draw(const EnrichedString &text, const core::rect<s32>& position, bool hcenter, bool vcenter, const core::rect<s32>* clip, bool use_rtl)
{
	const std::vector<video::SColor> &colors = text.getColors();

	if (!Driver)
		return;

	// Clear the glyph pages of their render information.
	for (u32 i = 0; i < Glyph_Pages.size(); ++i)
	{
		Glyph_Pages[i]->render_positions.clear();
		Glyph_Pages[i]->render_source_rects.clear();
		Glyph_Pages[i]->render_colors.clear();
		Glyph_Pages[i]->shadow_positions.clear();
		Glyph_Pages[i]->shadow_source_rects.clear();
	}

	// Set up some variables.
	core::dimension2d<s32> textDimension;
	core::position2d<s32> offset = position.UpperLeftCorner;

	// Determine offset positions.
	if (hcenter || vcenter)
	{
		textDimension = getDimension(text.c_str());

		if (hcenter)
			offset.X = ((position.getWidth() - textDimension.Width) >> 1) + offset.X;

		if (vcenter)
			offset.Y = ((position.getHeight() - textDimension.Height) >> 1) + offset.Y;
	}

	// Shape the text with HarfBuzz
	std::vector<ShapedRun> shaped_runs = shapeText(text.c_str(), use_rtl);
	loadGlyphsForShapedText(shaped_runs);

	// Set up our render map.
	std::map<u32, CGUITTGlyphPage*> Render_Map;

	for (const auto& run : shaped_runs)
	{
		for (const auto& shaped_glyph : run.glyphs)
		{
			uint32_t currentChar = 0;
			if (shaped_glyph.cluster < text.size())
				currentChar = (text.c_str())[shaped_glyph.cluster];

			bool visible = (Invisible.findFirst(currentChar) == -1);

			bool lineBreak = (currentChar == L'\n' || currentChar == L'\r');

			if (lineBreak)
			{
				offset.Y += max_font_height;
				offset.X = position.UpperLeftCorner.X;

				if (hcenter)
					offset.X += (position.getWidth() - textDimension.Width) >> 1;

				continue;
			}

			if (shaped_glyph.glyph_index > 0 && visible)
			{
				u64 key = makeGlyphKey(shaped_glyph.face_index, shaped_glyph.glyph_index);
				SGUITTGlyph* glyph = Glyphs[key];

				// Calculate the glyph offset.
				s32 offx = glyph->offset.X + shaped_glyph.x_offset;
				s32 offy = (font_metrics.ascender / 64) - glyph->offset.Y + shaped_glyph.y_offset;

				if (!glyph->isLoaded || glyph->glyph_page >= Glyph_Pages.size())
					continue;

				// Determine rendering information.
				CGUITTGlyphPage* const page = Glyph_Pages[glyph->glyph_page];
				page->render_positions.push_back(core::position2di(offset.X + offx, offset.Y + offy));
				page->render_source_rects.push_back(glyph->source_rect);

				if (shadow_offset && !glyph->isColor) {
					page->shadow_positions.push_back(core::position2di(
							offset.X + offx + shadow_offset,
							offset.Y + offy + shadow_offset));
					page->shadow_source_rects.push_back(glyph->source_rect);
				}

				u32 color_index = shaped_glyph.cluster;
				if (!glyph->isColor && color_index < colors.size())
					page->render_colors.push_back(colors[color_index]);
				else
					page->render_colors.push_back(video::SColor(255,255,255,255));

				Render_Map[glyph->glyph_page] = page;
			}

			offset.X += shaped_glyph.x_advance;
			offset.Y += shaped_glyph.y_advance;
		}
	}

	// Draw now.
	update_glyph_pages();
	auto it = Render_Map.begin();
	auto ie = Render_Map.end();
	core::array<core::vector2di> tmp_positions;
	core::array<core::recti> tmp_source_rects;
	while (it != ie)
	{
		CGUITTGlyphPage* page = it->second;
		++it;

		if (!page->shadow_positions.empty()) {
			Driver->draw2DImageBatch(page->texture, page->shadow_positions, page->shadow_source_rects, clip, video::SColor(shadow_alpha,0,0,0), true);
		}

		// render runs of matching color in batch
		size_t ibegin;
		video::SColor colprev;
		for (size_t i = 0; i < page->render_positions.size(); ++i) {
			ibegin = i;
			colprev = page->render_colors[i];
			do
				++i;
			while (i < page->render_positions.size() && page->render_colors[i] == colprev);
			tmp_positions.set_data(&page->render_positions[ibegin], i - ibegin);
			tmp_source_rects.set_data(&page->render_source_rects[ibegin], i - ibegin);
			--i;
			if (!use_transparency)
				colprev.color |= 0xff000000;
			Driver->draw2DImageBatch(page->texture, tmp_positions, tmp_source_rects, clip, colprev, true);
		}
	}
}

core::dimension2d<u32> CGUITTFont::getCharDimension(const wchar_t ch) const
{
	core::stringw str;
	str.append(ch);

	return getDimension(str);
}

core::dimension2d<u32> CGUITTFont::getDimension(const wchar_t* text, bool use_rtl) const
{
	return getDimension(core::stringw(text), use_rtl);
}

core::dimension2d<u32> CGUITTFont::getDimension(const core::stringw& text, bool use_rtl) const
{
	std::vector<ShapedRun> shaped_runs = shapeText(text, use_rtl);
	const_cast<CGUITTFont*>(this)->loadGlyphsForShapedText(shaped_runs);

	core::dimension2d<u32> text_dimension(0, max_font_height);
	core::dimension2d<u32> line(0, max_font_height);

	for (const auto& run : shaped_runs) {
		for (const auto& glyph : run.glyphs) {
			if (glyph.cluster < text.size()) {
				uint32_t c = text[glyph.cluster];
				if (c == L'\n' || c == L'\r') {
					text_dimension.Height += line.Height;
					if (text_dimension.Width < line.Width)
						text_dimension.Width = line.Width;
					line.Width = 0;
					line.Height = max_font_height;
					continue;
				}
			}
			line.Width += glyph.x_advance;
		}
	}

	if (text_dimension.Width < line.Width)
		text_dimension.Width = line.Width;

	// Each character has spacing added to it so that the next character will
	// be properly spaced, so we need to subtract character_spacing from the
	// calculated width to get the actual width.
	if (text_dimension.Width > 0)
		text_dimension.Width -= character_spacing;

	return text_dimension;
}

core::dimension2d<u32> CGUITTFont::getTotalDimension(const wchar_t* text) const
{
	return getTotalDimension(core::stringw(text));
}

core::dimension2d<u32> CGUITTFont::getTotalDimension(const core::stringw& text) const
{
	core::dimension2d<u32> text_dimension = getDimension(text);

	if (italic) {
		float slant = 0.2f;
		u32 italic_extra_width = static_cast<u32>(max_font_height * slant);
		text_dimension.Width += italic_extra_width;
	}

	if (bold) {
		u32 bold_extra_width = size * 0.1f;
		text_dimension.Width += bold_extra_width;
	}

	text_dimension.Width += outline * 2;

	return text_dimension;
}

s32 CGUITTFont::getFaceIndexByChar(uint32_t c) const
{
	for (size_t i = 0; i < tt_faces.size(); i++) {
		u32 glyph = FT_Get_Char_Index(tt_faces[i], c);

#ifdef __APPLE__
		// System faces are chosen by pickSystemFace
		if (system_face_scripts.count(i))
			continue;
#endif
		if (glyph != 0)
			return i;
	}

#ifdef __APPLE__
	return const_cast<CGUITTFont *>(this)->pickSystemFace(c);
#else
	return -1;
#endif
}

#ifdef __APPLE__
//! Picks a system face that has c and that the system uses for its script, asked once per face
//! and script. Punctuation, symbols and marks take the first face that has them
s32 CGUITTFont::pickSystemFace(uint32_t c)
{
	hb_script_t script = scriptOf(c);
	s32 refused = -1;
	for (auto &[index, scripts] : system_face_scripts) {
		if (!FT_Get_Char_Index(tt_faces[index], c))
			continue;
		if (script == HB_SCRIPT_COMMON)
			return index;
		if (auto shows = scripts.find(script); shows != scripts.end()) {
			if (shows->second)
				return index;
			if (refused < 0)
				refused = index;
			continue;
		}
		s32 picked = loadSystemFace(c);
		if (picked < 0)
			return index;
		scripts.try_emplace(script, (size_t)picked == index);
		return picked;
	}

	// A face the system didn't choose is still better than an empty box
	s32 index = loadSystemFace(c);
	return index >= 0 ? index : refused;
}

//! The system face named key, opened by open the first time; -1 if it lacks c
s32 CGUITTFont::addSystemFace(uint32_t c, const std::string &key_utf8,
		const std::function<FT_Face()> &open)
{
	io::path key = key_utf8.c_str();
	if (system_face_unreadable.count(key_utf8))
		return -1;

	hb_script_t script = scriptOf(c);
	SGUITTFace *face = nullptr;
	if (auto node = c_faces.find(key); node != c_faces.end()) {
		face = node->second;
		// Already loaded for another script, use it for this one too, unless the system chose
		// another face for this script before
		if (auto loaded = std::find(tt_faces.begin(), tt_faces.end(), face->face);
				loaded != tt_faces.end()) {
			size_t index = loaded - tt_faces.begin();
			if (!FT_Get_Char_Index(*loaded, c))
				return -1;
			system_face_scripts[index].try_emplace(script, true);
			return index;
		}
		face->grab();
	} else if (FT_Face ft_face = open()) {
		face = new SGUITTFace();
		face->face = ft_face;
		c_faces.emplace(key, face);
	} else {
		system_face_unreadable.insert(key_utf8);
		return -1;
	}

	if (!FT_Get_Char_Index(face->face, c)) {
		if (face->drop())
			c_faces.erase(key);
		return -1;
	}

	shaped_stale = true;
	filenames.push_back(key);
	tt_faces.push_back(face->face);
	system_face_scripts[tt_faces.size() - 1].try_emplace(script, true);
	// Emoji sizes for a color face the system found
	if (!color_emoji_target_height) {
		FT_Set_Pixel_Sizes(tt_faces[0], 0, size);
		calculateColorEmojiParams(face->face);
	}
	return tt_faces.size() - 1;
}

s32 CGUITTFont::loadSystemFace(uint32_t c)
{
	hb_unicode_general_category_t category =
			hb_unicode_general_category(hb_unicode_funcs_get_default(), c);
	if (category == HB_UNICODE_GENERAL_CATEGORY_CONTROL ||
			category == HB_UNICODE_GENERAL_CATEGORY_UNASSIGNED ||
			category == HB_UNICODE_GENERAL_CATEGORY_PRIVATE_USE ||
			category == HB_UNICODE_GENERAL_CATEGORY_SURROGATE)
		return -1;

	return *system_face_answers.lookupCache(c);
}

s32 CGUITTFont::querySystemFace(uint32_t c)
{
	// The language of the current translation
	std::string language = gettext("LANG_CODE");
	if (language == "LANG_CODE")
		language = "";
	std::replace(language.begin(), language.end(), '_', '-');

	s32 index = -1;
	// Core Text's first choice, then its fallback list
	for (bool fallbacks : {false, true}) {
		char *fonts = MultiCraft::getSystemFonts(c, size, language.c_str(), fallbacks);
		std::vector<std::string> keys = str_split(std::string(fonts), '\n');
		free(fonts);

		for (const std::string &key : keys) {
			size_t hash = key.rfind('#');
			if (hash == std::string::npos)
				continue;
			std::string path = key.substr(0, hash), name = key.substr(hash + 1);

			// Find the face Core Text named in the collection. A variable face is opened by its
			// named instance, which FreeType takes in the upper 16 bits of the index
			index = addSystemFace(c, key, [&]() -> FT_Face {
				FT_Long count = 1;
				for (FT_Long i = 0; i < count; i++) {
					FT_Long instances = 0;
					for (FT_Long j = 0; j <= instances; j++) {
						FT_Face face = nullptr;
						if (FT_New_Face(c_library, path.c_str(), (j << 16) | i, &face))
							break;
						count = face->num_faces;
						instances = face->style_flags >> 16;
						const char *ps = FT_Get_Postscript_Name(face);
						if (ps && name == ps)
							return face;
						FT_Done_Face(face);
					}
				}
				return nullptr;
			});
			if (index >= 0)
				return index;
		}
	}
	return index;
}
#endif

void CGUITTFont::setKerningWidth(s32 kerning)
{
	GlobalKerningWidth = kerning;
}

void CGUITTFont::setKerningHeight(s32 kerning)
{
	GlobalKerningHeight = kerning;
}

s32 CGUITTFont::getKerningWidth(const wchar_t* thisLetter, const wchar_t* previousLetter) const
{
	return 0;
}

s32 CGUITTFont::getKerningWidth(const uint32_t thisLetter, const uint32_t previousLetter) const
{
	return 0;
}

s32 CGUITTFont::getKerningHeight() const
{
	return 0;
}

void CGUITTFont::setInvisibleCharacters(const wchar_t *s)
{
	core::stringw us;
	us.append(s);
	Invisible = us;
}

void CGUITTFont::setInvisibleCharacters(const core::stringw& s)
{
	Invisible = s;
}

core::recti CGUITTFont::getCharInk(const uint32_t ch)
{
	core::stringw text;
	text.append(ch);
	std::vector<ShapedRun> shaped = shapeText(text);
	if (shaped.empty() || shaped[0].glyphs.empty())
		return core::recti();
	loadGlyphsForShapedText(shaped);

	// As draw() places it
	const ShapedGlyph &shaped_glyph = shaped[0].glyphs[0];
	const auto it = Glyphs.find(makeGlyphKey(shaped_glyph.face_index, shaped_glyph.glyph_index));
	if (it == Glyphs.end() || !it->second || !it->second->isLoaded)
		return core::recti();
	const SGUITTGlyph *glyph = it->second;
	const core::vector2di corner(glyph->offset.X + shaped_glyph.x_offset,
			font_metrics.ascender / 64 - glyph->offset.Y + shaped_glyph.y_offset);
	return core::recti(corner, glyph->source_rect.getSize());
}

video::IImage* CGUITTFont::createTextureFromChar(const uint32_t& ch)
{
	core::stringw temp_text;
	temp_text.append(ch);

	std::vector<ShapedRun> shaped = shapeText(temp_text);

	if (shaped.empty() || shaped[0].glyphs.empty()) {
		return nullptr;
	}

	loadGlyphsForShapedText(shaped);

	const ShapedGlyph& shaped_glyph = shaped[0].glyphs[0];
	u64 key = makeGlyphKey(shaped_glyph.face_index, shaped_glyph.glyph_index);

	SGUITTGlyph* glyph = Glyphs[key];

	if (!glyph || !glyph->isLoaded) {
		return nullptr; // Glyph not loaded
	}

	CGUITTGlyphPage* page = Glyph_Pages[glyph->glyph_page];

	if (page->dirty)
		page->updateTexture();

	video::ITexture* tex = page->texture;

	// Acquire a read-only lock of the corresponding page texture.
	void* ptr = tex->lock(video::ETLM_READ_ONLY);
	if (!ptr)
		return nullptr;

	video::ECOLOR_FORMAT format = tex->getColorFormat();
	core::dimension2du tex_size = tex->getOriginalSize();
	video::IImage* pageholder = Driver->createImageFromData(format, tex_size, ptr, true, false);

	// Copy the image data out of the page texture.
	core::dimension2du glyph_size(glyph->source_rect.getSize());
	video::IImage* image = Driver->createImage(format, glyph_size);
	pageholder->copyTo(image, core::position2di(0, 0), glyph->source_rect);
	pageholder->drop();

	tex->unlock();

	return image;
}

video::ITexture* CGUITTFont::getPageTextureByIndex(const u32& page_index) const
{
	if (page_index < Glyph_Pages.size())
		return Glyph_Pages[page_index]->texture;
	else
		return 0;
}

void CGUITTFont::createSharedPlane()
{
	/*
		2___3
		|  /|
		| / |	<-- plane mesh is like this, point 2 is (0,0), point 0 is (0, -1)
		|/  |	<-- the texture coords of point 2 is (0,0, point 0 is (0, 1)
		0---1
	*/

	using namespace core;
	using namespace video;
	using namespace scene;
	S3DVertex vertices[4];
	u16 indices[6] = {0,2,3,3,1,0};
	vertices[0] = S3DVertex(vector3df(0,-1,0), vector3df(0,0,-1), SColor(255,255,255,255), vector2df(0,1));
	vertices[1] = S3DVertex(vector3df(1,-1,0), vector3df(0,0,-1), SColor(255,255,255,255), vector2df(1,1));
	vertices[2] = S3DVertex(vector3df(0, 0,0), vector3df(0,0,-1), SColor(255,255,255,255), vector2df(0,0));
	vertices[3] = S3DVertex(vector3df(1, 0,0), vector3df(0,0,-1), SColor(255,255,255,255), vector2df(1,0));

	SMeshBuffer* buf = new SMeshBuffer();
	buf->append(vertices, 4, indices, 6);

	shared_plane_.addMeshBuffer( buf );

	shared_plane_ptr_ = &shared_plane_;
	buf->drop(); //the addMeshBuffer method will grab it, so we can drop this ptr.
}

core::dimension2d<u32> CGUITTFont::getDimensionUntilEndOfLine(const wchar_t* p) const
{
	core::stringw s;
	for (const wchar_t* temp = p; temp && *temp != '\0' && *temp != L'\r' && *temp != L'\n'; ++temp )
		s.append(*temp);

	return getDimension(s.c_str());
}

core::array<scene::ISceneNode*> CGUITTFont::addTextSceneNode(const wchar_t* text, scene::ISceneManager* smgr, scene::ISceneNode* parent, const video::SColor& color, bool center)
{
	using namespace core;
	using namespace video;
	using namespace scene;

	array<scene::ISceneNode*> container;

	if (!Driver || !smgr) return container;
	if (!parent)
		parent = smgr->addEmptySceneNode(smgr->getRootSceneNode(), -1);
	// if you don't specify parent, then we add a empty node attached to the root node
	// this is generally undesirable.

	if (!shared_plane_ptr_) //this points to a static mesh that contains the plane
		createSharedPlane(); //if it's not initialized, we create one.

	core::stringw utext(text);
	std::vector<ShapedRun> shaped_runs = shapeText(utext);
	loadGlyphsForShapedText(shaped_runs);

	dimension2d<s32> text_size(getDimension(text));
	vector3df start_point(0, 0, 0), offset;

	/** NOTICE:
		Because we are considering adding texts into 3D world, all Y axis vectors are inverted.
	**/

	// There's currently no "vertical center" concept when you apply text scene node to the 3D world.
	if (center)
	{
		offset.X = start_point.X = -text_size.Width / 2.f;
		offset.Y = start_point.Y = +text_size.Height / 2.f;
		offset.X += (text_size.Width - getDimensionUntilEndOfLine(text).Width) >> 1;
	}

	// the default font material
	SMaterial mat;
	mat.setFlag(video::EMF_LIGHTING, true);
	mat.setFlag(video::EMF_ZWRITE_ENABLE, false);
	mat.setFlag(video::EMF_NORMALIZE_NORMALS, true);
	mat.ColorMaterial = video::ECM_NONE;
	mat.MaterialType = use_transparency ? video::EMT_TRANSPARENT_ALPHA_CHANNEL : video::EMT_SOLID;
	mat.MaterialTypeParam = 0.01f;
	mat.DiffuseColor = color;

	array<u64> glyph_keys;

	// Process shaped runs
	for (const auto& run : shaped_runs)
	{
		for (const auto& shaped_glyph : run.glyphs)
		{
			// Check for line breaks
			uint32_t currentChar = 0;
			if (shaped_glyph.cluster < utext.size()) {
				currentChar = utext[shaped_glyph.cluster];
			}

			bool lineBreak = false;
			if (currentChar == L'\r')
			{
				lineBreak = true;
			}
			else if (currentChar == (uint32_t)'\n')
			{
				lineBreak = true;
			}

			if (lineBreak)
			{
				offset.Y -= font_metrics.ascender / 64;
				offset.X = start_point.X;
				if (center)
					offset.X += (text_size.Width - getDimensionUntilEndOfLine(text + shaped_glyph.cluster + 1).Width) >> 1;
				continue;
			}

			if (shaped_glyph.glyph_index > 0)
			{
				u64 key = makeGlyphKey(shaped_glyph.face_index, shaped_glyph.glyph_index);
				SGUITTGlyph* glyph = Glyphs[key];

				if (!glyph || !glyph->isLoaded) {
					offset.X += shaped_glyph.x_advance;
					continue;
				}

				glyph_keys.push_back(key);

				// Store glyph size and offset informations.
				u32 texw = glyph->source_rect.getWidth();
				u32 texh = glyph->source_rect.getHeight();
				s32 offx = glyph->offset.X + shaped_glyph.x_offset;
				s32 offy = (font_metrics.ascender / 64) - glyph->offset.Y + shaped_glyph.y_offset;

				vector3df current_pos(offset.X + offx, offset.Y - offy, 0);
				dimension2d<u32> letter_size = dimension2d<u32>(texw, texh);

				// Now we copy planes corresponding to the letter size.
				IMeshManipulator* mani = smgr->getMeshManipulator();
				IMesh* meshcopy = mani->createMeshCopy(shared_plane_ptr_);
				mani->scale(meshcopy, vector3df((f32)letter_size.Width, (f32)letter_size.Height, 1));

				ISceneNode* current_node = smgr->addMeshSceneNode(meshcopy, parent, -1, current_pos);
				meshcopy->drop();

				current_node->getMaterial(0) = mat;
				current_node->setAutomaticCulling(EAC_OFF);
				current_node->setIsDebugObject(true);  //so the picking won't have any effect on individual letter
				//current_node->setDebugDataVisible(EDS_BBOX); //de-comment this when debugging

				container.push_back(current_node);
			}

			offset.X += shaped_glyph.x_advance;
			offset.Y += shaped_glyph.y_advance;
		}
	}

	update_glyph_pages();
	//only after we update the textures can we use the glyph page textures.

	for (u32 i = 0; i < glyph_keys.size(); ++i)
	{
		u64 key = glyph_keys[i];
		SGUITTGlyph* glyph = Glyphs[key];

		if (!glyph)
			continue;

		ITexture* current_tex = Glyph_Pages[glyph->glyph_page]->texture;
		f32 page_texture_size = (f32)current_tex->getSize().Width;
		//Now we calculate the UV position according to the texture size and the source rect.
		//
		//  2___3
		//  |  /|
		//  | / |	<-- plane mesh is like this, point 2 is (0,0), point 0 is (0, -1)
		//  |/  |	<-- the texture coords of point 2 is (0,0, point 0 is (0, 1)
		//  0---1
		//
		f32 u1 = glyph->source_rect.UpperLeftCorner.X / page_texture_size;
		f32 u2 = u1 + (glyph->source_rect.getWidth() / page_texture_size);
		f32 v1 = glyph->source_rect.UpperLeftCorner.Y / page_texture_size;
		f32 v2 = v1 + (glyph->source_rect.getHeight() / page_texture_size);

		//we can be quite sure that this is IMeshSceneNode, because we just added them in the above loop.
		IMeshSceneNode* node = static_cast<IMeshSceneNode*>(container[i]);

		S3DVertex* pv = static_cast<S3DVertex*>(node->getMesh()->getMeshBuffer(0)->getVertices());
		//pv[0].TCoords.Y = pv[1].TCoords.Y = (letter_size.Height - 1) / static_cast<f32>(letter_size.Height);
		//pv[1].TCoords.X = pv[3].TCoords.X = (letter_size.Width - 1)  / static_cast<f32>(letter_size.Width);
		pv[0].TCoords = vector2df(u1, v2);
		pv[1].TCoords = vector2df(u2, v2);
		pv[2].TCoords = vector2df(u1, v1);
		pv[3].TCoords = vector2df(u2, v1);

		container[i]->getMaterial(0).setTexture(0, current_tex);
	}

	return container;
}

} // end namespace gui
} // end namespace irr
