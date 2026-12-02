#include <cctype>
#include <format>
#include <functional>
#include <algorithm>
#include <cstring>
#include <unordered_map>
#include "ast/Gs1Events.h"
#include "visitors/ASTNodeVisitor.h"
#include <unordered_set>
#include <cassert>
#include <cstdint>
#include "Parser.h"

#include "gs2parser.tab.hh"
#include "lex.yy.h"

std::string GetLineByLineNumber(const std::string& subject, uint32_t lineNumber)
{
	size_t pos = 0;
	for (uint32_t i = 0; i < lineNumber - 1; i++)
	{
		pos = subject.find("\n", pos);
		if (pos == std::string::npos)
			return {};

		++pos;
	}

	auto end = subject.find("\n", pos);
	if (end == std::string::npos)
		return subject.substr(pos);
	return subject.substr(pos, end - pos);
}

void ReplaceStringInPlace(std::string& subject, const std::string& search, const std::string& replace)
{
	size_t pos = 0;
	while ((pos = subject.find(search, pos)) != std::string::npos)
	{
		subject.replace(pos, search.length(), replace);
		pos += replace.length();
	}
}

std::string unquoteString(std::string_view str)
{
	std::string result;
	result.reserve(str.length());

	for (size_t i = 0; i < str.length(); i++)
	{
		if (str[i] == '\\' && i + 1 < str.length())
		{
			switch (str[i + 1])
			{
				case '\\': result += '\\'; i++; break;
				case '"':  result += '"';  i++; break;
				case '\'': result += '\''; i++; break;
				case 'n':  result += '\n'; i++; break;
				case 'r':  result += '\r'; i++; break;
				case 't':  result += '\t'; i++; break;
				default:   result += str[i]; break;  // Unknown escape, keep backslash
			}
		}
		else
		{
			result += str[i];
		}
	}
	return result;
}

struct ParserContext::Gs1Sub
{
	bool failed = false;
	GS2ErrorService service;
	ParserContext ctx;
	Gs1Sub() : service([this](GS2CompilerError&) { failed = true; }), ctx(service) {}
};

ParserContext::ParserContext(GS2ErrorService& service)
		: lineNumber(0), columnNumber(0), scanner(nullptr), buffer(nullptr), failed(false), inputStringPtr(nullptr),
		  lambdaFunctionCount(0), programNode(nullptr), errorService(service)
{
	yylex_init_extra(this, &scanner);
}

ParserContext::~ParserContext()
{
	if (scanner)
	{
		if (buffer)
			yy_delete_buffer(buffer, scanner);

		yylex_destroy(scanner);
	}

	cleanup();
}

void ParserContext::cleanup()
{
#ifdef DBGALLOCATIONS
	printf("Memory allocated for nodes: %zu bytes in %zu chunks\n",
		nodeArena.total_allocated(), nodeArena.chunk_count());
#endif

	// Reset arena - frees all nodes at once
	nodeArena.reset();
}

void ParserContext::reset()
{
	// Cleanup any allocated nodes
	cleanup();

	// Reset our tables
	constantsTable = {};
	gs1Subs.clear();
	gs1TextStore.clear();
	gs1TextSet.clear();
	gs1ActionFlags.clear();
	switchCases = {};
	stringTable = {};

	// Delete the buffer associated with the parser
	if (buffer)
	{
		yy_delete_buffer(buffer, scanner);
		buffer = nullptr;
	}

	lineNumber = 1;
	columnNumber = 0;
	programNode = nullptr;
	inputStringPtr = nullptr;
	lambdaFunctionCount = 0;
	failed = false;
}

std::string* ParserContext::saveString(const char* str, int length, bool unquote)
{
	auto tmpStr = unquote ? unquoteString(std::string_view(str, length)) : std::string(str, length);

	auto it = stringTable.find(tmpStr);
	if (it != stringTable.end())
		return it->second.get();

	auto ptr = std::make_shared<std::string>(std::move(tmpStr));
	stringTable.insert({ *ptr, ptr });
	return ptr.get();
}

std::string * ParserContext::saveGs1Text(const char* str, int length)
{
	auto& s = gs1TextStore.emplace_back(std::make_unique<std::string>(str, length));
	gs1TextSet.insert(s.get());
	return s.get();
}

size_t ParserContext::gs1OpCodeLen(const std::string& text, size_t i)
{
	if (i + 1 >= text.size() || text[i] != '#') return 0;
	const char c = text[i + 1];
	size_t len = 0;
	bool index = false, needArgs = false;
	const bool digitCode = c == '1' || c == '2' || c == '3' || c == '5' || c == '8';
	if (c == 'C' && i + 2 < text.size() && text[i + 2] >= '0' && text[i + 2] <= '5') { len = 3; index = true; }
	else if (c == 'P' && i + 2 < text.size() && text[i + 2] >= '1' && text[i + 2] <= '9') { len = 3; index = true; }
	else if (c == 'P' || c == 'K' || c == 'k' || c == 'p' || c == 'R' || c == 'T') { len = 2; needArgs = true; }
	else if (c == 'L' || c == 'F' || c == 'S' || c == 'D' || c == 'E') len = 2;
	else if (c == 'a' || c == 'm' || c == 'c' || c == 'g' || c == 'n' || c == 'f' || c == 'W' || c == 'w' || digitCode) { len = 2; index = true; }
	else return 0;
	if (digitCode && i + 2 < text.size() && std::isdigit(static_cast<unsigned char>(text[i + 2]))) return 0;
	if ((index || needArgs) && i + len < text.size() && text[i + len] == '(')
	{
		int depth = 0;
		for (size_t j = i + len; j < text.size(); ++j)
		{
			if (text[j] == '(') ++depth;
			else if (text[j] == ')' && --depth == 0) return j + 1 - i;
		}
	}
	return needArgs ? 0 : len;
}

bool ParserContext::gs1HasOpCode(const std::string& text)
{
	for (size_t i = text.find('#'); i != std::string::npos; i = text.find('#', i + 1))
		if (gs1OpCodeLen(text, i) > 0) return true;
	return false;
}

std::string * ParserContext::generateLambdaFuncName()
{
	const std::string fnName = std::format("function_{}_1", 100 + lambdaFunctionCount);
	lambdaFunctionCount++;
	return saveString(fnName.c_str(), static_cast<int>(fnName.length()));
}

ExpressionNode * ParserContext::enumMemberAccess(ExpressionPostfixNode *object, ExpressionNode *member)
{
	if (object == nullptr || object->nodes.size() != 1)
		return nullptr;
	auto *owner = dynamic_cast<ExpressionIdentifierNode *>(object->nodes.front());
	auto *name = dynamic_cast<ExpressionIdentifierNode *>(member);
	if (owner == nullptr || name == nullptr || owner->val == nullptr || name->val == nullptr)
		return nullptr;
	const std::string key = *owner->val + "::" + *name->val;
	if (getConstant(key) == nullptr)
		return nullptr;
	return alloc<ExpressionIdentifierNode>(saveString(key.c_str(), static_cast<int>(key.size())));
}

void ParserContext::addEnum(EnumList *enumList, std::string prefix)
{
	if (prefix.empty())
	{
		for (const auto& en : enumList->getMembers())
			addConstant(*en->node, alloc<ExpressionIntegerNode>(en->idx));
	}
	else
	{
		prefix.append("::");
		for (const auto& en : enumList->getMembers())
		{
			std::string key = prefix;
			key.append(*en->node);

			addConstant(key, alloc<ExpressionIntegerNode>(en->idx));
		}
	}

	delete enumList;
}

void ParserContext::addConstant(const std::string& ident, ExpressionIdentifierNode *node)
{

	// Map ident to the same constant pointed from the right hand identifier
	const auto rhIdent = node->toString();
	auto* constNode = getConstant(rhIdent);

	// Handle special constants that we can't define directly as a constant
	// because gs2 allows these identifiers in object field names.
	if (!constNode)
	{
		if (rhIdent == "true")
		{
			constNode = alloc<ExpressionConstantNode>(ExpressionConstantNode::ConstantType::TRUE_T);
		}
		else if (rhIdent == "false")
		{
			constNode = alloc<ExpressionConstantNode>(ExpressionConstantNode::ConstantType::FALSE_T);
		}
		else if (rhIdent == "null")
		{
			constNode = alloc<ExpressionConstantNode>(ExpressionConstantNode::ConstantType::NULL_T);
		}
		else
		{
			constNode = node;
		}
	}

	constantsTable[ident] = constNode;
}

void ParserContext::addConstant(const std::string& ident, ExpressionNode *node)
{
	if (node->expressionType() == ExpressionType::EXPR_IDENT)
	{
		addConstant(ident, (ExpressionIdentifierNode*)node);
		return;
	}

	constantsTable[ident] = node;
}

ExpressionBinaryOpNode * ParserContext::makeAssign(ExpressionNode *left, ExpressionNode *right)
{
	const char *type = left ? left->NodeType() : nullptr;
	const bool notAssignable = type == ExpressionBinaryOpNode::NodeName || type == ExpressionStrConcatNode::NodeName
		|| type == ExpressionInOpNode::NodeName || type == ExpressionTernaryOpNode::NodeName
		|| type == ExpressionIntegerNode::NodeName || type == ExpressionNumberNode::NodeName || type == ExpressionStringConstNode::NodeName;
	if (notAssignable)
		return alloc<ExpressionBinaryOpNode>(left, right, ExpressionOp::Equal);
	return alloc<ExpressionBinaryOpNode>(left, right, ExpressionOp::Assign, true);
}

static double evalSimpleNumber(const std::string& s, bool& ok)
{
	size_t i = 0;
	auto skip = [&] { while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i; };
	std::function<double()> expr, term, factor;
	factor = [&]() -> double {
		skip();
		if (i < s.size() && s[i] == '(') { ++i; double v = expr(); skip(); if (i < s.size() && s[i] == ')') ++i; else ok = false; return v; }
		if (i < s.size() && s[i] == '-') { ++i; return -factor(); }
		size_t st = i;
		while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.')) ++i;
		if (st == i) { ok = false; return 0; }
		return std::stod(s.substr(st, i - st));
	};
	term = [&]() -> double {
		double v = factor();
		for (skip(); i < s.size() && (s[i] == '*' || s[i] == '/'); skip()) { const char op = s[i++]; const double r = factor(); v = op == '*' ? v * r : (r != 0 ? v / r : 0); }
		return v;
	};
	expr = [&]() -> double {
		double v = term();
		for (skip(); i < s.size() && (s[i] == '+' || s[i] == '-'); skip()) { const char op = s[i++]; const double r = term(); v = op == '+' ? v + r : v - r; }
		return v;
	};
	const double v = expr();
	skip();
	if (i != s.size()) ok = false;
	return v;
}

StatementNode * ParserContext::makeGs1RawCommand(std::string *text)
{
	const std::string& t = *text;
	size_t sp = 0;
	while (sp < t.size() && t[sp] != ' ' && t[sp] != '\t') ++sp;
	std::string name = t.substr(0, sp);
	auto list = new std::vector<ExpressionNode *>();
	std::vector<std::string> parts;
	{
		std::string cur;
		for (size_t i = sp; i <= t.size(); ++i)
		{
			if (i == t.size() || t[i] == ',') { parts.push_back(cur); cur.clear(); }
			else cur += t[i];
		}
	}
	for (size_t k = 0; k < parts.size(); ++k)
	{
		std::string a = parts[k];
		while (!a.empty() && (a.front() == ' ' || a.front() == '\t')) a.erase(a.begin());
		while (!a.empty() && (a.back() == ' ' || a.back() == '\t' || a.back() == '\r')) a.pop_back();
		if (a.size() >= 2 && a.front() == '"' && a.back() == '"') a = a.substr(1, a.size() - 2);
		bool ok = true;
		const double v = k >= 2 && !a.empty() ? evalSimpleNumber(a, ok) : 0;
		if (k >= 2 && !a.empty() && ok)
		{
			const std::string num = std::format("{}", v);
			list->push_back(alloc<ExpressionNumberNode>(saveString(num.c_str(), static_cast<int>(num.size()))));
		}
		else
		{
			if (a.size() >= 2 && a[0] == '#' && std::all_of(a.begin() + 1, a.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)); }))
				list->push_back(alloc<ExpressionIdentifierNode>(saveString(a.c_str(), static_cast<int>(a.size()))));
			else
				list->push_back(alloc<ExpressionStringConstNode>(saveString(a.c_str(), static_cast<int>(a.size()))));
		}
	}
	for (auto& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	auto call = alloc<ExpressionFnCallNode>(alloc<ExpressionIdentifierNode>(saveString(name.c_str(), static_cast<int>(name.size()))), nullptr, list);
	return alloc<ExpressionPostfixNode>(call);
}


static const auto& gs1EventFlags = gs1EventFlagMap();

static bool collectEventFlags(ExpressionNode *e, std::vector<std::string>& out)
{
	if (e == nullptr) return false;
	if (e->NodeType() == ExpressionIdentifierNode::NodeName)
	{
		std::string w = *static_cast<ExpressionIdentifierNode *>(e)->val;
		for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (!gs1EventFlags.contains(w)) return false;
		out.push_back(w);
		return true;
	}
	if (e->NodeType() == ExpressionBinaryOpNode::NodeName)
	{
		auto b = static_cast<ExpressionBinaryOpNode *>(e);
		return b->op == ExpressionOp::LogicalOr && collectEventFlags(b->left, out) && collectEventFlags(b->right, out);
	}
	return false;
}

namespace
{
const std::unordered_map<std::string, std::string>& gs1MoreEventFlags()
{
	static const std::unordered_map<std::string, std::string> m = {
		{"exploded", "onExploded"}, {"waspelt", "onWasPelt"}, {"wasthrown", "onWasThrown"}, {"movementfinished", "onMovementFinished"},
		{"playerendsreading", "onPlayerEndsReading"}, {"playertouchsother", "onPlayerTouchsOther"}, {"playerlaysitem", "onPlayerLaysItem"},
		{"compusdied", "onCompusDied"}};
	return m;
}

class Gs1ActionFlagCollector : public ASTNodeVisitor
{
public:
	std::unordered_set<std::string> flags;
	int inCondition = 0;

	void Visit(StatementIfNode *node) override
	{
		++inCondition;
		if (node->expr) node->expr->visit(this);
		--inCondition;
		if (node->thenBlock) node->thenBlock->visit(this);
		if (node->elseBlock) node->elseBlock->visit(this);
	}

	void Visit(ExpressionPostfixNode *node) override
	{
		if (node->nodes.size() == 1)
		{
			node->nodes.front()->visit(this);
			return;
		}
		for (auto *n : node->nodes)
			if (n != nullptr && n->NodeType() != ExpressionIdentifierNode::NodeName)
				n->visit(this);
	}

	void Visit(ExpressionIdentifierNode *node) override
	{
		if (inCondition == 0 || node->val == nullptr) return;
		std::string w = *node->val;
		for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		if (gs1MoreEventFlags().contains(w)) { flags.insert(w); return; }
		if (w.size() <= 6 || !w.starts_with("action") || gs1EventFlagMap().contains(w)) return;
		for (const char ch : w)
			if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')) return;
		flags.insert(w);
	}
};

std::string gs1EventFunction(const std::string& flag)
{
	if (const auto it = gs1EventFlagMap().find(flag); it != gs1EventFlagMap().end()) return it->second;
	if (const auto it = gs1MoreEventFlags().find(flag); it != gs1MoreEventFlags().end()) return it->second;
	std::string name = flag.substr(6);
	if (!name.empty()) name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
	return "onAction" + name;
}
}

void ParserContext::setRootStatement(StatementBlock *block)
{
	programNode = block;
	if (block == nullptr) return;

	bool hasFunction = false;
	for (auto *n : block->statements)
		hasFunction = hasFunction || (n && n->NodeType() == StatementFnDeclNode::NodeName);
	if (!hasFunction && inputStringPtr != nullptr)
	{
		std::string low = *inputStringPtr;
		for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		std::vector<std::string> events;
		for (const auto& [flag, fn] : gs1EventFlags)
		{
			size_t pos = 0;
			while ((pos = low.find(flag, pos)) != std::string::npos)
			{
				const bool startOk = pos == 0 || !(std::isalnum(static_cast<unsigned char>(low[pos - 1])) || low[pos - 1] == '_' || low[pos - 1] == '.');
				const size_t end = pos + flag.size();
				const bool endOk = end >= low.size() || !(std::isalnum(static_cast<unsigned char>(low[end])) || low[end] == '_');
				if (startOk && endOk) { events.push_back(flag); break; }
				pos = end;
			}
		}
		if (!events.empty())
		{
			Gs1ActionFlagCollector collector;
			for (auto *n : block->statements)
				if (n) n->visit(&collector);
			for (const auto& flag : collector.flags)
			{
				bool assigned = false;
				for (size_t pos = low.find(flag); pos != std::string::npos && !assigned; pos = low.find(flag, pos + 1))
				{
					size_t k = pos + flag.size();
					if (k < low.size() && (std::isalnum(static_cast<unsigned char>(low[k])) || low[k] == '_')) continue;
					while (k < low.size() && (low[k] == ' ' || low[k] == '\t')) ++k;
					if (k + 1 < low.size() && ((low[k] == '=' && low[k + 1] != '=') || (std::strchr("+-*/", low[k]) && low[k + 1] == '=')))
						assigned = true;
				}
				if (!assigned)
				{
					events.push_back(flag);
					gs1ActionFlags.insert(flag);
				}
			}
		}
		if (!events.empty())
		{
			for (const char *always : {"created", "playerenters"})
				if (std::find(events.begin(), events.end(), always) == events.end())
					events.push_back(always);
			std::sort(events.begin(), events.end());
			std::vector<StatementNode *> out;
			for (const auto& flag : events)
			{
				auto *body = alloc<StatementBlock>();
				for (auto *n : block->statements)
					if (n) body->append(n);
				const std::string fn = gs1EventFunction(flag);
				auto *decl = alloc<StatementFnDeclNode>(saveString(fn.c_str(), static_cast<int>(fn.size())), nullptr, body);
				decl->gs1Event = flag;
				out.push_back(decl);
			}
			block->statements = std::move(out);
			for (auto *n : block->statements)
				if (n) n->parent = block;
			return;
		}
	}

	std::unordered_set<std::string> existing;
	for (auto *n : block->statements)
		if (n && n->NodeType() == StatementFnDeclNode::NodeName && static_cast<StatementFnDeclNode *>(n)->objectName == nullptr)
		{
			std::string w = *static_cast<StatementFnDeclNode *>(n)->ident;
			for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			existing.insert(w);
		}
	std::vector<StatementNode *> out;
	for (auto *n : block->statements)
	{
		std::vector<std::string> flags;
		if (n && n->NodeType() == StatementIfNode::NodeName && static_cast<StatementIfNode *>(n)->elseBlock == nullptr
			&& collectEventFlags(static_cast<StatementIfNode *>(n)->expr, flags))
		{
			bool clash = false;
			for (const auto& f : flags)
			{
				std::string fn = gs1EventFlags.at(f);
				for (auto& ch : fn) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				clash = clash || existing.contains(fn);
			}
			if (!clash)
			{
				auto *ifNode = static_cast<StatementIfNode *>(n);
				StatementBlock *body = ifNode->thenBlock && ifNode->thenBlock->NodeType() == StatementBlock::NodeName
					? static_cast<StatementBlock *>(ifNode->thenBlock) : nullptr;
				if (body == nullptr)
				{
					body = alloc<StatementBlock>();
					if (ifNode->thenBlock) body->append(ifNode->thenBlock);
				}
				std::unordered_set<std::string> done;
				for (const auto& f : flags)
				{
					if (!done.insert(f).second) continue;
					const auto& fn = gs1EventFlags.at(f);
					auto *decl = alloc<StatementFnDeclNode>(saveString(fn.c_str(), static_cast<int>(fn.size())), nullptr, body);
					out.push_back(decl);
					std::string low = fn;
					for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					existing.insert(low);
				}
				continue;
			}
		}
		out.push_back(n);
	}
	block->statements = std::move(out);
	for (auto *n : block->statements)
		if (n) n->parent = block;
}

StatementNode * ParserContext::makeGs1TextCommand(std::string *raw)
{
	std::string text = *raw;
	size_t i = 0;
	while (i < text.size() && (std::isalnum(static_cast<unsigned char>(text[i])) || text[i] == '_')) ++i;
	std::string name = text.substr(0, i);
	std::string rest = text.substr(i);
	const auto first = rest.find_first_not_of(" \t\r\n");
	rest = first == std::string::npos ? std::string{} : rest.substr(first);
	while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t' || rest.back() == '\r' || rest.back() == '\n')) rest.pop_back();
	{
		std::string flat;
		for (size_t k = 0; k < rest.size(); ++k)
		{
			if (rest[k] == '\n' || rest[k] == '\r')
			{
				while (!flat.empty() && (flat.back() == ' ' || flat.back() == '\t')) flat.pop_back();
				while (k + 1 < rest.size() && (rest[k + 1] == '\n' || rest[k + 1] == '\r' || rest[k + 1] == ' ' || rest[k + 1] == '\t')) ++k;
				const bool afterBreak = flat.size() >= 2 && (flat.compare(flat.size() - 2, 2, "#b") == 0 || flat.compare(flat.size() - 2, 2, "#B") == 0);
				if (!afterBreak && !flat.empty()) flat += ' ';
				continue;
			}
			flat += rest[k];
		}
		rest = flat;
	}
	ExpressionNode *arg = nullptr;
	static const char *prefixes[] = {"this.", "temp.", "player.", "client.", "clientr.", "server.", "serverr.", "params"};
	bool isPath = !rest.empty() && std::all_of(rest.begin(), rest.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '.'; });
	bool known = false;
	for (const char *p : prefixes) known = known || rest.rfind(p, 0) == 0;
	if (isPath && known)
	{
		ExpressionPostfixNode *path = nullptr;
		size_t start = 0;
		while (start <= rest.size())
		{
			const auto dot = std::min(rest.find('.', start), rest.size());
			const std::string part = rest.substr(start, dot - start);
			auto *id = alloc<ExpressionIdentifierNode>(saveString(part.c_str(), static_cast<int>(part.size())));
			if (!path) path = alloc<ExpressionPostfixNode>(id); else path->addNode(id);
			start = dot + 1;
		}
		arg = path;
	}
	else if (ExpressionNode *e = gs1TextWithCodes(rest, rest.find('"') == std::string::npos); e != nullptr)
		arg = e;
	else
		arg = alloc<ExpressionStringConstNode>(saveString(rest.c_str(), static_cast<int>(rest.size())));
	auto *list = new std::vector<ExpressionNode *>{arg};
	auto call = alloc<ExpressionFnCallNode>(alloc<ExpressionIdentifierNode>(saveString(name.c_str(), static_cast<int>(name.size()))), nullptr, list);
	return alloc<ExpressionPostfixNode>(call);
}

StatementNode * ParserContext::makeGs1PropCommand(std::string *raw)
{
	const std::string& t = *raw;
	size_t sp = 0;
	while (sp < t.size() && t[sp] != ' ' && t[sp] != '\t') ++sp;
	std::string name = t.substr(0, sp);
	for (auto& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	const size_t comma = t.find(',', sp);
	auto trim = [](std::string s) {
		while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
		while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.pop_back();
		return s;
	};
	const std::string code = trim(t.substr(sp, comma - sp));
	const std::string value = trim(t.substr(comma + 1));
	auto *args = new std::vector<ExpressionNode *>{
		alloc<ExpressionStringConstNode>(saveString(code.c_str(), static_cast<int>(code.size()))),
		alloc<ExpressionStringConstNode>(value.find('"') == std::string::npos && gs1HasOpCode(value)
			? saveGs1Text(value.c_str(), static_cast<int>(value.size())) : saveString(value.c_str(), static_cast<int>(value.size())))};
	return makeGs1Command(saveString(name.c_str(), static_cast<int>(name.size())), args);
}

ExpressionNode * ParserContext::makeGs1StrCompare(std::string *raw)
{
	const std::string& t = *raw;
	const size_t open = t.find('('), close = t.rfind(')');
	size_t comma = open + 1;
	for (int d = 0; comma < close; ++comma) { if (t[comma] == '(') ++d; else if (t[comma] == ')') --d; else if (t[comma] == ',' && d == 0) break; }
	std::string name = t.substr(0, open);
	while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
	for (auto& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	auto trim = [](std::string s) {
		while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
		while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
		return s;
	};
	const std::string first = trim(t.substr(open + 1, comma - open - 1));
	const std::string second = trim(t.substr(comma + 1, close - comma - 1));
	auto arg = [&](const std::string& x) -> ExpressionNode * {
		if (x.size() > 4 && x[0] == '#' && x[1] == 't' && x[2] == '(' && x.back() == ')')
		{
			const std::string in = x.substr(3, x.size() - 4);
			ExpressionNode *idx = std::all_of(in.begin(), in.end(), [](char ch) { return std::isdigit(static_cast<unsigned char>(ch)); })
				? static_cast<ExpressionNode *>(alloc<ExpressionIntegerNode>(std::atoi(in.c_str())))
				: static_cast<ExpressionNode *>(alloc<ExpressionIdentifierNode>(saveString(in.c_str(), static_cast<int>(in.size()))));
			auto *tok = alloc<ExpressionPostfixNode>(alloc<ExpressionIdentifierNode>(saveString("tokens", 6)));
			tok->addNode(alloc<ExpressionArrayIndexNode>(new std::vector<ExpressionNode *>{idx}));
			return tok;
		}
		if (x.size() > 3 && x[0] == '#' && (x[1] == 'e' || x[1] == 'I') && x[2] == '(')
			if (ExpressionNode *e = gs1ParseExpr(x); e != nullptr) return e;
		if (!x.empty() && x[0] == '#') return alloc<ExpressionIdentifierNode>(saveString(x.c_str(), static_cast<int>(x.size())));
		return alloc<ExpressionStringConstNode>(saveString(x.c_str(), static_cast<int>(x.size())));
	};
	auto *list = new std::vector<ExpressionNode *>{arg(first), arg(second)};
	auto call = alloc<ExpressionFnCallNode>(alloc<ExpressionIdentifierNode>(saveString(name.c_str(), static_cast<int>(name.size()))), nullptr, list);
	return alloc<ExpressionPostfixNode>(call);
}

StatementNode * ParserContext::makeGs1Command(std::string *name, std::vector<ExpressionNode *> *args)
{
	static const std::unordered_set<std::string> nameFirst = {"join", "loadmap", "play", "playersetani", "playlooped", "setani", "setcharani", "setgif", "setimg", "setlevel", "setlevel2", "showani"};
	auto list = new std::vector<ExpressionNode *>();
	if (args)
	{
		while (!args->empty() && args->back() == nullptr)
			args->pop_back();
		static const std::unordered_map<std::string, std::string> gs1Prototypes = {
		{"addguildmember", "SSS"},
		{"addstring", "SS"},
		{"addtiledef", "SSR"},
		{"addtiledef2", "SSRR"},
		{"addweapon", "S"},
		{"attachplayertoobj", "RR"},
		{"blockagain", ""},
		{"blockagainlocal", ""},
		{"callnpc", "RS"},
		{"callweapon", "RS"},
		{"canbecarried", ""},
		{"canbepulled", ""},
		{"canbepushed", ""},
		{"cannotbecarried", ""},
		{"cannotbepulled", ""},
		{"cannotbepushed", ""},
		{"cannotwarp", ""},
		{"canwarp", ""},
		{"canwarp2", ""},
		{"carryobject", "L"},
		{"changeimgcolors", "RRRRR"},
		{"changeimgmode", "RR"},
		{"changeimgpart", "RRRRR"},
		{"changeimgvis", "RR"},
		{"changeimgzoom", "RR"},
		{"copylevel", "SS"},
		{"copystrings", "SS"},
		{"deletelevel", "S"},
		{"deletestring", "SR"},
		{"destroy", ""},
		{"detachplayer", ""},
		{"disabledefmovement", ""},
		{"disablemap", ""},
		{"disablepause", ""},
		{"disableselectweapons", ""},
		{"disableweapons", ""},
		{"dontblock", ""},
		{"dontblocklocal", ""},
		{"drawaslight", ""},
		{"drawoverplayer", ""},
		{"drawovertrees", ""},
		{"drawunderplayer", ""},
		{"enabledefmovement", ""},
		{"enablefeatures", "R"},
		{"enablemap", ""},
		{"enablepause", ""},
		{"enableselectweapons", ""},
		{"enableweapons", ""},
		{"explodebomb", "R"},
		{"followplayer", ""},
		{"freezeplayer", "R"},
		{"freezeplayer2", ""},
		{"hide", ""},
		{"hideimg", "R"},
		{"hideimgs", "RR"},
		{"hidelocal", ""},
		{"hideplayer", "R"},
		{"hidesword", "R"},
		{"hitcompu", "RRRR"},
		{"hitnpc", "RRRR"},
		{"hitobjects", "RRR"},
		{"hitplayer", "RRRR"},
		{"hurt", "R"},
		{"insertstring", "SRS"},
		{"join", "S"},
		{"lay", "I"},
		{"lay2", "IRR"},
		{"loadmap", "S"},
		{"message", "S"},
		{"move", "RRRR"},
		{"noplayerkilling", ""},
		{"noplayeronwall", ""},
		{"openurl", "M"},
		{"openurl2", "MRR"},
		{"play", "F"},
		{"play2", "FRRR"},
		{"playlooped", "F"},
		{"putbomb", "RRR"},
		{"putcomp", "BRR"},
		{"putexplosion", "RRR"},
		{"putexplosion2", "RRRR"},
		{"puthorse", "MRR"},
		{"putleaps", "RRR"},
		{"putnewcomp", "BRRMR"},
		{"putnpc", "QQRR"},
		{"putnpc2", "RRS"},
		{"putobject", "ORR"},
		{"reducebombs", "R"},
		{"reducedarts", "R"},
		{"reducerupees", "R"},
		{"reflectarrow", "R"},
		{"removearrow", "R"},
		{"removebomb", "R"},
		{"removecompus", ""},
		{"removeexplo", "R"},
		{"removeguild", "S"},
		{"removeguildmember", "SSS"},
		{"removehorse", "R"},
		{"removeitem", "R"},
		{"removestring", "SS"},
		{"removetiledefs", "S"},
		{"removeweapon", "S"},
		{"replaceani", "MM"},
		{"replacestring", "SRS"},
		{"resetfocus", ""},
		{"saveinfo", "SS"},
		{"savelog", "S"},
		{"savelog2", "MS"},
		{"say", "R"},
		{"say2", "S"},
		{"sendpm", "S"},
		{"sendrpgmessage", "S"},
		{"sendtonc", "S"},
		{"sendtorc", "S"},
		{"serverwarp", "S"},
		{"set", "M"},
		{"setani", "SS"},
		{"setarray", "RR"},
		{"setbackpal", "F"},
		{"setbacktile", "R"},
		{"setbacktile2", "RRRRR"},
		{"setbeltcolor", "C"},
		{"setbody", "F"},
		{"setbow", "S"},
		{"setcharani", "SS"},
		{"setchargender", "S"},
		{"setcharprop", "MS"},
		{"setcoatcolor", "C"},
		{"setcoloreffect", "RRRR"},
		{"setcursor", "R"},
		{"setcursor2", "F"},
		{"seteffect", "RRRR"},
		{"seteffectmode", "R"},
		{"setfocus", "RR"},
		{"setgender", "S"},
		{"setgif", "F"},
		{"setgifpart", "FRRRR"},
		{"sethead", "F"},
		{"setimg", "F"},
		{"setimgpart", "FRRRR"},
		{"setletters", "F"},
		{"setlevel", "M"},
		{"setlevel2", "MRR"},
		{"setmap", "FFRR"},
		{"setminimap", "FFRR"},
		{"setmusicvolume", "RR"},
		{"setplayerdir", "D"},
		{"setplayerprop", "MS"},
		{"setplayerx", "R"},
		{"setplayery", "R"},
		{"setpm", "S"},
		{"setshape", "RRR"},
		{"setshape2", "RRR"},
		{"setshield", "MR"},
		{"setshoecolor", "C"},
		{"setshootparams", "S"},
		{"setskincolor", "C"},
		{"setsleevecolor", "C"},
		{"setspritesimage", "S"},
		{"setstatusimage", "S"},
		{"setstring", "SS"},
		{"setsword", "MR"},
		{"seturllevel", "M"},
		{"setx", "R"},
		{"sety", "R"},
		{"setz", "RRRRRRRR"},
		{"setzoomeffect", "R"},
		{"shoot", "RRRRRRSS"},
		{"shootarrow", "D"},
		{"shootball", ""},
		{"shootfireball", "D"},
		{"shootfireblast", "D"},
		{"shootnuke", "D"},
		{"show", ""},
		{"showani", "RRRRS"},
		{"showani2", "RRRRRS"},
		{"showcharacter", ""},
		{"showfile", "F"},
		{"showimg", "RMRR"},
		{"showimg2", "RMRRR"},
		{"showlocal", ""},
		{"showpoly", "RR"},
		{"showpoly2", "RR"},
		{"showstats", "R"},
		{"showtext", "RRRSSS"},
		{"showtext2", "RRRRSSS"},
		{"sleep", "R"},
		{"spyfire", "RR"},
		{"stopmidi", ""},
		{"stopsound", "F"},
		{"take", "I"},
		{"take2", "R"},
		{"takehorse", "R"},
		{"takeplayercarry", ""},
		{"takeplayerhorse", ""},
		{"throwcarry", ""},
		{"timereverywhere", ""},
		{"timershow", ""},
		{"toinventory", "S"},
		{"tokenize", "S"},
		{"tokenize2", "SS"},
		{"toweapons", "M"},
		{"triggeraction", "RRSS"},
		{"unfreezeplayer", ""},
		{"unset", "M"},
		{"updateboard", "RRRR"},
		{"updateboard2", "RRRR"},
		{"updateterrain", ""},
		{"warpto", "SRR"},
		{"wraptext", "RSS"},
		{"wraptext2", "RRSS"}
		};
		std::string lowName = *name;
		for (auto& ch : lowName) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		const auto proto = gs1Prototypes.find(lowName);
		size_t position = 0;
		for (auto *arg : *args)
		{
			if (arg != nullptr) { list->push_back(arg); ++position; continue; }
			char type = 0;
			if (proto != gs1Prototypes.end() && !proto->second.empty())
				type = position < proto->second.size() ? proto->second[position] : proto->second.back();
			if (type == 'R' || type == 'D')
				list->push_back(alloc<ExpressionIntegerNode>(0));
			else if (type != 0 && std::string_view("SMFBCILUNXQK").find(type) != std::string_view::npos)
				list->push_back(alloc<ExpressionStringConstNode>(saveString("", 0)));
			else
			{
				addParserError(std::format("omitted argument {} of GS1 command '{}': its type is not known", position + 1, *name));
				list->push_back(alloc<ExpressionIntegerNode>(0));
			}
			++position;
		}
		delete args;
	}
	std::string low = *name;
	for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	static const std::unordered_map<std::string, size_t> minArgs = {{"setani", 2}, {"setcharani", 2}, {"playersetani", 2}, {"removetiledefs", 1}};
	if (const auto it = minArgs.find(low); it != minArgs.end())
		while (list->size() < it->second)
			list->push_back(alloc<ExpressionStringConstNode>(saveString("", 0)));
	static const std::unordered_map<std::string, std::vector<size_t>> textArgs = {
		{"setcharprop", {0, 1}}, {"setplayerprop", {0, 1}}, {"setani", {0, 1}}, {"setcharani", {0, 1}}, {"playersetani", {0, 1}},
		{"showimg", {1}}, {"showimg2", {1}}, {"setimgpart", {0}}, {"sethead", {0}}, {"setbody", {0}}, {"setsword", {0}}, {"setshield", {0}},
		{"message", {0}}, {"setstring", {1}}, {"triggeraction", {2, 3, 4, 5, 6, 7}},
		{"showtext", {3, 4, 5}}, {"showtext2", {4, 5, 6}}, {"replaceani", {0, 1}}};
	std::vector<size_t> positions;
	if (nameFirst.contains(low)) positions.push_back(0);
	if (const auto it = textArgs.find(low); it != textArgs.end()) positions.insert(positions.end(), it->second.begin(), it->second.end());
	for (const size_t i : positions)
	{
		if (i >= list->size() || (*list)[i]->NodeType() != ExpressionIdentifierNode::NodeName)
			continue;
		const auto& word = *static_cast<ExpressionIdentifierNode *>((*list)[i])->val;
		if (gs1OpCodeLen(word, 0) == word.size() && !(i == 0 && (low == "setcharprop" || low == "setplayerprop")))
			continue;
		if (!word.starts_with("this") && !word.starts_with("temp"))
			(*list)[i] = alloc<ExpressionStringConstNode>(saveString(word.c_str(), static_cast<int>(word.size())));
	}
	for (size_t ai = (low == "setstring" ? 1 : 0); ai < list->size(); ++ai)
		if (auto& a = (*list)[ai]; a != nullptr && a->NodeType() == ExpressionStringConstNode::NodeName)
			if (ExpressionNode *e = gs1TextWithCodes(*static_cast<ExpressionStringConstNode *>(a)->val, isGs1Text(static_cast<ExpressionStringConstNode *>(a)->val)); e != nullptr)
				a = e;
	if ((low == "setcharprop" || low == "setplayerprop") && !list->empty() && (*list)[0]->NodeType() == ExpressionStringConstNode::NodeName)
	{
		const std::string code = *static_cast<ExpressionStringConstNode *>((*list)[0])->val;
		std::string member;
		int index = -1;
		if (code == "#n") member = "nick";
		else if (code == "#1") member = "swordimg";
		else if (code == "#2") member = "shieldimg";
		else if (code == "#3") member = "headimg";
		else if (code == "#5") member = "horseimg";
		else if (code == "#8") member = "bodyimg";
		else if (code == "#c") member = "chat";
		else if (code == "#m") member = "ani";
		else if (code.size() >= 3 && code[1] == 'C' && std::isdigit(static_cast<unsigned char>(code[2])))
			member = "colors", index = std::atoi(code.c_str() + 2);
		else if (code.size() >= 6 && code.compare(1, 4, "ATTR") == 0 && std::isdigit(static_cast<unsigned char>(code[5])))
			member = "attr", index = std::atoi(code.c_str() + 5);
		else if (code.size() >= 3 && code[1] == 'P')
		{
			const auto digits = code.find_first_of("0123456789");
			if (digits != std::string::npos) member = "attr", index = std::atoi(code.c_str() + digits);
		}
		if (!member.empty())
		{
			const char *root = low == "setcharprop" ? "this" : "player";
			auto *target = alloc<ExpressionPostfixNode>(alloc<ExpressionIdentifierNode>(saveString(root, static_cast<int>(std::strlen(root)))));
			target->addNode(alloc<ExpressionIdentifierNode>(saveString(member.c_str(), static_cast<int>(member.size()))));
			if (index >= 0)
				target->addNode(alloc<ExpressionArrayIndexNode>(new std::vector<ExpressionNode *>{alloc<ExpressionIntegerNode>(index)}));
			ExpressionNode *value = list->size() >= 2 ? (*list)[1] : alloc<ExpressionStringConstNode>(saveString("", 0));
			delete list;
			return alloc<ExpressionBinaryOpNode>(target, value, ExpressionOp::Assign, true);
		}
	}
	if (low == "setgif") *name = "setimg";
	if (low == "setgifpart") *name = "setimgpart";

	if ((low == "tokenize" && list->size() >= 1) || (low == "tokenize2" && list->size() >= 2))
	{
		ExpressionNode *text = low == "tokenize" ? (*list)[0] : (*list)[1];
		auto *targs = new std::vector<ExpressionNode *>();
		if (low == "tokenize2") targs->push_back((*list)[0]);
		delete list;
		auto *fnTok = alloc<ExpressionIdentifierNode>(saveString("tokenize", 8)); fnTok->checkForReservedIdents = false;
		auto *tokCall = alloc<ExpressionPostfixNode>(alloc<ExpressionFnCallNode>(fnTok, text, targs));
		auto *set1 = alloc<ExpressionBinaryOpNode>(alloc<ExpressionIdentifierNode>(saveString("tokens", 6)), tokCall, ExpressionOp::Assign, true);
		auto *fnSize = alloc<ExpressionIdentifierNode>(saveString("size", 4)); fnSize->checkForReservedIdents = false;
		auto *sizeCall = alloc<ExpressionPostfixNode>(alloc<ExpressionFnCallNode>(fnSize, alloc<ExpressionIdentifierNode>(saveString("tokens", 6)), new std::vector<ExpressionNode *>()));
		auto *set2 = alloc<ExpressionBinaryOpNode>(alloc<ExpressionIdentifierNode>(saveString("tokenscount", 11)), sizeCall, ExpressionOp::Assign, true);
		auto *block = alloc<StatementBlock>(set1);
		block->append(set2);
		return block;
	}

	if ((low == "wraptext" && list->size() >= 3) || (low == "wraptext2" && list->size() >= 4))
	{
		auto& delims = (*list)[low == "wraptext" ? 1 : 2];
		delims = alloc<ExpressionStrConcatNode>(alloc<ExpressionStringConstNode>(saveString(" ,", 2)), delims);
		auto *wrapCall = alloc<ExpressionPostfixNode>(alloc<ExpressionFnCallNode>(alloc<ExpressionIdentifierNode>(saveString(low.c_str(), static_cast<int>(low.size()))), nullptr, list));
		auto *set1 = alloc<ExpressionBinaryOpNode>(alloc<ExpressionIdentifierNode>(saveString("tokens", 6)), wrapCall, ExpressionOp::Assign, true);
		auto *fnSize = alloc<ExpressionIdentifierNode>(saveString("size", 4)); fnSize->checkForReservedIdents = false;
		auto *sizeCall = alloc<ExpressionPostfixNode>(alloc<ExpressionFnCallNode>(fnSize, alloc<ExpressionIdentifierNode>(saveString("tokens", 6)), new std::vector<ExpressionNode *>()));
		auto *set2 = alloc<ExpressionBinaryOpNode>(alloc<ExpressionIdentifierNode>(saveString("tokenscount", 11)), sizeCall, ExpressionOp::Assign, true);
		auto *block = alloc<StatementBlock>(set1);
		block->append(set2);
		return block;
	}

	if (low == "setstring" && list->size() >= 2 && (*list)[0]->NodeType() == ExpressionStringConstNode::NodeName)
		if (ExpressionNode *target = gs1VarByName(*static_cast<ExpressionStringConstNode *>((*list)[0])->val); target != nullptr && target->NodeType() == ExpressionPostfixNode::NodeName)
			(*list)[0] = target;
	if (low == "setstring" && list->size() >= 2 && ((*list)[0]->NodeType() == ExpressionPostfixNode::NodeName || (*list)[0]->NodeType() == ExpressionIdentifierNode::NodeName))
	{
		auto *assign = alloc<ExpressionBinaryOpNode>((*list)[0], (*list)[1], ExpressionOp::Assign, true);
		delete list;
		return assign;
	}
	if ((low == "set" || low == "unset") && list->size() == 1 && ((*list)[0]->NodeType() == ExpressionPostfixNode::NodeName || (*list)[0]->NodeType() == ExpressionIdentifierNode::NodeName))
	{
		auto *value = alloc<ExpressionConstantNode>(low == "set" ? ExpressionConstantNode::ConstantType::TRUE_T : ExpressionConstantNode::ConstantType::NULL_T);
		auto *assign = alloc<ExpressionBinaryOpNode>((*list)[0], value, ExpressionOp::Assign, true);
		delete list;
		return assign;
	}
	auto call = alloc<ExpressionFnCallNode>(alloc<ExpressionIdentifierNode>(name), nullptr, list);
	return alloc<ExpressionPostfixNode>(call);
}

ExpressionNode * ParserContext::gs1ParseExpr(const std::string& src)
{
	auto sub = std::make_unique<Gs1Sub>();
	const bool ok = sub->ctx.parse("function __gs1code__() { return (" + src + "); }");
	if (!ok || sub->failed)
		return nullptr;
	StatementBlock *root = sub->ctx.getRootStatement();
	if (root == nullptr) return nullptr;
	for (StatementNode *st : root->statements)
	{
		if (st == nullptr || st->NodeType() != StatementFnDeclNode::NodeName) continue;
		auto *fn = static_cast<StatementFnDeclNode *>(st);
		if (fn->ident == nullptr || *fn->ident != "__gs1code__" || fn->stmtBlock == nullptr) continue;
		std::vector<StatementBlock *> blocks{fn->stmtBlock};
		while (!blocks.empty())
		{
			StatementBlock *blk = blocks.back(); blocks.pop_back();
			for (StatementNode *b : blk->statements)
			{
				if (b == nullptr) continue;
				if (b->NodeType() == StatementBlock::NodeName) { blocks.push_back(static_cast<StatementBlock *>(b)); continue; }
				if (b->NodeType() != StatementReturnNode::NodeName) continue;
				ExpressionNode *e = static_cast<StatementReturnNode *>(b)->expr;
				if (e == nullptr) return nullptr;
				gs1Subs.push_back(std::move(sub));
				return e;
			}
		}
	}
	return nullptr;
}

ExpressionNode * ParserContext::gs1CodeValue(char code, const std::string& inner)
{
	if (code == 's')
		return gs1VarByName(inner);
	if (code == 'e' || code == 'I')
		return gs1ParseExpr(std::string("#") + code + "(" + inner + ")");
	ExpressionNode *e = gs1ParseExpr(inner);
	if (e == nullptr) return nullptr;
	if (code == 't')
	{
		auto *tok = alloc<ExpressionPostfixNode>(alloc<ExpressionIdentifierNode>(saveString("tokens", 6)));
		tok->addNode(alloc<ExpressionArrayIndexNode>(new std::vector<ExpressionNode *>{e}));
		return tok;
	}
	return e;
}

ExpressionNode * ParserContext::gs1SplitCodes(const std::string& text, bool name, bool gs1Text)
{
	std::vector<ExpressionNode *> parts;
	std::string lit;
	auto flush = [&]() { if (!lit.empty()) { parts.push_back(alloc<ExpressionStringConstNode>(saveString(lit.c_str(), static_cast<int>(lit.size())))); lit.clear(); } };
	for (size_t i = 0; i < text.size();)
	{
		if (text[i] == '#' && i + 2 < text.size() && (text[i + 1] == 'v' || text[i + 1] == 's' || text[i + 1] == 't' || text[i + 1] == 'e' || text[i + 1] == 'I') && text[i + 2] == '(')
		{
			size_t j = i + 3; int depth = 1;
			while (j < text.size() && depth > 0) { if (text[j] == '(') ++depth; else if (text[j] == ')') --depth; if (depth > 0) ++j; }
			if (j < text.size())
			{
				ExpressionNode *v = gs1CodeValue(text[i + 1], text.substr(i + 3, j - i - 3));
				if (v != nullptr) { flush(); parts.push_back(v); i = j + 1; continue; }
			}
		}
		if (const size_t len = !name && gs1Text ? gs1OpCodeLen(text, i) : 0; len > 0)
		{
			const size_t codeLen = (text[i + 1] == 'C' || text[i + 1] == 'P') && i + 2 < text.size() && std::isdigit(static_cast<unsigned char>(text[i + 2])) ? 3 : 2;
			ExpressionNode *v = nullptr;
			if (len == codeLen)
				v = alloc<ExpressionIdentifierNode>(saveString(text.c_str() + i, static_cast<int>(len)));
			else if (text[i + 1] == 'R' || text[i + 1] == 'T')
			{
				const std::string inner = text.substr(i + 3, len - 4);
				if (inner.find('"') == std::string::npos && inner.find('\\') == std::string::npos)
					v = gs1ParseExpr(text.substr(i, 2) + "(\"" + inner + "\")");
			}
			else
				v = gs1ParseExpr(text.substr(i, len));
			if (v != nullptr) { flush(); parts.push_back(v); i += len; continue; }
		}
		if (name && text[i] == '#' && i + 1 < text.size() && std::isalnum(static_cast<unsigned char>(text[i + 1])))
		{
			size_t len = 2;
			if (text[i + 1] == 'C' && i + 2 < text.size() && std::isdigit(static_cast<unsigned char>(text[i + 2]))) len = 3;
			flush();
			parts.push_back(alloc<ExpressionIdentifierNode>(saveString(text.c_str() + i, static_cast<int>(len))));
			i += len;
			continue;
		}
		lit += text[i++];
	}
	flush();
	if (parts.empty()) return alloc<ExpressionStringConstNode>(saveString("", 0));
	ExpressionNode *e = parts.front();
	for (size_t k = 1; k < parts.size(); ++k) e = alloc<ExpressionStrConcatNode>(e, parts[k]);
	return e;
}

ExpressionNode * ParserContext::gs1TextWithCodes(const std::string& raw, bool gs1Text)
{
	if (raw.find("#v(") == std::string::npos && raw.find("#s(") == std::string::npos && raw.find("#t(") == std::string::npos
		&& raw.find("#e(") == std::string::npos && raw.find("#I(") == std::string::npos && !(gs1Text && gs1HasOpCode(raw)))
		return nullptr;
	return gs1SplitCodes(raw, false, gs1Text);
}

ExpressionNode * ParserContext::gs1NameExpr(const std::string& name)
{
	return gs1SplitCodes(name, true);
}

ExpressionNode * ParserContext::gs1VarByName(const std::string& rawName)
{
	std::string n = rawName;
	while (!n.empty() && (n.front() == ' ' || n.front() == '\t')) n.erase(n.begin());
	while (!n.empty() && (n.back() == ' ' || n.back() == '\t')) n.pop_back();
	if (n.empty()) return nullptr;
	bool plain = std::isalpha(static_cast<unsigned char>(n[0])) || n[0] == '_';
	for (size_t i = 0; plain && i < n.size(); ++i)
	{
		const unsigned char c = static_cast<unsigned char>(n[i]);
		if (c == '.') { if (i + 1 >= n.size() || !(std::isalpha(static_cast<unsigned char>(n[i + 1])) || n[i + 1] == '_')) plain = false; }
		else if (!(std::isalnum(c) || c == '_')) plain = false;
	}
	if (plain)
	{
		ExpressionPostfixNode *path = nullptr;
		size_t start = 0;
		while (start <= n.size())
		{
			const size_t dot = std::min(n.find('.', start), n.size());
			const std::string part = n.substr(start, dot - start);
			auto *id = alloc<ExpressionIdentifierNode>(saveString(part.c_str(), static_cast<int>(part.size())));
			if (path == nullptr) path = alloc<ExpressionPostfixNode>(id); else path->addNode(id);
			start = dot + 1;
		}
		return path;
	}
	std::string low = n; for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	for (const char *root : {"this.", "temp.", "clientr.", "client.", "serverr.", "server.", "player."})
	{
		const size_t len = std::strlen(root);
		if (low.compare(0, len, root) == 0 && n.size() > len)
		{
			auto *path = alloc<ExpressionPostfixNode>(alloc<ExpressionIdentifierNode>(saveString(n.c_str(), static_cast<int>(len - 1))));
			path->addNode(gs1NameExpr(n.substr(len)));
			return path;
		}
	}
	auto *args = new std::vector<ExpressionNode *>{gs1NameExpr(n)};
	return alloc<ExpressionPostfixNode>(alloc<ExpressionFnCallNode>(alloc<ExpressionIdentifierNode>(saveString("makevar", 7)), nullptr, args));
}

ExpressionNode * ParserContext::makeGs1SCode(std::string *raw)
{
	const std::string& t = *raw;
	const std::string inner = t.size() >= 4 ? t.substr(3, t.size() - 4) : std::string{};
	if (ExpressionNode *e = gs1VarByName(inner); e != nullptr) return e;
	return alloc<ExpressionStringConstNode>(saveString(t.c_str(), static_cast<int>(t.size())));
}

void ParserContext::addParserError(const std::string& errmsg)
{
	assert(inputStringPtr != nullptr);

	std::string lineText;
	if (inputStringPtr)
		lineText = GetLineByLineNumber(*inputStringPtr, lineNumber);

	std::string msg;
	if (lineText.empty())
	{
		msg = std::format("parser error occurred near line {}: {}", lineNumber, errmsg);
	}
	else
	{
		msg = std::format("{} at line {}: {}", errmsg, lineNumber, lineText);
	}

	addError({ ErrorLevel::E_ERROR, GS2CompilerError::ErrorCategory::Parser, std::move(msg) });
}

static void flattenCaseBlocks(std::string& src)
{
	enum class Ctx { Other, Switch, CaseBlock };
	struct Open { Ctx ctx; size_t pos; bool hasLabel; };
	std::vector<Open> stack;
	std::vector<size_t> drop;
	auto isWord = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
	auto wordAt = [&](size_t i, std::string_view w) {
		return src.compare(i, w.size(), w) == 0 && (i == 0 || !isWord(src[i - 1])) && (i + w.size() >= src.size() || !isWord(src[i + w.size()]));
	};
	bool switchNext = false;
	int parenDepth = 0;
	char lastSig = 0;
	for (size_t i = 0; i < src.size(); ++i)
	{
		const char ch = src[i];
		if (ch == '/' && i + 1 < src.size() && src[i + 1] == '/') { i = src.find('\n', i); if (i == std::string::npos) break; continue; }
		if (ch == '/' && i + 1 < src.size() && src[i + 1] == '*') { i = src.find("*/", i + 2); if (i == std::string::npos) break; ++i; continue; }
		if (ch == '"') { for (++i; i < src.size() && src[i] != '"' && src[i] != '\n'; ++i) if (src[i] == '\\') ++i; lastSig = '"'; continue; }
		if (std::isspace(static_cast<unsigned char>(ch))) continue;
		if (wordAt(i, "switch")) { switchNext = true; parenDepth = 0; i += 5; lastSig = 'h'; continue; }
		if (ch == '\'') { const size_t e = src.find_first_of("'\n", i + 1); if (e != std::string::npos && src[e] == '\'') { i = e; lastSig = '\''; continue; } }
		if (!stack.empty() && stack.back().ctx == Ctx::CaseBlock && (i == 0 || src[i - 1] != '.'))
		{
			if (wordAt(i, "default")) { size_t k = i + 7; while (k < src.size() && (src[k] == ' ' || src[k] == '\t')) ++k; if (k < src.size() && src[k] == ':') stack.back().hasLabel = true; }
			else if (wordAt(i, "case")) { const size_t e = src.find_first_of(":;{}\n", i + 4); if (e != std::string::npos && src[e] == ':') stack.back().hasLabel = true; }
		}
		if (ch == '(') ++parenDepth;
		else if (ch == ')') --parenDepth;
		else if (ch == '{')
		{
			Ctx ctx = Ctx::Other;
			if (switchNext && parenDepth == 0) { ctx = Ctx::Switch; switchNext = false; }
			else if (lastSig == ':' && !stack.empty() && stack.back().ctx == Ctx::Switch) ctx = Ctx::CaseBlock;
			stack.push_back({ctx, i, false});
		}
		else if (ch == '}' && !stack.empty())
		{
			const Open o = stack.back();
			stack.pop_back();
			if (o.ctx == Ctx::CaseBlock && o.hasLabel) { drop.push_back(o.pos); drop.push_back(i); }
		}
		lastSig = ch;
	}
	for (const size_t pos : drop) src[pos] = ' ';
}

bool ParserContext::parse(const std::string& source)
{
	reset();

	// Holding a pointer to the source incase we have an error msg raised
	inputStringPtr = &source;
	std::string withEnd = source;
	{
		bool inBlock = false;
		for (size_t i = 0; i + 1 < source.size(); ++i)
		{
			if (!inBlock && source[i] == '/' && source[i + 1] == '/') { i = source.find('\n', i); if (i == std::string::npos) break; continue; }
			if (!inBlock && source[i] == '"') { for (++i; i < source.size() && source[i] != '"' && source[i] != '\n'; ++i) if (source[i] == '\\') ++i; continue; }
			if (!inBlock && source[i] == '/' && source[i + 1] == '*') { inBlock = true; ++i; continue; }
			if (inBlock && source[i] == '*' && source[i + 1] == '/') { inBlock = false; ++i; continue; }
		}
		if (inBlock) withEnd += "*/";
	}
	withEnd += "\n;\n";
	{
		int depth = 0;
		for (size_t i = 0; i < source.size(); ++i)
		{
			const char ch = source[i];
			if (ch == '/' && i + 1 < source.size() && source[i + 1] == '/') { i = source.find('\n', i); if (i == std::string::npos) break; continue; }
			if (ch == '/' && i + 1 < source.size() && source[i + 1] == '*') { i = source.find("*/", i + 2); if (i == std::string::npos) break; ++i; continue; }
			if ((ch == 's' || ch == 'S' || ch == 'm' || ch == 'M') && (i == 0 || !(std::isalnum(static_cast<unsigned char>(source[i - 1])) || source[i - 1] == '_')))
			{
				size_t w = 0;
				for (const char* kw : {"say2", "message"})
				{
					const size_t len = std::char_traits<char>::length(kw);
					if (i + len <= source.size() && std::equal(kw, kw + len, source.begin() + static_cast<std::ptrdiff_t>(i),
							[](char a, char b) { return a == std::tolower(static_cast<unsigned char>(b)); }))
						w = len;
				}
				size_t j = i + w;
				if (w > 0 && j < source.size() && std::isspace(static_cast<unsigned char>(source[j])))
				{
					while (j < source.size() && std::isspace(static_cast<unsigned char>(source[j]))) ++j;
					bool gs2String = false;
					if (j < source.size() && source[j] == '"')
					{
						size_t k = j + 1; while (k < source.size() && source[k] != '"') k += source[k] == '\\' ? 2 : 1;
						size_t r = k + 1; while (r < source.size() && std::isspace(static_cast<unsigned char>(source[r]))) ++r;
						gs2String = k < source.size() && r < source.size() && (source[r] == ';' || source[r] == '}' || source[r] == '@');
					}
					size_t semi = gs2String ? std::string::npos : source.find_first_of(";}", j);
					if (semi != std::string::npos && source[semi] == '}') --semi;
					if (j < source.size() && semi != std::string::npos && std::string_view(";+%&|@}").find(source[j]) == std::string_view::npos)
					{
						i = semi;
						continue;
					}
				}
			}
			if ((ch == 'p' || ch == 'P') && (i == 0 || !(std::isalnum(static_cast<unsigned char>(source[i - 1])) || source[i - 1] == '_')))
			{
				size_t w = 0;
				for (const char* kw : {"playlooped", "play"})
				{
					const size_t len = std::char_traits<char>::length(kw);
					if (i + len < source.size() && (source[i + len] == ' ' || source[i + len] == '\t') && std::equal(kw, kw + len, source.begin() + static_cast<std::ptrdiff_t>(i),
							[](char a, char b) { return a == std::tolower(static_cast<unsigned char>(b)); }))
					{ w = len; break; }
				}
				if (w > 0)
				{
					size_t j = i + w;
					while (j < source.size() && (source[j] == ' ' || source[j] == '\t')) ++j;
					if (j < source.size() && std::string_view("\"#@(;}\r\n").find(source[j]) == std::string_view::npos)
					{
						const size_t e = source.find_first_of(";}\n", j);
						if (e == std::string::npos) break;
						i = e - 1;
						continue;
					}
				}
			}
			if (ch == '\'')
			{
				size_t k = i + 1;
				while (k < source.size() && source[k] != '\'' && source[k] != '\n') k += source[k] == '\\' ? 2 : 1;
				if (k >= source.size() || source[k] != '\'') continue;
			}
			if (ch == '"' || ch == '\'')
			{
				for (++i; i < source.size() && source[i] != ch && source[i] != '\n'; ++i)
					if (source[i] == '\\') ++i;
				continue;
			}
			if (ch == '{') ++depth;
			else if (ch == '}' && depth > 0) --depth;
		}
		if (depth > 0 && depth < 16)
			withEnd += std::string(static_cast<size_t>(depth), '}') + "\n";
	}
	flattenCaseBlocks(withEnd);
	buffer = yy_scan_string(withEnd.c_str(), scanner);
	yyparse(this, scanner);
	return !failed;
}
