
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <format>
#include <ranges>

#include <BabyDI.h>
#include <Server.h>
#include <level/Level.h>
#include <npcserver/NPCServer.h>
#include <object/NPC.h>
#include <object/Player.h>
#include <object/Weapon.h>
#include <player/PlayerClient.h>
#include <scripting/Script.h>
#include <scripting/ScriptClass.h>
#include <scripting/gs1/ScriptEngineGS1.h>
#include <scripting/gs2/GS2ServerHost.h>
#include <scripting/gs2/GS2DrawingPanel.h>
#include <scripting/gs2/GS2Socket.h>
#ifdef __linux__
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif
#include <utilities/ImageSize.h>
#include <scripting/gs2/ScriptEngineGS2.h>
#include <utilities/Log.h>
#include <utilities/StringUtils.h>

namespace preagonal::gs2
{

using gs2vm::Value;
using gs2vm::ObjectPtr;
using gs2vm::Thread;
using gs2vm::num;
using gs2vm::text;
using gs2vm::lower;
using gs2vm::makeArray;

namespace
{
Value arg(const std::vector<Value>& a, size_t i) { return i < a.size() ? a[i] : Value{}; }

Value fromAny(const std::any& a)
{
	if (const auto* s = std::any_cast<std::string>(&a)) return Value(*s);
	if (const auto* s = std::any_cast<std::string_view>(&a)) return Value(std::string{*s});
	if (const auto* s = std::any_cast<const char*>(&a)) return Value(std::string{*s});
	if (const auto* d = std::any_cast<double>(&a)) return Value(*d);
	if (const auto* f = std::any_cast<float>(&a)) return Value(static_cast<double>(*f));
	if (const auto* i = std::any_cast<int>(&a)) return Value(static_cast<double>(*i));
	if (const auto* b = std::any_cast<bool>(&a)) return Value::boolean(*b);
	return {};
}

std::string guildOf(const std::string& nick)
{
	const auto open = nick.rfind('(');
	const auto close = nick.rfind(')');
	if (open == std::string::npos || close == std::string::npos || close < open) return {};
	return nick.substr(open + 1, close - open - 1);
}

GS2ServerHost* g_host = nullptr;
bool scriptBuiltinFwd(gs2vm::Instance* inst, Thread& th, const std::string& low, std::vector<Value>& args, Value& out);
void setImageWithShape(const NPCPtr& npc, const std::string& image);
std::pair<uint16_t, uint16_t> imageSize(const std::string& name);

template<PlayerProp P, typename... A>
void setPlayerProp(const PlayerPtr& p, A... values)
{
	auto results = p->setPropWith<P>(SetBy::SERVER, values...);
	results.resultFlags = props::SetResults::sendToAll;
	p->sendPropsFromResults(results);
}

constexpr std::array<NPCProp, 30> npcGaniAttrProps{NPCProp::GATTRIB1, NPCProp::GATTRIB2, NPCProp::GATTRIB3, NPCProp::GATTRIB4, NPCProp::GATTRIB5, NPCProp::GATTRIB6, NPCProp::GATTRIB7, NPCProp::GATTRIB8, NPCProp::GATTRIB9, NPCProp::GATTRIB10, NPCProp::GATTRIB11, NPCProp::GATTRIB12, NPCProp::GATTRIB13, NPCProp::GATTRIB14, NPCProp::GATTRIB15, NPCProp::GATTRIB16, NPCProp::GATTRIB17, NPCProp::GATTRIB18, NPCProp::GATTRIB19, NPCProp::GATTRIB20, NPCProp::GATTRIB21, NPCProp::GATTRIB22, NPCProp::GATTRIB23, NPCProp::GATTRIB24, NPCProp::GATTRIB25, NPCProp::GATTRIB26, NPCProp::GATTRIB27, NPCProp::GATTRIB28, NPCProp::GATTRIB29, NPCProp::GATTRIB30};
constexpr std::array<PlayerProp, 30> playerGaniAttrProps{PlayerProp::GATTRIB1, PlayerProp::GATTRIB2, PlayerProp::GATTRIB3, PlayerProp::GATTRIB4, PlayerProp::GATTRIB5, PlayerProp::GATTRIB6, PlayerProp::GATTRIB7, PlayerProp::GATTRIB8, PlayerProp::GATTRIB9, PlayerProp::GATTRIB10, PlayerProp::GATTRIB11, PlayerProp::GATTRIB12, PlayerProp::GATTRIB13, PlayerProp::GATTRIB14, PlayerProp::GATTRIB15, PlayerProp::GATTRIB16, PlayerProp::GATTRIB17, PlayerProp::GATTRIB18, PlayerProp::GATTRIB19, PlayerProp::GATTRIB20, PlayerProp::GATTRIB21, PlayerProp::GATTRIB22, PlayerProp::GATTRIB23, PlayerProp::GATTRIB24, PlayerProp::GATTRIB25, PlayerProp::GATTRIB26, PlayerProp::GATTRIB27, PlayerProp::GATTRIB28, PlayerProp::GATTRIB29, PlayerProp::GATTRIB30};
template<size_t... I>
void setNpcGaniAttr(const NPCPtr& np, size_t i, const std::string& s, std::index_sequence<I...>)
{
	((i == I ? (void)np->setPropWith<npcGaniAttrProps[I]>(SetBy::SERVER, s) : (void)0), ...);
}
template<size_t... I>
void setPlayerGaniAttr(const PlayerPtr& p, size_t i, const std::string& s, std::index_sequence<I...>)
{
	((i == I ? (void)setPlayerProp<playerGaniAttrProps[I]>(p, s) : (void)0), ...);
}
}


struct FlagsObject : gs2vm::Object
{
	std::string prefix;
	std::optional<PlayerID> player;

	FlagsObject(std::string p, std::optional<PlayerID> pl) : prefix(std::move(p)), player(pl) {}
	std::string objType() const override { return "TFlags"; }

	std::optional<std::string> read(const std::string& name)
	{
		auto* server = g_host->server();
		const auto flag = prefix + name;
		if (!player) return server->getFlag(flag);
		const auto p = server->getPlayer(*player);
		if (!p) return std::nullopt;
		if (const auto v = p->account.variables.get(flag).lock(); v != nullptr)
		{
			if (auto s = v->get<std::string>(); s.has_value()) return s;
			if (auto d = v->get<double>(); d.has_value()) return gs2vm::numText(*d);
			return std::string{"1"};
		}
		return std::nullopt;
	}
	bool has(const std::string& name) override { return true; }
	Value get(const std::string& name) override
	{
		auto v = read(name);
		if (!v) return {};
		return Value(*v);
	}
	static std::string joinPath(const std::vector<std::string>& path)
	{
		std::string out;
		for (const auto& p : path) { if (!out.empty()) out += '.'; out += p; }
		return out;
	}
	bool getPath(const std::vector<std::string>& path, Value& out) override
	{
		auto v = read(joinPath(path));
		out = v ? Value(*v) : Value{};
		return true;
	}
	bool setPath(const std::vector<std::string>& path, const Value& value) override
	{
		set(joinPath(path), value);
		return true;
	}
	void set(const std::string& name, const Value& value) override
	{
		auto* server = g_host->server();
		const auto flag = prefix + name;
		const auto t = text(value);
		if (!player)
		{
			if (t.empty()) server->deleteFlag(flag);
			else server->setFlag(flag, t);
			return;
		}
		if (const auto p = server->getPlayer(*player); p)
		{
			if (t.empty()) p->deleteFlag(flag, SetBy::SERVER);
			else p->setFlag(flag, t, SetBy::SERVER);
		}
	}
};

struct ServerOptionsObject : gs2vm::Object
{
	std::string objType() const override { return "TServerOptions"; }
	bool has(const std::string& name) override { return true; }
	Value get(const std::string& name) override
	{
		auto v = g_host->server()->getSettings().get<std::string>(lower(name));
		return v ? Value(*v) : Value{};
	}
};

static PlayerPtr currentPlayer(Thread& th);
static NPCPtr currentNPC(Thread& th);
static double scriptTile(const LevelPtr& lv, const Character& c, bool xAxis);
static void setNpcScriptTile(const NPCPtr& np, bool xAxis, double tile);

struct LevelObject : gs2vm::Object
{
	std::string name;
	explicit LevelObject(std::string n) : name(std::move(n)) {}
	std::string objType() const override { return "TServerLevel"; }
	std::string str() override { return name; }
	std::string identity() override { return "l:" + lower(name); }
	LevelPtr level() const { return g_host->server()->getLoadedLevelNoHint(name); }
	bool has(const std::string& n) override
	{
		static const std::set<std::string> props{"name", "players", "npcs", "playerscount", "npcscount", "isnopkzone", "issparringzone"};
		return props.contains(lower(n));
	}
	Value get(const std::string& n) override
	{
		const auto low = lower(n);
		if (low == "name") return Value(name);
		const auto lv = level();
		if (!lv) return {};
		if (low == "players" || low == "playerscount")
		{
			std::vector<Value> out;
			for (const auto id : lv->getPlayers()) out.push_back(g_host->playerValue(id));
			if (low == "playerscount") return Value(out.size());
			return Value(makeArray(std::move(out)));
		}
		if (low == "npcs" || low == "npcscount")
		{
			std::vector<Value> out;
			for (const auto id : lv->getNPCs()) out.push_back(g_host->npcValue(id));
			if (low == "npcscount") return Value(out.size());
			return Value(makeArray(std::move(out)));
		}
		return {};
	}
	bool call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out) override
	{
		if (lower(name) == "getmappartfile")
		{
			out = Value(std::string{});
			const auto lv = level();
			if (!lv) return true;
			const double x = num(args.size() > 0 ? args[0] : Value{}), y = num(args.size() > 1 ? args[1] : Value{});
			const int dx = static_cast<int>(std::floor(x / 64.0)), dy = static_cast<int>(std::floor(y / 64.0));
			if (lv->isGmap())
			{
				if (x >= 0 && y >= 0)
				{
					const auto part = lv->getLevelNameAtPosition(toPixelPosition(TilePosition{static_cast<float>(x), static_cast<float>(y)}));
					if (part != lv->levelName) out = Value(std::string{part});
				}
			}
			else if (const auto map = lv->getMap(); map)
			{
				if (const auto pos = map->getLevelPosition(lv->levelName); pos)
					out = Value(map->getLevelNameAt(pos->x() + dx, pos->y() + dy));
			}
			else if (dx == 0 && dy == 0)
				out = Value(lv->levelName);
			return true;
		}
		if (lower(name) != "putnpc2") return false;
		out = {};
		const auto lv = level();
		if (!lv) return true;
		std::string body{string::trim(text(args.size() > 2 ? args[2] : Value{}))};
		if (body.size() >= 2 && body.front() == '{' && body.back() == '}') body = body.substr(1, body.size() - 2);
		if (body.find("//#CLIENTSIDE") == std::string::npos) body += "\n//#CLIENTSIDE\n";
		const float x = static_cast<float>(num(args.size() > 0 ? args[0] : Value{})), y = static_cast<float>(num(args.size() > 1 ? args[1] : Value{}));
		if (const auto npc = g_host->server()->getNPCServer()->addNPC({}, body, lv, TilePosition{x, y}); npc)
		{
			out = g_host->npcValue(npc->id);
			g_host->sendAfterCreated(npc->id);
		}
		if (std::getenv("GS2_DEBUG") != nullptr) log::printLine(log::script, "GS2 debug: putnpc2 in {} at {},{} by {} -> {}", lv->levelName, x, y, th.event, text(out));
		return true;
	}
};

static PlayerPtr anyPlayer(const Server* server, PlayerID id)
{
	if (auto p = server->getPlayer(id); p) return p;
	if (const auto npcServer = server->getNPCServer(); npcServer) return npcServer->getDeletedPlayer(id);
	return nullptr;
}

struct PlayerObject : gs2vm::Object
{
	PlayerID id;
	explicit PlayerObject(PlayerID i) : id(i) {}
	std::string objType() const override { return "TServerPlayer"; }
	bool withKeepsThis() const override { return true; }
	std::string identity() override { return std::format("p:{}", id); }
	PlayerPtr player() const { return anyPlayer(g_host->server(), id); }
	std::string str() override
	{
		const auto p = player();
		return p ? p->account.name : std::string{};
	}
	bool has(const std::string& n) override
	{
		static const std::set<std::string> props{"account", "nick", "nickname", "chat", "x", "y", "level", "levelname", "dir", "ani", "head", "headimg", "body",
			"bodyimg", "sword", "shield", "horseimg", "colors", "hearts", "hp", "maxhp", "fullhearts", "rupees", "gralats", "bombs", "darts", "arrows", "id", "guild",
			"clientr", "client", "attr", "kills", "deaths", "onlinetime", "isclient", "mp", "ap", "weapons", "communityname", "name",
			"adminlevel", "isrc", "isstaff", "levelname"};
		if (props.contains(lower(n))) return true;
		auto vars = g_host->playerVars(id, false);
		return vars && vars->has(n);
	}
	Value get(const std::string& n) override
	{
		const auto p = player();
		if (!p) return {};
		const auto low = lower(n);
		auto& c = p->account.character;
		if (low == "account" || low == "communityname" || low == "name") return Value(p->account.name);
		if (low == "nick" || low == "nickname") return Value(c.nickName);
		if (low == "chat") return Value(c.chatMessage);
		if (low == "x") return Value(scriptTile(p->getLevel(), c, true));
		if (low == "y") return Value(scriptTile(p->getLevel(), c, false));
		if (low == "level") return g_host->levelValue(p->getLevelName());
		if (low == "levelname") return Value(p->getLevelName());
		if (low == "dir") return Value(static_cast<double>(c.direction));
		if (low == "ani") return Value(c.gani);
		if (low == "head" || low == "headimg") return Value(c.headImage);
		if (low == "body" || low == "bodyimg") return Value(c.bodyImage);
		if (low == "sword") return Value(c.swordImage);
		if (low == "shield") return Value(c.shieldImage);
		if (low == "horseimg") return Value(c.horseImage);
		if (low == "colors")
		{
			std::vector<Value> out;
			for (size_t i = 0; i < 5; ++i) out.emplace_back(static_cast<double>(c.colors[i]));
			return Value(makeArray(std::move(out)));
		}
		if (low == "hearts" || low == "hp") return Value(static_cast<double>(c.hitpointsInHalves) / 2.0);
		if (low == "maxhp" || low == "fullhearts") return Value(static_cast<double>(p->account.maxHitpoints));
		if (low == "rupees" || low == "gralats") return Value(static_cast<double>(c.gralats));
		if (low == "bombs") return Value(static_cast<double>(c.bombs));
		if (low == "darts" || low == "arrows") return Value(static_cast<double>(c.arrows));
		if (low == "mp") return Value(static_cast<double>(c.mp));
		if (low == "ap") return Value(static_cast<double>(c.ap));
		if (low == "id") return Value(static_cast<double>(p->getId()));
		if (low == "guild") return Value(guildOf(c.nickName));
		if (low == "kills") return Value(static_cast<double>(p->account.kills));
		if (low == "deaths") return Value(static_cast<double>(p->account.deaths));
		if (low == "onlinetime") return Value(static_cast<double>(p->account.onlineSeconds));
		if (low == "isclient") return Value::boolean(p->isClient());
		if (low == "isrc") return Value::boolean(p->isRC());
		if (low == "isstaff") return Value::boolean(p->isStaff());
		if (low == "adminlevel") return Value(p->isStaff() ? 1.0 : 0.0);
		if (low == "clientr") return Value(ObjectPtr{std::make_shared<FlagsObject>("clientr.", id)});
		if (low == "client") return Value(ObjectPtr{std::make_shared<FlagsObject>("client.", id)});
		if (low == "attr")
		{
			std::vector<Value> out{Value(std::string{})};
			for (const auto& a : c.ganiAttributes) out.emplace_back(a);
			return Value(makeArray(std::move(out)));
		}
		if (low == "weapons")
		{
			std::vector<Value> out;
			for (const auto& w : p->account.weapons) out.push_back(g_host->weaponValue(w));
			return Value(makeArray(std::move(out)));
		}
		if (auto vars = g_host->playerVars(id, false); vars) return vars->get(n);
		return {};
	}
	void set(const std::string& n, const Value& v) override
	{
		const auto p = player();
		if (!p) return;
		const auto low = lower(n);
		if (low == "chat") setPlayerProp<PlayerProp::MESSAGE>(p, text(v));
		else if (low == "nick" || low == "nickname") setPlayerProp<PlayerProp::NICKNAME>(p, text(v));
		else if (low == "guild")
		{
			std::string nick = p->account.character.nickName;
			if (const auto open = nick.rfind(" ("); open != std::string::npos && nick.ends_with(')')) nick.resize(open);
			else if (const auto open2 = nick.rfind('('); open2 != std::string::npos && nick.ends_with(')')) nick.resize(open2);
			while (!nick.empty() && nick.back() == ' ') nick.pop_back();
			const auto g = text(v);
			setPlayerProp<PlayerProp::NICKNAME>(p, g.empty() ? nick : nick + " (" + g + ")");
		}
		else if (low == "ani") setPlayerProp<PlayerProp::GANI>(p, text(v));
		else if (low == "head" || low == "headimg") setPlayerProp<PlayerProp::HEADIMAGE>(p, text(v));
		else if (low == "body" || low == "bodyimg") setPlayerProp<PlayerProp::BODYIMAGE>(p, text(v));
		else if (low == "x" || low == "y")
		{
			if (const auto lv = p->getLevel(); lv && lv->isGmap())
			{
				auto pos = p->account.character.getGlobalPosition();
				const auto px = static_cast<int32_t>(std::clamp(num(v) * 16.0, -2000000.0, 2000000.0));
				(low == "x" ? pos.x() : pos.y()) = px;
				p->warp(p->getLevelName(), pos);
			}
			else
			{
				auto pos = p->account.character.getLocalPosition();
				const auto px = static_cast<int16_t>(std::clamp(num(v) * 16.0, -32000.0, 32000.0));
				LocalPixelPosition np{low == "x" ? px : pos.x(), low == "y" ? px : pos.y(), 0};
				p->warp(p->getLevelName(), np);
			}
		}
		else if (low == "colors" && v.isArr())
		{
			auto colors = p->account.character.colors;
			for (size_t i = 0; i < 5 && i < v.arr()->items.size(); ++i)
			{
				const auto& x = v.arr()->items[i];
				if (x.isStr())
				{
					const auto name = lower(x.strRaw());
					if (auto it = std::ranges::find(gs1::colorNames, name); it != gs1::colorNames.end())
						colors[i] = static_cast<uint8_t>(std::distance(gs1::colorNames.begin(), it));
				}
				else colors[i] = static_cast<uint8_t>(std::clamp(num(x), 0.0, 255.0));
			}
			setPlayerProp<PlayerProp::COLORS>(p, colors);
		}
		else if (low == "horseimg") setPlayerProp<PlayerProp::HORSEIMAGE>(p, text(v));
		else if (low == "attr" && v.isArr())
		{
			for (size_t i = 1; i <= 30 && i < v.arr()->items.size(); ++i)
				if (const auto s = text(v.arr()->items[i]); s != p->account.character.ganiAttributes[i - 1])
					setPlayerGaniAttr(p, i - 1, s, std::make_index_sequence<30>{});
		}
		else if (!isProperty(n))
			g_host->playerVars(id, true)->set(n, v);
	}
	bool isProperty(const std::string& n) override
	{
		auto vars = g_host->playerVars(id, false);
		return has(n) && !(vars && vars->has(n));
	}
	bool storesVariables() override { return true; }
	gs2vm::Instance* scriptInstance() override { return g_host->playerInstance(id, false); }
	bool call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out) override;
};

struct NPCObject : gs2vm::Object
{
	NPCID id;
	explicit NPCObject(NPCID i) : id(i) {}
	std::string objType() const override { return "TServerNPC"; }
	std::string identity() override { return std::format("n:{}", id); }
	NPCPtr npc() const { return g_host->server()->getNPC(id); }
	std::string str() override
	{
		const auto n = npc();
		if (!n) return {};
		return n->name.empty() ? std::format("npc{}", n->id) : n->name;
	}
	gs2vm::Instance* scriptInstance() override { return g_host->instanceOf(source::FromNPC(id)); }
	bool has(const std::string& n) override
	{
		static const std::set<std::string> props{"x", "y", "name", "id", "image", "chat", "message", "ani", "dir", "nick", "head", "body", "level",
			"visible", "colors", "attr", "headimg", "bodyimg", "shield", "shieldimg", "shieldpower", "sword", "swordimg", "swordpower", "width", "height"};
		if (isProperty(n)) return true;
		auto* inst = scriptInstance();
		return inst && inst->self->hasLow(lower(n));
	}
	bool isProperty(const std::string& n) override
	{
		static const std::set<std::string> props{"x", "y", "name", "id", "image", "chat", "message", "ani", "dir", "nick", "head", "body", "level",
			"visible", "colors", "attr", "headimg", "bodyimg", "shield", "shieldimg", "shieldpower", "sword", "swordimg", "swordpower", "width", "height"};
		return props.contains(lower(n));
	}
	Value get(const std::string& n) override
	{
		const auto np = npc();
		if (!np) return {};
		const auto low = lower(n);
		auto& c = np->character;
		if (low == "x") return Value(scriptTile(np->getLevel(), c, true));
		if (low == "y") return Value(scriptTile(np->getLevel(), c, false));
		if (low == "name") return Value(np->name);
		if (low == "id") return Value(static_cast<double>(np->id));
		if (low == "width" || low == "height")
		{
			double px = low == "width" ? np->shape.width() : np->shape.height();
			if (px == 0 && np->isCharacter()) px = 48;
			return Value(px / 16.0);
		}
		if (low == "image") return Value(np->image);
		if (low == "chat" || low == "message") return Value(c.chatMessage);
		if (low == "ani") return Value(c.gani);
		if (low == "dir") return Value(static_cast<double>(c.direction));
		if (low == "nick") return Value(c.nickName);
		if (low == "head" || low == "headimg") return Value(c.headImage);
		if (low == "body" || low == "bodyimg") return Value(c.bodyImage);
		if (low == "shield" || low == "shieldimg") return Value(c.shieldImage);
		if (low == "shieldpower") return Value(static_cast<double>(c.shieldPower));
		if (low == "sword" || low == "swordimg") return Value(c.swordImage);
		if (low == "swordpower") return Value(static_cast<double>(c.swordPower));
		if (low == "level") { const auto lv = np->getLevel(); return lv ? g_host->levelValue(lv->levelName) : Value{}; }
		if (low == "visible") return Value::boolean((np->visFlags & PROPID(NPCVisFlags::VISIBLE)) != 0);
		if (low == "colors")
		{
			std::vector<Value> out;
			for (size_t i = 0; i < 5; ++i) out.emplace_back(static_cast<double>(c.colors[i]));
			return Value(makeArray(std::move(out)));
		}
		if (low == "attr")
		{
			std::vector<Value> out{Value(std::string{})};
			for (const auto& a : c.ganiAttributes) out.emplace_back(a);
			return Value(makeArray(std::move(out)));
		}
		if (auto* inst = scriptInstance(); inst) return inst->self->get(n);
		return {};
	}
	void set(const std::string& n, const Value& v) override
	{
		const auto np = npc();
		if (!np) return;
		const auto low = lower(n);
		if (low == "x" || low == "y")
		{
			setNpcScriptTile(np, low == "x", num(v));
		}
		else if (low == "image") setImageWithShape(np, text(v));
		else if (low == "chat" || low == "message") np->setPropWith<NPCProp::MESSAGE>(SetBy::SERVER, text(v));
		else if (low == "ani") np->setPropWith<NPCProp::GANI>(SetBy::SERVER, text(v));
		else if (low == "nick") np->setPropWith<NPCProp::NICKNAME>(SetBy::SERVER, text(v));
		else if (low == "head" || low == "headimg") np->setPropWith<NPCProp::HEADIMAGE>(SetBy::SERVER, text(v));
		else if (low == "body" || low == "bodyimg") np->setPropWith<NPCProp::BODYIMAGE>(SetBy::SERVER, text(v));
		else if (low == "shield" || low == "shieldimg")
			np->setPropWith<NPCProp::SHIELDIMAGE>(SetBy::SERVER, text(v), static_cast<uint8_t>(std::max<int>(np->character.shieldPower, 1)));
		else if (low == "shieldpower")
			np->setPropWith<NPCProp::SHIELDIMAGE>(SetBy::SERVER, np->character.shieldImage, static_cast<uint8_t>(std::clamp(static_cast<int>(num(v)), 0, 3)));
		else if (low == "sword" || low == "swordimg")
			np->setPropWith<NPCProp::SWORDIMAGE>(SetBy::SERVER, text(v), static_cast<int8_t>(std::max<int>(np->character.swordPower, 1)));
		else if (low == "swordpower")
			np->setPropWith<NPCProp::SWORDIMAGE>(SetBy::SERVER, np->character.swordImage, static_cast<int8_t>(std::clamp(static_cast<int>(num(v)), 0, 4)));
		else if (low == "visible")
		{
			const auto f = gs2vm::truth(v) ? static_cast<uint8_t>(np->visFlags | PROPID(NPCVisFlags::VISIBLE)) : static_cast<uint8_t>(np->visFlags & ~PROPID(NPCVisFlags::VISIBLE));
			np->setPropWith<NPCProp::VISFLAGS>(SetBy::SERVER, f);
		}
		else if (low == "dir")
			np->setPropWith<NPCProp::SPRITE>(SetBy::SERVER, np->character.sprite, static_cast<uint8_t>(static_cast<int>(num(v)) & 3));
		else if (low == "colors")
		{
			std::vector<Value> list = v.isArr() ? v.arr()->items : std::vector<Value>{};
			if (v.isStr()) for (auto& t : gs2vm::csvSplit(v.strRaw())) list.emplace_back(t);
			auto colors = np->character.colors;
			for (size_t i = 0; i < 5 && i < list.size(); ++i)
			{
				int code = static_cast<int>(num(list[i]));
				if (list[i].isStr())
					for (size_t c = 0; c < gs1::colorNames.size(); ++c)
						if (lower(list[i].strRaw()) == gs1::colorNames[c]) { code = static_cast<int>(c); break; }
				colors[i] = static_cast<uint8_t>(std::clamp(code, 0, 19));
			}
			np->setPropWith<NPCProp::COLORS>(SetBy::SERVER, colors);
		}
		else if (low == "attr")
		{
			if (v.isArr())
				for (size_t i = 1; i <= 30 && i < v.arr()->items.size(); ++i)
					if (const auto s = text(v.arr()->items[i]); s != np->character.ganiAttributes[i - 1])
						setNpcGaniAttr(np, i - 1, s, std::make_index_sequence<30>{});
		}
		else if (low == "name" || low == "id" || low == "level" || low == "width" || low == "height") {}
		else if (auto* inst = scriptInstance(); inst)
		{
			inst->self->gs2vm::DictObject::set(n, v);
			if (inst->self->onSet) inst->self->onSet(low, v);
		}
		else
		{
			GameVariable gv{.name = low, .value = GameValue(v.isArr() ? text(v) : text(v)), .lifetime = variables::Lifetime::PERMANENT};
			np->scripting.variables.add(std::move(gv));
			g_host->m_pendingNpcValues[id].emplace_back(n, v);
		}
	}
	bool call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out) override;
};

struct WeaponObject : gs2vm::Object
{
	std::string name;
	explicit WeaponObject(std::string n) : name(std::move(n)) {}
	std::string objType() const override { return "TServerWeapon"; }
	std::string str() override { return name; }
	std::string identity() override { return "w:" + lower(name); }
	gs2vm::Instance* scriptInstance() override
	{
		const auto owner = std::make_pair(string::string_hash{}(name), ScriptObjectType::WEAPON);
		if (auto* inst = g_host->instanceOf(owner); inst) return inst;
		if (const auto w = g_host->server()->getWeapon(name); w != nullptr)
		{
			const auto& ctx = w->getScript().getServerCompiledScript();
			if (ctx != nullptr && ctx->engine != nullptr && ctx->engine->getEngineName() == ScriptEngineGS2::EngineName)
				if (auto inst = g_host->instanceFor(owner, ctx); inst) return inst.get();
		}
		return nullptr;
	}
	bool has(const std::string& n) override
	{
		const auto low = lower(n);
		if (low == "name" || low == "image") return true;
		auto* inst = scriptInstance();
		return inst && inst->self->hasLow(low);
	}
	bool isProperty(const std::string& n) override
	{
		const auto low = lower(n);
		return low == "name" || low == "image";
	}
	Value get(const std::string& n) override
	{
		const auto low = lower(n);
		if (low == "name") return Value(name);
		if (low == "image")
		{
			const auto w = g_host->server()->getWeapon(name);
			return w ? Value(w->image) : Value{};
		}
		if (auto* inst = scriptInstance(); inst) return inst->self->get(n);
		return {};
	}
	void set(const std::string& n, const Value& v) override
	{
		if (auto* inst = scriptInstance(); inst) inst->self->set(n, v);
	}
	bool call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out) override;
};

bool WeaponObject::call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out)
{
	return scriptBuiltinFwd(scriptInstance(), th, lower(name), args, out);
}


namespace
{
std::string v6TriggerFields(const std::vector<std::string>& fields)
{
	std::string out;
	for (const auto& f : fields)
	{
		if (!out.empty()) out += ',';
		const bool quote = f.empty() || std::ranges::any_of(f, [](char c) { return c == ' ' || c == ',' || c == '"' || c == '\\' || c < 32 || c > 126; });
		if (!quote) { out += f; continue; }
		out += '"';
		for (char c : f) { out += c; if (c == '"' || c == '\\') out += c; }
		out += '"';
	}
	return out;
}

bool playerCommand(const PlayerPtr& p, const std::string& low, std::vector<Value>& args, Value& out)
{
	if (!p) return false;
	auto* server = g_host->server();
	if (low == "addweapon") { out = Value::boolean(p->addWeapon(text(arg(args, 0)))); return true; }
	if (low == "sendtoirc")
	{
		const std::string cmd = lower(text(arg(args, 0)));
		const CString weapon = p->isClient() ? "-Serverlist_Chat" : "GraalEngine";
		if (cmd == "join" || cmd == "part")
		{
			const std::string ch = text(arg(args, 1));
			if (!ch.empty() && (cmd == "join" ? p->addChatChannel(ch) : p->removeChatChannel(ch)))
				p->sendPacket(CString() >> (char)PLO_SERVERTEXT << weapon << ",irc," << cmd << "," << CString(ch).gtokenize());
		}
		else if (cmd == "privmsg")
			p->sendPacket(CString() >> (char)PLO_SERVERTEXT << weapon << ",irc,privmsg," << CString(text(arg(args, 1))).gtokenize() << ","
				<< CString(text(arg(args, 2))).gtokenize() << "," << CString(text(arg(args, 3))).gtokenize());
		out = Value(true);
		return true;
	}
	if (low == "getpersonaluploadfolder")
	{
		const std::string rel = "levels/uploads/" + p->account.name + "/";
		if (const auto file = g_host->safePath(rel + "x", true, "getpersonaluploadfolder", true); file)
		{
			std::error_code ec;
			std::filesystem::create_directories(file->parent_path(), ec);
		}
		out = Value(rel);
		return true;
	}
	if (low == "removeweapon" || low == "deleteweapon") { out = Value::boolean(p->deleteWeapon(text(arg(args, 0)))); return true; }
	if (low == "triggerclient")
	{
		std::vector<std::string> fields;
		for (size_t i = 1; i < args.size(); ++i) fields.push_back(text(args[i]));
		const auto payload = v6TriggerFields(fields);
		if (std::getenv("GS2_DEBUG") != nullptr)
			log::printLine(log::script, "GS2 debug: triggerclient to {} ({} fields, {} bytes): {}", p->account.name, fields.size(), payload.size(), payload.substr(0, 2000));
		server->sendTriggerAction(p->getId(), 0, LocalPixelPosition{0, 0, 0}, "clientside", payload);
		return true;
	}
	if (low == "setlevel2" || low == "warp")
	{
		const auto level = text(arg(args, 0));
		const auto x = static_cast<int32_t>(std::clamp(num(arg(args, 1)) * 16.0, -2000000.0, 2000000.0));
		const auto y = static_cast<int32_t>(std::clamp(num(arg(args, 2)) * 16.0, -2000000.0, 2000000.0));
		out = Value::boolean(p->warp(level, PixelPosition{x, y, 0}));
		return true;
	}
	if (low == "setani")
	{
		setPlayerProp<PlayerProp::GANI>(p, text(arg(args, 0)));
		return true;
	}
	if (low == "sendpm")
	{
		PlayerID from = NPCServerPlayerID;
		if (const Value f = arg(args, 1); f.isObj())
		{
			if (auto* po = dynamic_cast<PlayerObject*>(f.obj().get()); po) from = po->id;
		}
		else if (f.isStr() && !f.strRaw().empty())
		{
			for (const auto& [id, q] : server->getPlayerList())
				if (q && lower(q->account.name) == lower(f.strRaw())) { from = id; break; }
		}
		p->sendPrivateMessage(from, text(arg(args, 0)));
		return true;
	}
	if (low == "sendtorc")
	{
		p->sendPacket(CString() >> (char)PLO_RC_CHAT << text(arg(args, 0)));
		return true;
	}
	return false;
}

std::pair<uint16_t, uint16_t> imageSize(const std::string& name)
{
	if (name.empty() || name.starts_with('#')) return {0, 0};
	const auto* info = g_host->server()->getFileSystem().infoi(fs::FileCategory::ALL, name);
	if (info == nullptr) return {0, 0};
	return utilities::imageFileSize(info->file);
}

void setImageWithShape(const NPCPtr& npc, const std::string& image)
{
	npc->setPropWith<NPCProp::IMAGE>(SetBy::SERVER, image);
	if (const auto [w, h] = imageSize(image); w > 0 && h > 0) npc->shape = {w, h};
}

struct ShowImgObject : gs2vm::Object
{
	NPCID npcId;
	uint8_t index;
	std::string image;
	double x = 0, y = 0, z = 0, zoom = 1, red = 1, green = 1, blue = 1, alpha = 1, layer = 1, mode = 0;
	ShowImgObject(NPCID id, uint8_t i) : npcId(id), index(i) {}
	std::string objType() const override { return "TShowImg"; }
	std::string str() override { return std::to_string(index); }
	std::string identity() override { return std::format("img:{}:{}", npcId, index); }
	NPCPtr npc() const { return g_host->server()->getNPC(npcId); }
	bool has(const std::string& n) override
	{
		static const std::set<std::string> props{"index", "image", "x", "y", "z", "zoom", "red", "green", "blue", "alpha", "layer", "mode"};
		return props.contains(lower(n));
	}
	Value get(const std::string& n) override
	{
		const auto low = lower(n);
		if (low == "index") return Value(static_cast<double>(index));
		if (low == "image") return Value(image);
		const std::map<std::string, double> v{{"x", x}, {"y", y}, {"z", z}, {"zoom", zoom}, {"red", red}, {"green", green}, {"blue", blue},
			{"alpha", alpha}, {"layer", layer}, {"mode", mode}};
		if (auto it = v.find(low); it != v.end()) return Value(it->second);
		return {};
	}
	void set(const std::string& n, const Value& value) override
	{
		const auto low = lower(n);
		const auto np = npc();
		auto* ns = g_host->server()->getNPCServer().get();
		if (!np || !ns) return;
		if (low == "zoom") { zoom = num(value); ns->changeShowImgZoom(np, index, static_cast<float>(zoom)); }
		else if (low == "red" || low == "green" || low == "blue" || low == "alpha")
		{
			(low == "red" ? red : low == "green" ? green : low == "blue" ? blue : alpha) = num(value);
			ns->changeShowImgColors(np, index, static_cast<float>(red), static_cast<float>(green), static_cast<float>(blue), static_cast<float>(alpha));
		}
		else if (low == "layer") { layer = num(value); ns->changeShowImgLayer(np, index, static_cast<uint8_t>(std::clamp(layer, 0.0, 255.0))); }
		else if (low == "mode") { mode = num(value); ns->changeShowImgMode(np, index, static_cast<uint8_t>(std::clamp(mode, 0.0, 255.0))); }
		else if (low == "image" || low == "x" || low == "y" || low == "z")
		{
			if (low == "image") image = text(value);
			else (low == "x" ? x : low == "y" ? y : z) = num(value);
			ns->showImage(np, index, toPixelPosition(TilePosition{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)}), image);
		}
	}
};

uint8_t imgIndex(const Value& v) { return static_cast<uint8_t>(std::clamp(num(v), 0.0, 255.0)); }

bool npcCommand(const NPCPtr& npc, const std::string& low, std::vector<Value>& args, Value& out)
{
	if (!npc) return false;
	if (low == "showimg" || low == "showimg2" || low == "findimg" || low == "hideimg" || low == "hideimgs" || low.starts_with("changeimg"))
	{
		auto* ns = g_host->server()->getNPCServer().get();
		if (!ns) return false;
		const uint8_t index = imgIndex(arg(args, 0));
		if (low == "showimg" || low == "showimg2")
		{
			auto img = std::make_shared<ShowImgObject>(npc->id, index);
			img->image = text(arg(args, 1));
			img->x = num(arg(args, 2));
			img->y = num(arg(args, 3));
			if (low == "showimg2") img->z = num(arg(args, 4));
			ns->showImage(npc, index, toPixelPosition(TilePosition{static_cast<float>(img->x), static_cast<float>(img->y), static_cast<float>(img->z)}), img->image);
			out = Value(gs2vm::ObjectPtr{img});
		}
		else if (low == "findimg") out = Value(gs2vm::ObjectPtr{std::make_shared<ShowImgObject>(npc->id, index)});
		else if (low == "hideimg") ns->hideImages(npc, index);
		else if (low == "hideimgs") ns->hideImages(npc, index, imgIndex(arg(args, 1)));
		else if (low == "changeimgzoom") ns->changeShowImgZoom(npc, index, static_cast<float>(num(arg(args, 1))));
		else if (low == "changeimgcolors")
			ns->changeShowImgColors(npc, index, static_cast<float>(num(arg(args, 1))), static_cast<float>(num(arg(args, 2))),
				static_cast<float>(num(arg(args, 3))), static_cast<float>(num(arg(args, 4))));
		else if (low == "changeimgmode") ns->changeShowImgMode(npc, index, imgIndex(arg(args, 1)));
		else if (low == "changeimgvis") ns->changeShowImgLayer(npc, index, imgIndex(arg(args, 1)));
		else if (low == "changeimgpart")
		{
			const auto u16 = [](const Value& v) { return static_cast<uint16_t>(std::clamp(num(v), 0.0, 65535.0)); };
			ns->changeShowImgPart(npc, index, ImagePartRectangle{{u16(arg(args, 1)), u16(arg(args, 2))}, {imgIndex(arg(args, 3)), imgIndex(arg(args, 4))}});
		}
		else return false;
		return true;
	}
	if (low == "triggeraction")
	{
		const auto level = npc->getLevel();
		if (level == nullptr) return true;
		const float gx = static_cast<float>(num(arg(args, 0)));
		const float gy = static_cast<float>(num(arg(args, 1)));
		std::string params;
		for (size_t i = 3; i < args.size(); ++i) { if (i > 3) params += ","; params += text(args[i]); }
		g_host->server()->sendTriggerAction(level, npc->id, toPixelPosition(TilePosition{gx, gy}), text(arg(args, 2)), params);
		return true;
	}
	if (low == "setcharani")
	{
		std::string ani = text(arg(args, 0)), params;
		for (size_t i = 1; i < args.size(); ++i) { if (i > 1) params += ","; params += text(args[i]); }
		if (params.find_first_not_of(',') != std::string::npos) ani += "," + params;
		npc->setPropWith<NPCProp::GANI>(SetBy::SERVER, ani);
		return true;
	}
	if (low == "message") { npc->setPropWith<NPCProp::MESSAGE>(SetBy::SERVER, text(arg(args, 0))); return true; }
	if (low == "setimg") { setImageWithShape(npc, text(arg(args, 0))); return true; }
	if (low == "setimgpart")
	{
		npc->setPropWith<NPCProp::IMAGE>(SetBy::SERVER, text(arg(args, 0)));
		npc->setPropWith<NPCProp::IMAGEPART>(SetBy::SERVER, static_cast<int16_t>(num(arg(args, 1))), static_cast<int16_t>(num(arg(args, 2))),
			static_cast<uint8_t>(num(arg(args, 3))), static_cast<uint8_t>(num(arg(args, 4))));
		const auto partW = static_cast<uint16_t>(std::max(0.0, num(arg(args, 3)))), partH = static_cast<uint16_t>(std::max(0.0, num(arg(args, 4))));
		if (partW == 0 && partH == 0)
		{
			if (const auto [w, h] = imageSize(text(arg(args, 0))); w > 0 && h > 0)
				npc->shape = {w, h};
		}
		else
			npc->shape = {partW, partH};
		return true;
	}
	if (low == "show") { npc->setPropWith<NPCProp::VISFLAGS>(SetBy::SERVER, static_cast<uint8_t>(npc->visFlags | PROPID(NPCVisFlags::VISIBLE))); return true; }
	if (low == "hide") { npc->setPropWith<NPCProp::VISFLAGS>(SetBy::SERVER, static_cast<uint8_t>(npc->visFlags & ~PROPID(NPCVisFlags::VISIBLE))); return true; }
	if (low == "dontblock") { npc->setPropWith<NPCProp::BLOCKFLAGS>(SetBy::SERVER, static_cast<uint8_t>(npc->blockFlags | PROPID(NPCBlockFlags::NOBLOCK))); return true; }
	if (low == "blockagain")
	{
		npc->setPropWith<NPCProp::BLOCKFLAGS>(SetBy::SERVER, static_cast<uint8_t>(npc->blockFlags & ~PROPID(NPCBlockFlags::NOBLOCK)));
		npc->setPropWith<NPCProp::VISFLAGS>(SetBy::SERVER, static_cast<uint8_t>(npc->visFlags & ~(PROPID(NPCVisFlags::DRAWUNDERPLAYER) | PROPID(NPCVisFlags::DRAWOVERPLAYER))));
		return true;
	}
	if (low == "drawoverplayer" || low == "drawunderplayer")
	{
		uint8_t f = npc->visFlags & ~(PROPID(NPCVisFlags::DRAWUNDERPLAYER) | PROPID(NPCVisFlags::DRAWOVERPLAYER));
		f |= (low == "drawoverplayer" ? PROPID(NPCVisFlags::DRAWOVERPLAYER) : PROPID(NPCVisFlags::DRAWUNDERPLAYER));
		npc->setPropWith<NPCProp::VISFLAGS>(SetBy::SERVER, f);
		return true;
	}
	if (low == "setshape")
	{
		if (static_cast<int>(num(arg(args, 0))) == 1)
			npc->shape = {static_cast<uint16_t>(std::max(0.0, num(arg(args, 1)))), static_cast<uint16_t>(std::max(0.0, num(arg(args, 2))))};
		return true;
	}
	if (low == "setshape2")
	{
		npc->shape = {static_cast<uint16_t>(std::max(0.0, num(arg(args, 0)) * 16)), static_cast<uint16_t>(std::max(0.0, num(arg(args, 1)) * 16))};
		return true;
	}
	if (low == "warpto")
	{
		const auto server = g_host->server();
		const auto name = text(arg(args, 0));
		if (const auto level = server->getLoadedLevel(name, npc->getLevel()); level != nullptr)
		{
			auto position = toPixelPosition(TilePosition{static_cast<float>(num(arg(args, 1))), static_cast<float>(num(arg(args, 2)))});
			if (level->isGmap() && level->levelName != name)
				if (const auto part = level->getSubLevelByName(name); part != nullptr)
					position = position.translate(Level::getSubLevelOrigin(part).value_or(PixelPosition{}));
			npc->warp(level, position);
		}
		return true;
	}
	if (low == "move")
	{
		npc->addMoveToQueue(toLocalPixelPosition(LocalTilePosition({static_cast<float>(num(arg(args, 0))), static_cast<float>(num(arg(args, 1)))})),
			static_cast<float>(num(arg(args, 2))), static_cast<uint8_t>(num(arg(args, 3))));
		return true;
	}
	if (low == "showcharacter")
	{
		npc->setPropWith<NPCProp::IMAGE>(SetBy::SERVER, std::string{"#c#"});
		npc->shape = {0, 0};
		if (!npc->modTime[PROPID(NPCProp::SHIELDIMAGE)].has_value())
			npc->setPropWith<NPCProp::SHIELDIMAGE>(SetBy::SERVER, std::string{}, static_cast<uint8_t>(0));
		return true;
	}
	if (low == "setcharprop" || low == "setnick") { npc->setPropWith<NPCProp::NICKNAME>(SetBy::SERVER, text(arg(args, low == "setnick" ? 0 : 1))); return true; }
	return false;
}
}

static bool scriptBuiltin(gs2vm::Instance* inst, Thread& th, const std::string& low, std::vector<Value>& args, Value& out)
{
	if (!inst) return false;
	if (inst->hasFunction(low)) { inst->call(low, args, th.player, &out); return true; }
	return inst->instanceBuiltin(th, low, args, out);
}

namespace { bool scriptBuiltinFwd(gs2vm::Instance* inst, Thread& th, const std::string& low, std::vector<Value>& args, Value& out) { return scriptBuiltin(inst, th, low, args, out); } }

bool PlayerObject::call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out)
{
	const auto low = lower(name);
	if (low == "sendping") { out = Value(g_host->sendPing(id)); return true; }
	if (low == "hasright")
	{
		out = Value::boolean(false);
		const auto p = player();
		if (!p) return true;
		const std::string rights = lower(text(args.size() > 0 ? args[0] : Value{}));
		std::string path = text(args.size() > 1 ? args[1] : Value{});
		std::ranges::replace(path, '\\', '/');
		std::vector<std::string> paths{path};
		if (!path.empty() && path.find('/') == std::string::npos)
			if (const auto* info = g_host->server()->getFileSystem().infoi(fs::FileCategory::ALL, path); info != nullptr)
			{
				std::error_code ec;
				const auto world = std::filesystem::current_path(ec) / "world";
				auto rel = std::filesystem::relative(std::filesystem::absolute(info->file, ec), world, ec).generic_string();
				if (!ec && !rel.empty() && !rel.starts_with("..")) { paths.push_back("levels/" + rel); paths.push_back("world/" + rel); }
			}
		auto allowed = [&](FilePermissions::Type type) {
			return std::ranges::any_of(paths, [&](const std::string& pth) { return p->account.folderRights.hasPermission(pth, type); });
		};
		bool ok = !rights.empty();
		if (rights.find('r') != std::string::npos) ok = ok && allowed(FilePermissions::Read);
		if (rights.find('w') != std::string::npos) ok = ok && allowed(FilePermissions::Write);
		out = Value::boolean(ok);
		return true;
	}
	if (low == "sendrpgmessage")
	{
		if (auto pc = std::dynamic_pointer_cast<PlayerClient>(player()); pc) pc->sendRPGMessage(text(args.size() > 0 ? args[0] : Value{}));
		return true;
	}
	if (low == "join" || low == "trigger" || low == "scheduleevent")
		if (auto* inst = g_host->playerInstance(id, true); inst) return scriptBuiltin(inst, th, low, args, out);
	if (playerCommand(player(), low, args, out)) return true;
	return scriptBuiltin(scriptInstance(), th, low, args, out);
}

bool NPCObject::call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out)
{
	const auto low = lower(name);
	if (npcCommand(npc(), low, args, out)) return true;
	if (low == "join" && scriptInstance() == nullptr && g_host->joinScriptlessNpc(id, text(arg(args, 0)), th.player)) return true;
	if (low == "isinclass" && scriptInstance() == nullptr)
	{
		bool found = false;
		if (const auto np = npc(); np)
			for (const auto& c : np->getJoinedClasses())
				if (lower(c->name) == lower(text(arg(args, 0)))) { found = true; break; }
		out = Value::boolean(found);
		return true;
	}
	return scriptBuiltin(scriptInstance(), th, low, args, out);
}


static bool tileArea(const LevelPtr& lv, const std::vector<Value>& args, size_t first, WholeTileRectangleArea& area)
{
	auto at = [&](size_t i) { return std::floor(num(first + i < args.size() ? args[first + i] : Value{})); };
	const auto size = lv->sizeInTiles();
	const double lw = size.width(), lh = size.height();
	double x = at(0), y = at(1), w = at(2), h = at(3);
	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	w = std::min(w, lw - x);
	h = std::min(h, lh - y);
	if (w <= 0 || h <= 0) return false;
	area = {{static_cast<WholeTilePosition::ValueType>(x), static_cast<WholeTilePosition::ValueType>(y)},
		{static_cast<WholeTileDimension::ValueType>(w), static_cast<WholeTileDimension::ValueType>(h)}};
	return true;
}

static void updateBoardFromScript(const LevelPtr& lv, const std::vector<Value>& args, size_t first, bool save)
{
	if (!lv) return;
	WholeTileRectangleArea area;
	if (!tileArea(lv, args, first, area)) return;
	if (save) lv->updateBoard2(area);
	else lv->updateBoard(area);
	if (std::getenv("GS2_DEBUG") != nullptr)
		log::printLine(log::script, "GS2 debug: updateboard{} {} {},{} {}x{}", save ? "2" : "", lv->levelName, area.position.x(), area.position.y(), area.size.width(), area.size.height());
}

struct TileColumnObject : gs2vm::Object
{
	std::weak_ptr<Level> level;
	size_t layer;
	double x;
	TileColumnObject(std::weak_ptr<Level> l, size_t la, double xx) : level(std::move(l)), layer(la), x(xx) {}
	std::string objType() const override { return "TTileColumn"; }
	Value get(const std::string& n) override
	{
		const auto lv = level.lock();
		const double y = num(std::string_view{n});
		if (!lv || x < 0 || y < 0) return Value(0.0);
		if (const auto t = lv->getScriptTileAtPosition(TilePosition{static_cast<float>(x), static_cast<float>(y)}, layer); t.has_value())
			return Value(static_cast<double>(t.value()));
		return Value(0.0);
	}
	void set(const std::string& n, const Value& v) override
	{
		const auto lv = level.lock();
		const double y = num(std::string_view{n});
		if (!lv || x < 0 || y < 0) return;
		if (layer != 0)
		{
			log::printLine(log::script, "GS2: tilelayers[{}].tiles[x, y] = ... is not supported yet (only layer 0 can be changed)", layer);
			return;
		}
		if (auto* t = lv->getMapTileForEditing(TilePosition{static_cast<float>(x), static_cast<float>(y)}); t != nullptr)
			*t = static_cast<uint16_t>(std::clamp(num(v), 0.0, 65535.0));
	}
};

struct TilesObject : gs2vm::Object
{
	std::weak_ptr<Level> level;
	size_t layer;
	TilesObject(std::weak_ptr<Level> l, size_t la) : level(std::move(l)), layer(la) {}
	std::string objType() const override { return "TTiles"; }
	Value get(const std::string& n) override { return Value(ObjectPtr{std::make_shared<TileColumnObject>(level, layer, num(std::string_view{n}))}); }
};

struct TileLayerObject : gs2vm::Object
{
	std::weak_ptr<Level> level;
	size_t layer;
	TileLayerObject(std::weak_ptr<Level> l, size_t la) : level(std::move(l)), layer(la) {}
	std::string objType() const override { return "TServerTileLayer"; }
	bool has(const std::string& n) override { const auto low = lower(n); return low == "tiles" || low == "index"; }
	Value get(const std::string& n) override
	{
		const auto low = lower(n);
		if (low == "tiles") return Value(ObjectPtr{std::make_shared<TilesObject>(level, layer)});
		if (low == "index") return Value(static_cast<double>(layer));
		return {};
	}
	bool call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out) override
	{
		const auto low = lower(name);
		if (low != "updateboard" && low != "updateboard2") return false;
		if (layer != 0) { log::printLine(log::script, "GS2: tilelayers[{}].{}() is not supported yet (only layer 0)", layer, low); return true; }
		updateBoardFromScript(level.lock(), args, 0, low == "updateboard2");
		return true;
	}
};

struct TileLayersObject : gs2vm::Object
{
	std::weak_ptr<Level> level;
	explicit TileLayersObject(std::weak_ptr<Level> l) : level(std::move(l)) {}
	std::string objType() const override { return "TTileLayers"; }
	Value get(const std::string& n) override
	{
		const double i = num(std::string_view{n});
		if (i < 0 || i > 255) return {};
		return Value(ObjectPtr{std::make_shared<TileLayerObject>(level, static_cast<size_t>(i))});
	}
};


static std::string md5Hex(const std::string& msg)
{
	static const uint32_t K[64] = {
		0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
		0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
		0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
		0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
		0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
		0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};
	static const int R[64] = {7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
		4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
	std::vector<uint8_t> data(msg.begin(), msg.end());
	const uint64_t bits = static_cast<uint64_t>(data.size()) * 8;
	data.push_back(0x80);
	while (data.size() % 64 != 56) data.push_back(0);
	for (int i = 0; i < 8; ++i) data.push_back(static_cast<uint8_t>(bits >> (8 * i)));
	uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	for (size_t off = 0; off < data.size(); off += 64)
	{
		uint32_t w[16];
		for (int i = 0; i < 16; ++i)
			w[i] = data[off + i * 4] | (data[off + i * 4 + 1] << 8) | (data[off + i * 4 + 2] << 16) | (static_cast<uint32_t>(data[off + i * 4 + 3]) << 24);
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
		for (int i = 0; i < 64; ++i)
		{
			uint32_t f;
			int g;
			if (i < 16) { f = (b & c) | (~b & d); g = i; }
			else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
			else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
			else { f = c ^ (b | ~d); g = (7 * i) % 16; }
			const uint32_t tmp = d;
			d = c;
			c = b;
			const uint32_t x = a + f + K[i] + w[g];
			b = b + ((x << R[i]) | (x >> (32 - R[i])));
			a = tmp;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d;
	}
	std::string out;
	for (uint32_t v : h)
		for (int i = 0; i < 4; ++i) out += std::format("{:02x}", (v >> (8 * i)) & 0xff);
	return out;
}

GS2ServerHost::GS2ServerHost(Server* server) : m_server(server)
{
	g_host = this;
	std::error_code ec;
	m_root = std::filesystem::current_path(ec);
}

static bool wildcardMatch(std::string_view pat, std::string_view s);

bool GS2ServerHost::npcServerMay(const std::string& graalPath, bool write) const
{
	const auto npcs = m_server->getNPCServer();
	const auto pl = npcs ? npcs->getPlayerNPCServer() : nullptr;
	if (!pl) return false;
	auto split = [](std::string_view s) {
		std::vector<std::string_view> out;
		size_t start = 0;
		for (size_t i = 0; i <= s.size(); ++i)
			if (i == s.size() || s[i] == '/') { out.push_back(s.substr(start, i - start)); start = i + 1; }
		return out;
	};
	auto trim = [](std::string_view s) {
		while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
		while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
		return s;
	};
	std::vector<std::string> candidates{graalPath};
	if (!graalPath.empty() && graalPath.find('/') == std::string::npos)
		if (const auto* info = m_server->getFileSystem().infoi(fs::FileCategory::ALL, graalPath); info != nullptr)
		{
			std::error_code ec;
			auto relw = std::filesystem::relative(std::filesystem::absolute(info->file, ec), m_root / "world", ec).generic_string();
			if (!ec && !relw.empty() && !relw.starts_with("..")) candidates.push_back("levels/" + relw);
		}
	const char need = write ? 'w' : 'r';
	for (const auto& c : candidates)
	{
		const auto segs = split(c);
		bool allowed = false, denied = false;
		for (const auto& entry : pl->account.folderList)
		{
			std::string_view e = trim(entry);
			const bool neg = !e.empty() && e.front() == '-';
			if (neg) e.remove_prefix(1);
			const auto sp = e.find(' ');
			if (sp == std::string_view::npos) continue;
			if (e.substr(0, sp).find(need) == std::string_view::npos) continue;
			const auto pat = split(trim(e.substr(sp + 1)));
			if (pat.size() != segs.size()) continue;
			bool match = true;
			for (size_t i = 0; i < pat.size() && match; ++i) match = pat[i] == "*" || wildcardMatch(pat[i], segs[i]);
			if (match) (neg ? denied : allowed) = true;
		}
		if (allowed && !denied) return true;
	}
	return false;
}

void GS2ServerHost::reportFileDenied(const std::string& graalPath, bool write, const std::string& who, const std::string& why) const
{
	const auto msg = std::format("GS2 file access denied: {} '{}' by {} ({})", write ? "write" : "read", graalPath, who.empty() ? "?" : who, why);
	log::printLine(log::script, "{}", msg);
	const auto key = std::format("{}|{}|{}", who, lower(graalPath), write ? 'w' : 'r');
	const auto now = std::chrono::steady_clock::now();
	if (auto it = m_fileDeniedToRC.find(key); it == m_fileDeniedToRC.end() || now - it->second >= std::chrono::seconds(60))
	{
		m_fileDeniedToRC[key] = now;
		m_server->sendToRC(msg);
	}
}

bool GS2ServerHost::folderRightsGate(const std::string& graalPath, bool write, bool builtinDenied, const std::string& who) const
{
	const auto mode = lower(m_server->getSettings().get<std::string>("gs2_folderrights").value_or("off"));
	if (mode != "log" && mode != "on")
	{
		if (builtinDenied) reportFileDenied(graalPath, write, who, "built-in list of server files/folders");
		return !builtinDenied;
	}
	const bool rightsOk = npcServerMay(graalPath, write);
	if (!rightsOk)
	{
		const auto key = std::format("{}|{}|{}|{}", mode, who, lower(graalPath), write ? 'w' : 'r');
		if (m_folderRightsLogged.insert(key).second)
			m_server->logToFile("folderrights.txt", std::format("[{}] {} {} {} ({}){}", mode, mode == "on" ? "denied" : "would deny",
				write ? "write" : "read", graalPath, who.empty() ? "?" : who,
				mode == "log" ? (builtinDenied ? ", also denied today" : ", allowed today") : ""));
	}
	const bool allow = !builtinDenied && (mode != "on" || rightsOk);
	if (!allow)
		reportFileDenied(graalPath, write, who, builtinDenied ? "built-in list of server files/folders"
		                                                      : std::format("no {} folder right of (npcserver) covers it", write ? "rw" : "r"));
	return allow;
}

std::optional<std::filesystem::path> GS2ServerHost::safePath(const std::string& path, bool write, const std::string& who, bool gate) const
{
	if (path.empty() || m_root.empty()) return std::nullopt;
	std::string p = path;
	std::ranges::replace(p, '\\', '/');
	std::string graalPath = p;
	while (graalPath.starts_with("./")) graalPath.erase(0, 2);
	if (graalPath.size() >= 6 && lower(graalPath.substr(0, 6)) == "world/") graalPath = "levels/" + graalPath.substr(6);
	const bool fromLevels = (p.size() >= 7 && lower(p.substr(0, 7)) == "levels/") || lower(p) == "levels";
	if (fromLevels) p = "world" + p.substr(6);
	const auto rel = std::filesystem::path(p).lexically_normal();
	if (rel.empty() || rel.is_absolute() || rel.has_root_name()) { reportFileDenied(graalPath, write, who, "not a path inside the server folder"); return std::nullopt; }
	for (const auto& part : rel)
		if (part == "..") { reportFileDenied(graalPath, write, who, "\"..\" leads out of the server folder"); return std::nullopt; }
	if (const auto worked = rel.generic_string(); worked != ".")
		graalPath = lower(worked.substr(0, 6)) == "world/" ? "levels/" + worked.substr(6) : lower(worked) == "world" ? std::string{"levels"} : worked;
	const auto first = lower(rel.begin()->string());
	bool builtinDenied = first == "config" || (write && (first == "accounts" || first == "weapons" || first == "scripts"));
	if (write && !builtinDenied)
	{
		static const std::set<std::string> serverFolders{"npcs", "guilds", "npcprops", "translations", "documents", "execscripts", "logs"};
		static const std::set<std::string> serverFiles{"serverflags.txt", "servermessage.html", "rules.txt", "allowedversions.txt",
			"adminconfig.txt", "ipbans.txt", "foldersconfig.txt", "serveroptions.txt", "defaultaccount.txt"};
		if (serverFolders.contains(first)) builtinDenied = true;
		else if (std::distance(rel.begin(), rel.end()) == 1 && (serverFiles.contains(first) || first.starts_with("(") || first.ends_with(".exe")))
			builtinDenied = true;
	}
	if (gate ? !folderRightsGate(graalPath, write, builtinDenied, who) : builtinDenied)
	{
		if (!gate) reportFileDenied(graalPath, write, who, "built-in list of server files/folders");
		return std::nullopt;
	}
	auto full = m_root / rel;
	if (fromLevels && !write)
	{
		std::error_code exEc;
		if (!std::filesystem::exists(full, exEc))
			if (auto found = m_server->getFileSystem().findi(fs::FileCategory::ALL, rel.filename()); !found.empty())
				full = found.is_absolute() ? found : m_root / found;
	}
	std::error_code ec;
	const auto canon = std::filesystem::weakly_canonical(full, ec);
	if (ec) return std::nullopt;
	const auto rootCanon = std::filesystem::weakly_canonical(m_root, ec);
	auto [a, b] = std::mismatch(rootCanon.begin(), rootCanon.end(), canon.begin(), canon.end());
	if (a != rootCanon.end()) { reportFileDenied(graalPath, write, who, "a link leads out of the server folder"); return std::nullopt; }
	return full;
}

bool GS2ServerHost::readFile(gs2vm::Instance& inst, const std::string& path, std::string& out)
{
	const auto p = safePath(path, false, inst.who);
	if (!p) { unknown(inst, std::format("reading '{}' (outside the allowed folders)", path)); return false; }
	std::error_code fec;
	if (!std::filesystem::is_regular_file(*p, fec)) return false;
	std::ifstream f(*p, std::ios::binary);
	if (!f) return false;
	out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
	if (out.size() > gs2vm::MaxString * 8) out.resize(gs2vm::MaxString * 8);
	return true;
}

bool GS2ServerHost::writeFile(gs2vm::Instance& inst, const std::string& path, const std::string& data, bool append)
{
	const auto p = safePath(path, true, inst.who);
	if (!p) { unknown(inst, std::format("writing '{}' (outside the allowed folders)", path)); return false; }
	std::error_code ec;
	std::filesystem::create_directories(p->parent_path(), ec);
	std::ofstream f(*p, std::ios::binary | (append ? std::ios::app : std::ios::trunc));
	if (!f) return false;
	f << data;
	return true;
}

static bool wildcardMatch(std::string_view pat, std::string_view s)
{
	size_t p = 0, i = 0, star = std::string_view::npos, mark = 0;
	while (i < s.size())
	{
		if (p < pat.size() && (pat[p] == '?' || std::tolower(static_cast<unsigned char>(pat[p])) == std::tolower(static_cast<unsigned char>(s[i])))) { ++p; ++i; }
		else if (p < pat.size() && pat[p] == '*') { star = p++; mark = i; }
		else if (star != std::string_view::npos) { p = star + 1; i = ++mark; }
		else return false;
	}
	while (p < pat.size() && pat[p] == '*') ++p;
	return p == pat.size();
}

std::vector<std::string> GS2ServerHost::listFiles(gs2vm::Instance& inst, const std::string& pattern, bool recursive)
{
	std::vector<std::string> out;
	std::string pat = pattern;
	std::ranges::replace(pat, '\\', '/');
	const auto slash = pat.rfind('/');
	const std::string dir = slash == std::string::npos ? std::string{"."} : pat.substr(0, slash);
	const std::string mask = slash == std::string::npos ? pat : pat.substr(slash + 1);
	const auto p = safePath(dir == "." ? std::string{"./"} : dir, false, inst.who, false);
	if (!p) return out;
	if (!safePath((dir == "." ? std::string{} : dir + "/") + (mask.empty() ? std::string{"*"} : mask), false, inst.who)) return out;
	std::error_code ec;
	if (!std::filesystem::is_directory(*p, ec)) return out;
	static const std::set<std::string> unlisted{"accounts", "weapons", "logs", "config"};
	auto firstPart = [](const std::filesystem::path& rel) { return rel.empty() ? std::string{} : lower(rel.begin()->string()); };
	const auto inRoot = p->lexically_relative(m_root).lexically_normal();
	if (const auto first = firstPart(inRoot); first != "." && unlisted.contains(first))
	{
		reportFileDenied(dir + "/" + (mask.empty() ? std::string{"*"} : mask), false, inst.who, "the files of this folder are not listed");
		return out;
	}
	const bool fromRoot = inRoot.empty() || inRoot == ".";
	auto add = [&](const std::filesystem::directory_entry& e, const std::filesystem::path& rel) {
		if (out.size() >= gs2vm::MaxArray) return;
		if (fromRoot && rel.has_parent_path() && unlisted.contains(firstPart(rel))) return;
		if (e.is_regular_file(ec) && wildcardMatch(mask.empty() ? "*" : mask, e.path().filename().string())) out.push_back(rel.generic_string());
	};
	if (recursive)
		for (auto it = std::filesystem::recursive_directory_iterator(*p, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
			add(*it, it->path().lexically_relative(*p));
	else
		for (auto it = std::filesystem::directory_iterator(*p, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec))
			add(*it, it->path().filename());
	std::ranges::sort(out);
	return out;
}

void GS2ServerHost::scriptedObjectCreated(const gs2vm::ObjectPtr& obj)
{
	m_scripted.push_back(obj);
}

void GS2ServerHost::destroyObject(const gs2vm::ObjectPtr& obj)
{
	socketDestroyed(obj.get());
	drawingPanelDestroyed(obj.get());
	std::erase_if(m_named, [&](const auto& kv) { return kv.second.lock() == obj; });
	auto* t = dynamic_cast<gs2vm::ThisObject*>(obj.get());
	if (t && t->owned) t->owned->dead = true;
	auto* d = dynamic_cast<gs2vm::DictObject*>(obj.get());
	if (d && !d->group && (t == nullptr || t->props == nullptr))
	{
		d->vars.clear();
		d->order.clear();
		d->dead = true;
	}
}

std::shared_ptr<gs2vm::DictObject> GS2ServerHost::playerVars(PlayerID id, bool create)
{
	const auto p = anyPlayer(m_server, id);
	const std::string account = p ? p->account.name : std::string{};
	if (auto it = m_playerVars.find(id); it != m_playerVars.end())
	{
		if (m_playerVarsAccount[id] == account) return it->second;
		m_playerVars.erase(it);
		m_playerVarsAccount.erase(id);
	}
	if (!create) return nullptr;
	auto d = std::make_shared<gs2vm::DictObject>();
	m_playerVars[id] = d;
	m_playerVarsAccount[id] = account;
	return d;
}

gs2vm::Instance* GS2ServerHost::playerInstance(PlayerID id, bool create)
{
	if (auto it = m_playerScripts.find(id); it != m_playerScripts.end())
	{
		if (const auto cur = anyPlayer(m_server, id); cur && it->second->who == cur->account.name) return it->second.get();
		it->second->dead = true;
		m_playerScripts.erase(it);
	}
	if (!create || !anyPlayer(m_server, id)) return nullptr;
	const auto p = anyPlayer(m_server, id);
	auto inst = std::make_unique<gs2vm::Instance>(this, p->account.name);
	inst->self->props = std::make_shared<PlayerObject>(id);
	auto* raw = inst.get();
	m_playerScripts[id] = std::move(inst);
	return raw;
}

bool GS2ServerHost::namedObject(const std::string& name, Value& out)
{
	if (name.empty()) return false;
	if (auto it = m_named.find(lower(name)); it != m_named.end())
	{
		if (auto o = it->second.lock(); o) { out = Value(o); return true; }
		m_named.erase(it);
	}
	if (const auto w = m_server->getWeapon(name); w != nullptr)
	{
		out = weaponValue(name);
		return true;
	}
	if (const auto npc = m_server->getNPCServer()->getNPCByName(name); npc != nullptr)
	{
		out = npcValue(npc->id);
		return true;
	}
	return false;
}

double GS2ServerHost::now()
{
	using namespace std::chrono;
	static const auto start = steady_clock::now();
	return duration<double>(steady_clock::now() - start).count();
}

Value GS2ServerHost::playerValue(PlayerID id)
{
	if (!anyPlayer(m_server, id)) return {};
	return Value(ObjectPtr{std::make_shared<PlayerObject>(id)});
}

Value GS2ServerHost::npcValue(NPCID id)
{
	if (!m_server->getNPC(id)) return {};
	return Value(ObjectPtr{std::make_shared<NPCObject>(id)});
}

Value GS2ServerHost::weaponValue(const std::string& name)
{
	if (!m_server->getWeapon(name)) return {};
	return Value(ObjectPtr{std::make_shared<WeaponObject>(name)});
}

Value GS2ServerHost::levelValue(const std::string& name)
{
	if (name.empty()) return {};
	return Value(ObjectPtr{std::make_shared<LevelObject>(name)});
}

gs2vm::Instance* GS2ServerHost::instanceOf(const ScriptObject& owner)
{
	auto it = m_instances.find(InstanceKey{owner.first, owner.second, nullptr});
	return it == m_instances.end() ? nullptr : it->second.instance.get();
}

static PlayerPtr currentPlayer(Thread& th)
{
	for (auto it = th.withs.rbegin(); it != th.withs.rend(); ++it)
		if (auto* p = dynamic_cast<PlayerObject*>(it->get()); p) return p->player();
	if (th.player.isObj())
		if (auto* p = dynamic_cast<PlayerObject*>(th.player.obj().get()); p) return p->player();
	return nullptr;
}

static NPCPtr currentNPC(Thread& th)
{
	for (auto it = th.withs.rbegin(); it != th.withs.rend(); ++it)
		if (auto* n = dynamic_cast<NPCObject*>(it->get()); n) return n->npc();
	if (th.instance && th.instance->self && th.instance->self->props)
		if (auto* n = dynamic_cast<NPCObject*>(th.instance->self->props.get()); n) return n->npc();
	return nullptr;
}

bool GS2ServerHost::global(Thread& th, const std::string& low, Value& out)
{
	if (low == "player" || low == "playero")
	{
		if (auto p = currentPlayer(th); p) out = playerValue(p->getId());
		else out = {};
		return true;
	}
	if (low == "server") { out = Value(ObjectPtr{std::make_shared<FlagsObject>("server.", std::nullopt)}); return true; }
	if (low == "serverr") { out = Value(ObjectPtr{std::make_shared<FlagsObject>("serverr.", std::nullopt)}); return true; }
	if (low == "clientr" || low == "client")
	{
		if (auto p = currentPlayer(th); p) out = Value(ObjectPtr{std::make_shared<FlagsObject>(low + ".", p->getId())});
		else out = {};
		return true;
	}
	if (low == "level")
	{
		if (auto n = currentNPC(th); n && n->getLevel()) { out = levelValue(n->getLevel()->levelName); return true; }
		if (auto p = currentPlayer(th); p) { out = levelValue(p->getLevelName()); return true; }
		out = {};
		return true;
	}
	if (low == "tiles" || low == "tilelayers")
	{
		LevelPtr lv;
		if (auto n = currentNPC(th); n) lv = n->getLevel();
		if (!lv) if (auto p = currentPlayer(th); p) lv = p->getLevel();
		if (!lv) { out = {}; return true; }
		out = low == "tiles" ? Value(ObjectPtr{std::make_shared<TilesObject>(lv, 0)}) : Value(ObjectPtr{std::make_shared<TileLayersObject>(lv)});
		return true;
	}
	if (low == "players" || low == "playerscount")
	{
		LevelPtr lv;
		if (auto n = currentNPC(th); n) lv = n->getLevel();
		if (!lv) if (auto p = currentPlayer(th); p) lv = p->getLevel();
		std::vector<Value> list;
		if (lv)
			for (const auto id : lv->getPlayers()) list.push_back(playerValue(id));
		out = low == "players" ? Value(makeArray(std::move(list))) : Value(list.size());
		return true;
	}
	if (low == "allplayers" || low == "allplayerscount")
	{
		std::vector<Value> list;
		for (const auto& [id, p] : m_server->getPlayerList())
			if (p && (p->isClient() || p->isRC())) list.push_back(playerValue(id));
		out = low == "allplayers" ? Value(makeArray(std::move(list))) : Value(list.size());
		return true;
	}
	if (low == "serveroptions")
	{
		out = Value(ObjectPtr{std::make_shared<ServerOptionsObject>()});
		return true;
	}
	if (low == "timevar")
	{
		out = Value(static_cast<double>(m_server->getNWTime()));
		return true;
	}
	if (low == "timevar2")
	{
		using namespace std::chrono;
		out = Value(duration<double>(system_clock::now().time_since_epoch()).count());
		return true;
	}
	if (low == "true") { out = Value(1.0); return true; }
	if (low == "false") { out = Value(0.0); return true; }
	if (low == "null") { out = {}; return true; }
	return false;
}

static double scriptTile(const LevelPtr& lv, const Character& c, const bool xAxis)
{
	const double local = static_cast<double>(xAxis ? c.localPixelX : c.localPixelY) / 16.0;
	if (!lv || !lv->isGmap()) return local;
	return local + (xAxis ? c.mapX : c.mapY) * 64.0;
}

static void setNpcScriptTile(const NPCPtr& np, const bool xAxis, const double tile)
{
	if (const auto lv = np->getLevel(); lv && lv->isGmap())
	{
		auto global = np->character.getGlobalPosition();
		(xAxis ? global.x() : global.y()) = static_cast<int32_t>(std::clamp(tile * 16.0, -2000000.0, 2000000.0));
		const auto map = lv->clampMapPositionToLevel(toMapPosition(global));
		if (np->storageType == NPCStorageType::LEVEL && (map.x() != np->character.mapX || map.y() != np->character.mapY)) np->indexInLevelFile = std::nullopt;
		if (xAxis && map.x() != np->character.mapX) np->setPropWith<NPCProp::GMAPLEVELX>(SetBy::SERVER, map.x());
		if (!xAxis && map.y() != np->character.mapY) np->setPropWith<NPCProp::GMAPLEVELY>(SetBy::SERVER, map.y());
		const float local = static_cast<float>(tile - (xAxis ? np->character.mapX : np->character.mapY) * 64.0);
		if (xAxis) np->setPropWith<NPCProp::X>(SetBy::SERVER, local);
		else np->setPropWith<NPCProp::Y>(SetBy::SERVER, local);
		return;
	}
	TilePosition position = np->getTilePosition();
	if (xAxis) { position.x() = static_cast<float>(tile); np->setPropWith<NPCProp::X>(SetBy::SERVER, position.x()); }
	else { position.y() = static_cast<float>(tile); np->setPropWith<NPCProp::Y>(SetBy::SERVER, position.y()); }
}

static std::map<PlayerID, double> g_unfreezeAt;

bool GS2ServerHost::builtin(Thread& th, const std::string& low, std::vector<Value>& args, Value& out)
{
	const std::string who = th.instance ? th.instance->who : std::string{};
	if (low == "echo" || low == "echo2")
	{
		const auto msg = text(arg(args, 0));
		log::printLine(log::script, "[GS2 {}] {}", who, msg);
		m_server->sendToNC(msg);
		return true;
	}
	if (low == "md5")
	{
		out = Value(md5Hex(text(arg(args, 0))));
		return true;
	}
	if (low == "setpm") return true;
	if (low == "getstringkeys")
	{
		const std::string full = text(arg(args, 0));
		const auto dot = full.find('.');
		const std::string scope = lower(dot == std::string::npos ? std::string{} : full.substr(0, dot));
		const std::string prefix = dot == std::string::npos ? full : full.substr(dot + 1);
		const std::string lp = lower(prefix);
		std::vector<Value> keys;
		auto fromNames = [&](const std::vector<std::string>& names) {
			for (const auto& n : names)
				if (lower(n).starts_with(lp) && n.size() > prefix.size()) keys.emplace_back(n.substr(prefix.size()));
		};
		if (scope == "this" && th.instance) fromNames(th.instance->self->varNames());
		else if (scope == "temp" && !th.frames.empty()) fromNames(th.frames.back().temp->varNames());
		else if (scope == "server" || scope == "serverr" || scope == "client" || scope == "clientr")
		{
			const std::string flagPrefix = lower(scope + "." + prefix);
			std::vector<std::string> names;
			auto collect = [&](auto& store) {
				for (const auto& [name, var] : store)
				{
					std::string n{var ? var->name : std::string{}};
					if (lower(n).starts_with(flagPrefix) && n.size() > flagPrefix.size()) keys.emplace_back(n.substr(flagPrefix.size()));
				}
			};
			if (scope == "server" || scope == "serverr") collect(m_server->Scripting.variables.store);
			else if (auto p = currentPlayer(th); p) collect(p->account.variables.store);
		}
		else if (auto* g = globals(); g) fromNames(g->varNames());
		out = Value(makeArray(std::move(keys)));
		return true;
	}
	if (low == "printf")
	{
		std::vector<Value> rest(args.size() > 1 ? args.begin() + 1 : args.end(), args.end());
		const auto msg = gs2vm::formatString(text(arg(args, 0)), rest);
		log::printLine(log::script, "[GS2 {}] {}", who, msg);
		m_server->sendToNC(msg);
		return true;
	}
	if (low == "sendtorc")
	{
		const std::string msg = text(arg(args, 0));
		if (msg.starts_with('/'))
			if (const auto npcs = m_server->getNPCServer(); npcs && m_server->processRCChat(msg, npcs->getPlayerNPCServer()))
				return true;
		m_server->sendToRC(msg);
		return true;
	}
	if (low == "sendtonc") { m_server->sendToNC(text(arg(args, 0))); return true; }
	if (low == "requesturl") { out = Value(makeHttpRequest(this, text(arg(args, 0)), th.instance ? th.instance->who : std::string{})); return true; }
	if (low == "savelog2") { m_server->logToFile(text(arg(args, 0)), text(arg(args, 1))); return true; }
	if (low == "strequals")
	{
		auto bare = [](std::string t) {
			size_t a = 0, b = t.size();
			while (a < b && t[a] == ' ') ++a;
			while (b > a && t[b - 1] == ' ') --b;
			return lower(t.substr(a, b - a));
		};
		out = Value::boolean(bare(text(arg(args, 0))) == bare(text(arg(args, 1))));
		return true;
	}
	if (low == "getascii")
	{
		const auto t = text(arg(args, 0));
		out = Value(t.empty() ? 0.0 : static_cast<double>(static_cast<unsigned char>(t[0])));
		return true;
	}
	if (low == "strlen") { out = Value(text(arg(args, 0)).size()); return true; }
	if (low == "strtofloat" || low == "strtoint")
	{
		const double d = num(std::string_view{text(arg(args, 0))});
		out = Value(low == "strtoint" ? std::trunc(d) : d);
		return true;
	}
	if (low == "lowercase") { out = Value(lower(text(arg(args, 0)))); return true; }
	if (low == "uppercase")
	{
		auto s = text(arg(args, 0));
		for (auto& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
		out = Value(s);
		return true;
	}
	if (low == "startswith") { out = Value::boolean(lower(text(arg(args, 1))).starts_with(lower(text(arg(args, 0))))); return true; }
	if (low == "endswith") { out = Value::boolean(lower(text(arg(args, 1))).ends_with(lower(text(arg(args, 0))))); return true; }
	if (low == "isobject") { out = Value::boolean(arg(args, 0).isObj()); return true; }
	if (low == "tostring") { out = Value(text(arg(args, 0))); return true; }
	if (low == "sqrt") { out = Value(std::sqrt(std::max(0.0, num(arg(args, 0))))); return true; }
	if (low == "floor") { out = Value(std::floor(num(arg(args, 0)))); return true; }
	if (low == "ceil") { out = Value(std::ceil(num(arg(args, 0)))); return true; }
	if (low == "round") { out = Value(std::round(num(arg(args, 0)))); return true; }
	if (low == "tokenize")
	{
		const auto s = text(arg(args, 0));
		const auto seps = args.size() > 1 ? text(args[1]) : std::string{" ,"};
		std::vector<Value> toks;
		for (auto& t : gs2vm::graalTokenize(s, seps)) toks.emplace_back(std::move(t));
		out = Value(makeArray(std::move(toks)));
		return true;
	}
	if (low == "findplayer" || low == "findplayerbycommunityname" || low == "getplayer")
	{
		const auto acc = lower(text(arg(args, 0)));
		out = {};
		for (const auto& [id, p] : m_server->getPlayerList())
			if (p && p->isClient() && lower(p->account.name) == acc) { out = playerValue(id); break; }
		return true;
	}
	if (low == "findname")
	{
		const auto want = lower(text(arg(args, 0)));
		out = {};
		for (const auto& [id, p] : m_server->getPlayerList())
		{
			if (!p || !p->isClient()) continue;
			auto nick = p->account.character.nickName;
			if (const auto paren = nick.find('('); paren != std::string::npos) nick = nick.substr(0, paren);
			while (!nick.empty() && nick.back() == ' ') nick.pop_back();
			if (lower(nick) == want || lower(p->account.name) == want) { out = Value(p->account.name); break; }
		}
		return true;
	}
	if (low == "findnpc")
	{
		out = {};
		if (const auto npc = m_server->getNPCServer()->getNPCByName(text(arg(args, 0))); npc) out = npcValue(npc->id);
		return true;
	}
	if (low == "findweapon") { out = weaponValue(text(arg(args, 0))); return true; }
	if (low == "findlevel")
	{
		const auto name = text(arg(args, 0));
		out = m_server->getLoadedLevelNoHint(name) ? levelValue(name) : Value{};
		return true;
	}
	if (low == "fileexists")
	{
		std::string name = text(arg(args, 0));
		const auto p = safePath(name, false, who);
		std::error_code ec;
		bool found = p && std::filesystem::exists(*p, ec);
		if (!found && p)
		{
			std::ranges::replace(name, '\\', '/');
			while (name.starts_with("./")) name.erase(0, 2);
			if (!name.empty() && name.find('/') == std::string::npos && name != "." && name != "..")
				if (const auto* info = m_server->getFileSystem().infoi(fs::FileCategory::ALL, name); info != nullptr)
					found = std::filesystem::exists(info->file, ec);
		}
		out = Value::boolean(found);
		return true;
	}
	if (low == "findfiles")
	{
		std::string pattern = text(arg(args, 0));
		std::ranges::replace(pattern, '\\', '/');
		const auto slash = pattern.rfind('/');
		const std::string dir = slash == std::string::npos ? std::string{"levels"} : pattern.substr(0, slash);
		const std::string mask = slash == std::string::npos ? pattern : pattern.substr(slash + 1);
		std::vector<Value> found;
		if (th.instance && !mask.empty())
			for (auto& f : listFiles(*th.instance, dir + "/" + mask, (static_cast<int>(num(arg(args, 1))) & 1) != 0))
				found.emplace_back(dir + "/" + f);
		out = Value(makeArray(std::move(found)));
		return true;
	}
	if (low == "deletefile")
	{
		const auto p = safePath(text(arg(args, 0)), true, who);
		std::error_code ec;
		out = Value::boolean(p && std::filesystem::is_regular_file(*p, ec) && std::filesystem::remove(*p, ec));
		return true;
	}
	if (low == "getfilemodtime")
	{
		const auto p = safePath(text(arg(args, 0)), false, who);
		std::error_code ec;
		out = Value(0.0);
		if (p && std::filesystem::exists(*p, ec))
		{
			const auto t = std::chrono::clock_cast<std::chrono::system_clock>(std::filesystem::last_write_time(*p, ec));
			out = Value(static_cast<double>(std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count()));
		}
		return true;
	}
	if (low == "extractfilename" || low == "extractfilepath" || low == "extractfilebase" || low == "extractfileext")
	{
		std::string p = text(arg(args, 0));
		std::ranges::replace(p, '\\', '/');
		const auto slash = p.rfind('/');
		const std::string file = slash == std::string::npos ? p : p.substr(slash + 1);
		const auto dot = file.rfind('.');
		if (low == "extractfilename") out = Value(file);
		else if (low == "extractfilepath") out = Value(slash == std::string::npos ? std::string{} : p.substr(0, slash + 1));
		else if (low == "extractfilebase") out = Value(dot == std::string::npos ? file : file.substr(0, dot));
		else out = Value(dot == std::string::npos ? std::string{} : file.substr(dot));
		return true;
	}
	if (low == "filesize")
	{
		const auto p = safePath(text(arg(args, 0)), false, who);
		std::error_code ec;
		out = Value(0.0);
		if (p && std::filesystem::is_regular_file(*p, ec)) out = Value(static_cast<double>(std::filesystem::file_size(*p, ec)));
		return true;
	}
	if (low == "movefile")
	{
		const auto from = safePath(text(arg(args, 0)), true, who), to = safePath(text(arg(args, 1)), true, who);
		std::error_code ec;
		bool ok = false;
		if (from && to && std::filesystem::is_regular_file(*from, ec))
		{
			std::filesystem::create_directories(to->parent_path(), ec);
			std::filesystem::rename(*from, *to, ec);
			ok = !ec;
		}
		out = Value::boolean(ok);
		return true;
	}
	if (low == "levelexists" || low == "headexists" || low == "bodyexists")
	{
		const auto cat = low == "levelexists" ? fs::FileCategory::LEVEL : low == "headexists" ? fs::FileCategory::HEAD : fs::FileCategory::BODY;
		const auto name = text(arg(args, 0));
		out = Value::boolean(!name.empty() && m_server->getFileSystem().infoi(cat, name) != nullptr);
		return true;
	}
	if (low == "getimgwidth" || low == "getimgheight")
	{
		const auto [w, h] = imageSize(text(arg(args, 0)));
		out = Value(static_cast<double>(low == "getimgwidth" ? w : h));
		return true;
	}
	if (low == "urlencode" || low == "urldecode")
	{
		if (args.empty()) { out = Value(0.0); return true; }
		const auto in = args.size() == 1 ? text(args[0]) : text(Value(makeArray(std::vector<Value>(args.begin(), args.end()))));
		std::string r;
		if (low == "urlencode")
		{
			static const char* hex = "0123456789ABCDEF";
			for (const char ch : in)
			{
				const auto c = static_cast<unsigned char>(ch);
				if (std::isalnum(c) || c == '*' || c == '-' || c == '.' || c == '_') r += ch;
				else if (c == ' ') r += '+';
				else { r += '%'; r += hex[c >> 4]; r += hex[c & 15]; }
			}
		}
		else
		{
			const auto digit = [](char ch) { return ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1; };
			for (size_t i = 0; i < in.size(); ++i)
			{
				if (in[i] == '+') r += ' ';
				else if (in[i] == '%' && i + 2 < in.size())
				{
					const int hi = digit(in[i + 1]), lo = digit(in[i + 2]);
					r += hi < 0 || lo < 0 ? '\0' : static_cast<char>(hi * 16 + lo);
					i += 2;
				}
				else r += in[i];
			}
		}
		out = Value(r);
		return true;
	}
	if (low == "base64encode" || low == "base64decode")
	{
		static const char* tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
		const auto in = text(arg(args, 0));
		std::string r;
		if (low == "base64encode")
		{
			for (size_t i = 0; i < in.size(); i += 3)
			{
				uint32_t v = static_cast<uint8_t>(in[i]) << 16;
				if (i + 1 < in.size()) v |= static_cast<uint8_t>(in[i + 1]) << 8;
				if (i + 2 < in.size()) v |= static_cast<uint8_t>(in[i + 2]);
				r += tbl[(v >> 18) & 63];
				r += tbl[(v >> 12) & 63];
				r += i + 1 < in.size() ? tbl[(v >> 6) & 63] : '=';
				r += i + 2 < in.size() ? tbl[v & 63] : '=';
			}
		}
		else
		{
			uint32_t v = 0;
			int bits = 0;
			for (const char c : in)
			{
				const char* f = std::strchr(tbl, c);
				if (c == '=' || c == '\0' || f == nullptr) continue;
				v = (v << 6) | static_cast<uint32_t>(f - tbl);
				bits += 6;
				if (bits >= 8) { bits -= 8; r += static_cast<char>((v >> bits) & 0xFF); }
			}
		}
		out = Value(r);
		return true;
	}
	if (low == "strcmp")
	{
		const auto x = text(arg(args, 0)), y = text(arg(args, 1));
		int c = 0;
		for (size_t i = 0;; ++i)
		{
			const int cx = i < x.size() ? std::tolower(static_cast<unsigned char>(x[i])) : 0;
			const int cy = i < y.size() ? std::tolower(static_cast<unsigned char>(y[i])) : 0;
			if (cx != cy || cx == 0) { c = cx - cy; break; }
		}
		out = Value(static_cast<double>(c));
		return true;
	}
	if (low == "converttimetostring")
	{
		const std::time_t t = static_cast<std::time_t>(num(arg(args, 0)));
		std::tm tm{};
		localtime_r(&t, &tm);
		char buf[64];
		std::strftime(buf, sizeof(buf), "%a %b %e %H:%M:%S %Y", &tm);
		out = Value(std::string{buf});
		return true;
	}
	if (low == "findareanpcs")
	{
		LevelPtr level;
		if (auto n = currentNPC(th); n) level = n->getLevel();
		if (!level) if (auto p = currentPlayer(th); p) level = p->getLevel();
		std::vector<Value> list;
		if (level)
		{
			const double x = num(arg(args, 0)), y = num(arg(args, 1)), w = num(arg(args, 2)), h = num(arg(args, 3));
			for (const auto id : level->getNPCs())
			{
				const auto npc = m_server->getNPC(id);
				if (!npc) continue;
				const double nx = scriptTile(level, npc->character, true), ny = scriptTile(level, npc->character, false);
				const auto shape = npc->getComputedShape();
				const double nw = std::max(1.0, shape.width() / 16.0), nh = std::max(1.0, shape.height() / 16.0);
				if (nx < x + w && nx + nw > x && ny < y + h && ny + nh > y && list.size() < gs2vm::MaxArray) list.push_back(npcValue(id));
			}
		}
		out = Value(makeArray(std::move(list)));
		return true;
	}
	if (low == "onwater" || low == "onwater2")
	{
		out = Value::boolean(false);
		const auto npc = currentNPC(th);
		const auto pl = npc ? PlayerPtr{} : currentPlayer(th);
		LevelPtr lv = npc ? npc->getLevel() : (pl ? pl->getLevel() : nullptr);
		if (!lv) return true;
		const double x = num(arg(args, 0)), y = num(arg(args, 1));
		if (low == "onwater")
		{
			const auto floored = toPixelPosition(TilePosition{static_cast<float>(std::floor(x)), static_cast<float>(std::floor(y))});
			out = Value::boolean(lv->isOnWater(floored));
			return true;
		}
		const auto w = static_cast<uint16_t>(std::clamp(std::floor(num(arg(args, 2)) * 16), 0.0, 65535.0));
		const auto h = static_cast<uint16_t>(std::clamp(std::floor(num(arg(args, 3)) * 16), 0.0, 65535.0));
		const PixelRectangleArea area{toPixelPosition(TilePosition{static_cast<float>(x), static_cast<float>(y)}), {w, h}};
		out = Value::boolean(lv->isOnWater2(area));
		return true;
	}
	if (low == "onwall" || low == "onwall2")
	{
		out = Value::boolean(false);
		const auto npc = currentNPC(th);
		const auto pl = npc ? PlayerPtr{} : currentPlayer(th);
		LevelPtr lv = npc ? npc->getLevel() : (pl ? pl->getLevel() : nullptr);
		if (!lv) return true;
		const double x = num(arg(args, 0)), y = num(arg(args, 1));
		const auto position = toPixelPosition(TilePosition{static_cast<float>(x), static_cast<float>(y)});
		if (low == "onwall")
		{
			const auto floored = toPixelPosition(TilePosition{static_cast<float>(std::floor(x)), static_cast<float>(std::floor(y))});
			if (lv->isOnWall(floored)) { out = Value::boolean(true); return true; }
			if (npc)
			{
				const auto subLevel = lv->getSubLevelAtPosition(npc->character.getMapPosition());
				if (subLevel == nullptr || (!npc->noPlayerOnWall && !subLevel->isNoPkZone && lv->isOnPlayer(position)) || lv->testNPC(position, npc->id).first >= 0)
					out = Value::boolean(true);
			}
			return true;
		}
		const auto w = static_cast<uint16_t>(std::clamp(std::floor(num(arg(args, 2)) * 16), 0.0, 65535.0));
		const auto h = static_cast<uint16_t>(std::clamp(std::floor(num(arg(args, 3)) * 16), 0.0, 65535.0));
		const PixelRectangleArea area{position, {w, h}};
		if (lv->isOnWall2(area)) { out = Value::boolean(true); return true; }
		if (npc)
		{
			const auto subLevel = lv->getSubLevelAtPosition(npc->character.getMapPosition());
			if (subLevel == nullptr || (!npc->noPlayerOnWall && !subLevel->isNoPkZone && lv->isOnPlayer(area)) || lv->testNPC(area, npc->id).first >= 0)
				out = Value::boolean(true);
		}
		return true;
	}
	if (low == "updateboard" || low == "updateboard2")
	{
		LevelPtr lv;
		if (auto n = currentNPC(th); n) lv = n->getLevel();
		if (!lv) if (auto p = currentPlayer(th); p) lv = p->getLevel();
		updateBoardFromScript(lv, args, 0, low == "updateboard2");
		return true;
	}
	if (low == "randomstring")
	{
		const Value list = arg(args, 0);
		std::vector<Value> items = list.isArr() ? list.arr()->items : std::vector<Value>{};
		if (!list.isArr())
			for (auto& t : string::fromCSV(text(list))) items.emplace_back(t);
		static std::mt19937 rng{std::random_device{}()};
		out = items.empty() ? Value(std::string{}) : items[std::uniform_int_distribution<size_t>(0, items.size() - 1)(rng)];
		return true;
	}
	if (low == "format2")
	{
		std::vector<Value> rest;
		if (const Value list = arg(args, 1); args.size() == 2 && list.isArr()) rest = list.arr()->items;
		else rest.assign(args.size() > 1 ? args.begin() + 1 : args.end(), args.end());
		out = Value(gs2vm::formatString(text(arg(args, 0)), rest));
		return true;
	}
	if (low == "printcallstack") { log::printLine(log::script, "[GS2 {}] printcallstack: event {}, {} frames", who, th.event, th.frames.size()); return true; }
	if (low == "error") { error(*th.instance, text(arg(args, 0))); return true; }
	if (low == "putnpc2")
	{
		LevelPtr level;
		if (auto n = currentNPC(th); n) level = n->getLevel();
		if (!level) if (auto p = currentPlayer(th); p) level = p->getLevel();
		out = {};
		if (!level)
		{
			if (std::getenv("GS2_DEBUG") != nullptr) log::printLine(log::script, "GS2 debug: putnpc2 by {} has no level (no NPC, no player)", th.event);
			return true;
		}
		const std::string scriptText = text(arg(args, 2));
		std::string body{string::trim(scriptText)};
		if (body.size() >= 2 && body.front() == '{' && body.back() == '}') body = body.substr(1, body.size() - 2);
		if (body.find("//#CLIENTSIDE") == std::string::npos) body += "\n//#CLIENTSIDE\n";
		if (const auto npc = m_server->getNPCServer()->addNPC({}, body, level, TilePosition{static_cast<float>(num(arg(args, 0))), static_cast<float>(num(arg(args, 1)))}); npc)
		{
			out = npcValue(npc->id);
			sendAfterCreated(npc->id);
		}
		if (std::getenv("GS2_DEBUG") != nullptr) log::printLine(log::script, "GS2 debug: putnpc2 in {} by {} -> {}", level->levelName, th.event, text(out));
		return true;
	}
	if (low == "say2")
	{
		if (auto p = std::dynamic_pointer_cast<PlayerClient>(currentPlayer(th)); p)
		{
			auto msg = text(arg(args, 0));
			std::erase_if(msg, [](char c) { return c == '\r' || c == '\n'; });
			p->sendSignMessage(msg);
		}
		return true;
	}
	if (low == "freezeplayer" || low == "freezeplayer2" || low == "unfreezeplayer")
	{
		if (auto p = std::dynamic_pointer_cast<PlayerClient>(currentPlayer(th)); p)
		{
			if (low == "unfreezeplayer") { p->unfreezePlayer(); g_unfreezeAt.erase(p->getId()); }
			else
			{
				p->freezePlayer();
				const double secs = low == "freezeplayer" ? num(arg(args, 0)) : 0.0;
				if (secs > 0) g_unfreezeAt[p->getId()] = now() + secs;
				else g_unfreezeAt.erase(p->getId());
			}
		}
		return true;
	}
	if (low == "destroy")
	{
		if (th.instance && th.instance->self->props)
			if (auto* n = dynamic_cast<NPCObject*>(th.instance->self->props.get()); n)
				if (const auto npc = n->npc(); npc)
				{
					if (m_server->getSettings().get<bool>("protectdbnpcs").value_or(true) && npc->storageType == NPCStorageType::DATABASE
						&& npc->scriptType != NPCTYPE_LOCAL && npc->scriptType != NPCTYPE_ITEM)
					{
						log::printLine(log::npc, "NPC '{}' attempted to destroy itself, but DB NPCs are protected.", npc->name);
						return true;
					}
					m_server->getNPCServer()->deleteNPC(npc->id);
					th.instance->dead = true;
				}
		return true;
	}
	if (low == "addweapon" || low == "removeweapon" || low == "deleteweapon" || low == "triggerclient" || low == "setlevel2" || low == "sendpm"
		|| low == "setani")
	{
		if (playerCommand(currentPlayer(th), low, args, out)) return true;
		if (std::getenv("GS2_DEBUG") != nullptr && th.instance != nullptr)
			log::printLine(log::script, "GS2 debug: {}() without a player in {} (event {})", low, th.instance->who, th.event);
		out = {};
		return true;
	}
	if (auto npc = currentNPC(th); npc && npcCommand(npc, low, args, out))
		return true;
	if (low == "message")
		if (auto p = currentPlayer(th); p) { setPlayerProp<PlayerProp::MESSAGE>(p, text(arg(args, 0))); return true; }
	return false;
}

gs2vm::ObjectPtr GS2ServerHost::createObject(Thread& th, const std::string& type, std::vector<Value>& args)
{
	const auto lowType = lower(type);
	auto obj = lowType == "tsocket" ? makeSocket(this, args) : lowType == "tdrawingpanel" ? makeDrawingPanel(this, args) : gs2vm::Host::createObject(th, type, args);
	if (!args.empty() && !args[0].isNull() && !text(args[0]).empty())
		m_named[lower(text(args[0]))] = obj;
	return obj;
}

void GS2ServerHost::unknown(gs2vm::Instance& inst, const std::string& what)
{
	const auto msg = std::format("GS2 server script '{}': {} is not supported yet", inst.who, what);
	log::printLine(log::script, "{}", msg);
	m_server->sendToNC(msg);
}

void GS2ServerHost::missingFunction(gs2vm::Instance& inst, const std::string& what, const std::string& function)
{
	const auto msg = std::format("Script: Function {} not found{} in script of {}", what, function.empty() ? std::string{} : " in function " + function, inst.who);
	log::printLine(log::script, "{}", msg);
	m_server->sendToRC(msg);
}

void GS2ServerHost::debug(gs2vm::Instance& inst, const std::string& message)
{
	log::printLine(log::script, "GS2 debug: {}: {}", inst.who, message);
}

void GS2ServerHost::error(gs2vm::Instance& inst, const std::string& message)
{
	const auto msg = std::format("GS2 server script '{}' stopped: {}", inst.who, message);
	log::printLine(log::script, "{}", msg);
	m_server->sendToNC(msg);
}

gs2vm::ProgramPtr GS2ServerHost::programFor(const CompiledScriptResultPtr& context, const std::string& who)
{
	if (!context || !context->script) return nullptr;
	const void* key = context->script.get();
	if (auto it = m_programs.find(key); it != m_programs.end() && !it->second.first.expired() && it->second.first.lock().get() == key)
		return it->second.second;
	const auto* bytecode = std::any_cast<std::vector<uint8_t>>(context->script.get());
	if (bytecode == nullptr) return nullptr;
	try
	{
		auto prog = gs2vm::Program::decode(bytecode->data(), bytecode->size(), who);
		m_programs[key] = std::make_pair(std::weak_ptr<std::any>{context->script}, prog);
		return prog;
	}
	catch (const std::exception& e)
	{
		log::printLine(log::script, "GS2 server script '{}': bad bytecode: {}", who, e.what());
		return nullptr;
	}
}

static const ScriptExecutionContext* mainContextOf(Server* server, const ScriptObject& owner);

bool GS2ServerHost::joinScriptlessNpc(NPCID id, const std::string& name, const gs2vm::Value& player)
{
	const auto npc = m_server->getNPC(id);
	if (!npc || name.empty()) return false;
	const auto owner = source::FromNPC(id);
	if (mainContextOf(m_server, owner) != nullptr) return false;
	const auto cls = m_server->getNPCServer()->getClass(name);
	if (!cls)
	{
		log::printLine(log::script, "GS2 server script: NPC {} joins class '{}', which is not found", npc->id, name);
		return true;
	}
	npc->joinClass(name);
	const auto& ctx = cls->getScript().getServerCompiledScript();
	if (!ctx || ctx->engine == nullptr || ctx->engine->getEngineName() != ScriptEngineGS2::EngineName) return true;
	if (auto* existing = instanceOf(owner); existing != nullptr)
	{
		if (!existing->joined.contains(lower(name))) existing->joinProgram(name, programFor(ctx, name), player);
		return true;
	}
	auto inst = instanceFor(owner, ctx);
	if (!inst) return true;
	inst->joined.insert(lower(name));
	inst->queueOwnCreated(player);
	return true;
}

gs2vm::ProgramPtr GS2ServerHost::loadClass(gs2vm::Instance& inst, const std::string& name)
{
	const auto cls = m_server->getNPCServer()->getClass(name);
	if (!cls)
	{
		unknown(inst, std::format("class '{}' (not found)", name));
		return nullptr;
	}
	if (!string::trim(cls->getScript().getClientSideSource()).empty() && inst.self && inst.self->props)
	{
		if (auto* n = dynamic_cast<NPCObject*>(inst.self->props.get()); n)
		{
			if (auto npc = n->npc(); npc) npc->joinClass(name);
		}
		else if (auto* w = dynamic_cast<WeaponObject*>(inst.self->props.get()); w)
		{
			if (auto weapon = m_server->getWeapon(w->name); weapon) weapon->joinClass(name);
		}
	}
	const auto& ctx = cls->getScript().getServerCompiledScript();
	if (!ctx || ctx->engine == nullptr || ctx->engine->getEngineName() != ScriptEngineGS2::EngineName) return nullptr;
	return programFor(ctx, name);
}

void GS2ServerHost::wake(const std::string& target, const std::string& event)
{
	for (auto& [key, entry] : m_instances)
		if (entry.instance) entry.instance->wake(target, event);
	for (auto& w : m_scripted)
		if (auto obj = w.lock(); obj)
			if (auto* t = dynamic_cast<gs2vm::ThisObject*>(obj.get()); t && t->owned && !t->owned->dead) t->owned->wake(target, event);
	for (auto& [pid, inst] : m_playerScripts)
		if (inst && !inst->dead) inst->wake(target, event);
}

static const ScriptExecutionContext* mainContextOf(Server* server, const ScriptObject& owner)
{
	if (owner.second == ScriptObjectType::NPC)
	{
		const auto npc = server->getNPC(static_cast<NPCID>(owner.first));
		return npc ? npc->getScript().getServerCompiledScript().get() : nullptr;
	}
	if (owner.second == ScriptObjectType::WEAPON)
	{
		const auto it = server->getWeaponList().find(owner.first);
		return it != server->getWeaponList().end() ? it->second->getScript().getServerCompiledScript().get() : nullptr;
	}
	return nullptr;
}

std::shared_ptr<gs2vm::Instance> GS2ServerHost::instanceFor(const ScriptObject& owner, const CompiledScriptResultPtr& context)
{
	const auto* mainContext = mainContextOf(m_server, owner);
	const void* classKey = nullptr;
	const bool scriptless = owner.second == ScriptObjectType::NPC && mainContext == nullptr;
	if (context.get() != mainContext)
	{
		if (mainContext != nullptr && mainContext->engine != nullptr && mainContext->engine->getEngineName() == ScriptEngineGS2::EngineName)
			return nullptr;
		if (!scriptless) classKey = context.get();
	}
	const auto key = InstanceKey{owner.first, owner.second, classKey};
	if (auto it = m_instances.find(key); it != m_instances.end())
	{
		if (it->second.context == context.get()) return it->second.instance;
		if (scriptless) return nullptr;
		if (std::getenv("GS2_DEBUG") != nullptr)
			log::printLine(log::script, "GS2 debug: new script context for {} (instance replaced)", it->second.instance->who);
		it->second.instance->dead = true;
		m_instances.erase(it);
	}
	std::string who;
	ObjectPtr props;
	if (owner.second == ScriptObjectType::NPC)
	{
		const auto npc = m_server->getNPC(static_cast<NPCID>(owner.first));
		if (!npc) return nullptr;
		who = npc->name.empty() ? std::format("npc{}", npc->id) : npc->name;
		props = std::make_shared<NPCObject>(npc->id);
	}
	else if (owner.second == ScriptObjectType::WEAPON)
	{
		const auto it = m_server->getWeaponList().find(owner.first);
		if (it == m_server->getWeaponList().end()) return nullptr;
		who = it->second->name;
		props = std::make_shared<WeaponObject>(who);
	}
	else return nullptr;
	auto program = programFor(context, who);
	if (!program) return nullptr;
	auto inst = std::make_shared<gs2vm::Instance>(this, who);
	inst->self->props = props;
	inst->hostData = owner;
	if (scriptless && context.get() != mainContext)
		if (const auto npc = m_server->getNPC(static_cast<NPCID>(owner.first)); npc)
			for (const auto& c : npc->getJoinedClasses())
				if (c->getScript().getServerCompiledScript().get() == context.get()) { inst->joined.insert(lower(c->name)); break; }
	if (owner.second == ScriptObjectType::NPC && classKey == nullptr)
	{
		const auto npcId = static_cast<NPCID>(owner.first);
		if (const auto npc = m_server->getNPC(npcId); npc)
		{
			if (npc->shape.width() == 0 && npc->shape.height() == 0 && !npc->image.empty())
				if (const auto [w, h] = imageSize(npc->image); w > 0 && h > 0) npc->shape = {w, h};
			for (const auto& [flag, var] : npc->scripting.variables.store | variables::serializable)
			{
				Value v;
				if (auto d = var->get<double>(); d.has_value()) v = Value(static_cast<double>(*d));
				else if (auto sv = var->get<std::string>(); sv.has_value())
				{
					const std::string str = sv->get();
					if (str == "{}") v = Value(makeArray());
					else if (str.find(',') != std::string::npos || (str.size() >= 2 && str.front() == '"'))
					{
						std::vector<Value> items;
						for (auto& t : string::fromCSV(str)) items.emplace_back(t);
						v = Value(makeArray(std::move(items)));
					}
					else if (const double d = num(std::string_view{str}); !str.empty() && gs2vm::numText(d) == str) v = Value(d);
					else v = Value(str);
				}
				else continue;
				inst->self->DictObject::set(var->name, v);
			}
			if (auto pending = m_pendingNpcValues.find(npcId); pending != m_pendingNpcValues.end())
			{
				for (const auto& [name, value] : pending->second)
					inst->self->DictObject::set(name, value);
				m_pendingNpcValues.erase(pending);
			}
		}
		inst->self->onSet = [this, npcId](const std::string& low, const Value& v) {
			const auto npc = m_server->getNPC(npcId);
			if (!npc) return;
			const auto existing = npc->scripting.variables.get(low).lock();
			if (v.isObj() || v.isNull() || (v.isStr() && v.strRaw().empty()))
			{
				if (existing)
				{
					npc->scripting.variables.remove(low);
					npc->lastUpdateTime = m_server->getFrameStartTime();
				}
				return;
			}
			std::string asText;
			if (v.isNum()) asText = gs2vm::numText(v.numRaw());
			else if (v.isArr())
			{
				std::vector<std::string> fields;
				for (const auto& x : v.arr()->items) fields.push_back(text(x));
				asText = fields.empty() ? std::string{"\"\""} : string::toCSV(fields, true);
				if (fields.empty()) asText = "{}";
			}
			else asText = text(v);
			GameValue gv(asText);
			if (existing)
				if (auto t = existing->get<std::string>(); t.has_value() && t->get() == asText) return;
			npc->lastUpdateTime = m_server->getFrameStartTime();
			npc->scripting.variables.add(GameVariable{.name = low, .value = std::move(gv), .lifetime = variables::Lifetime::PERMANENT});
		};
	}
	m_instances[key] = Entry{inst, context.get()};
	if (owner.second == ScriptObjectType::NPC && classKey == nullptr && !scriptless)
		if (const auto npc = m_server->getNPC(static_cast<NPCID>(owner.first)); npc && npc->isCreated())
			for (const auto& c : npc->getJoinedClasses())
			{
				const auto& cctx = c->getScript().getServerCompiledScript();
				if (!cctx || cctx->engine == nullptr || cctx->engine->getEngineName() != ScriptEngineGS2::EngineName) continue;
				if (inst->joined.contains(lower(c->name))) continue;
				if (auto prog = programFor(cctx, c->name); prog)
				{
					inst->joined.insert(lower(c->name));
					inst->load(prog);
				}
			}
	inst->load(program);
	if (owner.second == ScriptObjectType::WEAPON && classKey == nullptr)
		if (const auto w = m_server->getWeaponList().find(owner.first); w != m_server->getWeaponList().end() && w->second)
			for (const auto& cls : w->second->getScript().getClientJoinedClassNames())
			{
				const auto low = lower(cls);
				if (inst->joined.contains(low) || !m_server->getNPCServer()->getClass(cls)) continue;
				if (auto prog = loadClass(*inst, cls); prog)
				{
					inst->joined.insert(low);
					inst->load(prog);
					if (std::getenv("GS2_DEBUG") != nullptr) log::printLine(log::script, "GS2 debug: {} joins {} on the server (client part joins it)", who, cls);
				}
			}
	return inst;
}

void GS2ServerHost::dispatch(gs2vm::Instance& inst, ScriptEvent& event, ScriptEventType type, bool withArgs)
{
	Value player;
	if (event.initiator.second == ScriptObjectType::PLAYER) player = playerValue(static_cast<PlayerID>(event.initiator.first));
	std::vector<Value> args;
	if (withArgs)
		for (const auto& a : event.args) args.push_back(fromAny(a));
	switch (type)
	{
		case ScriptEventType::CREATED:
			if (std::getenv("GS2_DEBUG") != nullptr) log::printLine(log::script, "GS2 debug: created event for {}", inst.who);
			inst.fireEvent("created", {}, player);
			break;
		case ScriptEventType::INITIALIZED: inst.fireEvent("initialized", {}, player); break;
		case ScriptEventType::PLAYERLOGIN: inst.fireEvent("playerlogin", {player}, player); break;
		case ScriptEventType::PLAYERLOGOUT: inst.fireEvent("playerlogout", {player}, player); break;
		case ScriptEventType::PLAYERENTERS: inst.fireEvent("playerenters", {player}, player); break;
		case ScriptEventType::PLAYERLEAVES: inst.fireEvent("playerleaves", {player}, player); break;
		case ScriptEventType::PLAYERTOUCHSME:
			if (std::getenv("GS2_DEBUG") != nullptr) log::printLine(log::script, "GS2 debug: playertouchsme for {}", inst.who);
			inst.fireEvent("playertouchsme", {player}, player);
			break;
		case ScriptEventType::PLAYERCHATS: inst.fireEvent("playerchats", {}, player); break;
		case ScriptEventType::PLAYERHURT: inst.fireEvent("playerhurt", args, player); break;
		case ScriptEventType::PLAYERDIES: inst.fireEvent("playerdies", {player}, player); break;
		case ScriptEventType::WASHIT: inst.fireEvent("washit", args, player); break;
		case ScriptEventType::WASSHOT: inst.fireEvent("wasshot", args, player); break;
		case ScriptEventType::TIMEOUT: inst.fireEvent("timeout", {}, {}); break;
		case ScriptEventType::PRIVATEMESSAGE:
			inst.fireEvent("pm", {player, arg(args, 2)}, player);
			break;
		case ScriptEventType::TRIGGERACTION:
		{
			const auto action = lower(text(arg(args, 0)));
			std::vector<Value> params;
			if (args.size() == 2 && args[1].isStr())
				for (auto& t : string::fromCSV(args[1].strRaw())) params.emplace_back(t);
			else
				for (size_t i = 1; i < args.size(); ++i) params.push_back(args[i]);
			if (std::getenv("GS2_DEBUG") != nullptr)
			{
				std::string shown;
				for (const auto& v : params) shown += (shown.empty() ? "" : "|") + text(v).substr(0, 200);
				log::printLine(log::script, "GS2 debug: action{} to {}: {}", action, inst.who, shown.substr(0, 1000));
			}
			inst.fireEvent("action" + action, std::move(params), player);
			break;
		}
		case ScriptEventType::CUSTOM:
		{
			if (args.empty()) break;
			const auto name = text(args[0]);
			std::vector<Value> rest(args.begin() + 1, args.end());
			inst.fireEvent(name, std::move(rest), player);
			break;
		}
		default:
		{
			const auto it = gs1::eventFlagMap.find(type);
			if (it != gs1::eventFlagMap.end()) inst.fireEvent(it->second, args, player);
			break;
		}
	}
}

void GS2ServerHost::flushVariables()
{
	for (auto& [key, entry] : m_instances)
	{
		auto& self = entry.instance->self;
		if (!self || !self->onSet) continue;
		for (const auto& [name, value] : self->vars)
			if (!value.isObj()) self->onSet(name, value);
	}
}

void GS2ServerHost::catchEvent(gs2vm::Instance& listener, const gs2vm::ObjectPtr& source, const std::string& event, const std::string& handler)
{
	const auto ev = gs2vm::lower(event);
	std::erase_if(m_catches, [&](const Catch& c) { return c.source.expired() || c.listener.expired(); });
	for (auto& c : m_catches)
		if (c.raw == source.get() && c.event == ev && c.listener.lock() == listener.self) { c.handler = handler; return; }
	m_catches.push_back(Catch{source, source.get(), listener.self, ev, handler});
}

void GS2ServerHost::uncatchEvent(gs2vm::Instance& listener, const gs2vm::ObjectPtr& source, const std::string& event)
{
	const auto ev = gs2vm::lower(event);
	std::erase_if(m_catches, [&](const Catch& c) { return c.raw == source.get() && c.event == ev && c.listener.lock() == listener.self; });
}

void GS2ServerHost::notifyCatchers(const gs2vm::ObjectPtr& source, const std::string& event, const std::vector<Value>& args, const Value& player)
{
	if (m_catches.empty() || !source) return;
	const auto ev = gs2vm::lower(event);
	const auto evOn = ev.starts_with("on") ? ev : "on" + ev;
	std::vector<std::pair<std::shared_ptr<gs2vm::ThisObject>, std::string>> calls;
	for (const auto& c : m_catches)
		if (c.raw == source.get() && (c.event == ev || c.event == evOn) && !c.source.expired())
			if (auto l = c.listener.lock(); l && l->instance) calls.emplace_back(l, c.handler);
	for (auto& [l, handler] : calls)
	{
		std::vector<Value> a{Value(source)};
		a.insert(a.end(), args.begin(), args.end());
		if (l->instance) l->instance->call(handler, std::move(a), player);
	}
}

gs2vm::ObjectPtr GS2ServerHost::sendPing(PlayerID id)
{
	auto obj = std::make_shared<gs2vm::DictObject>();
	double seconds = 0;
#ifdef __linux__
	if (const auto p = m_server->getPlayer(id); p && p->getSocket())
	{
		tcp_info info{};
		socklen_t len = sizeof(info);
		if (getsockopt(static_cast<int>(p->getSocket()->getHandle()), IPPROTO_TCP, TCP_INFO, &info, &len) == 0)
			seconds = info.tcpi_rtt / 1000000.0;
	}
#endif
	m_pings.push_back(PendingPing{obj, id, seconds});
	return obj;
}

void GS2ServerHost::update()
{
	pollSockets(this);
	if (!m_pings.empty())
	{
		auto pings = std::move(m_pings);
		m_pings.clear();
		for (auto& ping : pings)
		{
			const auto p = m_server->getPlayer(ping.player);
			if (!p) continue;
			notifyCatchers(ping.obj, "onReceivePing", {Value(p->account.name), Value(ping.seconds)}, playerValue(ping.player));
		}
	}
	const double t = now();
	for (auto it = g_unfreezeAt.begin(); it != g_unfreezeAt.end();)
	{
		if (t < it->second) { ++it; continue; }
		if (auto p = std::dynamic_pointer_cast<PlayerClient>(m_server->getPlayer(it->first)); p) p->unfreezePlayer();
		it = g_unfreezeAt.erase(it);
	}
	if (m_firstUpdate < 0) m_firstUpdate = t;
	if (!m_startupDone && t - m_firstUpdate > 3) m_startupDone = true;
	for (auto pending = std::move(m_pendingInit); auto& w : pending)
		if (w && !w->dead) w->fireEvent("initialized", {}, {});
	std::vector<std::shared_ptr<gs2vm::Instance>> all;
	all.reserve(m_instances.size());
	for (auto& [key, entry] : m_instances)
	{
		if (std::get<1>(key) == ScriptObjectType::NPC && m_server->getNPC(static_cast<NPCID>(std::get<0>(key))) == nullptr)
		{
			entry.instance->dead = true;
			continue;
		}
		all.push_back(entry.instance);
	}
	for (auto& inst : all)
		if (!inst->dead) inst->tick(t);
	for (auto& [pid, inst] : m_playerScripts)
		if (inst && !inst->dead) inst->tick(t);
	for (size_t i = 0; i < m_scripted.size();)
	{
		auto obj = m_scripted[i].lock();
		auto* t2 = obj ? dynamic_cast<gs2vm::ThisObject*>(obj.get()) : nullptr;
		if (!t2 || !t2->owned || t2->owned->dead) { m_scripted.erase(m_scripted.begin() + static_cast<ptrdiff_t>(i)); continue; }
		t2->owned->tick(t);
		++i;
	}

	if (t - m_lastSweep < 5) return;
	m_lastSweep = t;
	if (std::getenv("GS2_DEBUG") != nullptr)
		for (auto& [key, entry] : m_instances)
			log::printLine(log::script, "GS2 debug: {} timer in {:.2f}s, {} sleeping, {} scheduled", entry.instance->who,
				entry.instance->timerAt > 0 ? entry.instance->timerAt - t : -1.0, entry.instance->threadCount(), entry.instance->scheduled.size());
	for (auto it = m_instances.begin(); it != m_instances.end();)
	{
		bool alive = true;
		const auto& [id, type, cls] = it->first;
		if (type == ScriptObjectType::NPC) alive = m_server->getNPC(static_cast<NPCID>(id)) != nullptr;
		else if (type == ScriptObjectType::WEAPON) alive = m_server->getWeaponList().find(id) != m_server->getWeaponList().end();
		if (!alive)
		{
			it->second.instance->dead = true;
			it = m_instances.erase(it);
		}
		else ++it;
	}
	std::erase_if(m_playerVars, [this](const auto& kv) { return anyPlayer(m_server, kv.first) == nullptr; });
	std::erase_if(m_playerVarsAccount, [this](const auto& kv) { return !m_playerVars.contains(kv.first); });
	std::erase_if(m_playerScripts, [this](const auto& kv) { return anyPlayer(m_server, kv.first) == nullptr; });
	std::erase_if(m_programs, [](const auto& kv) { return kv.second.first.expired(); });
}

}
