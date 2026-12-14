
#include <scripting/gs2/GS2DrawingPanel.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <Server.h>
#include <scripting/gs2/GS2ServerHost.h>
#include <utilities/Log.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_MAX_DIMENSIONS 8192
#include <stb/stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#include <stb/stb_image_write.h>
#pragma GCC diagnostic pop

namespace preagonal::gs2
{

using gs2vm::lower;
using gs2vm::num;
using gs2vm::text;
using gs2vm::Value;

namespace
{

constexpr int MaxSide = 8192;
constexpr int64_t MaxPixels = 16 * 1024 * 1024;
constexpr uintmax_t MaxFileBytes = 64u * 1024 * 1024;
constexpr size_t CacheBytes = 96u * 1024 * 1024;

struct Image
{
	int w = 0, h = 0;
	std::vector<uint8_t> px;
};
using ImagePtr = std::shared_ptr<const Image>;

struct Cached
{
	std::filesystem::path file;
	std::filesystem::file_time_type time;
	uintmax_t size = 0;
	ImagePtr image;
};
std::vector<Cached> g_cache;
std::unordered_map<std::string, std::filesystem::path> g_written;
uint64_t g_saves = 0;

ImagePtr loadImage(const std::filesystem::path& file)
{
	std::error_code ec;
	const auto time = std::filesystem::last_write_time(file, ec);
	if (ec) return nullptr;
	const auto size = std::filesystem::file_size(file, ec);
	if (ec || size == 0 || size > MaxFileBytes) return nullptr;
	for (auto it = g_cache.begin(); it != g_cache.end(); ++it)
		if (it->file == file && it->time == time && it->size == size)
		{
			std::rotate(it, it + 1, g_cache.end());
			return g_cache.back().image;
		}
	std::erase_if(g_cache, [&](const Cached& c) { return c.file == file; });
	std::ifstream f(file, std::ios::binary);
	if (!f) return nullptr;
	const std::vector<unsigned char> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	int w = 0, h = 0, channels = 0;
	unsigned char* raw = stbi_load_from_memory(data.data(), static_cast<int>(data.size()), &w, &h, &channels, 4);
	if (raw == nullptr) return nullptr;
	auto image = std::make_shared<Image>();
	if (w > 0 && h > 0 && static_cast<int64_t>(w) * h <= MaxPixels)
	{
		image->w = w;
		image->h = h;
		image->px.assign(raw, raw + static_cast<size_t>(w) * h * 4);
	}
	stbi_image_free(raw);
	if (image->px.empty()) return nullptr;
	g_cache.push_back({file, time, size, image});
	size_t total = 0;
	for (const auto& c : g_cache) total += c.image->px.size();
	while (g_cache.size() > 1 && total > CacheBytes)
	{
		total -= g_cache.front().image->px.size();
		g_cache.erase(g_cache.begin());
	}
	return image;
}

std::optional<std::filesystem::path> findImage(GS2ServerHost* host, const std::string& name, const std::string& who)
{
	if (name.empty()) return std::nullopt;
	std::string n = name;
	std::ranges::replace(n, '\\', '/');
	const auto slash = n.rfind('/');
	std::error_code ec;
	if (slash != std::string::npos)
		if (const auto p = host->safePath(n, false, who); p && std::filesystem::is_regular_file(*p, ec)) return p;
	if (const auto it = g_written.find(lower(slash == std::string::npos ? n : n.substr(slash + 1))); it != g_written.end() && std::filesystem::is_regular_file(it->second, ec))
		return it->second;
	if (slash == std::string::npos)
		if (const auto* info = host->server()->getFileSystem().infoi(fs::FileCategory::ALL, n); info != nullptr) return info->file;
	return std::nullopt;
}

int whole(const Value& v)
{
	const double d = num(v);
	if (!(d == d)) return 0;
	return static_cast<int>(std::clamp(d, -1000000.0, 1000000.0));
}

void pngWrite(void* context, void* data, int size)
{
	static_cast<std::string*>(context)->append(static_cast<const char*>(data), static_cast<size_t>(size));
}

struct PanelObject : gs2vm::ThisObject
{
	GS2ServerHost* gs2host = nullptr;
	int w = 0, h = 0;
	bool sized = false;
	bool clear = true;
	std::vector<uint8_t> px;
	std::set<std::string> missing;
	std::unordered_map<std::string, std::filesystem::path> resolved;
	uint64_t resolvedAt = 0;

	std::string objType() const override { return "TDrawingPanel"; }

	static bool isPanelProperty(const std::string& low) { return low == "width" || low == "height" || low == "isclear"; }
	bool has(const std::string& name) override { return isPanelProperty(lower(name)) || ThisObject::has(name); }
	bool isProperty(const std::string& name) override { return isPanelProperty(lower(name)) || ThisObject::isProperty(name); }

	Value get(const std::string& name) override
	{
		const auto low = lower(name);
		if (low == "width") return Value(w);
		if (low == "height") return Value(h);
		if (low == "isclear") return Value::boolean(clear);
		return ThisObject::get(name);
	}

	void set(const std::string& name, const Value& value) override
	{
		if (isPanelProperty(lower(name))) return;
		ThisObject::set(name, value);
	}

	void resize(int nw, int nh)
	{
		nw = std::clamp(nw, 0, MaxSide);
		nh = std::clamp(nh, 0, MaxSide);
		if (static_cast<int64_t>(nw) * nh > MaxPixels) nh = static_cast<int>(MaxPixels / std::max(nw, 1));
		if (nw == w && nh == h) return;
		std::vector<uint8_t> next(static_cast<size_t>(nw) * nh * 4, 0);
		const int cw = std::min(w, nw), ch = std::min(h, nh);
		for (int y = 0; y < ch; ++y)
			std::memcpy(&next[static_cast<size_t>(y) * nw * 4], &px[static_cast<size_t>(y) * w * 4], static_cast<size_t>(cw) * 4);
		px = std::move(next);
		w = nw;
		h = nh;
	}

	void growTo(int right, int bottom)
	{
		if (!sized && (right > w || bottom > h)) resize(std::max(w, right), std::max(h, bottom));
	}

	ImagePtr source(gs2vm::Thread& th, const std::string& name)
	{
		const std::string who = th.instance ? th.instance->who : std::string{};
		if (resolvedAt != g_saves) { resolved.clear(); resolvedAt = g_saves; }
		if (const auto it = resolved.find(name); it != resolved.end())
		{
			if (auto image = loadImage(it->second); image) return image;
			resolved.erase(it);
		}
		if (const auto file = findImage(gs2host, name, who); file)
			if (auto image = loadImage(*file); image)
			{
				if (resolved.size() < 256) resolved[name] = *file;
				return image;
			}
		if (missing.size() < 64 && missing.insert(lower(name)).second)
			log::printLine(log::script, "GS2 server script '{}': TDrawingPanel: the image '{}' was not found or could not be read", who, name);
		return nullptr;
	}

	static void over(uint8_t* d, const uint8_t* s)
	{
		const unsigned sa = s[3];
		if (sa == 0) return;
		if (sa == 255 || d[3] == 0) { std::memcpy(d, s, 4); return; }
		const unsigned da = d[3] * (255 - sa) / 255;
		const unsigned a = sa + da;
		for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>((s[c] * sa + d[c] * da) / a);
		d[3] = static_cast<uint8_t>(a);
	}

	void draw(const Image& img, int dx, int dy, int sx, int sy, int sw, int sh)
	{
		if (sx < 0) { dx -= sx; sw += sx; sx = 0; }
		if (sy < 0) { dy -= sy; sh += sy; sy = 0; }
		sw = std::min(sw, img.w - sx);
		sh = std::min(sh, img.h - sy);
		if (sw <= 0 || sh <= 0) return;
		growTo(dx + sw, dy + sh);
		const int x0 = std::max(dx, 0), y0 = std::max(dy, 0), x1 = std::min(dx + sw, w), y1 = std::min(dy + sh, h);
		for (int y = y0; y < y1; ++y)
		{
			const uint8_t* s = &img.px[(static_cast<size_t>(sy + y - dy) * img.w + (sx + x0 - dx)) * 4];
			uint8_t* d = &px[(static_cast<size_t>(y) * w + x0) * 4];
			for (int x = x0; x < x1; ++x, s += 4, d += 4) over(d, s);
		}
		if (x1 > x0 && y1 > y0) clear = false;
	}

	void drawStretched(const Image& img, int dx, int dy, int dw, int dh, int sx, int sy, int sw, int sh)
	{
		if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0) return;
		growTo(dx + dw, dy + dh);
		const int x0 = std::max(dx, 0), y0 = std::max(dy, 0), x1 = std::min(dx + dw, w), y1 = std::min(dy + dh, h);
		for (int y = y0; y < y1; ++y)
		{
			const int j = y - dy;
			const int sy0 = sy + static_cast<int>(static_cast<int64_t>(j) * sh / dh);
			const int sy1 = std::max(sy0 + 1, sy + static_cast<int>(static_cast<int64_t>(j + 1) * sh / dh));
			for (int x = x0; x < x1; ++x)
			{
				const int i = x - dx;
				const int sx0 = sx + static_cast<int>(static_cast<int64_t>(i) * sw / dw);
				const int sx1 = std::max(sx0 + 1, sx + static_cast<int>(static_cast<int64_t>(i + 1) * sw / dw));
				uint64_t sum[3] = {0, 0, 0}, alpha = 0;
				unsigned count = 0;
				for (int yy = sy0; yy < sy1; ++yy)
					for (int xx = sx0; xx < sx1; ++xx, ++count)
					{
						if (xx < 0 || yy < 0 || xx >= img.w || yy >= img.h) continue;
						const uint8_t* s = &img.px[(static_cast<size_t>(yy) * img.w + xx) * 4];
						for (int c = 0; c < 3; ++c) sum[c] += static_cast<uint64_t>(s[c]) * s[3];
						alpha += s[3];
					}
				if (alpha == 0 || count == 0) continue;
				const uint8_t s[4] = {static_cast<uint8_t>(sum[0] / alpha), static_cast<uint8_t>(sum[1] / alpha), static_cast<uint8_t>(sum[2] / alpha),
					static_cast<uint8_t>(alpha / count)};
				over(&px[(static_cast<size_t>(y) * w + x) * 4], s);
			}
		}
		if (x1 > x0 && y1 > y0) clear = false;
	}

	bool mask(const Image& img, int dx, int dy, const std::string& mode)
	{
		const bool add = mode == "add";
		if (!add && mode != "multiply") return false;
		const int x0 = std::max(dx, 0), y0 = std::max(dy, 0), x1 = std::min(dx + img.w, w), y1 = std::min(dy + img.h, h);
		for (int y = y0; y < y1; ++y)
		{
			const uint8_t* s = &img.px[(static_cast<size_t>(y - dy) * img.w + (x0 - dx)) * 4];
			uint8_t* d = &px[(static_cast<size_t>(y) * w + x0) * 4];
			for (int x = x0; x < x1; ++x, s += 4, d += 4)
				for (int c = 0; c < 3; ++c)
				{
					const unsigned full = add ? std::min(255u, static_cast<unsigned>(d[c]) + s[c]) : static_cast<unsigned>(d[c]) * s[c] / 255;
					d[c] = static_cast<uint8_t>((full * s[3] + d[c] * (255u - s[3])) / 255);
				}
		}
		return true;
	}

	void clearRect(int x, int y, int cw, int ch)
	{
		const int x0 = std::max(x, 0), y0 = std::max(y, 0), x1 = std::min(x + cw, w), y1 = std::min(y + ch, h);
		for (int yy = y0; yy < y1; ++yy)
			if (x1 > x0) std::memset(&px[(static_cast<size_t>(yy) * w + x0) * 4], 0, static_cast<size_t>(x1 - x0) * 4);
	}

	bool save(gs2vm::Thread& th, const std::string& path, int depth)
	{
		const std::string who = th.instance ? th.instance->who : std::string{};
		std::string p = path;
		std::ranges::replace(p, '\\', '/');
		if (lower(std::filesystem::path(p).extension().string()) != ".png")
		{
			if (th.instance) gs2host->unknown(*th.instance, std::format("TDrawingPanel saving '{}' (only .png files are written)", path));
			return false;
		}
		const auto file = gs2host->safePath(p, true, who);
		if (!file)
		{
			if (th.instance) gs2host->unknown(*th.instance, std::format("writing '{}' (outside the allowed folders)", path));
			return false;
		}
		if (w <= 0 || h <= 0) return false;
		std::string png;
		int ok = 0;
		stbi_write_force_png_filter = 0;
		if (depth >= 32) ok = stbi_write_png_to_func(pngWrite, &png, w, h, 4, px.data(), w * 4);
		else
		{
			std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
			for (size_t i = 0, n = static_cast<size_t>(w) * h; i < n; ++i) std::memcpy(&rgb[i * 3], &px[i * 4], 3);
			ok = stbi_write_png_to_func(pngWrite, &png, w, h, 3, rgb.data(), w * 3);
		}
		if (!ok || png.empty()) return false;
		std::error_code ec;
		std::filesystem::create_directories(file->parent_path(), ec);
		auto part = *file;
		part += ".part";
		{
			std::ofstream f(part, std::ios::binary | std::ios::trunc);
			if (!f) return false;
			f.write(png.data(), static_cast<std::streamsize>(png.size()));
			if (!f) return false;
		}
		std::filesystem::rename(part, *file, ec);
		if (ec) { std::filesystem::remove(part, ec); return false; }
		std::erase_if(g_cache, [&](const Cached& c) { return c.file == *file; });
		g_written[lower(file->filename().string())] = *file;
		++g_saves;
		return true;
	}

	bool call(gs2vm::Thread& th, const std::string& name, std::vector<Value>& args, Value& out) override
	{
		const auto low = lower(name);
		auto arg = [&](size_t i) { return i < args.size() ? args[i] : Value{}; };
		out = {};
		if (low == "setsize")
		{
			sized = true;
			resize(whole(arg(0)), whole(arg(1)));
			return true;
		}
		if (low == "clearall")
		{
			std::ranges::fill(px, 0);
			clear = true;
			return true;
		}
		if (low == "clearrectangle") { clearRect(whole(arg(0)), whole(arg(1)), whole(arg(2)), whole(arg(3))); return true; }
		if (low == "drawimage")
		{
			if (const auto img = source(th, text(arg(2))); img) draw(*img, whole(arg(0)), whole(arg(1)), 0, 0, img->w, img->h);
			return true;
		}
		if (low == "drawimagerectangle")
		{
			if (const auto img = source(th, text(arg(2))); img)
				draw(*img, whole(arg(0)), whole(arg(1)), whole(arg(3)), whole(arg(4)), whole(arg(5)), whole(arg(6)));
			return true;
		}
		if (low == "drawimagestretched")
		{
			if (const auto img = source(th, text(arg(4))); img)
				drawStretched(*img, whole(arg(0)), whole(arg(1)), whole(arg(2)), whole(arg(3)), whole(arg(5)), whole(arg(6)), whole(arg(7)), whole(arg(8)));
			return true;
		}
		if (low == "maskimage")
		{
			const auto img = source(th, text(arg(2)));
			out = Value::boolean(img && mask(*img, whole(arg(0)), whole(arg(1)), lower(text(arg(3)))));
			return true;
		}
		if (low == "saveimage") { save(th, text(arg(0)), 32); return true; }
		if (low == "saveimage2") { save(th, text(arg(0)), whole(arg(1))); return true; }
		return ThisObject::call(th, name, args, out);
	}
};

}

gs2vm::ObjectPtr makeDrawingPanel(GS2ServerHost* host, const std::vector<Value>& args)
{
	auto panel = std::make_shared<PanelObject>();
	panel->gs2host = host;
	panel->host = host;
	panel->type = "TDrawingPanel";
	if (!args.empty() && !args[0].isNull())
	{
		panel->staticName = text(args[0]);
		panel->DictObject::set("name", args[0]);
	}
	return panel;
}

void drawingPanelDestroyed(gs2vm::Object* obj)
{
	if (auto* panel = dynamic_cast<PanelObject*>(obj); panel)
	{
		panel->px = {};
		panel->w = panel->h = 0;
		panel->clear = true;
	}
}

}
