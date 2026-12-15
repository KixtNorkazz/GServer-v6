
#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <numbers>
#include <random>
#include <stdexcept>

#include <scripting/gs2/vm/GS2VM.h>

namespace preagonal::gs2vm
{

namespace
{
struct ScriptError : std::runtime_error
{
	using std::runtime_error::runtime_error;
};

std::mt19937_64& rng()
{
	static std::mt19937_64 r{std::random_device{}()};
	return r;
}

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
}


std::string lower(std::string_view s)
{
	std::string out{s};
	for (auto& c : out)
		c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::vector<std::string> csvSplit(std::string_view s)
{
	std::vector<std::string> out;
	if (s.empty()) return out;
	std::string cur;
	bool quoted = false, inField = false;
	for (size_t i = 0; i < s.size(); ++i)
	{
		const char c = s[i];
		if (quoted)
		{
			if (c == '"')
			{
				if (i + 1 < s.size() && s[i + 1] == '"') { cur += '"'; ++i; }
				else quoted = false;
			}
			else if (c == '\\' && i + 1 < s.size() && (s[i + 1] == '\\' || s[i + 1] == '"')) { cur += s[i + 1]; ++i; }
			else cur += c;
		}
		else if (c == '"' && !inField) { quoted = true; inField = true; }
		else if (c == ',') { out.push_back(std::move(cur)); cur.clear(); inField = false; }
		else { cur += c; inField = true; }
		if (out.size() >= MaxArray) return out;
	}
	if (!(cur.empty() && !inField && !quoted && s.back() == ','))
		out.push_back(std::move(cur));
	return out;
}

std::vector<std::string> graalTokenize(std::string_view s, std::string_view seps)
{
	std::vector<std::string> toks;
	const auto isSep = [&](char c) { return seps.find(c) != std::string_view::npos; };
	size_t i = 0;
	while (i < s.size())
	{
		while (i < s.size() && isSep(s[i])) ++i;
		if (i >= s.size()) break;
		std::string cur;
		if (s[i] == '"')
		{
			++i;
			while (i < s.size())
			{
				if (s[i] == '"')
				{
					if (i + 1 < s.size() && s[i + 1] == '"') { cur += '"'; i += 2; continue; }
					++i;
					break;
				}
				cur += s[i++];
			}
		}
		while (i < s.size() && !isSep(s[i])) cur += s[i++];
		toks.push_back(std::move(cur));
	}
	return toks;
}

std::string csvQuote(const std::string& field)
{
	if (!field.empty() && field.find_first_of(",\" \t\r\n\\") == std::string::npos) return field;
	std::string out = "\"";
	for (char c : field) { if (c == '"') out += '"'; else if (c == '\\') out += '\\'; out += c; }
	out += '"';
	return out;
}

double num(std::string_view s)
{
	size_t i = 0;
	while (i < s.size() && isSpace(s[i])) ++i;
	size_t start = i;
	if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
	size_t digits = 0;
	while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++digits; }
	if (i < s.size() && s[i] == '.')
	{
		++i;
		while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++digits; }
	}
	if (digits == 0)
	{
		size_t e = s.size();
		while (e > start && isSpace(s[e - 1])) --e;
		if (e == start) return s.empty() ? 0.0 : -1.0;
		const std::string word = lower(s.substr(start, e - start));
		if (word == "false") return 0.0;
		if (word == "true") return 1.0;
		return -1.0;
	}
	if (i < s.size() && (s[i] == 'e' || s[i] == 'E'))
	{
		size_t j = i + 1;
		if (j < s.size() && (s[j] == '-' || s[j] == '+')) ++j;
		if (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j])))
		{
			i = j;
			while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
		}
	}
	try
	{
		return std::stod(std::string{s.substr(start, i - start)});
	}
	catch (...)
	{
		return 0.0;
	}
}

double num(const Value& v)
{
	if (v.isNum()) return v.numRaw();
	if (v.isStr()) return num(std::string_view{v.strRaw()});
	return 0.0;
}

static double v6Int(double x)
{
	const double y = x + 0.0001;
	if (!(y >= -2147483648.0 && y < 2147483648.0)) return -2147483648.0;
	return std::floor(y);
}

struct V6Parts
{
	bool negative = false;
	long long whole = 0;
	long long frac9 = 0;
};

static V6Parts v6Parts(double d)
{
	V6Parts p;
	if (std::isnan(d)) return p;
	p.negative = d < 0;
	const double a = std::abs(d);
	if (a >= 2147483647.0) { p.whole = 2147483647; return p; }
	const double whole = std::floor(a);
	p.whole = static_cast<long long>(whole);
	p.frac9 = static_cast<long long>(std::floor((a - whole) * 1e9));
	if (p.frac9 % 1000 == 999 && ++p.frac9 >= 1000000000) { p.frac9 = 0; ++p.whole; }
	return p;
}

static std::string v6Fixed(double d)
{
	const V6Parts p = v6Parts(d);
	std::string s = std::format("{}", p.whole);
	if (p.frac9 > 0)
	{
		auto f = std::format("{:09}", p.frac9);
		while (f.back() == '0') f.pop_back();
		s += "." + f;
	}
	return p.negative && s != "0" ? "-" + s : s;
}

std::string numText(double d)
{
	if (std::isnan(d) || std::isinf(d)) return "0";
	if (static_cast<float>(std::abs(d)) <= 0.0001f) return "0";
	return v6Fixed(d);
}

std::string text(const Value& v)
{
	switch (v.v.index())
	{
		case 1: return numText(v.numRaw());
		case 2: return v.strRaw();
		case 3:
		{
			if (!v.arr()) return {};
			std::string out;
			bool first = true;
			for (const auto& x : v.arr()->items)
			{
				if (!first) out += ',';
				first = false;
				out += csvQuote(text(x));
				if (out.size() > MaxString) break;
			}
			if (v.arr()->items.size() == 1) out += ',';
			return out;
		}
		case 4: return v.obj() ? v.obj()->str() : std::string{};
		default: return {};
	}
}

bool truth(const Value& v)
{
	switch (v.v.index())
	{
		case 1: return v.numRaw() != 0.0;
		case 2: return !v.strRaw().empty() && v.strRaw() != "0" && lower(v.strRaw()) != "false";
		case 3: return v.arr() && !v.arr()->items.empty();
		case 4: return v.obj() != nullptr && !v.obj()->destroyed();
		default: return false;
	}
}

static bool looksNumeric(std::string_view s)
{
	size_t i = 0;
	while (i < s.size() && isSpace(s[i])) ++i;
	if (i < s.size() && s[i] == '-') ++i;
	size_t digits = 0;
	while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++digits; }
	if (i < s.size() && s[i] == '.')
	{
		++i;
		while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) { ++i; ++digits; }
	}
	while (i < s.size() && isSpace(s[i])) ++i;
	return digits > 0 && i == s.size();
}

bool equal(const Value& a0, const Value& b0)
{
	const Value a = a0.isObj() && a0.obj() && a0.obj()->destroyed() ? Value{} : a0;
	const Value b = b0.isObj() && b0.obj() && b0.obj()->destroyed() ? Value{} : b0;
	if (a.isNull() || b.isNull())
	{
		const Value& o = a.isNull() ? b : a;
		if (o.isNull()) return true;
		if (o.isNum()) return o.numRaw() == 0;
		if (o.isStr()) return o.strRaw().empty() || (looksNumeric(o.strRaw()) && num(o) == 0);
		return false;
	}
	if (a.isObj() || b.isObj() || a.isArr() || b.isArr())
	{
		if (a.isObj() && b.isObj())
		{
			if (a.obj() == b.obj()) return true;
			const auto ia = a.obj()->identity();
			return !ia.empty() && ia == b.obj()->identity();
		}
		if (a.isArr() && b.isArr()) return a.arr() == b.arr();
		if ((a.isObj() && b.isStr()) || (a.isStr() && b.isObj()))
			return lower(text(a)) == lower(text(b));
		return false;
	}
	if (a.isStr() || b.isStr())
	{
		if (a.isStr() && b.isStr()) return lower(a.strRaw()) == lower(b.strRaw());
		const Value& s = a.isStr() ? a : b;
		const Value& o = a.isStr() ? b : a;
		if (o.isNum() && s.strRaw().empty()) return o.numRaw() == 0;
		if (o.isNum() && looksNumeric(s.strRaw())) return num(s) == o.numRaw();
		return lower(text(a)) == lower(text(b));
	}
	const double x = num(a), y = num(b);
	return x == y || std::abs(x - y) <= 1e-7 + 1e-12 * std::max(std::abs(x), std::abs(y));
}

static bool sameItem(const Value& a, const Value& b)
{
	if (a.isStr() && b.isStr()) return a.strRaw() == b.strRaw();
	if ((a.isStr() && a.strRaw().empty() && b.isNum()) || (b.isStr() && b.strRaw().empty() && a.isNum())) return false;
	return equal(a, b);
}

static std::string formatOne(char c, bool left, bool plus, bool alt, int width, int prec, const Value& v)
{
	std::string s;
	auto padded = [](std::string digits, int least) {
		if (least > 0 && static_cast<int>(digits.size()) < least) digits.insert(0, static_cast<size_t>(least) - digits.size(), '0');
		return digits;
	};
	if (c == 'd' || c == 'i' || c == 'u')
	{
		const double n = v6Int(num(v));
		if (n == -2147483648.0) s = "-";
		else s = (n < 0 ? "-" : plus ? "+" : "") + padded(std::format("{}", static_cast<long long>(std::abs(n))), prec);
	}
	else if (c == 'x' || c == 'X')
	{
		const auto n = static_cast<uint32_t>(static_cast<int32_t>(v6Int(num(v))));
		s = padded(c == 'x' ? std::format("{:x}", n) : std::format("{:X}", n), prec);
		if (alt) s = (c == 'x' ? "0x" : "0X") + s;
	}
	else if (c == 'c')
	{
		return std::string(1, static_cast<char>(static_cast<long long>(v6Int(num(v))) & 255));
	}
	else if (c == 'f')
	{
		const double n = num(v);
		if (prec < 0) s = (plus && n >= 0 ? "+" : "") + v6Fixed(n);
		else
		{
			const V6Parts p = v6Parts(n);
			s = (p.negative ? "-" : plus ? "+" : "") + std::format("{}", p.whole);
			if (prec > 0)
			{
				std::string digits;
				if (prec <= 9)
				{
					long long f = p.frac9;
					for (int k = prec; k < 9; ++k) f /= 10;
					digits = padded(std::format("{}", f), prec);
				}
				else
				{
					uint32_t f = static_cast<uint32_t>(p.frac9);
					for (int k = 9; k < prec; ++k) f *= 10u;
					const auto wrapped = static_cast<int32_t>(f);
					digits = (wrapped < 0 ? "-" : "") + padded(std::format("{}", std::abs(static_cast<long long>(wrapped))), prec);
				}
				s += "." + digits;
			}
		}
	}
	else
	{
		s = text(v);
		if (prec >= 0 && static_cast<int>(s.size()) > prec) s.resize(static_cast<size_t>(prec));
	}
	if (width > 0 && static_cast<int>(s.size()) < width)
	{
		const std::string fill(static_cast<size_t>(width) - s.size(), ' ');
		s = left ? s + fill : fill + s;
	}
	return s;
}

std::string formatString(std::string_view fmt, const std::vector<Value>& args)
{
	std::string out;
	size_t ai = 0;
	auto digit = [&](size_t k) { return k < fmt.size() && std::isdigit(static_cast<unsigned char>(fmt[k])); };
	for (size_t i = 0; i < fmt.size(); ++i)
	{
		if (fmt[i] != '%' || i + 1 >= fmt.size())
		{
			out += fmt[i];
			if (out.size() > MaxString) break;
			continue;
		}
		if (fmt[i + 1] == '%') { out += '%'; ++i; continue; }
		size_t j = i + 1;
		size_t position = 0;
		while (digit(j)) ++j;
		if (j > i + 1 && j < fmt.size() && fmt[j] == '$')
		{
			position = static_cast<size_t>(std::stoul(std::string{fmt.substr(i + 1, std::min<size_t>(j - i - 1, 6))}));
			++j;
		}
		else j = i + 1;
		const bool positional = j > i + 1;
		bool left = false, plus = false, alt = false;
		for (; j < fmt.size() && (fmt[j] == '-' || fmt[j] == '+' || fmt[j] == '#'); ++j)
			(fmt[j] == '-' ? left : fmt[j] == '+' ? plus : alt) = true;
		int width = 0, prec = -1;
		for (; digit(j); ++j) width = std::min(width * 10 + (fmt[j] - '0'), 1000);
		if (j < fmt.size() && fmt[j] == '.')
		{
			prec = 0;
			for (++j; digit(j); ++j) prec = std::min(prec * 10 + (fmt[j] - '0'), 50);
		}
		if (j + 1 < fmt.size() && fmt[j] == 'l') ++j;
		if (j >= fmt.size()) { out += fmt.substr(i); break; }
		const char c = fmt[j];
		if (c == 's' || c == 'd' || c == 'i' || c == 'u' || c == 'f' || c == 'x' || c == 'X' || c == 'c')
		{
			Value v;
			if (positional) v = position >= 1 && position <= args.size() ? args[position - 1] : Value{};
			else if (ai < args.size()) v = args[ai++];
			else ++ai;
			out += formatOne(c, left, plus, alt, width, prec, v);
		}
		i = j;
		if (out.size() > MaxString) break;
	}
	return out;
}


Value DictObject::get(const std::string& name)
{
	if (auto it = vars.find(lower(name)); it != vars.end())
		return it->second;
	return {};
}

void DictObject::set(const std::string& name, const Value& value)
{
	auto low = lower(name);
	if (!vars.contains(low))
		order.push_back(low);
	vars[low] = value;
}

static std::string dotted(const std::vector<std::string>& path)
{
	std::string out;
	for (const auto& p : path) { if (!out.empty()) out += '.'; out += p; }
	return out;
}

bool DictObject::getPath(const std::vector<std::string>& path, Value& out)
{
	out = get(dotted(path));
	return true;
}

bool DictObject::setPath(const std::vector<std::string>& path, const Value& value)
{
	if (path.empty()) return false;
	DictObject* cur = this;
	for (size_t i = 0; i + 1 < path.size(); ++i)
	{
		Value next = cur->get(path[i]);
		if (!next.isObj() || dynamic_cast<DictObject*>(next.obj().get()) == nullptr)
		{
			auto child = std::make_shared<DictObject>();
			child->group = true;
			next = Value(ObjectPtr{child});
			cur->set(path[i], next);
		}
		cur = static_cast<DictObject*>(next.obj().get());
	}
	cur->set(path.back(), value);
	return true;
}

std::string DictObject::str()
{
	if (auto it = vars.find("name"); it != vars.end())
		return text(it->second);
	return {};
}


const std::string& Program::string(uint32_t i) const
{
	static const std::string empty;
	return i < strings.size() ? strings[i] : empty;
}

static uint32_t be32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]); }

std::shared_ptr<Program> Program::decode(const uint8_t* data, size_t length, std::string name)
{
	auto prog = std::make_shared<Program>();
	prog->name = std::move(name);
	const uint8_t* funcRaw = nullptr; size_t funcLen = 0;
	const uint8_t* opsRaw = nullptr; size_t opsLen = 0;
	size_t pos = 0;
	while (pos + 8 <= length)
	{
		const uint32_t seg = be32(data + pos), len = be32(data + pos + 4);
		pos += 8;
		if (pos + len > length) throw std::runtime_error("truncated bytecode segment");
		const uint8_t* body = data + pos;
		pos += len;
		if (seg == 1 && len >= 4) prog->gs1flags = be32(body);
		else if (seg == 2) { funcRaw = body; funcLen = len; }
		else if (seg == 3)
		{
			size_t s = 0;
			for (size_t i = 0; i < len; ++i)
			{
				if (body[i] == 0)
				{
					prog->strings.emplace_back(reinterpret_cast<const char*>(body + s), i - s);
					s = i + 1;
				}
			}
		}
		else if (seg == 4) { opsRaw = body; opsLen = len; }
		else if (seg == 0x0a && len == 0) break;
	}
	for (size_t i = 0; funcRaw != nullptr && i + 4 <= funcLen;)
	{
		const uint32_t idx = be32(funcRaw + i);
		i += 4;
		size_t e = i;
		while (e < funcLen && funcRaw[e] != 0) ++e;
		prog->functions.emplace_back(std::string{reinterpret_cast<const char*>(funcRaw + i), e - i}, idx);
		i = e + 1;
	}
	for (size_t i = 0; opsRaw != nullptr && i < opsLen;)
	{
		Op o;
		o.code = opsRaw[i++];
		const bool strOp = o.code == op::TYPE_STRING || o.code == op::TYPE_VAR;
		const bool numOp = o.code == op::TYPE_NUMBER || o.code == op::SET_INDEX || o.code == op::SET_INDEX_TRUE || o.code == op::OR || o.code == op::IF
			|| o.code == op::AND || o.code == op::WITH || o.code == op::FOREACH;
		if (strOp || numOp)
		{
			if (i >= opsLen) throw std::runtime_error("truncated operand");
			const uint8_t p = opsRaw[i++];
			o.hasArg = true;
			auto need = [&](size_t n) { if (i + n > opsLen) throw std::runtime_error("truncated operand"); };
			if (strOp)
			{
				if (p == 0xF0) { need(1); o.index = opsRaw[i]; i += 1; }
				else if (p == 0xF1) { need(2); o.index = (uint32_t(opsRaw[i]) << 8) | opsRaw[i + 1]; i += 2; }
				else if (p == 0xF2) { need(4); o.index = be32(opsRaw + i); i += 4; }
				else throw std::runtime_error(std::format("bad string prefix {:#x} at op {}", p, prog->ops.size()));
			}
			else
			{
				if (p == 0xF3) { need(1); o.number = static_cast<int8_t>(opsRaw[i]); i += 1; }
				else if (p == 0xF4) { need(2); o.number = static_cast<int16_t>((uint16_t(opsRaw[i]) << 8) | opsRaw[i + 1]); i += 2; }
				else if (p == 0xF5) { need(4); o.number = static_cast<int32_t>(be32(opsRaw + i)); i += 4; }
				else if (p == 0xF6)
				{
					size_t e = i;
					while (e < opsLen && opsRaw[e] != 0) ++e;
					o.number = num(std::string_view{reinterpret_cast<const char*>(opsRaw + i), e - i});
					i = e + 1;
				}
				else throw std::runtime_error(std::format("bad number prefix {:#x} at op {}", p, prog->ops.size()));
			}
		}
		prog->ops.push_back(o);
	}
	return prog;
}

std::string Program::disassemble() const
{
	std::string out;
	for (size_t k = 0; k < ops.size(); ++k)
	{
		for (const auto& [n, idx] : functions)
			if (idx == k) out += n + ":\n";
		const auto& o = ops[k];
		out += std::format("{:5}  {}", k, o.code);
		if (o.code == op::TYPE_STRING || o.code == op::TYPE_VAR) out += " '" + string(o.index) + "'";
		else if (o.hasArg) out += " " + numText(o.number);
		out += "\n";
	}
	return out;
}

std::string shortFunctionName(std::string_view name)
{
	auto low = lower(name);
	if (auto c = low.find(','); c != std::string::npos) low.resize(c);
	if (low.starts_with("public.")) low.erase(0, 7);
	return low;
}


ObjectPtr Host::createObject(Thread&, const std::string& type, std::vector<Value>& args)
{
	auto o = std::make_shared<ThisObject>();
	o->type = type.empty() ? "TStaticVar" : type;
	o->host = this;
	if (!args.empty() && !args[0].isNull())
	{
		o->staticName = text(args[0]);
		o->DictObject::set("name", args[0]);
	}
	return o;
}


std::string ThisObject::objType() const
{
	if (props) return props->objType();
	return host != nullptr ? type : std::string{"TServerNPC"};
}

bool ThisObject::has(const std::string& name)
{
	return DictObject::has(name) || (props && props->has(name));
}

Value ThisObject::get(const std::string& name)
{
	auto low = lower(name);
	if (instance != nullptr && low == "timeout")
		return Value(instance->timerAt > 0 ? std::max(0.0, instance->timerAt - instance->host->now()) : 0.0);
	if (auto it = vars.find(low); it != vars.end())
		return it->second;
	if (props && props->has(name))
		return props->get(name);
	if (low == "name" && instance) return Value(instance->who);
	return {};
}

void ThisObject::set(const std::string& name, const Value& value)
{
	if (instance != nullptr && lower(name) == "timeout") { const double s = num(value); instance->timerAt = s > 0 ? instance->host->now() + s : 0; return; }
	if (!hasLow(lower(name)) && props && (props->has(name) || props->storesVariables()))
		props->set(name, value);
	else
	{
		DictObject::set(name, value);
		if (onSet) onSet(lower(name), value);
		if (lower(name) == "joinedclasses" && host != nullptr && ensureInstance() != nullptr)
		{
			Thread th;
			th.instance = instance;
			std::vector<Value> classes = value.isArr() ? value.arr()->items : std::vector<Value>{};
			if (value.isStr()) for (auto& t : csvSplit(value.strRaw())) classes.emplace_back(t);
			for (const auto& c : classes)
			{
				std::vector<Value> a{c};
				Value ignored;
				instance->instanceBuiltin(th, "join", a, ignored);
			}
		}
	}
}

std::string ThisObject::str()
{
	if (props) { auto s = props->str(); if (!s.empty()) return s; }
	if (!staticName.empty() || !instance) return DictObject::str();
	return instance->who;
}

ThisObject::~ThisObject() = default;

Instance* ThisObject::ensureInstance()
{
	if (instance != nullptr) return instance;
	if (host == nullptr) return nullptr;
	owned = std::make_unique<Instance>(host, staticName.empty() ? std::string{"TStaticVar"} : staticName);
	owned->self->instance = nullptr;
	owned->self = std::shared_ptr<ThisObject>(std::shared_ptr<ThisObject>{}, this);
	instance = owned.get();
	try { host->scriptedObjectCreated(shared_from_this()); } catch (const std::bad_weak_ptr&) {}
	return instance;
}

bool ThisObject::call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out)
{
	const auto low = lower(name);
	if (instance == nullptr && host != nullptr && (low == "join" || low == "trigger" || low == "scheduleevent" || low == "settimer"))
		ensureInstance();
	if (instance == nullptr) return false;
	if (instance->hasFunction(low))
	{
		instance->call(low, args, Instance::effectivePlayer(th), &out);
		return true;
	}
	if (instance->instanceBuiltin(th, low, args, out)) return true;
	if (props && props->call(th, name, args, out)) return true;
	return instance->host->builtin(th, low, args, out);
}


Instance::Instance(Host* h, std::string w) : host(h), who(std::move(w))
{
	self = std::make_shared<ThisObject>();
	self->instance = this;
	self->host = h;
}

namespace
{
struct PendingClassCreated
{
	Instance* instance;
	FuncEntry entry;
	Value player;
};
std::vector<PendingClassCreated> g_pendingClassCreated;
int g_callDepth = 0;
}

Instance::~Instance()
{
	dead = true;
	if (self) self->instance = nullptr;
	std::erase_if(g_pendingClassCreated, [this](const PendingClassCreated& p) { return p.instance == this; });
}

void Instance::joinProgram(const std::string& className, const ProgramPtr& prog, const Value& player)
{
	joined.insert(lower(className));
	if (prog == nullptr) return;
	load(prog);
	for (const auto& [fname, idx] : prog->functions)
	{
		if (lower(shortFunctionName(fname)) != "oncreated") continue;
		g_pendingClassCreated.push_back({this, FuncEntry{prog, idx, fname}, player});
		break;
	}
}

void Instance::queueOwnCreated(const Value& player)
{
	auto it = funcs.find("oncreated");
	if (it == funcs.end() || it->second.empty()) return;
	g_pendingClassCreated.push_back({this, it->second.front(), player});
}

void Instance::runClassCreated(const FuncEntry& entry, const Value& player)
{
	auto t = std::make_unique<Thread>();
	t->instance = this;
	t->player = player;
	t->event = "onCreated";
	t->id = m_nextThread++;
	startFrame(*t, entry, {}, true, {});
	if (!run(*t)) suspended.push_back(std::move(t));
}

void Instance::runPendingClassCreated()
{
	if (g_callDepth > 0) return;
	for (int round = 0; round < 100 && !g_pendingClassCreated.empty(); ++round)
	{
		auto list = std::move(g_pendingClassCreated);
		g_pendingClassCreated.clear();
		for (auto& p : list)
		{
			if (p.instance == nullptr || p.instance->dead) continue;
			++g_callDepth;
			p.instance->runClassCreated(p.entry, p.player);
			--g_callDepth;
		}
	}
}

void Instance::reportUnknown(const std::string& what)
{
	if (reported.size() < 200 && reported.insert(lower(what)).second)
		host->unknown(*this, what);
}

void Instance::reportMissing(Thread& th, const std::string& what)
{
	if (self)
		if (Value v = self->get("scriptlogmissingfunctions"); !v.isNull() && !truth(v)) return;
	if (reported.size() < 200 && reported.insert(lower(what)).second)
		host->missingFunction(*this, what, th.frames.empty() ? th.event : th.frames.back().name);
}

static bool hasTopCode(const Program& program)
{
	size_t i = 0;
	for (size_t guard = 0; i < program.ops.size() && program.ops[i].code == op::SET_INDEX && guard < program.ops.size(); ++guard)
		i = static_cast<size_t>(program.ops[i].number);
	return i < program.ops.size() && program.ops[i].code != op::RET;
}

static void collectTopNames(const Program& program, std::set<std::string>& out)
{
	std::vector<bool> inFunction(program.ops.size(), false);
	for (const auto& [name, idx] : program.functions)
	{
		if (idx == 0 || idx >= program.ops.size() || program.ops[idx - 1].code != op::SET_INDEX) continue;
		const auto end = std::min(program.ops.size(), static_cast<size_t>(program.ops[idx - 1].number));
		for (size_t i = idx; i < end; ++i) inFunction[i] = true;
	}
	for (size_t i = 0; i < program.ops.size(); ++i)
		if (!inFunction[i] && program.ops[i].code == op::TYPE_VAR)
			out.insert(lower(program.string(program.ops[i].index)));
}

static bool isGs1EventFlag(std::string_view low)
{
	static const std::set<std::string, std::less<>> flags = {"created", "initialized", "playerlogin", "playerlogout", "playerenters",
		"playerleaves", "playertouchsme", "playertouchsother", "playerlaysitem", "playerchats", "playerhurt", "playerdies", "playerkilled",
		"compusdied", "npcwarped", "exploded", "washit", "wasshot", "waspelt", "wasthrown", "timeout", "movementfinished"};
	return flags.contains(low) || (low.starts_with("action") && low.size() > 6);
}

void Instance::runTop(const Value& player, std::string_view flag)
{
	if (inTop) return;
	inTop = true;
	struct Reset { bool& f; ~Reset() { f = false; } } reset{inTop};
	for (const auto& program : topPrograms)
	{
		auto th = std::make_unique<Thread>();
		th->instance = this;
		th->player = player;
		th->event = "(top)";
		th->topFlag = std::string{flag};
		th->id = m_nextThread++;
		startFrame(*th, FuncEntry{program, 0, "(top)"}, {}, false, {});
		if (!run(*th))
			suspended.push_back(std::move(th));
	}
}

void Instance::load(const ProgramPtr& program)
{
	if (!program) return;
	for (const auto& [name, idx] : program->functions)
		funcs[shortFunctionName(name)].push_back(FuncEntry{program, idx, name});
	if (program->ops.empty()) return;
	if (hasTopCode(*program))
	{
		topPrograms.push_back(program);
		collectTopNames(*program, topNames);
	}
	auto th = std::make_unique<Thread>();
	th->instance = this;
	th->event = "(top)";
	th->id = m_nextThread++;
	startFrame(*th, FuncEntry{program, 0, "(top)"}, {}, false, {});
	if (!run(*th))
		suspended.push_back(std::move(th));
}

bool Instance::isPublicFunction(std::string_view name) const
{
	auto it = funcs.find(lower(name));
	if (it == funcs.end()) return false;
	for (const auto& f : it->second)
		if (lower(f.name).starts_with("public.")) return true;
	return false;
}

bool Instance::hasFunction(std::string_view name) const
{
	auto it = funcs.find(lower(name));
	return it != funcs.end() && !it->second.empty();
}

namespace
{
std::vector<Thread*> g_running;
constexpr size_t MaxCallers = 256;

ObjectPtr callObjectOf(Instance* inst)
{
	if (inst == nullptr || !inst->self) return nullptr;
	if (inst->self->props) return inst->self->props;
	try { return inst->self->shared_from_this(); }
	catch (const std::bad_weak_ptr&) { return ObjectPtr{inst->self}; }
}
}

bool Instance::call(std::string_view name, std::vector<Value> args, Value player, Value* result, std::string_view event)
{
	auto it = funcs.find(lower(name));
	if (it == funcs.end() || it->second.empty())
		return false;
	auto list = it->second;
	auto th = std::make_unique<Thread>();
	th->instance = this;
	th->player = std::move(player);
	th->event = event.empty() ? std::string{name} : std::string{event};
	th->id = m_nextThread++;
	if (!g_running.empty())
	{
		const Thread* caller = g_running.back();
		th->callers = caller->callers;
		const ObjectPtr callerObject = callObjectOf(caller->instance);
		for (const auto& fr : caller->frames)
			if (th->callers.size() < MaxCallers) th->callers.push_back({fr.name, callerObject});
	}
	if (lower(name) == "oncreated")
		std::erase_if(g_pendingClassCreated, [this, &list](const PendingClassCreated& p) {
			return p.instance == this && std::ranges::any_of(list, [&p](const FuncEntry& e) { return e.program == p.entry.program && e.index == p.entry.index; });
		});
	std::vector<FuncEntry> pending(list.begin() + 1, list.end());
	startFrame(*th, list.front(), std::move(args), true, std::move(pending));
	++g_callDepth;
	const bool done = run(*th);
	--g_callDepth;
	if (result) *result = done ? th->result : Value{};
	if (!done)
	{
		if (suspended.size() >= 1000)
		{
			host->error(*this, "more than 1000 sleeping calls; the oldest is dropped");
			suspended.erase(suspended.begin());
		}
		suspended.push_back(std::move(th));
	}
	runPendingClassCreated();
	return true;
}

bool Instance::fireEvent(std::string_view name, std::vector<Value> args, Value player)
{
	std::string target = "on" + std::string{name};
	if (!hasFunction(target) && lower(name).starts_with("on") && hasFunction(name))
		target = std::string{name};
	const auto low = lower(name);
	const bool flagRead = isGs1EventFlag(low) && topNames.contains(low);
	if (!hasFunction(target))
	{
		if (!flagRead) return false;
		runTop(player, low);
		return true;
	}
	runTop(player, flagRead ? std::string_view{low} : std::string_view{});
	return call(target, std::move(args), std::move(player), nullptr, name);
}

void Instance::tick(double now)
{
	if (dead) return;
	if (!suspended.empty())
	{
		std::vector<std::unique_ptr<Thread>> ready;
		for (auto it = suspended.begin(); it != suspended.end();)
		{
			Thread& th = **it;
			const bool due = th.waiting ? (th.waitSucceeded || (th.wakeAt > 0 && now >= th.wakeAt)) : now >= th.wakeAt;
			if (due) { ready.push_back(std::move(*it)); it = suspended.erase(it); }
			else ++it;
		}
		for (auto& th : ready)
		{
			if (th->waiting)
			{
				th->waiting = false;
				if (!th->frames.empty()) th->frames.back().stack.emplace_back(Value::boolean(th->waitSucceeded));
				th->waitSucceeded = false;
			}
			if (!run(*th) && !dead)
				suspended.push_back(std::move(th));
		}
	}
	if (timerAt > 0 && now >= timerAt)
	{
		timerAt = 0;
		fireEvent("timeout", {}, {});
	}
	if (!scheduled.empty())
	{
		std::vector<Scheduled> due;
		for (auto it = scheduled.begin(); it != scheduled.end();)
		{
			if (now >= it->at) { due.push_back(std::move(*it)); it = scheduled.erase(it); }
			else ++it;
		}
		for (auto& s : due)
			fireEvent(s.event, std::move(s.args), s.player);
	}
	runPendingClassCreated();
}

bool Instance::instanceBuiltin(Thread& th, const std::string& low, std::vector<Value>& args, Value& out)
{
	auto arg = [&](size_t i) -> Value { return i < args.size() ? args[i] : Value{}; };
	if (low == "join")
	{
		const auto cls = lower(text(arg(0)));
		if (cls.empty() || joined.contains(cls)) return true;
		joined.insert(cls);
		if (auto prog = host->loadClass(*this, text(arg(0))); prog != nullptr)
		{
			joinProgram(cls, prog, th.player);
		}
		return true;
	}
	if (low == "hasfunction") { out = Value::boolean(hasFunction(lower(text(arg(0))))); return true; }
	if (low == "isinclass") { out = Value::boolean(joined.contains(lower(text(arg(0))))); return true; }
	if (low == "getcallstack")
	{
		std::vector<Value> list;
		auto entry = [&](const std::string& name, const ObjectPtr& obj) {
			auto e = std::make_shared<DictObject>();
			e->type = "TScriptCallStackEntry";
			e->set("name", Value(name));
			if (obj) e->set("scriptcallobject", Value(obj));
			list.emplace_back(ObjectPtr{e});
		};
		for (const auto& c : th.callers) entry(c.name, c.object.lock());
		const ObjectPtr own = callObjectOf(th.instance);
		for (const auto& fr : th.frames) entry(fr.name, own);
		out = Value(makeArray(std::move(list)));
		return true;
	}
	if (low == "settimer")
	{
		const double secs = num(arg(0));
		timerAt = secs > 0 ? host->now() + secs : 0;
		return true;
	}
	if (low == "scheduleevent")
	{
		if (scheduled.size() < 1000)
		{
			std::vector<Value> rest(args.size() > 2 ? args.begin() + 2 : args.end(), args.end());
			scheduled.push_back(Scheduled{host->now() + std::max(0.0, num(arg(0))), text(arg(1)), std::move(rest), effectivePlayer(th)});
			if (std::getenv("GS2_DEBUG") != nullptr && host != nullptr)
				host->debug(*this, std::format("scheduleevent {} (from {} event {}, player {})", text(arg(1)), th.instance ? th.instance->who : std::string{"?"},
					th.event, effectivePlayer(th).isObj() ? "yes" : "NO"));
		}
		return true;
	}
	if (low == "cancelevents")
	{
		const auto ev = lower(text(arg(0)));
		std::erase_if(scheduled, [&](const Scheduled& s) { return lower(s.event) == ev; });
		return true;
	}
	if (low == "catchevent" || low == "uncatchevent")
	{
		const Value src = arg(0);
		if (src.isObj())
		{
			const auto ev = text(arg(1));
			if (low == "catchevent") host->catchEvent(*this, src.obj(), ev, args.size() > 2 ? text(arg(2)) : ev);
			else host->uncatchEvent(*this, src.obj(), ev);
		}
		return true;
	}
	if (low == "trigger")
	{
		const auto ev = text(arg(0));
		std::vector<Value> rest(args.size() > 1 ? args.begin() + 1 : args.end(), args.end());
		host->notifyCatchers(self, ev, rest, effectivePlayer(th));
		fireEvent(ev, std::move(rest), effectivePlayer(th));
		host->wake(who, ev);
		return true;
	}
	return false;
}

void Instance::wake(const std::string& target, const std::string& event)
{
	for (auto& th : suspended)
		if (th->waiting && lower(th->waitTarget) == lower(target) && lower(th->waitEvent) == lower(event))
			th->waitSucceeded = true;
}

void Instance::startFrame(Thread& th, const FuncEntry& f, std::vector<Value> args, bool keepResult, std::vector<FuncEntry> pending)
{
	if (th.frames.size() >= MaxDepth)
		throw ScriptError("too many nested calls");
	Frame fr;
	fr.program = f.program;
	fr.pc = f.index;
	fr.temp = std::make_shared<DictObject>();
	fr.temp->type = "TTempVars";
	fr.args = std::move(args);
	fr.withBase = th.withs.size();
	fr.keepResult = keepResult;
	fr.pending = std::move(pending);
	{
		std::string_view n = f.name;
		if (const auto comma = n.find(','); comma != std::string_view::npos) n = n.substr(0, comma);
		if (const auto dot = n.rfind('.'); dot != std::string_view::npos) n = n.substr(dot + 1);
		fr.name = std::string{n};
	}
	th.frames.push_back(std::move(fr));
}

void Instance::finishFrame(Thread& th, Value ret)
{
	Frame fr = std::move(th.frames.back());
	th.frames.pop_back();
	if (th.withs.size() > fr.withBase)
		th.withs.resize(fr.withBase);
	if (!fr.pending.empty())
	{
		FuncEntry next = fr.pending.front();
		std::vector<FuncEntry> rest(fr.pending.begin() + 1, fr.pending.end());
		startFrame(th, next, std::move(fr.args), fr.keepResult, std::move(rest));
		return;
	}
	if (th.frames.empty())
		th.result = std::move(ret);
	else if (fr.keepResult)
		th.frames.back().stack.emplace_back(std::move(ret));
}

Value Instance::selfValue()
{
	try { return Value(self->shared_from_this()); }
	catch (const std::bad_weak_ptr&) { return Value(ObjectPtr{self}); }
}

Value Instance::pathBase(Thread& th, const Ref& r, std::vector<std::string>& path)
{
	path.insert(path.begin(), r.name);
	const Ref* cur = &r;
	for (int guard = 0; guard < 16; ++guard)
	{
		if (!cur->objRef || !cur->objRef->isRef()) return {};
		const Ref& up = *std::get<RefPtr>(cur->objRef->v);
		if (up.kind != Ref::MEMBER) return {};
		path.insert(path.begin(), up.name);
		if (up.obj.isObj()) return up.obj;
		if (!up.obj.isNull()) return {};
		cur = &up;
	}
	return {};
}

Value Instance::val(Thread& th, const Item& it)
{
	switch (it.v.index())
	{
		case 0: return std::get<Value>(it.v);
		case 1: return getRef(th, *std::get<RefPtr>(it.v));
		default: return {};
	}
}

Value Instance::getAttr(const Value& o, const std::string& name)
{
	if (o.isObj()) return o.obj()->get(name);
	auto low = lower(name);
	if (o.isArr() && (low == "size" || low == "length")) return Value(o.arr()->items.size());
	if (o.isStr() && low == "name") return o;
	if (o.isStr() && low == "length") return Value(o.strRaw().size());
	return {};
}

Value Instance::indexValue(const Value& o, const Value& idx)
{
	if (o.isArr())
	{
		const double d = num(idx);
		if (d >= 0 && d < static_cast<double>(o.arr()->items.size())) return o.arr()->items[static_cast<size_t>(d)];
		return {};
	}
	if (o.isStr())
	{
		const auto list = csvSplit(o.strRaw());
		const double d = num(idx);
		if (d >= 0 && d < static_cast<double>(list.size())) return Value(list[static_cast<size_t>(d)]);
		return {};
	}
	if (o.isObj()) return o.obj()->get(text(idx));
	return {};
}

Value Instance::effectivePlayer(const Thread& th)
{
	for (auto it = th.withs.rbegin(); it != th.withs.rend(); ++it)
		if (*it && (*it)->withKeepsThis()) return Value(*it);
	return th.player;
}

Value Instance::thisValue(Thread& th)
{
	for (auto it = th.withs.rbegin(); it != th.withs.rend(); ++it)
		if (*it && !(*it)->withKeepsThis()) return Value(*it);
	return selfValue();
}

Value Instance::readName(Thread& th, const std::string& name)
{
	const auto low = lower(name);
	if (!th.topFlag.empty() && low == th.topFlag) return Value(1.0);
	for (auto it = th.withs.rbegin(); it != th.withs.rend(); ++it)
		if (*it && (*it)->has(name)) return (*it)->get(name);
	if (!th.frames.empty())
	{
		auto& fr = th.frames.back();
		if (auto v = fr.temp->vars.find(low); v != fr.temp->vars.end()) return v->second;
		if (low == "params") return Value(makeArray(th.frames.front().args));
		if (low == "temp") return Value(ObjectPtr{fr.temp});
	}
	if (low == "this") return thisValue(th);
	if (low == "thiso") return selfValue();
	if (low == "timeout") return Value(timerAt > 0 ? std::max(0.0, timerAt - host->now()) : 0.0);
	Value out;
	if (host->global(th, low, out)) return out;
	if (self->props && self->props->isProperty(name)) return self->props->get(name);
	if (hasFunction(low))
	{
		Value r;
		call(low, {}, effectivePlayer(th), &r);
		return r;
	}
	if (auto* g = host->globals(); g != nullptr && g->hasLow(low)) return g->get(name);
	Value named;
	if (host->namedObject(name, named)) return named;
	if (Value v = self->get(name); !v.isNull()) return v;
	return {};
}

void Instance::assignName(Thread& th, const std::string& name, const Value& v)
{
	const auto low = lower(name);
	for (auto it = th.withs.rbegin(); it != th.withs.rend(); ++it)
		if (*it && (*it)->has(name)) { (*it)->set(name, v); return; }
	if (!th.frames.empty())
	{
		auto& temp = th.frames.back().temp;
		if (temp->hasLow(low)) { temp->set(name, v); return; }
	}
	if (low == "timeout") { const double s = num(v); timerAt = s > 0 ? host->now() + s : 0; return; }
	if (self->props && self->props->isProperty(name)) { self->props->set(name, v); return; }
	if (auto* g = host->globals(); g != nullptr && !self->hasLow(low)) { g->set(name, v); return; }
	self->set(name, v);
}

Value Instance::getRef(Thread& th, const Ref& r)
{
	switch (r.kind)
	{
		case Ref::VAR: return readName(th, r.name);
		case Ref::MEMBER:
		{
			if (r.obj.isNull())
			{
				std::vector<std::string> path;
				if (Value base = pathBase(th, r, path); base.isObj())
				{
					Value v;
					if (base.obj()->getPath(path, v)) return v;
				}
			}
			return getAttr(r.obj, r.name);
		}
		case Ref::INDEX: return indexValue(r.container ? val(th, *r.container) : Value{}, r.index);
	}
	return {};
}

namespace
{
bool sameVariable(const Ref& a, const Ref& b)
{
	if (a.kind != b.kind || lower(a.name) != lower(b.name)) return false;
	if (a.kind == Ref::VAR) return true;
	if (a.kind == Ref::MEMBER) return a.obj.isObj() && b.obj.isObj() && a.obj.obj() == b.obj.obj();
	return false;
}
}

void Instance::setRef(Thread& th, const Ref& r, const Value& v)
{
	switch (r.kind)
	{
		case Ref::VAR: assignName(th, r.name, v); return;
		case Ref::MEMBER:
			if (r.obj.isObj()) r.obj.obj()->set(r.name, v);
			else
			{
				std::vector<std::string> path;
				if (Value base = pathBase(th, r, path); base.isObj()) base.obj()->setPath(path, v);
			}
			return;
		case Ref::INDEX:
		{
			Value o = r.container ? val(th, *r.container) : Value{};
			const bool listText = o.isStr() && !o.strRaw().empty();
			const Ref* store = r.container && r.container->isRef() ? std::get<RefPtr>(r.container->v).get() : nullptr;
			if (store == nullptr && listText && r.container && r.container->origin) store = r.container->origin.get();
			if (o.isNull() || (o.isNum() && o.numRaw() == 0) || o.isStr())
			{
				if (store != nullptr)
				{
					std::vector<Value> items;
					if (listText) for (auto& t : csvSplit(o.strRaw())) items.emplace_back(t);
					o = Value(makeArray(std::move(items)));
					if (o.isArr())
					{
						const double d = num(r.index);
						if (d >= 0 && d < static_cast<double>(MaxArray))
						{
							auto& v2 = o.arr()->items;
							if (v2.size() <= static_cast<size_t>(d)) v2.resize(static_cast<size_t>(d) + 1, Value(0.0));
							v2[static_cast<size_t>(d)] = v;
						}
					}
					setRef(th, *store, o);
					if (listText)
					{
						if (!th.frames.empty())
							for (auto it = th.frames.back().foreachBind.begin(); it != th.frames.back().foreachBind.end(); ++it)
							{
								auto& bind = it->second;
								if (!bind.target || !bind.target->isRef() || !sameVariable(*std::get<RefPtr>(bind.target->v), *store)) continue;
								if (bind.source && bind.index < bind.source->items.size())
									if (auto& el = bind.source->items[bind.index]; el.isStr() && el.strRaw() == bind.original) el = o;
								th.frames.back().foreachBind.erase(it);
								break;
							}
					}
					return;
				}
			}
			if (o.isArr())
			{
				const double d = num(r.index);
				if (d >= 0 && d < static_cast<double>(MaxArray))
				{
					auto& items = o.arr()->items;
					const auto i = static_cast<size_t>(d);
					if (items.size() <= i) items.resize(i + 1, Value(0.0));
					items[i] = v;
					const RefPtr from = !r.container ? RefPtr{} : r.container->isRef() ? std::get<RefPtr>(r.container->v) : r.container->origin;
					if (from && from->kind == Ref::MEMBER)
						if (const Value again = getRef(th, *from); !again.isArr() || again.arr() != o.arr())
							setRef(th, *from, o);
				}
			}
			else if (o.isObj())
				o.obj()->set(text(r.index), v);
			return;
		}
	}
}

void Instance::assignItem(Thread& th, const Item& target, const Value& v)
{
	if (target.isRef()) setRef(th, *std::get<RefPtr>(target.v), v);
	else if (const auto* x = std::get_if<Value>(&target.v); x && x->isStr() && !x->strRaw().empty()) assignName(th, x->strRaw(), v);
}

std::vector<Value> Instance::items(const Value& o)
{
	std::vector<Value> out;
	if (o.isArr()) return o.arr()->items;
	if (o.isStr())
	{
		for (auto& t : csvSplit(o.strRaw())) out.emplace_back(std::move(t));
		return out;
	}
	if (o.isObj())
		for (auto& n : o.obj()->varNames()) out.emplace_back(n);
	return out;
}

Value Instance::makevar(Thread& th, const std::string& path)
{
	std::vector<std::string> parts;
	size_t s = 0;
	for (size_t i = 0; i <= path.size(); ++i)
		if (i == path.size() || path[i] == '.')
		{
			if (i > s) parts.push_back(path.substr(s, i - s));
			s = i + 1;
		}
	if (parts.empty()) return {};
	auto funcRef = [](Value target, const std::string& name) {
		auto f = std::make_shared<FuncRefObject>();
		f->target = std::move(target);
		f->name = name;
		return Value(ObjectPtr{f});
	};
	if (parts.size() == 1 && hasFunction(lower(parts[0]))) return funcRef(selfValue(), parts[0]);
	Value o = readName(th, parts[0]);
	for (size_t k = 1; k < parts.size(); ++k)
	{
		if (k == parts.size() - 1 && o.isObj())
		{
			auto* inst = o.obj()->scriptInstance();
			if (inst && inst->hasFunction(lower(parts[k])) && (inst == this || inst->isPublicFunction(lower(parts[k])))) return funcRef(o, parts[k]);
			if (!o.obj()->has(parts[k]) && dynamic_cast<DictObject*>(o.obj().get()) == nullptr) return funcRef(o, parts[k]);
		}
		o = getAttr(o, parts[k]);
	}
	return o;
}

static double typeCode(const Value& x)
{
	if (x.isNull()) return -1.0;
	if (x.isObj() && x.obj() && x.obj()->destroyed()) return 0.0;
	if (x.isStr()) return 1.0;
	if (x.isArr()) return x.arr() && !x.arr()->items.empty() ? 3.0 : 2.0;
	if (x.isNum()) return 0.0;
	if (auto* d = dynamic_cast<DictObject*>(x.obj().get()); d && d->group) return -1.0;
	return 2.0;
}

static bool sortLess(const Value& a, const Value& b)
{
	if (a.isStr() != b.isStr()) return !a.isStr();
	if (!a.isStr()) return num(a) < num(b);
	return lower(a.strRaw()) < lower(b.strRaw());
}

bool Instance::callMethod(Thread& th, const Value& o, const std::string& name, std::vector<Value>& args, Value& out)
{
	const auto low = lower(name);
	auto arg = [&](size_t i) -> Value { return i < args.size() ? args[i] : Value{}; };
	if (o.isObj())
	{
		if (auto* inst = o.obj()->scriptInstance(); inst != nullptr && inst != this && inst->hasFunction(low))
		{
			if (!inst->isPublicFunction(low))
			{
				if (std::getenv("GS2_DEBUG") != nullptr && host != nullptr)
					host->debug(*this, std::format("function {}.{} not accessible (not public) in event {}", inst->who, name, th.event));
				out = Value(0.0);
				return true;
			}
			inst->call(low, args, Instance::effectivePlayer(th), &out);
			return true;
		}
		if (o.obj()->call(th, name, args, out)) return true;
	}
	if (o.isObj())
	{
		if (auto* d = dynamic_cast<DictObject*>(o.obj().get()); d != nullptr)
		{
			if (low == "savevarstoarray")
			{
				std::vector<Value> lines;
				for (const auto& n : d->order)
					if (auto it = d->vars.find(n); it != d->vars.end() && !it->second.isObj())
						lines.emplace_back(n + "=" + text(it->second));
				out = Value(makeArray(std::move(lines)));
				return true;
			}
			auto loadPairs = [&](const std::vector<Value>& lines) {
				for (const auto& l : lines)
				{
					const auto s = text(l);
					if (auto eq = s.find('='); eq != std::string::npos && eq > 0) d->set(s.substr(0, eq), Value(s.substr(eq + 1)));
				}
			};
			if (low == "loadvarsfromarray") { if (arg(0).isArr()) loadPairs(arg(0).arr()->items); return true; }
			if (low == "loadvars" || low == "savevars")
			{
				const auto path = text(arg(0));
				if (low == "loadvars")
				{
					std::string data;
					if (host->readFile(*this, path, data))
					{
						std::vector<Value> lines;
						size_t s = 0;
						for (size_t i = 0; i <= data.size(); ++i)
							if (i == data.size() || data[i] == '\n') { auto l = data.substr(s, i - s); if (!l.empty() && l.back() == '\r') l.pop_back(); lines.emplace_back(l); s = i + 1; }
						loadPairs(lines);
					}
				}
				else
				{
					std::string data;
					for (const auto& n : d->order)
						if (auto it = d->vars.find(n); it != d->vars.end() && !it->second.isObj()) data += n + "=" + text(it->second) + "\n";
					host->writeFile(*this, path, data, false);
				}
				return true;
			}
			if (low == "clearvars") { d->vars.clear(); d->order.clear(); return true; }
			if (low == "clearemptyvars")
			{
				std::erase_if(d->order, [&](const std::string& n) {
					auto it = d->vars.find(n);
					if (it == d->vars.end()) return true;
					const Value& v = it->second;
					const bool empty = v.isNull() || (v.isStr() && v.strRaw().empty()) || (v.isNum() && v.numRaw() == 0) || (v.isArr() && v.arr()->items.empty());
					if (empty) d->vars.erase(it);
					return empty;
				});
				return true;
			}
			if (low == "copyfrom")
			{
				const Value src = arg(0);
				if (src.isObj())
				{
					auto copyValue = [](const Value& v) { return v.isArr() ? Value(makeArray(std::vector<Value>(v.arr()->items))) : v; };
					if (auto* sd = dynamic_cast<DictObject*>(src.obj().get()); sd != nullptr)
					{
						for (const auto& n : sd->order)
							if (auto it = sd->vars.find(n); it != sd->vars.end()) d->set(n, copyValue(it->second));
					}
					else
						for (const auto& n : src.obj()->varNames()) d->set(n, copyValue(src.obj()->get(n)));
				}
				return true;
			}
			if (low == "geteditvarnames")
			{
				std::vector<Value> names;
				for (const auto& n : d->order) if (d->vars.contains(n)) names.emplace_back(n);
				out = Value(makeArray(std::move(names)));
				return true;
			}
			if (low == "getstaticvarnames") { out = Value(makeArray()); return true; }
			if (low == "isinclass") { out = Value::boolean(false); return true; }
			if (low == "hasfunction")
			{
				auto* inst = o.obj()->scriptInstance();
				out = Value::boolean(inst != nullptr && inst->hasFunction(lower(text(arg(0)))));
				return true;
			}
			if (low == "getvarnames" || low == "getdynamicvarnames")
			{
				std::vector<Value> names;
				for (const auto& n : d->order) if (d->vars.contains(n)) names.emplace_back(n);
				out = Value(makeArray(std::move(names)));
				return true;
			}
			if (low == "destroy") { host->destroyObject(o.obj()); return true; }
		}
	}
	if (low == "type")
	{
		out = Value(typeCode(o));
		return true;
	}
	if (low == "objecttype") { out = Value(o.isObj() ? o.obj()->objType() : std::string{}); return true; }
	if (o.isArr())
	{
		auto& v = o.arr()->items;
		if (low == "size" || low == "length") { out = Value(v.size()); return true; }
		if (low == "add") { if (v.size() < MaxArray) v.push_back(arg(0)); return true; }
		if (low == "clear") { v.clear(); return true; }
		if (low == "remove" || low == "delete")
		{
			const double d = num(arg(0));
			if (d >= 0 && d < static_cast<double>(v.size())) v.erase(v.begin() + static_cast<ptrdiff_t>(d));
			return true;
		}
		if (low == "insert")
		{
			const auto i = static_cast<size_t>(std::clamp(num(arg(0)), 0.0, static_cast<double>(v.size())));
			if (v.size() < MaxArray) v.insert(v.begin() + static_cast<ptrdiff_t>(i), arg(1));
			return true;
		}
		if (low == "index")
		{
			out = Value(-1.0);
			for (size_t i = 0; i < v.size(); ++i)
				if (sameItem(v[i], arg(0))) { out = Value(i); break; }
			return true;
		}
		if (low == "addarray")
		{
			if (arg(0).isArr())
				for (auto& x : arg(0).arr()->items) if (v.size() < MaxArray) v.push_back(x);
			return true;
		}
		if (low == "sortascending") { std::stable_sort(v.begin(), v.end(), sortLess); return true; }
		if (low == "sortdescending") { std::stable_sort(v.begin(), v.end(), [](auto& a, auto& b) { return sortLess(b, a); }); return true; }
		if (low == "tostring") { out = Value(text(o)); return true; }
		if (low == "loadlines")
		{
			std::string data;
			v.clear();
			if (host->readFile(*this, text(arg(0)), data))
			{
				size_t s = 0;
				for (size_t i = 0; i <= data.size() && v.size() < MaxArray; ++i)
					if (i == data.size() || data[i] == '\n')
					{
						auto l = data.substr(s, i - s);
						if (!l.empty() && l.back() == '\r') l.pop_back();
						if (!(i == data.size() && l.empty())) v.emplace_back(l);
						s = i + 1;
					}
			}
			return true;
		}
		if (low == "savelines")
		{
			std::string data;
			for (const auto& x : v) { data += text(x); data += '\n'; }
			host->writeFile(*this, text(arg(0)), data, truth(arg(1)));
			return true;
		}
		if (low == "loadfolder")
		{
			v.clear();
			for (auto& f : host->listFiles(*this, text(arg(0)), truth(arg(1))))
				if (v.size() < MaxArray) v.emplace_back(f);
			return true;
		}
		if (low == "subarray")
		{
			const auto st = static_cast<size_t>(std::max(0.0, num(arg(0))));
			const auto n = args.size() > 1 ? static_cast<size_t>(std::max(0.0, num(arg(1)))) : v.size();
			std::vector<Value> sub;
			for (size_t i = st; i < v.size() && sub.size() < n; ++i) sub.push_back(v[i]);
			out = Value(makeArray(std::move(sub)));
			return true;
		}
	}
	if (o.isNull()) return false;
	const std::string s = text(o);
	if (o.isStr() || o.isNum() || o.isArr())
	{
		if (low == "length") { out = Value(s.size()); return true; }
		if (low == "size") { out = Value(csvSplit(s).size()); return true; }
		if (low == "index")
		{
			const auto list = csvSplit(s);
			out = Value(-1.0);
			for (size_t i = 0; i < list.size(); ++i) if (sameItem(Value(list[i]), arg(0))) { out = Value(i); break; }
			return true;
		}
		if (low == "substring")
		{
			const auto a = static_cast<long long>(num(arg(0)));
			const long long n = args.size() > 1 ? static_cast<long long>(num(arg(1))) : -1;
			if (a < 0 || static_cast<size_t>(a) >= s.size()) { out = Value(std::string{}); return true; }
			out = Value(n >= 0 ? s.substr(static_cast<size_t>(a), static_cast<size_t>(n)) : s.substr(static_cast<size_t>(a)));
			return true;
		}
		if (low == "pos")
		{
			const auto sub = text(arg(0));
			const auto p = sub.empty() ? std::string::npos : s.find(sub);
			out = Value(p == std::string::npos ? -1.0 : static_cast<double>(p));
			return true;
		}
		if (low == "starts") { out = Value::boolean(lower(s).starts_with(lower(text(arg(0))))); return true; }
		if (low == "ends") { out = Value::boolean(lower(s).ends_with(lower(text(arg(0))))); return true; }
		if (low == "contains") { out = Value::boolean(lower(s).find(lower(text(arg(0)))) != std::string::npos); return true; }
		if (low == "trim")
		{
			size_t a = 0, b = s.size();
			while (a < b && isSpace(s[a])) ++a;
			while (b > a && isSpace(s[b - 1])) --b;
			out = Value(s.substr(a, b - a));
			return true;
		}
		if (low == "lower") { out = Value(lower(s)); return true; }
		if (low == "escape")
		{
			std::string r;
			r.reserve(s.size());
			for (const char c : s) { r += c; if (c == '\'') r += '\''; }
			out = Value(r);
			return true;
		}
		if (low == "upper") { std::string u = s; for (auto& c : u) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); out = Value(u); return true; }
		if (low == "charat")
		{
			const double d = num(arg(0));
			out = Value(d >= 0 && d < static_cast<double>(s.size()) ? std::string(1, s[static_cast<size_t>(d)]) : std::string{});
			return true;
		}
		if (low == "replace")
		{
			const auto from = text(arg(0)), to = text(arg(1));
			std::string r = s;
			if (!from.empty())
				for (size_t p = r.find(from); p != std::string::npos; p = r.find(from, p + to.size())) r.replace(p, from.size(), to);
			out = Value(r);
			return true;
		}
		if (low == "loadstring")
		{
			std::string data;
			out = Value(host->readFile(*this, text(arg(0)), data) ? data : std::string{});
			return true;
		}
		if (low == "savestring")
		{
			host->writeFile(*this, text(arg(0)), s, truth(arg(1)));
			return true;
		}
		if (low == "tokenize")
		{
			const std::string seps = args.empty() ? std::string{" ,\t\n"} : text(arg(0));
			std::vector<Value> toks;
			for (auto& t : graalTokenize(s, seps)) toks.emplace_back(std::move(t));
			out = Value(makeArray(std::move(toks)));
			return true;
		}
	}
	return false;
}

bool Instance::doCall(Thread& th, const Item& f, std::vector<Value>& args, Value& out)
{
	if (f.isRef() && std::get<RefPtr>(f.v)->kind == Ref::MEMBER)
	{
		const Ref& r = *std::get<RefPtr>(f.v);
		const auto low = lower(r.name);
		if (r.obj.isObj() && r.obj.obj()->scriptInstance() == this)
		{
			if (auto it = funcs.find(low); it != funcs.end() && !it->second.empty())
			{
				auto list = it->second;
				startFrame(th, list.front(), std::move(args), true, std::vector<FuncEntry>(list.begin() + 1, list.end()));
				return true;
			}
		}
		if (low == "loadstring" && r.objRef && r.objRef->isRef())
		{
			std::string data;
			const bool ok = host->readFile(*this, args.empty() ? std::string{} : text(args[0]), data);
			setRef(th, *std::get<RefPtr>(r.objRef->v), Value(ok ? data : std::string{}));
			out = Value::boolean(ok);
			return false;
		}
		if (callMethod(th, r.obj, r.name, args, out)) return false;
		static const std::set<std::string> makesList{"add", "addarray", "insert", "loadlines", "loadfolder", "clear", "savelines", "sortascending", "sortdescending"};
		if ((r.obj.isNull() || (r.obj.isStr() && r.obj.strRaw().empty()) || (r.obj.isNum() && r.obj.numRaw() == 0)) && r.objRef && r.objRef->isRef() && makesList.contains(low))
		{
			Value list(makeArray());
			setRef(th, *std::get<RefPtr>(r.objRef->v), list);
			callMethod(th, list, r.name, args, out);
			setRef(th, *std::get<RefPtr>(r.objRef->v), list);
			return false;
		}
		if (r.obj.isStr() && r.objRef && r.objRef->isRef() && makesList.contains(low))
		{
			std::vector<Value> items;
			for (auto& t : csvSplit(r.obj.strRaw())) items.emplace_back(t);
			Value list(makeArray(std::move(items)));
			callMethod(th, list, r.name, args, out);
			setRef(th, *std::get<RefPtr>(r.objRef->v), list);
			return false;
		}
		const bool onEmpty = r.obj.isNull() || (r.obj.isStr() && r.obj.strRaw().empty()) || (r.obj.isNum() && r.obj.numRaw() == 0);
		{
			std::string target = r.objRef && r.objRef->isRef() ? std::get<RefPtr>(r.objRef->v)->name : std::string{};
			if (target.empty() && r.obj.isObj()) target = r.obj.obj()->objType();
			reportMissing(th, target + "." + r.name);
		}
		if (std::getenv("GS2_DEBUG") != nullptr && host != nullptr)
		{
			auto shown = r.obj.isObj() ? r.obj.obj()->objType() : text(r.obj);
			if (shown.size() > 60) shown = shown.substr(0, 60) + "...";
			host->debug(*this, std::format("{}() on {} [{}] (member '{}') in event {}", r.name, onEmpty ? "an empty value" : "type " +
				numText(typeCode(r.obj)), shown, r.objRef && r.objRef->isRef() ? std::get<RefPtr>(r.objRef->v)->name : std::string{}, th.event));
		}
		out = Value(0.0);
		return false;
	}
	std::string name;
	if (f.isRef()) name = std::get<RefPtr>(f.v)->name;
	else
	{
		Value fv = val(th, f);
		if (fv.isObj())
			if (auto* fr = dynamic_cast<FuncRefObject*>(fv.obj().get()); fr != nullptr)
			{
				Ref member;
				member.kind = Ref::MEMBER;
				member.obj = fr->target;
				member.name = fr->name;
				return doCall(th, Item{std::make_shared<Ref>(member)}, args, out);
			}
		name = text(fv);
	}
	const auto low = lower(name);
	if (auto it = funcs.find(low); it != funcs.end() && !it->second.empty())
	{
		auto list = it->second;
		startFrame(th, list.front(), std::move(args), true, std::vector<FuncEntry>(list.begin() + 1, list.end()));
		return true;
	}
	if (self->call(th, name, args, out)) return false;
	reportMissing(th, name);
	out = Value(0.0);
	return false;
}


bool Instance::run(Thread& th)
{
	g_running.push_back(&th);
	struct Leave { ~Leave() { g_running.pop_back(); } } leave;
	th.steps = 0;
	th.budgetStart = host->now();
	try
	{
		while (!th.frames.empty())
		{
			if (dead) { th.finished = true; return true; }
			Frame* fr = &th.frames.back();
			const auto& ops = fr->program->ops;
			if (fr->pc >= ops.size())
			{
				finishFrame(th, {});
				continue;
			}
			const Op o = ops[fr->pc++];
			auto& stack = fr->stack;
			if (++th.steps > MaxSteps)
				throw ScriptError("too many operations without a sleep (endless loop?)");
			if ((th.steps & 4095) == 0 && host->now() - th.budgetStart > MaxSeconds)
				throw ScriptError("the script ran too long without a sleep");

			auto pop = [&]() -> Item {
				if (stack.empty()) return Item{Value{}};
				Item x = std::move(stack.back());
				stack.pop_back();
				return x;
			};
			auto popVal = [&]() -> Value { Item x = pop(); return val(th, x); };
			auto popNum = [&]() -> double { return num(popVal()); };
			auto push = [&](Value v) { stack.emplace_back(std::move(v)); };
			auto topVal = [&]() -> Value { return stack.empty() ? Value{} : val(th, stack.back()); };
			auto setTop = [&](Value v) { if (stack.empty()) stack.emplace_back(std::move(v)); else stack.back() = Item{std::move(v)}; };
			auto jump = [&](double target) { fr->pc = target < 0 ? ops.size() : static_cast<size_t>(target); };
			auto popArgs = [&]() -> std::vector<Value> {
				std::vector<Value> a;
				while (!stack.empty())
				{
					Item x = pop();
					if (x.isMark()) break;
					a.push_back(val(th, x));
				}
				return a;
			};
			auto makeRef = [](Ref::Kind k) { auto r = std::make_shared<Ref>(); r->kind = k; return r; };

			switch (o.code)
			{
				case op::TYPE_NUMBER: push(Value(o.number)); break;
				case op::TYPE_STRING: push(Value(fr->program->string(o.index))); break;
				case op::TYPE_VAR:
				{
					auto r = makeRef(Ref::VAR);
					r->name = fr->program->string(o.index);
					stack.emplace_back(std::move(r));
					break;
				}
				case op::TYPE_ARRAY: stack.emplace_back(Mark{}); break;
				case op::TYPE_TRUE: push(Value(1.0)); break;
				case op::TYPE_FALSE: push(Value(0.0)); break;
				case op::TYPE_NULL: push(Value{}); break;
				case op::PI: push(Value(std::numbers::pi)); break;
				case op::THIS: push(thisValue(th)); break;
				case op::THISO: push(selfValue()); break;
				case op::PLAYER: case op::PLAYERO:
				{
					Value p;
					host->global(th, "player", p);
					push(p);
					break;
				}
				case op::LEVEL:
				{
					Value l;
					host->global(th, "level", l);
					push(l);
					break;
				}
				case op::TEMP: push(Value(ObjectPtr{fr->temp})); break;
				case op::PARAMS: push(Value(makeArray(th.frames.front().args))); break;
				case op::MEMBER_ACCESS:
				{
					Item nm = pop();
					Item objItem = pop();
					Value obj = val(th, objItem);
					auto r = makeRef(Ref::MEMBER);
					if (objItem.isRef()) r->objRef = std::make_shared<Item>(std::move(objItem));
					r->name = nm.isRef() && std::get<RefPtr>(nm.v)->kind == Ref::VAR ? std::get<RefPtr>(nm.v)->name : text(val(th, nm));
					r->obj = std::move(obj);
					stack.emplace_back(std::move(r));
					break;
				}
				case op::CONV_TO_OBJECT:
				{
					if (stack.empty()) break;
					if (stack.back().isRef())
					{
						Value v = val(th, stack.back());
						if (!(v.isNull() || (v.isStr() && v.strRaw().empty()) || (v.isNum() && v.numRaw() == 0)))
						{
							RefPtr from = std::get<RefPtr>(stack.back().v);
							stack.back() = Item{std::move(v)};
							stack.back().origin = std::move(from);
						}
					}
					else if (auto* v = std::get_if<Value>(&stack.back().v); v && v->isStr() && !v->strRaw().empty())
					{
						Value x = readName(th, v->strRaw());
						if (x.isObj()) setTop(x);
					}
					break;
				}
				case op::CONV_TO_FLOAT: setTop(Value(num(topVal()))); break;
				case op::CONV_TO_STRING: setTop(Value(text(topVal()))); break;
				case op::COPY_LAST_OP: if (!stack.empty()) stack.push_back(stack.back()); break;
				case op::SWAP_LAST_OPS: if (stack.size() >= 2) std::swap(stack[stack.size() - 1], stack[stack.size() - 2]); break;
				case op::INDEX_DEC: if (!stack.empty()) stack.pop_back(); break;
				case op::ASSIGN:
				{
					Value v = popVal();
					if (stack.empty()) break;
					Item t = pop();
					assignItem(th, t, v);
					break;
				}
				case op::INC: case op::DEC:
				{
					if (stack.empty()) break;
					const double d = o.code == op::INC ? 1.0 : -1.0;
					if (stack.back().isRef())
					{
						RefPtr r = std::get<RefPtr>(stack.back().v);
						setRef(th, *r, Value(num(getRef(th, *r)) + d));
					}
					else setTop(Value(num(topVal()) + d));
					break;
				}
				case op::SET_INDEX: jump(o.number); break;
				case op::SET_INDEX_TRUE: if (truth(popVal())) jump(o.number); break;
				case op::IF: if (!truth(popVal())) jump(o.number); break;
				case op::AND: case op::OR:
				{
					Value t = topVal();
					const bool tv = truth(t);
					if ((o.code == op::AND && !tv) || (o.code == op::OR && tv)) { setTop(t); jump(o.number); }
					else if (!stack.empty()) stack.pop_back();
					break;
				}
				case op::INLINE_CONDITIONAL: setTop(Value::boolean(truth(topVal()))); break;
				case op::CMD_CALL: case op::JMP: case op::NONE: case op::INLINE_NEW: case op::OBJ_FROM_STR: case op::TRANSLATE: break;
				case op::RET:
				{
					Value ret = stack.empty() ? Value{} : popVal();
					finishFrame(th, std::move(ret));
					break;
				}
				case op::FUNC_PARAMS_END:
				{
					std::vector<std::string> names;
					while (!stack.empty())
					{
						Item x = pop();
						if (x.isMark()) break;
						names.push_back(x.isRef() ? std::get<RefPtr>(x.v)->name : text(val(th, x)));
					}
					for (size_t i = 0; i < names.size(); ++i)
						fr->temp->set(names[i], i < fr->args.size() ? fr->args[i] : Value{});
					break;
				}
				case op::CALL:
				{
					Item f = pop();
					std::vector<Value> args = popArgs();
					Value out;
					if (!doCall(th, f, args, out))
						th.frames.back().stack.emplace_back(std::move(out));
					break;
				}
				case op::SLEEP:
				{
					const double secs = popNum();
					th.wakeAt = host->now() + std::max(0.0, secs);
					return false;
				}
				case op::WAITFOR:
				{
					const double timeout = popNum();
					const std::string ev = text(popVal());
					const std::string target = text(popVal());
					th.waiting = true;
					th.waitTarget = target;
					th.waitEvent = ev;
					th.waitSucceeded = false;
					th.wakeAt = timeout > 0 ? host->now() + timeout : 0;
					return false;
				}
				case op::WITH:
				{
					Value w = popVal();
					if (!w.isObj()) jump(o.number);
					else th.withs.push_back(w.obj());
					break;
				}
				case op::WITHEND: if (th.withs.size() > fr->withBase) th.withs.pop_back(); break;
				case op::FOREACH:
				{
					const size_t at = fr->pc - 1;
					if (auto fd = fr->foreachDepth.find(at); fd == fr->foreachDepth.end()) fr->foreachDepth[at] = stack.size();
					else if (stack.size() > fd->second && fd->second >= 3)
					{
						stack.resize(fd->second);
						stack.back() = Item{Value(num(val(th, stack.back())) + 1)};
					}
					fr->foreachBind.erase(at);
					if (stack.size() < 3) { fr->foreachDepth.erase(at); jump(o.number); break; }
					const auto idx = static_cast<long long>(num(val(th, stack[stack.size() - 1])));
					const Value source = val(th, stack[stack.size() - 2]);
					std::vector<Value> made;
					if (!source.isArr()) made = items(source);
					const std::vector<Value>& list = source.isArr() ? source.arr()->items : made;
					if (idx < 0 || idx >= static_cast<long long>(list.size()))
					{
						fr->foreachDepth.erase(at);
						jump(o.number);
					}
					else
					{
						Item target = stack[stack.size() - 3];
						const Value el = list[static_cast<size_t>(idx)];
						assignItem(th, target, el);
						if (source.isArr() && el.isStr() && (el.strRaw().find(',') != std::string::npos || (!el.strRaw().empty() && el.strRaw().front() == '"')))
							fr->foreachBind[at] = Frame::ForeachBind{source.arr(), static_cast<size_t>(idx), el.strRaw(), std::make_shared<Item>(target)};
					}
					break;
				}
				case op::ARRAY_END:
				{
					auto a = popArgs();
					push(Value(makeArray(std::move(a))));
					break;
				}
				case op::ARRAY_NEW:
				{
					const auto n = static_cast<size_t>(std::clamp(popNum(), 0.0, static_cast<double>(MaxArray)));
					push(Value(makeArray(std::vector<Value>(n, Value(0.0)))));
					break;
				}
				case op::ARRAY_NEW_MULTIDIM:
				{
					auto k = static_cast<size_t>(std::clamp(popNum(), 0.0, 10000.0));
					Value a = topVal();
					if (a.isArr())
					{
						const size_t n = a.arr()->items.size();
						k = std::min(k, static_cast<size_t>(1'000'000 / std::max<size_t>(1, n)));
						std::vector<Value> rows;
						for (size_t i = 0; i < n; ++i) rows.emplace_back(makeArray(std::vector<Value>(k, Value(0.0))));
						setTop(Value(makeArray(std::move(rows))));
					}
					break;
				}
				case op::SETARRAY:
				{
					const auto k = static_cast<size_t>(std::clamp(popNum(), 0.0, static_cast<double>(MaxArray)));
					Value a = popVal();
					if (a.isArr()) a.arr()->items.resize(k, Value(0.0));
					break;
				}
				case op::ARRAY:
				{
					Value i = popVal();
					Item c = pop();
					auto r = makeRef(Ref::INDEX);
					r->container = std::make_shared<Item>(std::move(c));
					r->index = std::move(i);
					stack.emplace_back(std::move(r));
					break;
				}
				case op::ARRAY_MULTIDIM:
				{
					Value j = popVal();
					Value i = popVal();
					Item c = pop();
					auto inner = makeRef(Ref::INDEX);
					inner->container = std::make_shared<Item>(std::move(c));
					inner->index = std::move(i);
					auto r = makeRef(Ref::INDEX);
					r->container = std::make_shared<Item>(Item{inner});
					r->index = std::move(j);
					stack.emplace_back(std::move(r));
					break;
				}
				case op::ARRAY_ASSIGN:
				{
					Value v = popVal();
					Item x = pop();
					if (x.isRef()) setRef(th, *std::get<RefPtr>(x.v), v);
					else
					{
						Item c = pop();
						Ref r;
						r.kind = Ref::INDEX;
						r.container = std::make_shared<Item>(std::move(c));
						r.index = val(th, x);
						setRef(th, r, v);
					}
					break;
				}
				case op::ARRAY_MULTIDIM_ASSIGN:
				{
					Value v = popVal();
					Item x = pop();
					if (x.isRef()) setRef(th, *std::get<RefPtr>(x.v), v);
					else
					{
						Value j = val(th, x);
						Value i = popVal();
						Item c = pop();
						auto inner = std::make_shared<Ref>();
						inner->kind = Ref::INDEX;
						inner->container = std::make_shared<Item>(std::move(c));
						inner->index = std::move(i);
						Ref r;
						r.kind = Ref::INDEX;
						r.container = std::make_shared<Item>(Item{inner});
						r.index = std::move(j);
						setRef(th, r, v);
					}
					break;
				}
				case op::NEW_OBJECT:
				{
					const std::string cls = text(popVal());
					std::vector<Value> args;
					if (!stack.empty())
					{
						Value a0 = popVal();
						if (!a0.isNull()) args.push_back(std::move(a0));
					}
					ObjectPtr obj = host->createObject(th, cls, args);
					push(obj ? Value(obj) : Value{});
					break;
				}
				case op::MAKEVAR:
				{
					const std::string path = text(popVal());
					std::vector<std::string> parts;
					for (size_t i = 0, s0 = 0; i <= path.size(); ++i)
						if (i == path.size() || path[i] == '.')
						{
							if (i > s0) parts.push_back(path.substr(s0, i - s0));
							s0 = i + 1;
						}
					if (parts.size() == 1 && !hasFunction(lower(parts[0])))
					{
						auto r = makeRef(Ref::VAR);
						r->name = parts[0];
						stack.emplace_back(std::move(r));
						break;
					}
					if (parts.size() >= 2)
					{
						Value base = readName(th, parts[0]);
						RefPtr chain;
						for (size_t k = 1; k + 1 < parts.size() && base.isObj(); ++k)
						{
							Value next = getAttr(base, parts[k]);
							if (next.isNull())
							{
								chain = makeRef(Ref::MEMBER);
								chain->name = parts[k];
								chain->obj = base;
								for (size_t j = k + 1; j < parts.size(); ++j)
								{
									auto r = makeRef(Ref::MEMBER);
									r->name = parts[j];
									r->obj = getRef(th, *chain);
									r->objRef = std::make_shared<Item>(chain);
									chain = std::move(r);
								}
								break;
							}
							base = std::move(next);
						}
						if (chain)
						{
							stack.emplace_back(std::move(chain));
							break;
						}
						const auto& last = parts.back();
						if (base.isObj())
						{
							auto* inst = base.obj()->scriptInstance();
							if (!(inst && inst->hasFunction(lower(last))))
							{
								auto r = makeRef(Ref::MEMBER);
								r->name = last;
								r->obj = std::move(base);
								stack.emplace_back(std::move(r));
								break;
							}
						}
					}
					push(makevar(th, path));
					break;
				}
				case op::ADD: case op::SUB: case op::MUL: case op::DIV: case op::MOD: case op::POW:
				{
					const double b = popNum(), a = popNum();
					double r = 0;
					switch (o.code)
					{
						case op::ADD: r = a + b; break;
						case op::SUB: r = a - b; break;
						case op::MUL: r = a * b; break;
						case op::DIV: r = b != 0 ? a / b : 0.0; break;
						case op::MOD: r = b != 0 ? std::fmod(a, b) : 0.0; break;
						case op::POW: r = std::abs(b) < 64 ? std::pow(a, b) : 0.0; break;
					}
					if (std::isnan(r) || std::isinf(r)) r = 0;
					push(Value(r));
					break;
				}
				case op::NOT: push(Value::boolean(!truth(popVal()))); break;
				case op::UNARYSUB: push(Value(-popNum())); break;
				case op::EQ: { Value b = popVal(), a = popVal(); push(Value::boolean(equal(a, b))); break; }
				case op::NEQ: { Value b = popVal(), a = popVal(); push(Value::boolean(!equal(a, b))); break; }
				case op::LT: case op::GT: case op::LTE: case op::GTE:
				{
					Value b = popVal(), a = popVal();
					int c;
					if (a.isStr() && b.isStr())
					{
						const auto x = lower(a.strRaw()), y = lower(b.strRaw());
						c = x < y ? -1 : (x > y ? 1 : 0);
					}
					else
					{
						const double x = num(a), y = num(b);
						c = x < y ? -1 : (x > y ? 1 : 0);
					}
					const bool r = o.code == op::LT ? c < 0 : o.code == op::GT ? c > 0 : o.code == op::LTE ? c <= 0 : c >= 0;
					push(Value::boolean(r));
					break;
				}
				case op::BWO: { auto b = static_cast<long long>(popNum()); auto a = static_cast<long long>(popNum()); push(Value(static_cast<double>(a | b))); break; }
				case op::BWA: { auto b = static_cast<long long>(popNum()); auto a = static_cast<long long>(popNum()); push(Value(static_cast<double>(a & b))); break; }
				case op::BWX: { auto b = static_cast<long long>(popNum()); auto a = static_cast<long long>(popNum()); push(Value(static_cast<double>(a ^ b))); break; }
				case op::BWI: push(Value(static_cast<double>(~static_cast<long long>(popNum())))); break;
				case op::BW_LEFTSHIFT: { auto b = static_cast<long long>(popNum()) & 63; auto a = static_cast<long long>(popNum()); push(Value(static_cast<double>(a << b))); break; }
				case op::BW_RIGHTSHIFT: { auto b = static_cast<long long>(popNum()) & 63; auto a = static_cast<long long>(popNum()); push(Value(static_cast<double>(a >> b))); break; }
				case op::IN_RANGE:
				{
					const double hi = popNum(), lo = popNum(), x = popNum();
					push(Value::boolean(lo <= x && x <= hi));
					break;
				}
				case op::IN_OBJ:
				{
					Value container = popVal(), x = popVal();
					bool r = false;
					if (container.isArr())
					{
						for (auto& e : container.arr()->items)
							if (sameItem(x, e) || (x.isNum() && x.numRaw() == 0 && e.isStr() && e.strRaw().empty())) { r = true; break; }
					}
					else if (container.isStr() && container.strRaw().find(',') != std::string::npos)
					{
						for (auto& t : csvSplit(container.strRaw()))
							if (sameItem(x, Value(t))) { r = true; break; }
					}
					else r = lower(text(container)).find(lower(text(x))) != std::string::npos;
					push(Value::boolean(r));
					break;
				}
				case op::JOIN:
				{
					Value b = popVal(), a = popVal();
					std::string s = text(a) + text(b);
					if (s.size() > MaxString) s.resize(MaxString);
					push(Value(std::move(s)));
					break;
				}
				case op::INT: push(Value(v6Int(popNum()))); break;
				case op::ABS: push(Value(std::abs(popNum()))); break;
				case op::RANDOM:
				{
					const double a = popNum(), b = popNum();
					const double lo = std::min(a, b), hi = std::max(a, b);
					push(Value(lo == hi ? lo : std::uniform_real_distribution<double>(lo, hi)(rng())));
					break;
				}
				case op::SIN: push(Value(std::sin(popNum()))); break;
				case op::COS: push(Value(std::cos(popNum()))); break;
				case op::ARCTAN: push(Value(std::atan(popNum()))); break;
				case op::EXP: push(Value(std::exp(std::min(60.0, popNum())))); break;
				case op::LOG:
				{
					const double a = popNum(), b = popNum();
					double r = 0;
					if (a > 0 && a != 1 && b > 0) r = std::log(b) / std::log(a);
					else if (b > 0) r = std::log(b);
					push(Value(r));
					break;
				}
				case op::MIN: { const double a = popNum(), b = popNum(); push(Value(std::min(a, b))); break; }
				case op::MAX: { const double a = popNum(), b = popNum(); push(Value(std::max(a, b))); break; }
				case op::GETANGLE:
				{
					const double dy = popNum(), dx = popNum();
					double r = std::atan2(-dy, dx);
					if (r < 0) r += 2 * std::numbers::pi;
					push(Value(r));
					break;
				}
				case op::GETDIR:
				{
					const double dy = popNum(), dx = popNum();
					push(Value(std::abs(dx) > std::abs(dy) ? (dx < 0 ? 1.0 : 3.0) : (dy < 0 ? 0.0 : 2.0)));
					break;
				}
				case op::VECX: { static const double t[4] = {0, -1, 0, 1}; push(Value(t[static_cast<long long>(popNum()) & 3])); break; }
				case op::VECY: { static const double t[4] = {-1, 0, 1, 0}; push(Value(t[static_cast<long long>(popNum()) & 3])); break; }
				case op::CHAR: push(Value(std::string(1, static_cast<char>(std::clamp(static_cast<int>(popNum()), 0, 255))))); break;
				case op::FORMAT:
				{
					auto a = popArgs();
					std::string fmt = a.empty() ? std::string{} : text(a[0]);
					if (!a.empty()) a.erase(a.begin());
					push(Value(formatString(fmt, a)));
					break;
				}
				case op::OBJ_TYPE: push(Value(typeCode(popVal()))); break;
				case op::OBJ_SIZE:
				{
					Value x = popVal();
					push(Value(x.isArr() ? static_cast<double>(x.arr()->items.size()) : x.isStr() ? static_cast<double>(csvSplit(x.strRaw()).size()) : 0.0));
					break;
				}
				case op::OBJ_LENGTH: push(Value(text(popVal()).size())); break;
				case op::OBJ_TRIM:
				{
					std::vector<Value> none;
					Value out;
					callMethod(th, Value(text(popVal())), "trim", none, out);
					push(out);
					break;
				}
				case op::OBJ_POS:
				{
					const auto sub = text(popVal()), s = text(popVal());
					const auto p = sub.empty() ? std::string::npos : s.find(sub);
					push(Value(p == std::string::npos ? -1.0 : static_cast<double>(p)));
					break;
				}
				case op::OBJ_CHARAT:
				{
					const double i = popNum();
					const auto s = text(popVal());
					push(Value(i >= 0 && i < static_cast<double>(s.size()) ? std::string(1, s[static_cast<size_t>(i)]) : std::string{}));
					break;
				}
				case op::OBJ_SUBSTR:
				{
					Value x = popVal();
					long long start, len = -1;
					const bool two = !stack.empty() && std::holds_alternative<Value>(stack.back().v) && std::get<Value>(stack.back().v).isNum()
						&& stack.size() >= 2;
					if (two) { len = static_cast<long long>(num(x)); start = static_cast<long long>(popNum()); }
					else start = static_cast<long long>(num(x));
					const auto s = text(popVal());
					if (start < 0) start = 0;
					if (static_cast<size_t>(start) >= s.size()) push(Value(std::string{}));
					else push(Value(len >= 0 ? s.substr(static_cast<size_t>(start), static_cast<size_t>(len)) : s.substr(static_cast<size_t>(start))));
					break;
				}
				case op::OBJ_STARTS: { const auto sub = lower(text(popVal())); push(Value::boolean(lower(text(popVal())).starts_with(sub))); break; }
				case op::OBJ_ENDS: { const auto sub = lower(text(popVal())); push(Value::boolean(lower(text(popVal())).ends_with(sub))); break; }
				case op::OBJ_TOKENIZE:
				{
					std::vector<Value> a{popVal()};
					Value s = Value(text(popVal()));
					Value out;
					callMethod(th, s, "tokenize", a, out);
					push(out);
					break;
				}
				case op::OBJ_POSITIONS:
				{
					const auto sub = text(popVal()), s = text(popVal());
					std::vector<Value> out;
					if (!sub.empty())
						for (auto p = s.find(sub); p != std::string::npos && out.size() < MaxArray; p = s.find(sub, p + 1)) out.emplace_back(static_cast<double>(p));
					push(Value(makeArray(std::move(out))));
					break;
				}
				case op::OBJ_INDEX:
				{
					Value x = popVal(), c = popVal();
					double r = -1;
					if (c.isArr())
					{
						for (size_t i = 0; i < c.arr()->items.size(); ++i)
							if (sameItem(c.arr()->items[i], x)) { r = static_cast<double>(i); break; }
					}
					else
					{
						const auto list = csvSplit(text(c));
						for (size_t i = 0; i < list.size(); ++i)
							if (sameItem(Value(list[i]), x)) { r = static_cast<double>(i); break; }
					}
					push(Value(r));
					break;
				}
				case op::OBJ_INDICES:
				{
					Value x = popVal();
					std::vector<Value> out;
					if (x.isObj()) for (auto& n : x.obj()->varNames()) out.emplace_back(n);
					push(Value(makeArray(std::move(out))));
					break;
				}
				case op::OBJ_LINK: push(popVal()); break;
				case op::OBJ_SUBARRAY:
				{
					Value c = popVal();
					const auto st = static_cast<long long>(popNum());
					const auto n = static_cast<long long>(popNum());
					std::vector<Value> out;
					if (c.isArr())
						for (long long i = std::max(0LL, st); i < static_cast<long long>(c.arr()->items.size()) && i < st + n; ++i)
							out.push_back(c.arr()->items[static_cast<size_t>(i)]);
					push(Value(makeArray(std::move(out))));
					break;
				}
				case op::OBJ_ADDSTRING:
				case op::OBJ_DELETESTRING:
				case op::OBJ_REMOVESTRING:
				case op::OBJ_REPLACESTRING:
				case op::OBJ_INSERTSTRING:
				case op::OBJ_CLEAR:
				{
					std::vector<Value> args;
					if (o.code == op::OBJ_ADDSTRING || o.code == op::OBJ_DELETESTRING || o.code == op::OBJ_REMOVESTRING) args.push_back(popVal());
					else if (o.code == op::OBJ_REPLACESTRING || o.code == op::OBJ_INSERTSTRING) { args.push_back(popVal()); args.push_back(popVal()); }
					Item c = pop();
					Value cv = val(th, c);
					const RefPtr ref = c.isRef() ? std::get<RefPtr>(c.v) : c.origin;
					if (o.code == op::OBJ_REPLACESTRING && !cv.isArr() && !args[0].isNum())
					{
						std::vector<Value> a{args[0], args[1]};
						Value out;
						callMethod(th, Value(text(cv)), "replace", a, out);
						push(out);
						break;
					}
					bool converted = false;
					if (!cv.isArr())
					{
						if (o.code == op::OBJ_CLEAR && !cv.isStr()) break;
						std::vector<Value> existing;
						if (cv.isStr()) for (auto& t : csvSplit(cv.strRaw())) existing.emplace_back(t);
						cv = Value(makeArray(std::move(existing)));
						converted = true;
					}
					auto& items = cv.arr()->items;
					switch (o.code)
					{
						case op::OBJ_ADDSTRING:
							if (items.size() < MaxArray) items.push_back(args[0]);
							break;
						case op::OBJ_DELETESTRING:
						{
							const double i = num(args[0]);
							if (i >= 0 && i < static_cast<double>(items.size())) items.erase(items.begin() + static_cast<ptrdiff_t>(i));
							break;
						}
						case op::OBJ_REMOVESTRING:
							for (auto it = items.begin(); it != items.end(); ++it)
								if (equal(*it, args[0])) { items.erase(it); break; }
							break;
						case op::OBJ_REPLACESTRING:
						{
							const double i = num(args[0]);
							if (i >= 0 && i < static_cast<double>(items.size())) items[static_cast<size_t>(i)] = args[1];
							break;
						}
						case op::OBJ_INSERTSTRING:
						{
							const double i = num(args[0]);
							if (items.size() < MaxArray)
							{
								const auto at = static_cast<size_t>(std::clamp(i, 0.0, static_cast<double>(items.size())));
								items.insert(items.begin() + static_cast<ptrdiff_t>(at), args[1]);
							}
							break;
						}
						case op::OBJ_CLEAR:
							items.clear();
							break;
						default:
							break;
					}
					if (ref && (converted || (ref->kind == Ref::MEMBER && ref->obj.isObj() && !dynamic_cast<DictObject*>(ref->obj.obj().get()))))
						setRef(th, *ref, cv);
					break;
				}
				default:
					reportUnknown(std::format("operation {}", o.code));
					break;
			}
		}
	}
	catch (const std::exception& e)
	{
		host->error(*this, std::format("{} (in {})", e.what(), th.event));
		th.frames.clear();
		th.withs.clear();
		th.finished = true;
		return true;
	}
	th.finished = true;
	return true;
}

}
