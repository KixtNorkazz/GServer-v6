%option nounput noyywrap 8bit  
%option reentrant bison-bridge bison-locations
%option extra-type="class ParserContext *"

%top{
#include <cstdint>
}

%{
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include "Parser.h"
#include <string>
#include <unordered_set>
#include "ast/ast.h"

#define YY_DECL int yylex(YYSTYPE * yylval_param, YYLTYPE * yylloc_param, YY_EXTRA_TYPE parser, yyscan_t yyscanner)

#include "gs2parser.tab.hh"

#define YY_USER_ACTION \
    yyextra->columnNumber += yyleng;

%}

DIGIT		 [0-9]
ALPHA		 [a-zA-Z_$]
ALPHANUM	 [a-zA-Z_0-9]
char_const   '(\\.|[^'])'
string_const \"(\\.|[^"\\])*\"
HEXNUM		 [a-fA-F0-9]
%x C_COMMENT
%s GS1ARG
%x GS1NAME
%x GS1PLAY
%x GS1TEXT

%{
static bool gs1HasTextCode(const std::string& t)
{
	if (t.find('"') != std::string::npos) return false;
	size_t at = std::string::npos;
	for (const char *c : {"#v(", "#s(", "#t(", "#e(", "#I("}) at = std::min(at, t.find(c));
	if (at == std::string::npos) return false;
	for (size_t k = at; k != std::string::npos && k < t.size(); k = t.find('#', k + 1))
	{
		if (k + 2 >= t.size() || t[k + 2] != '(' || std::string("vsteI").find(t[k + 1]) == std::string::npos) continue;
		int depth = 0; size_t j = k + 2;
		for (; j < t.size(); ++j) { if (t[j] == '(') ++depth; else if (t[j] == ')' && --depth == 0) break; }
		if (j >= t.size()) return false;
		if (k == 0 && j + 1 == t.size()) return false;
	}
	return true;
}
static int gs1TextArg(const std::string& cmd, int idx)
{
	if (cmd == "setcharprop") return idx == 0 ? 0 : -1;
	if (cmd == "showimg" || cmd == "showimg2") return idx == 1 ? 0 : -1;
	if (cmd == "setcharani" || cmd == "setani" || cmd == "playersetani") return idx == 1 ? 0 : -1;
	if (cmd == "setstring") return idx == 1 ? 1 : (idx == 0 ? 0 : -1);
	if (cmd == "showtext") return idx == 5 ? 1 : (idx == 3 || idx == 4 ? 0 : -1);
	if (cmd == "showtext2") return idx == 6 ? 1 : (idx == 4 || idx == 5 ? 0 : -1);
	if (cmd == "replaceani") return idx == 1 ? 1 : -1;
	if (cmd == "wraptext2") return idx == 3 ? 1 : (idx == 2 ? 0 : -1);
	if (cmd == "wraptext") return idx == 2 ? 1 : (idx == 1 ? 0 : -1);
	return -1;
}
static const char *gs1SkipBack(const char *base, const char *p, bool& crossedLine)
{
	const char *q = p;
	while (q > base)
	{
		const char c = q[-1];
		if (c == ' ' || c == '\t' || c == '\r') { --q; continue; }
		if (c == '\n')
		{
			--q; crossedLine = true;
			const char *ls = q; while (ls > base && ls[-1] != '\n') --ls;
			bool inStr = false;
			for (const char *k = ls; k + 1 < q; ++k)
			{
				if (inStr && *k == '\\') { ++k; continue; }
				if (*k == '"') inStr = !inStr;
				else if (!inStr && k[0] == '/' && k[1] == '/') { q = k; break; }
			}
			continue;
		}
		if (c == '/' && q - 1 > base && q[-2] == '*')
		{
			const char *k = q - 2;
			while (k > base && !(k[-1] == '/' && *k == '*')) --k;
			q = k > base ? k - 1 : base;
			continue;
		}
		break;
	}
	return q;
}
static bool gs1AtStatementStart(const char *base, const char *p)
{
	bool crossedLine = false;
	const char *q = gs1SkipBack(base, p, crossedLine);
	if (q == base) return true;
	const char c = q[-1];
	if (c == ';' || c == '{' || c == '}' || c == ')' || c == ':') return true;
	if (std::isalnum(static_cast<unsigned char>(c)) || c == '_')
	{
		const char *w = q; while (w > base && (std::isalnum(static_cast<unsigned char>(w[-1])) || w[-1] == '_')) --w;
		const std::string word(w, q);
		if (word == "else" || word == "do") return true;
		if (word == "function" || word == "return" || word == "new" || word == "in") return false;
		return crossedLine;
	}
	if (c == '"' || c == ']') return crossedLine;
	return false;
}

static bool gs2ColonInExpression(const char *base, const char *colon)
{
	int depth = 0;
	for (const char *k = colon; k > base; )
	{
		const char c = *--k;
		if (c == '\n')
		{
			const char *ls = k; while (ls > base && ls[-1] != '\n') --ls;
			bool inStr = false;
			for (const char *j = ls; j + 1 < k; ++j)
			{
				if (inStr && *j == '\\') { ++j; continue; }
				if (*j == '"') inStr = !inStr;
				else if (!inStr && j[0] == '/' && j[1] == '/') { k = j; break; }
			}
			continue;
		}
		if (c == '"')
		{
			do { --k; } while (k > base && *k != '\n' && !(*k == '"' && k[-1] != '\\'));
			if (*k != '"') return false;
			continue;
		}
		if (c == '/' && k > base && k[-1] == '*')
		{
			for (k -= 1; k > base && !(k[-1] == '/' && *k == '*'); --k) { }
			if (k == base) return false;
			--k;
			continue;
		}
		if (c == ')' || c == ']' || c == '}') { ++depth; continue; }
		if (c == '(' || c == '[') { if (depth == 0) return true; --depth; continue; }
		if (c == '{') { if (depth == 0) return false; --depth; continue; }
		if (depth > 0) continue;
		if (c == ';') return false;
		if (c == '?') return true;
		if (std::isalpha(static_cast<unsigned char>(c)) || c == '_')
		{
			const char *w = k; while (w > base && (std::isalnum(static_cast<unsigned char>(w[-1])) || w[-1] == '_')) --w;
			const std::string word(w, k + 1);
			if (word == "case" || word == "default") return false;
			k = w;
		}
	}
	return false;
}
static bool gs2BraceInExpression(const char *base, const char *p, bool afterAssign)
{
	bool crossedLine = false;
	const char *q = gs1SkipBack(base, p, crossedLine);
	if (q == base) return false;
	const char c = q[-1];
	if (c == '(' || c == ',' || c == '[' || c == '@' || c == '?') return true;
	if (c == '=') return (q - 1 > base && (q[-2] == '=' || q[-2] == '!')) ? true : afterAssign;
	if (c == ':') return gs2ColonInExpression(base, q - 1);
	if (c == '{') return gs2BraceInExpression(base, q - 1, true);
	if (std::isalpha(static_cast<unsigned char>(c)))
	{
		const char *w = q; while (w > base && (std::isalnum(static_cast<unsigned char>(w[-1])) || w[-1] == '_')) --w;
		const std::string word(w, q);
		return word == "return" || word == "in";
	}
	return false;
}

static int gs1TextIsExpr(const char *yt, int len)
{
	int i = 0;
	while (i < len && (std::isalnum(static_cast<unsigned char>(yt[i])) || yt[i] == '_')) ++i;
	while (i < len && std::isspace(static_cast<unsigned char>(yt[i]))) ++i;
	int e = len;
	while (e > i && std::isspace(static_cast<unsigned char>(yt[e - 1]))) --e;
	const std::string t(yt + i, static_cast<size_t>(e - i));
	if (t.empty()) return 0;
	auto wholeString = [](const std::string& x) {
		if (x.size() < 2 || x.front() != '"' || x.back() != '"') return false;
		for (size_t k = 1; k + 1 < x.size(); ++k) { if (x[k] == '\\') { ++k; continue; } if (x[k] == '"') return false; }
		return true;
	};
	if (wholeString(t)) return 1;
	if (t.front() == '"')
	{
		size_t k = 1; while (k < t.size() && t[k] != '"') k += t[k] == '\\' ? 2 : 1;
		if (k < t.size()) { size_t r = k + 1; while (r < t.size() && std::isspace(static_cast<unsigned char>(t[r]))) ++r; if (r < t.size() && t[r] == '@') return 1; }
	}
	if (t.front() == '(' && t.back() == ')')
	{
		std::string in = t.substr(1, t.size() - 2);
		while (!in.empty() && std::isspace(static_cast<unsigned char>(in.front()))) in.erase(in.begin());
		while (!in.empty() && std::isspace(static_cast<unsigned char>(in.back()))) in.pop_back();
		if (wholeString(in) || in.find('@') != std::string::npos) return 2;
		for (const char *pf : {"this.", "temp.", "player.", "client.", "clientr.", "server.", "serverr.", "params"}) if (in.rfind(pf, 0) == 0) return 2;
		bool word = !in.empty();
		for (const char ch : in) if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '.')) word = false;
		if (word) return 2;
		size_t q = 0; while (q < in.size() && (std::isalnum(static_cast<unsigned char>(in[q])) || in[q] == '_' || in[q] == '.')) ++q;
		if (q > 0 && q < in.size() && in[q] == '(' && in.back() == ')') return 2;
	}
	if (t[0] != '-') return 0;
	bool num = true;
	for (size_t k = 1; k < t.size(); ++k) if (!(std::isdigit(static_cast<unsigned char>(t[k])) || t[k] == '.')) num = false;
	return (num && t != "-" && t.find_first_of("0123456789") != std::string::npos) ? 1 : 0;
}
%}
%%
		if (yyextra->gs1Pending) { const int t = yyextra->gs1Pending; yyextra->gs1Pending = 0; if (t == ';') BEGIN(INITIAL); return t; }

"#s("([^()\n;]|"("[^()\n;]*")")*")"	{
				std::string in(yytext + 3, static_cast<size_t>(yyleng - 4));
				bool plain = !in.empty() && (std::isalpha(static_cast<unsigned char>(in[0])) || in[0] == '_');
				for (size_t i = 0; plain && i < in.size(); ++i)
				{
					const unsigned char ch = static_cast<unsigned char>(in[i]);
					if (ch == '.') { if (i + 1 >= in.size() || !(std::isalpha(static_cast<unsigned char>(in[i + 1])) || in[i + 1] == '_')) plain = false; }
					else if (!(std::isalnum(ch) || ch == '_')) plain = false;
				}
				if (plain) { yyless(2); yylval->sval = yyextra->saveString(yytext, 2); return T_IDENTIFIER; }
				yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1SCODE; }
<INITIAL>"#"[12358]/[^0-9A-Za-z_]	{ yylval->sval = yyextra->saveString(yytext, yyleng); return T_IDENTIFIER; }
#[A-Za-z][A-Za-z0-9]*	{ yylval->sval = yyextra->saveString(yytext, yyleng); return T_IDENTIFIER; }
<GS1PLAY>[ \t]+	{ }
<GS1PLAY>[^ \t;}\n"#@(][^;}\n]*	{
				int n = yyleng; while (n > 0 && (yytext[n - 1] == ' ' || yytext[n - 1] == '\t' || yytext[n - 1] == '\r')) --n;
				std::string w(yytext, n); for (auto& c : w) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				BEGIN(GS1ARG);
				if (w.find('.') == std::string::npos || w.find_first_of("\"#@") != std::string::npos || w.starts_with("this") || w.starts_with("temp") || w.starts_with("player") || w.starts_with("client") || w.starts_with("server") || w.starts_with("params"))
					yyless(0);
				else { yyless(n); yylval->sval = yyextra->saveString(yytext, n); return T_STRCONSTANT; }
			}
<GS1PLAY>.|\n	{ BEGIN(GS1ARG); yyless(0); }
<GS1NAME>[ \t]+	{ }
<GS1NAME>[A-Za-z_]([A-Za-z0-9_\-\.\/:%~?&=]|"#"[svt]"("[^()\n;]*")")*	{
				BEGIN(GS1ARG);
				std::string w(yytext, yyleng); for (auto& c : w) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (w.starts_with("this") || w.starts_with("temp") || w.starts_with("player") || w.starts_with("client") || w.starts_with("server") || w.starts_with("params") || w.find('.') == std::string::npos && w.find('-') == std::string::npos && w.find('/') == std::string::npos && w.find('#') == std::string::npos)
					yyless(0);
				else { yylval->sval = yyextra->saveString(yytext, yyleng); return T_STRCONSTANT; }
			}
<GS1NAME>.|\n	{ BEGIN(GS1ARG); yyless(0); }
<GS1TEXT>[ \t]+	{ }
<GS1TEXT>[^,;}\n \t][^;}\n]*	{
				const int kind = gs1TextArg(yyextra->gs1Cmd, yyextra->gs1ArgIdx);
				int n = yyleng;
				if (kind == 0) { for (int i = 0; i < yyleng; ++i) if (yytext[i] == ',') { n = i; break; } }
				while (n > 0 && (yytext[n - 1] == ' ' || yytext[n - 1] == '\t' || yytext[n - 1] == '\r')) --n;
				std::string t(yytext, n);
				bool raw = false, special = false;
				for (size_t i = 0; i < t.size(); ++i)
				{
					const unsigned char c = static_cast<unsigned char>(t[i]);
					if (c == '#' || c == '"' || c == '@') special = true;
					if (!(std::isalnum(c) || c == '_' || c == '.')) raw = true;
				}
				BEGIN(GS1ARG);
				if (!t.empty() && t[0] == '@') { raw = true; special = false; }
				if (special && gs1HasTextCode(t)) { raw = true; special = false; }
				if (raw && yyextra->gs1Cmd == "setstring" && yyextra->gs1ArgIdx == 0) special = false;
				if (raw && !special)
				{
					yyless(n);
					const bool k1 = !(yyextra->gs1Cmd == "setstring" && yyextra->gs1ArgIdx == 0) && t.find('"') == std::string::npos && ParserContext::gs1HasOpCode(t);
					yylval->sval = k1 ? yyextra->saveGs1Text(t.c_str(), static_cast<int>(t.size())) : yyextra->saveString(t.c_str(), static_cast<int>(t.size()));
					return T_STRCONSTANT;
				}
				yyless(0);
			}
<GS1TEXT>.|\n	{ BEGIN(GS1ARG); yyless(0); }
<GS1ARG>"("		{ yyextra->gs1Parens++; return '('; }
<GS1ARG>")"		{ if (yyextra->gs1Parens > 0) yyextra->gs1Parens--; return ')'; }
<GS1ARG>","		{
				if (yyextra->gs1Braces == 0 && yyextra->gs1Parens == 0)
				{
					++yyextra->gs1ArgIdx;
					if (gs1TextArg(yyextra->gs1Cmd, yyextra->gs1ArgIdx) >= 0) BEGIN(GS1TEXT);
				}
				return ','; }
<GS1ARG>";"		{ yyextra->gs1Braces = 0; BEGIN(INITIAL); return ';'; }
<GS1ARG>","/[ \t\r\n]*"}"	{ if (yyextra->gs1Braces == 0) return ','; }
<GS1ARG>\n/[ \t\r]*(?i:addstring|blockagain|blockagainlocal|canbecarried|canbepulled|canbepushed|cannotbecarried|cannotbepulled|cannotbepushed|changeimgcolors|changeimgmode|changeimgpart|changeimgvis|changeimgzoom|deletestring|destroy|detachplayer|disabledefmovement|disableweapons|dontblock|dontblocklocal|drawaslight|drawoverplayer|drawunderplayer|enabledefmovement|enablefeatures|enableweapons|followplayer|freezeplayer|freezeplayer2|hide|hideimg|hideimgs|hidelocal|hideplayer|hidesword|hitcompu|hitnpc|hitplayer|insertstring|join|lay|lay2|message|move|noplayerkilling|play|playersetani|playlooped|putbomb|putcomp|putexplosion|putexplosion2|putleaps|putnpc|removeitem|removestring|removetiledefs|replacestring|resetfocus|say|say2|sendtonc|sendtorc|setani|setarray|setbeltcolor|setbody|setcharani|setchargender|setcharprop|setcoatcolor|setcoloreffect|seteffect|seteffectmode|setfocus|setgif|sethead|setimg|setimgpart|setlevel|setlevel2|setmap|setminimap|setplayerdir|setplayerprop|setshape|setshape2|setshield|setshoecolor|setskincolor|setsleevecolor|setstring|setsword|settimer|setzoomeffect|shootarrow|shootball|shootfireball|shootfireblast|shootnuke|show|showani|showani2|showcharacter|showimg|showimg2|showlocal|showpoly|showpoly2|showstats|showtext|showtext2|sleep|stopmidi|stopsound|takeplayercarry|takeplayerhorse|throwcarry|timereverywhere|toinventory|tokenize|toweapons|triggeraction|unfreezeplayer)[ \t\r;]	{
				yyextra->lineNumber++; yyextra->columnNumber = 0;
				if (yyextra->gs1Braces == 0 && !yyextra->gs1AfterList) { BEGIN(INITIAL); return ';'; } }
<GS1ARG>"{"		{ yyextra->gs1Braces++; return '{'; }
<GS1ARG>"}"/[ \t\r\n]*[;,)]	{ if (yyextra->gs1Braces > 0) { yyextra->gs1Braces--; return '}'; } BEGIN(INITIAL); yyless(0); return ';'; }
<GS1ARG>"}"/[ \t\r\n]*"}"	{
				if (yyextra->gs1Braces > 0) { if (--yyextra->gs1Braces == 0) yyextra->gs1Pending = ';'; return '}'; }
				BEGIN(INITIAL); yyless(0); return ';'; }
<GS1ARG>"}"		{
				if (yyextra->gs1Braces > 0) { if (--yyextra->gs1Braces == 0) yyextra->gs1AfterList = true; return '}'; }
				BEGIN(INITIAL); yyless(0); return ';'; }
<GS1ARG>[A-Za-z0-9_\-]+(\.[A-Za-z0-9_\-]+)*\.(?i:png|gif|mng|gani|wav|mp3|ogg|jpg|nw|gmap|txt)	{ yylval->sval = yyextra->saveString(yytext, yyleng); return T_STRCONSTANT; }
<GS1ARG>#[A-Za-z0-9]+(\([0-9]+\))?	{ yylval->sval = yyextra->saveString(yytext, yyleng); return T_STRCONSTANT; }

[ \t]	{}; // ignore all whitespace
\n		{ yyextra->lineNumber++; yyextra->columnNumber = 0; };
"."		{return '.';}
","		{return ',';}
":"		{return ':';}
";"		{return ';';}
"|"		{return '|';}
"&"		{return '&';}

"("		{return '(';}
")"		{return ')';}
<INITIAL>"{"[ \t\r\n]*"}"	{
				if (gs2BraceInExpression(YY_CURRENT_BUFFER_LVALUE->yy_ch_buf, yytext, false))
				{
					for (int i = 0; i < yyleng; ++i) if (yytext[i] == '\n') { yyextra->lineNumber++; yyextra->columnNumber = 0; }
					return T_EMPTYLIST;
				}
				yyextra->columnNumber -= yyleng - 1; yyless(1); return '{'; }
"{"		{return '{';}
"}"		{return '}';}
"["		{return '[';}
"]"		{return ']';}

"?"		{return T_OPTERNARY;}
"!"		{return '!';}
"&&"	{return T_OPAND;}
"||"	{return T_OPOR;}
"=="	{return T_OPEQUALS;}
"!="	{return T_OPNOTEQUALS;}
"<>"	{return T_OPNOTEQUALS;}
"<"		{return '<';}
"<="	{return T_OPLESSTHANEQUAL;}
"==<"	{return T_OPLESSTHANEQUAL;}
"==>"	{return T_OPGREATERTHANEQUAL;}
"=<"	{return T_OPLESSTHANEQUAL;}
">"		{return '>';}
">="	{return T_OPGREATERTHANEQUAL;}
"=>"	{return T_OPGREATERTHANEQUAL;}

"+"		{return '+';}
"-"		{return '-';}
"*"		{return '*';}
"/"		{return '/';}
"^"		{return '^';}
"%"		{return '%';}
"="		{return '=';}
":="	{return '=';}

"+="	{return T_OPADDASSIGN;}
"-="	{return T_OPSUBASSIGN;}
"*="	{return T_OPMULASSIGN;}
"/="	{return T_OPDIVASSIGN;}
"^="	{return T_OPPOWASSIGN;}
"%="	{return T_OPMODASSIGN;}
"@="	{return T_OPCATASSIGN;}
"|="	{return T_OPBWORASSIGN;}
"&="	{return T_OPBWANDASSIGN;}
"<<="	{return T_OPBWLSHIFTASSIGN;}
">>="	{return T_OPBWRSHIFTASSIGN;}

"--"	{return T_OPDECREMENT;}
"++"	{return T_OPINCREMENT;}
"<<"	{return T_OPBWLSHIFT;}
">>"	{return T_OPBWRSHIFT;}
"~"		{return T_OPBWINVERT;}
"xor"	{return T_OPBWXOR;}

	/*
		Reserved Keywords
	*/
"public"	{return T_KWPUBLIC;}
"if"		{return T_KWIF;}
"else"		{return T_KWELSE;}
"elseif"	{return T_KWELSEIF;}
"for"		{return T_KWFOR;}
"while"		{return T_KWWHILE;}
"do"/[ \t\r\n]*"{"	{return T_KWDO;}
^[ \t]*{ALPHA}{ALPHANUM}*[ \t]*":"/[ \t]*(\r?\n|"//"|"for"|"while"|"switch"|"do"|"{")	{
				int a = 0; while (yytext[a] == ' ' || yytext[a] == '\t') ++a;
				int b = a; while (b < yyleng && yytext[b] != ' ' && yytext[b] != '\t' && yytext[b] != ':') ++b;
				std::string w(yytext + a, b - a);
				if (w == "default" || w == "case" || w == "public" || w == "private" || w == "protected") { yyless(b); if (w == "default") return T_KWDEFAULT; if (w == "case") return T_KWCASE; yylval->sval = yyextra->saveString(yytext + a, b - a); return T_IDENTIFIER; }
				yylval->sval = yyextra->saveString(yytext + a, b - a); return T_LABEL; }
"break"		{return T_KWBREAK;}
"continue"	{return T_KWCONTINUE;}
"return"	{return T_KWRETURN;}
"function"	{return T_KWFUNCTION;}
"new"		{return T_KWNEW;}
"with"		{return T_KWWITH;}
"switch"	{return T_KWSWITCH;}
"case"		{return T_KWCASE;}
"default"	{return T_KWDEFAULT;}
"const"		{return T_KWCONST;}
"enum"		{return T_KWENUM;}
"int"		{return T_KWCAST_INT;}
"float"		{return T_KWCAST_FLOAT;}
"in"		{return T_KWIN;}
"_"/[ \t\r\n]*"("	{return T_KWTRANSLATE;}
"@"			{yylval->cval = 0; return '@';}
"NL"		{yylval->cval = '\n'; return '@';}
"SPC"		{yylval->cval = ' '; return '@';}
"TAB"		{yylval->cval = '\t'; return '@';}

	/*
		Comments
	*/
"//".*\n			{ yyextra->lineNumber++;yyextra->columnNumber = 0; }
"//".*				{ /* Comment at end of file */ }

"/*"				{ BEGIN(C_COMMENT); }
<C_COMMENT>"*/"		{ BEGIN(INITIAL); }
<C_COMMENT>\n		{ yyextra->lineNumber++;yyextra->columnNumber = 0; }
<C_COMMENT>.		{ }

(?i:message|say2)[ \t\r\n]+\"(\\.|[^"\\])*\"[ \t\r\n]*/[;}@]	{
				int n = 0; while (n < yyleng && (std::isalnum(static_cast<unsigned char>(yytext[n])) || yytext[n] == '_')) ++n;
				yyless(n);
				yylval->sval = yyextra->saveString(yytext, n);
				if (!gs1AtStatementStart(YY_CURRENT_BUFFER_LVALUE->yy_ch_buf, yytext)) return T_IDENTIFIER;
				std::string w(yytext, n); for (auto& c : w) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				yyextra->gs1Braces = 0; yyextra->gs1Cmd = w; yyextra->gs1ArgIdx = 0; yyextra->gs1AfterList = false; yyextra->gs1Parens = 0;
				BEGIN(GS1ARG); return T_GS1CMD; }
(?i:message|say2)[ \t\r\n]+([^;+%&|@ \t\r\n}][^;}]*)?/"}"	{
				{
					int n = 0; while (n < yyleng && (std::isalnum(static_cast<unsigned char>(yytext[n])) || yytext[n] == '_')) ++n;
					int j = n; while (j < yyleng && std::isspace(static_cast<unsigned char>(yytext[j]))) ++j;
					const char *base = YY_CURRENT_BUFFER_LVALUE->yy_ch_buf;
					const bool afterDot = !gs1AtStatementStart(base, yytext);
					auto starts = [&](const char *op) { const size_t l = std::strlen(op); return j + static_cast<int>(l) <= yyleng && std::strncmp(yytext + j, op, l) == 0; };
					const bool oper = starts("==") || starts("!=") || starts("<=") || starts(">=") || ((starts("+=") || starts("-=") || starts("*=") || starts("/=")) && j + 2 < yyleng && (std::isspace(static_cast<unsigned char>(yytext[j + 2])) || std::isdigit(static_cast<unsigned char>(yytext[j + 2]))))
						|| (j < yyleng && yytext[j] == '=')
						|| ((starts("<") || starts(">")) && j + 1 < yyleng && (yytext[j + 1] == ' ' || std::isalnum(static_cast<unsigned char>(yytext[j + 1]))));
					if (afterDot || oper)
					{
						yyless(n);
						yylval->sval = yyextra->saveString(yytext, n);
						return T_IDENTIFIER;
					}
				}
				const int exprKind = gs1TextIsExpr(yytext, yyleng);
				if (exprKind == 2)
				{
					int n = 0; while (n < yyleng && (std::isalnum(static_cast<unsigned char>(yytext[n])) || yytext[n] == '_')) ++n;
					yyless(n); yylval->sval = yyextra->saveString(yytext, n); return T_IDENTIFIER;
				}
				if (exprKind == 1)
				{
					int n = 0; while (n < yyleng && (std::isalnum(static_cast<unsigned char>(yytext[n])) || yytext[n] == '_')) ++n;
					yyless(n);
					std::string w(yytext, n); for (auto& c : w) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					yylval->sval = yyextra->saveString(yytext, n); yyextra->gs1Braces = 0; yyextra->gs1Cmd = w; yyextra->gs1ArgIdx = 0; yyextra->gs1AfterList = false; yyextra->gs1Parens = 0;
					BEGIN(GS1ARG); return T_GS1CMD;
				}
				for (int i = 0; i < yyleng; ++i) if (yytext[i] == '\n') yyextra->lineNumber++;
				yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1TEXTEND; }
(?i:message|say2)[ \t\r\n]+([^;+%&|@ \t\r\n}][^;}]*)?/";"	{
				{
					int n = 0; while (n < yyleng && (std::isalnum(static_cast<unsigned char>(yytext[n])) || yytext[n] == '_')) ++n;
					int j = n; while (j < yyleng && std::isspace(static_cast<unsigned char>(yytext[j]))) ++j;
					const char *base = YY_CURRENT_BUFFER_LVALUE->yy_ch_buf;
					const bool afterDot = !gs1AtStatementStart(base, yytext);
					auto starts = [&](const char *op) { const size_t l = std::strlen(op); return j + static_cast<int>(l) <= yyleng && std::strncmp(yytext + j, op, l) == 0; };
					const bool oper = starts("==") || starts("!=") || starts("<=") || starts(">=") || ((starts("+=") || starts("-=") || starts("*=") || starts("/=")) && j + 2 < yyleng && (std::isspace(static_cast<unsigned char>(yytext[j + 2])) || std::isdigit(static_cast<unsigned char>(yytext[j + 2]))))
						|| (j < yyleng && yytext[j] == '=')
						|| ((starts("<") || starts(">")) && j + 1 < yyleng && (yytext[j + 1] == ' ' || std::isalnum(static_cast<unsigned char>(yytext[j + 1]))));
					if (afterDot || oper)
					{
						yyless(n);
						yylval->sval = yyextra->saveString(yytext, n);
						return T_IDENTIFIER;
					}
				}
				const int exprKind = gs1TextIsExpr(yytext, yyleng);
				if (exprKind == 2)
				{
					int n = 0; while (n < yyleng && (std::isalnum(static_cast<unsigned char>(yytext[n])) || yytext[n] == '_')) ++n;
					yyless(n); yylval->sval = yyextra->saveString(yytext, n); return T_IDENTIFIER;
				}
				if (exprKind == 1)
				{
					int n = 0; while (n < yyleng && (std::isalnum(static_cast<unsigned char>(yytext[n])) || yytext[n] == '_')) ++n;
					yyless(n);
					std::string w(yytext, n); for (auto& c : w) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					yylval->sval = yyextra->saveString(yytext, n); yyextra->gs1Braces = 0; yyextra->gs1Cmd = w; yyextra->gs1ArgIdx = 0; yyextra->gs1AfterList = false; yyextra->gs1Parens = 0;
					BEGIN(GS1ARG); return T_GS1CMD;
				}
				for (int i = 0; i < yyleng; ++i) if (yytext[i] == '\n') yyextra->lineNumber++;
				yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1TEXTCMD; }
(?i:setcharprop|setplayerprop)[ \t]+#[A-Za-z0-9]+(\([0-9]+\))?[ \t]*,[ \t]*([^;"#(){}\[\]@+*/=<>\n \t]+([ \t]+[^;"#{}\[\]@+*/=<>\n \t]+)+|[^;"#(){}\[\]@+*/=<>\n \t,]*[?'!:][^;"#(){}\[\]@+*/=<>\n \t,]*)/[ \t]*";"	{
				const char *c = std::strchr(yytext, ','); const char *v = c + 1; while (*v == ' ' || *v == '\t') ++v;
				std::string low(v); for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				bool path = false; for (const char *pf : {"this.", "temp.", "player.", "client.", "clientr.", "server.", "serverr.", "params"}) path = path || low.rfind(pf, 0) == 0;
				if (path) { int n = 0; while (n < yyleng && yytext[n] != ' ' && yytext[n] != '\t') ++n; yyless(n); yylval->sval = yyextra->saveString(yytext, n); yyextra->gs1Braces = 0; yyextra->gs1Cmd.clear(); BEGIN(GS1ARG); return T_GS1CMD; }
				yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1PROPCMD; }
(?i:setcharprop|setplayerprop)[ \t]*#[A-Za-z0-9]+(\([0-9]+\))?[ \t]*,[^;\n]*/";"	{
				int n = 0; while (n < yyleng && std::isalpha(static_cast<unsigned char>(yytext[n]))) ++n;
				const char *c = std::strchr(yytext, ','); std::string v(c + 1);
				while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
				while (!v.empty() && (v.back() == ' ' || v.back() == '\t' || v.back() == '\r')) v.pop_back();
				bool raw = false;
				if (!v.empty() && v[0] != '#')
				{
					std::string low(v); for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
					bool path = false; for (const char *pf : {"this.", "temp.", "player.", "client.", "clientr.", "server.", "serverr.", "params"}) path = path || low.rfind(pf, 0) == 0;
					const bool wholeString = v.size() >= 2 && v.front() == '"' && v.back() == '"' && v.find('"', 1) == v.size() - 1;
					bool call = false;
					for (size_t q = 1; q < v.size(); ++q) if (v[q] == '(' && (std::isalnum(static_cast<unsigned char>(v[q - 1])) || v[q - 1] == '_')) call = true;
					if (!path && !wholeString && v.find('@') == std::string::npos && !call)
					{
						if (v.find_first_of(" \t\"?'!:~") != std::string::npos || v.find("..") != std::string::npos || v.front() == '*' || v.back() == '*') raw = true;
						const auto dot = low.rfind('.');
						if (!raw && low.find('-') != std::string::npos && dot != std::string::npos && dot + 1 < low.size())
						{
							static const std::unordered_set<std::string> known = {"png", "gif", "mng", "gani", "wav", "mp3", "ogg", "jpg", "nw", "gmap", "txt"};
							bool letters = true; for (size_t q = dot + 1; q < low.size(); ++q) if (!std::isalpha(static_cast<unsigned char>(low[q]))) letters = false;
							if (letters && !known.contains(low.substr(dot + 1))) raw = true;
						}
					}
				}
				if (gs1HasTextCode(v)) raw = true;
				if (raw) { yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1PROPCMD; }
				std::string w(yytext, n); for (auto& ch : w) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				yyless(n); yylval->sval = yyextra->saveString(yytext, n);
				yyextra->gs1Braces = 0; yyextra->gs1Cmd = w; yyextra->gs1ArgIdx = 0; yyextra->gs1AfterList = false; yyextra->gs1Parens = 0; BEGIN(GS1ARG); return T_GS1CMD; }
(?i:strequals|strcontains|startswith)[ \t]*"("[ \t]*(#[A-Za-z][A-Za-z0-9]*|#t\(([0-9]+|[A-Za-z_][A-Za-z0-9_]*)\)|#[eI]\([^()\n;"]*\))[ \t]*,[ \t]*")"	{ yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1STRCMP; }
(?i:strequals|strcontains|startswith)[ \t]*"("[ \t]*((#[A-Za-z][A-Za-z0-9]*|#t\(([0-9]+|[A-Za-z_][A-Za-z0-9_]*)\)|#[eI]\([^()\n;"]*\))[ \t]*,[ \t]*"/"?[^(),;"#@+/=<>\n \t]+([ \t]+[^(),;"#@+/=<>\n \t]+)*|"/"?[^(),;"#@+/=<>\n \t]+([ \t]+[^(),;"#@+/=<>\n \t]+)*[ \t]*,[ \t]*(#[A-Za-z][A-Za-z0-9]*|#t\(([0-9]+|[A-Za-z_][A-Za-z0-9_]*)\)|#[eI]\([^()\n;"]*\)))[ \t]*")"	{
				const char *o = std::strchr(yytext, '('); const char *cm = o + 1; for (int d = 0; *cm; ++cm) { if (*cm == '(') ++d; else if (*cm == ')') { if (d == 0) break; --d; } else if (*cm == ',' && d == 0) break; }   /* S4: the comma outside #e(...) */ const char *cl = std::strrchr(yytext, ')');
				auto trimv = [](std::string x) { while (!x.empty() && (x.front() == ' ' || x.front() == '\t')) x.erase(x.begin()); while (!x.empty() && (x.back() == ' ' || x.back() == '\t')) x.pop_back(); return x; };
				std::string a = trimv(std::string(o + 1, cm)), b = trimv(std::string(cm + 1, cl));
				const std::string text = a.size() && a[0] == '#' ? b : a;
				bool plain = true; for (const char ch : text) if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')) plain = false;
				std::string low(text); for (auto& ch : low) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
				bool path = false; for (const char *pf : {"this.", "temp.", "player.", "client.", "clientr.", "server.", "serverr.", "params"}) path = path || low.rfind(pf, 0) == 0;
				bool expr = false;
				if (text.find('[') != std::string::npos && text[0] != '[') expr = true;
				if (text.find('*') != std::string::npos && text.front() != '*' && text.back() != '*') expr = true;
				{
					bool dotted = text.find('.') != std::string::npos && text.back() != '.' && (std::isalpha(static_cast<unsigned char>(text[0])) || text[0] == '_');
					for (const char ch : text) if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == '.')) dotted = false;
					if (dotted)
					{
						static const std::unordered_set<std::string> known = {"png", "gif", "mng", "gani", "wav", "mp3", "ogg", "jpg", "nw", "gmap", "txt"};
						std::string ext = low.substr(low.rfind('.') + 1);
						if (!known.contains(ext)) expr = true;
					}
				}
				if (plain || path || expr)
				{
					int n = 0; while (n < yyleng && std::isalpha(static_cast<unsigned char>(yytext[n]))) ++n;
					yyless(n); yylval->sval = yyextra->saveString(yytext, n); return T_IDENTIFIER;
				}
				yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1STRCMP; }
(?i:addtiledef2?)[ \t]+\([A-Za-z0-9_]+\)[A-Za-z0-9_\-.][^;\n]*	{yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1RAWCMD;}
(?i:addtiledef2?)[ \t]+[^;\n(][^;\n]*	{yylval->sval = yyextra->saveString(yytext, yyleng); return T_GS1RAWCMD;}
(?i:setzoomeffect)/\.{DIGIT}	{yylval->sval = yyextra->saveString(yytext, yyleng); yyextra->gs1Braces = 0;
	if (!gs1AtStatementStart(YY_CURRENT_BUFFER_LVALUE->yy_ch_buf, yytext)) return T_IDENTIFIER;
	yyextra->gs1Cmd = "setzoomeffect"; yyextra->gs1ArgIdx = 0; yyextra->gs1AfterList = false; yyextra->gs1Parens = 0; BEGIN(GS1ARG); return T_GS1CMD;}
(?i:set|unset)[ \t]+/[A-Za-z_][A-Za-z0-9_.]*[ \t]*[;}]	{int n = yyleng; while (n > 0 && (yytext[n - 1] == ' ' || yytext[n - 1] == '\t')) --n; yylval->sval = yyextra->saveString(yytext, n); yyextra->gs1Braces = 0;
	if (!gs1AtStatementStart(YY_CURRENT_BUFFER_LVALUE->yy_ch_buf, yytext)) { yyless(n); return T_IDENTIFIER; }
	std::string w(yytext, n); for (auto& c : w) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	yyextra->gs1Cmd = w; yyextra->gs1ArgIdx = 0; yyextra->gs1AfterList = false; yyextra->gs1Parens = 0; BEGIN(GS1ARG); return T_GS1CMD;}
(?i:addstring|attachplayertoobj|changeimgcolors|changeimgmode|changeimgpart|changeimgvis|changeimgzoom|deletestring|enablefeatures|freezeplayer|hideimg|hideimgs|hideplayer|hitcompu|hitnpc|hitplayer|insertstring|join|lay|lay2|loadmap|message|move|play|playersetani|playlooped|putbomb|putcomp|putexplosion|putexplosion2|puthorse|putleaps|putnpc|removeitem|removestring|replaceani|replacestring|say|say2|sendtonc|sendtorc|setani|setarray|setbeltcolor|setbody|setcharani|setchargender|setcharprop|setcoatcolor|setcoloreffect|seteffect|seteffectmode|setfocus|setgif|setgifpart|setmusicvolume|sethead|setimg|setimgpart|setlevel|setlevel2|setmap|setminimap|setplayerdir|setplayerprop|setshape|setshape2|setshield|setshoecolor|setskincolor|setsleevecolor|setstring|setsword|settimer|setzoomeffect|shootarrow|shootball|shootfireball|shootfireblast|shootnuke|showani|showani2|showimg|showimg2|showpoly|showpoly2|showstats|showtext|showtext2|sleep|stopsound|timereverywhere|tokenize|toweapons|triggeraction|wraptext|wraptext2)[ \t]+/[A-Za-z0-9_"'.\-#,+] {int n = yyleng; while (n > 0 && (yytext[n - 1] == ' ' || yytext[n - 1] == '\t')) --n; yylval->sval = yyextra->saveString(yytext, n); yyextra->gs1Braces = 0; { std::string w(yytext, n); for (auto& c : w) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	static const std::unordered_set<std::string> nameFirst = {"join", "loadmap", "play", "playersetani", "playlooped", "puthorse", "replaceani", "setani", "setcharani", "setgif", "setimg", "setlevel", "setlevel2", "showani"};
	if (!gs1AtStatementStart(YY_CURRENT_BUFFER_LVALUE->yy_ch_buf, yytext)) { yyless(n); return T_IDENTIFIER; }
	yyextra->gs1Cmd = w; yyextra->gs1ArgIdx = 0; yyextra->gs1AfterList = false; yyextra->gs1Parens = 0;
	if (w == "play" || w == "playlooped") BEGIN(GS1PLAY); else if (nameFirst.contains(w)) BEGIN(GS1NAME); else if (w == "setstring" || w == "setcharprop") BEGIN(GS1TEXT); else BEGIN(GS1ARG); } return T_GS1CMD;}
(?i:blockagain|blockagainlocal|removetiledefs|canwarp|canwarp2|disablemap|disablepause|disableselectweapons|enablemap|enablepause|enableselectweapons|removecompus|shootball|timereverywhere|timershow|updateterrain|canbecarried|canbepulled|canbepushed|cannotbecarried|cannotbepulled|cannotbepushed|destroy|detachplayer|disabledefmovement|disableweapons|dontblock|dontblocklocal|drawaslight|drawoverplayer|drawunderplayer|enabledefmovement|enablefeatures|enableweapons|followplayer|freezeplayer2|hide|hidelocal|hideplayer|hidesword|noplayerkilling|resetfocus|show|showcharacter|showlocal|showstats|stopmidi|stopsound|takeplayercarry|takeplayerhorse|throwcarry|toinventory|unfreezeplayer)[ \t]*/[ \t\r\n]*[;}] {int n = yyleng; while (n > 0 && (yytext[n - 1] == ' ' || yytext[n - 1] == '\t')) --n; yylval->sval = yyextra->saveString(yytext, n); yyextra->gs1Braces = 0; yyextra->gs1Cmd.clear(); BEGIN(GS1ARG); return T_GS1CMD0;}

0x{HEXNUM}+			{yylval->ival = std::stoul(yytext, nullptr, 16); return T_INT;}
{DIGIT}+\./[ \t]*[;),\]}]	{yylval->sval = yyextra->saveString(yytext, yyleng - 1); return T_FLOAT;}
({DIGIT}+|{DIGIT}*\.{DIGIT}+)[eE][+-]?{DIGIT}+	{
				double v = std::strtod(yytext, nullptr);
				if (v == std::floor(v) && v <= 2147483647.0) { yylval->ival = (int)v; return T_INT; }
				char buf[400]; auto r = std::to_chars(buf, buf + sizeof(buf), v, std::chars_format::fixed);
				if (!std::isfinite(v) || r.ec != std::errc()) { yylval->sval = yyextra->saveString(yytext, yyleng); return T_FLOAT; }
				yylval->sval = yyextra->saveString(buf, (int)(r.ptr - buf)); return T_FLOAT;}
{DIGIT}*\.{DIGIT}+	{yylval->sval = yyextra->saveString(yytext, yyleng); return T_FLOAT;}
{DIGIT}*\.{DIGIT}+[fF]	{yylval->sval = yyextra->saveString(yytext, yyleng - 1); return T_FLOAT;}
{DIGIT}+[fF]		{yylval->sval = yyextra->saveString(yytext, yyleng - 1); return T_FLOAT;}
{DIGIT}+			{
				if (yyleng > 10 || (yyleng == 10 && std::strcmp(yytext, "2147483647") > 0)) { yylval->sval = yyextra->saveString(yytext, yyleng); return T_FLOAT; }
				yylval->ival = atoi(yytext); return T_INT;}
{ALPHA}{ALPHANUM}*	{yylval->sval = yyextra->saveString(yytext, yyleng); return T_IDENTIFIER;}
{ALPHA}{ALPHANUM}*(::{ALPHA}{ALPHANUM}*)+ {yylval->sval = yyextra->saveString(yytext, yyleng); return T_IDENTIFIER;}
{string_const}		{yylval->sval = yyextra->saveString(yytext+1, yyleng - 2, true); return T_STRCONSTANT;}
{char_const}        {yylval->sval = yyextra->saveString(yytext+1, yyleng - 2, true); return T_STRCONSTANT;}

%%

		/* TODO(joey): fix string escapes */
