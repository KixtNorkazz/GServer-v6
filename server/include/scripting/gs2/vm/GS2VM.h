#ifndef GS2VM_H
#define GS2VM_H


#include <any>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace preagonal::gs2vm
{

struct Object;
struct Array;
class Instance;
struct Thread;
class Host;

using ObjectPtr = std::shared_ptr<Object>;
using ArrayPtr = std::shared_ptr<Array>;

inline constexpr size_t MaxString = 1 << 20;
inline constexpr size_t MaxArray = 100000;
inline constexpr size_t MaxDepth = 60;
inline constexpr uint64_t MaxSteps = 2'000'000;
inline constexpr double MaxSeconds = 0.5;


struct Value
{
	std::variant<std::monostate, double, std::string, ArrayPtr, ObjectPtr> v;

	Value() = default;
	Value(double d) : v(d) {}
	Value(int i) : v(static_cast<double>(i)) {}
	Value(size_t i) : v(static_cast<double>(i)) {}
	Value(std::string s) : v(std::move(s)) {}
	Value(std::string_view s) : v(std::string{s}) {}
	Value(const char* s) : v(std::string{s}) {}
	Value(ArrayPtr a) : v(std::move(a)) {}
	Value(ObjectPtr o) : v(std::move(o)) {}
	static Value boolean(bool b) { return Value(b ? 1.0 : 0.0); }

	bool isNull() const { return std::holds_alternative<std::monostate>(v); }
	bool isNum() const { return std::holds_alternative<double>(v); }
	bool isStr() const { return std::holds_alternative<std::string>(v); }
	bool isArr() const { return std::holds_alternative<ArrayPtr>(v) && std::get<ArrayPtr>(v) != nullptr; }
	bool isObj() const { return std::holds_alternative<ObjectPtr>(v) && std::get<ObjectPtr>(v) != nullptr; }
	double numRaw() const { return std::get<double>(v); }
	const std::string& strRaw() const { return std::get<std::string>(v); }
	const ArrayPtr& arr() const { return std::get<ArrayPtr>(v); }
	const ObjectPtr& obj() const { return std::get<ObjectPtr>(v); }
};

struct Array
{
	std::vector<Value> items;
	Array() = default;
	explicit Array(std::vector<Value> i) : items(std::move(i)) {}
};

inline ArrayPtr makeArray(std::vector<Value> items = {}) { return std::make_shared<Array>(std::move(items)); }

double num(const Value& v);
double num(std::string_view s);
std::string text(const Value& v);
std::string numText(double d);
bool truth(const Value& v);
bool equal(const Value& a, const Value& b);
std::string lower(std::string_view s);
std::vector<std::string> csvSplit(std::string_view s);
std::string csvQuote(const std::string& field);
std::vector<std::string> graalTokenize(std::string_view s, std::string_view seps);


struct Object : std::enable_shared_from_this<Object>
{
	virtual ~Object() = default;
	virtual std::string objType() const { return "TStaticVar"; }
	virtual bool has(const std::string& name) { return false; }
	virtual Value get(const std::string& name) { return {}; }
	virtual void set(const std::string& name, const Value& value) {}
	virtual bool call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out) { return false; }
	virtual std::string str() { return {}; }
	virtual std::vector<std::string> varNames() { return {}; }
	virtual Instance* scriptInstance() { return nullptr; }
	virtual std::string identity() { return {}; }
	virtual bool isProperty(const std::string& name) { return has(name); }
	virtual bool storesVariables() { return false; }
	virtual bool withKeepsThis() const { return false; }
	virtual bool getPath(const std::vector<std::string>& path, Value& out) { return false; }
	virtual bool setPath(const std::vector<std::string>& path, const Value& value) { return false; }
	virtual bool destroyed() const { return false; }
};

struct DictObject : Object
{
	std::unordered_map<std::string, Value> vars;
	std::vector<std::string> order;
	std::string type = "TStaticVar";
	bool group = false;
	bool dead = false;

	bool destroyed() const override { return dead; }
	std::string objType() const override { return type; }
	bool has(const std::string& name) override { return vars.contains(lower(name)); }
	Value get(const std::string& name) override;
	void set(const std::string& name, const Value& value) override;
	std::vector<std::string> varNames() override { return order; }
	std::string str() override;
	bool hasLow(const std::string& low) const { return vars.contains(low); }
	bool getPath(const std::vector<std::string>& path, Value& out) override;
	bool setPath(const std::vector<std::string>& path, const Value& value) override;
};

struct FuncRefObject : Object
{
	Value target;
	std::string name;
	std::string objType() const override { return "TFunction"; }
	bool has(const std::string& n) override { return lower(n) == "name"; }
	Value get(const std::string& n) override { return lower(n) == "name" ? Value(name) : Value{}; }
	std::string str() override { return name; }
};


namespace op
{
enum : uint8_t
{
	NONE = 0, SET_INDEX = 1, SET_INDEX_TRUE = 2, OR = 3, IF = 4, AND = 5, CALL = 6, RET = 7, SLEEP = 8, CMD_CALL = 9, JMP = 10, WAITFOR = 11,
	TYPE_NUMBER = 20, TYPE_STRING = 21, TYPE_VAR = 22, TYPE_ARRAY = 23, TYPE_TRUE = 24, TYPE_FALSE = 25, TYPE_NULL = 26, PI = 27,
	COPY_LAST_OP = 30, SWAP_LAST_OPS = 31, INDEX_DEC = 32, CONV_TO_FLOAT = 33, CONV_TO_STRING = 34, MEMBER_ACCESS = 35, CONV_TO_OBJECT = 36,
	ARRAY_END = 37, ARRAY_NEW = 38, SETARRAY = 39, INLINE_NEW = 40, MAKEVAR = 41, NEW_OBJECT = 42, OBJ_FROM_STR = 43, INLINE_CONDITIONAL = 44,
	ASSIGN = 50, FUNC_PARAMS_END = 51, INC = 52, DEC = 53,
	ADD = 60, SUB = 61, MUL = 62, DIV = 63, MOD = 64, POW = 65, NOT = 68, UNARYSUB = 69,
	EQ = 70, NEQ = 71, LT = 72, GT = 73, LTE = 74, GTE = 75, BWO = 76, BWA = 77, BWX = 78, BWI = 79,
	IN_RANGE = 80, IN_OBJ = 81, OBJ_INDEX = 82, OBJ_TYPE = 83, FORMAT = 84, INT = 85, ABS = 86, RANDOM = 87, SIN = 88, COS = 89,
	ARCTAN = 90, EXP = 91, LOG = 92, MIN = 93, MAX = 94, GETANGLE = 95, GETDIR = 96, VECX = 97, VECY = 98, OBJ_INDICES = 99,
	OBJ_LINK = 100, BW_LEFTSHIFT = 101, BW_RIGHTSHIFT = 102, CHAR = 103,
	OBJ_TRIM = 110, OBJ_LENGTH = 111, OBJ_POS = 112, JOIN = 113, OBJ_CHARAT = 114, OBJ_SUBSTR = 115, OBJ_STARTS = 116, OBJ_ENDS = 117,
	OBJ_TOKENIZE = 118, TRANSLATE = 119, OBJ_POSITIONS = 120, OBJ_SIZE = 130, ARRAY = 131, ARRAY_ASSIGN = 132, ARRAY_MULTIDIM = 133,
	ARRAY_MULTIDIM_ASSIGN = 134, OBJ_SUBARRAY = 135, OBJ_ADDSTRING = 136, OBJ_DELETESTRING = 137, OBJ_REMOVESTRING = 138,
	OBJ_REPLACESTRING = 139, OBJ_INSERTSTRING = 140, OBJ_CLEAR = 141, ARRAY_NEW_MULTIDIM = 142, WITH = 150, WITHEND = 151, FOREACH = 163,
	THIS = 180, THISO = 181, PLAYER = 182, PLAYERO = 183, LEVEL = 184, TEMP = 189, PARAMS = 190,
};
}

struct Op
{
	uint8_t code = 0;
	bool hasArg = false;
	double number = 0;
	uint32_t index = 0;
};

struct Program
{
	std::vector<Op> ops;
	std::vector<std::string> strings;
	std::vector<std::pair<std::string, size_t>> functions;
	uint32_t gs1flags = 0;
	std::string name;

	const std::string& string(uint32_t i) const;
	static std::shared_ptr<Program> decode(const uint8_t* data, size_t length, std::string name = {});
	std::string disassemble() const;
};
using ProgramPtr = std::shared_ptr<const Program>;

std::string shortFunctionName(std::string_view name);


struct Mark {};
struct Ref;
using RefPtr = std::shared_ptr<Ref>;
struct Item
{
	std::variant<Value, RefPtr, Mark> v;
	RefPtr origin;
	Item() = default;
	Item(Value x) : v(std::move(x)) {}
	Item(RefPtr r) : v(std::move(r)) {}
	Item(Mark m) : v(m) {}
	bool isMark() const { return std::holds_alternative<Mark>(v); }
	bool isRef() const { return std::holds_alternative<RefPtr>(v); }
};

struct Ref
{
	enum Kind { VAR, MEMBER, INDEX } kind = VAR;
	std::string name;
	Value obj;
	std::shared_ptr<Item> objRef;
	std::shared_ptr<Item> container;
	Value index;
};

struct FuncEntry
{
	ProgramPtr program;
	size_t index = 0;
	std::string name;
};

struct Frame
{
	ProgramPtr program;
	size_t pc = 0;
	std::vector<Item> stack;
	std::shared_ptr<DictObject> temp;
	std::vector<Value> args;
	size_t withBase = 0;
	bool keepResult = true;
	std::vector<FuncEntry> pending;
	std::unordered_map<size_t, size_t> foreachDepth;
	struct ForeachBind { ArrayPtr source; size_t index = 0; std::string original; std::shared_ptr<Item> target; };
	std::unordered_map<size_t, ForeachBind> foreachBind;

	std::string name;
};

struct Thread
{
	Instance* instance = nullptr;
	std::vector<Frame> frames;
	std::vector<ObjectPtr> withs;
	Value player;
	std::string event;
	std::string topFlag;
	double wakeAt = 0;
	bool waiting = false;
	std::string waitTarget, waitEvent;
	bool waitSucceeded = false;
	bool finished = false;
	Value result;
	uint64_t steps = 0;
	double budgetStart = 0;
	uint64_t id = 0;
	struct CallerEntry { std::string name; std::weak_ptr<Object> object; };
	std::vector<CallerEntry> callers;
};


class Host
{
public:
	virtual ~Host() = default;
	virtual double now() = 0;
	virtual bool global(Thread& th, const std::string& low, Value& out) = 0;
	virtual bool builtin(Thread& th, const std::string& low, std::vector<Value>& args, Value& out) = 0;
	virtual ObjectPtr createObject(Thread& th, const std::string& type, std::vector<Value>& args);
	virtual void unknown(Instance& inst, const std::string& what) {}
	virtual void missingFunction(Instance& inst, const std::string& what, const std::string& function) { unknown(inst, what); }
	virtual void error(Instance& inst, const std::string& message) {}
	virtual void debug(Instance& inst, const std::string& message) {}
	virtual ProgramPtr loadClass(Instance& inst, const std::string& name) { return nullptr; }
	virtual void wake(const std::string& target, const std::string& event) {}
	virtual void catchEvent(Instance& listener, const ObjectPtr& source, const std::string& event, const std::string& handler) {}
	virtual void uncatchEvent(Instance& listener, const ObjectPtr& source, const std::string& event) {}
	virtual void notifyCatchers(const ObjectPtr& source, const std::string& event, const std::vector<Value>& args, const Value& player) {}
	virtual bool namedObject(const std::string& name, Value& out) { return false; }
	virtual DictObject* globals() { return nullptr; }
	virtual void scriptedObjectCreated(const ObjectPtr& obj) {}
	virtual void destroyObject(const ObjectPtr& obj) {}
	virtual bool readFile(Instance& inst, const std::string& path, std::string& out) { return false; }
	virtual bool writeFile(Instance& inst, const std::string& path, const std::string& data, bool append) { return false; }
	virtual std::vector<std::string> listFiles(Instance& inst, const std::string& pattern, bool recursive) { return {}; }
};


struct ThisObject : DictObject
{
	Instance* instance = nullptr;
	ObjectPtr props;
	std::function<void(const std::string& low, const Value& value)> onSet;
	std::unique_ptr<Instance> owned;
	Host* host = nullptr;
	std::string staticName;
	ThisObject() = default;
	~ThisObject() override;
	Instance* ensureInstance();

	std::string objType() const override;
	bool has(const std::string& name) override;
	Value get(const std::string& name) override;
	void set(const std::string& name, const Value& value) override;
	bool call(Thread& th, const std::string& name, std::vector<Value>& args, Value& out) override;
	std::string str() override;
	Instance* scriptInstance() override { return instance; }
	bool isProperty(const std::string& name) override { return props && props->isProperty(name); }
};

class Instance
{
public:
	Instance(Host* host, std::string who);
	~Instance();
	Instance(const Instance&) = delete;
	Instance& operator=(const Instance&) = delete;

	Host* host;
	std::string who;
	std::shared_ptr<ThisObject> self;
	std::unordered_map<std::string, std::vector<FuncEntry>> funcs;
	bool isPublicFunction(std::string_view name) const;
	std::vector<ProgramPtr> topPrograms;
	bool inTop = false;
	std::set<std::string> topNames;
	std::set<std::string> joined;
	std::set<std::string> reported;
	std::vector<std::unique_ptr<Thread>> suspended;
	double timerAt = 0;
	struct Scheduled { double at; std::string event; std::vector<Value> args; Value player; };
	std::vector<Scheduled> scheduled;
	bool dead = false;
	std::any hostData;

	void load(const ProgramPtr& program);
	bool hasFunction(std::string_view name) const;
	bool call(std::string_view name, std::vector<Value> args, Value player, Value* result = nullptr, std::string_view event = {});
	bool fireEvent(std::string_view name, std::vector<Value> args, Value player);
	void runTop(const Value& player, std::string_view flag = {});
	void tick(double now);
	void wake(const std::string& target, const std::string& event);
	size_t threadCount() const { return suspended.size(); }

	bool run(Thread& th);
	bool instanceBuiltin(Thread& th, const std::string& low, std::vector<Value>& args, Value& out);
	void joinProgram(const std::string& className, const ProgramPtr& program, const Value& player);
	void queueOwnCreated(const Value& player);
	void runClassCreated(const FuncEntry& entry, const Value& player);
	static void runPendingClassCreated();

private:
	friend struct ThisObject;
	uint64_t m_nextThread = 1;
	void startFrame(Thread& th, const FuncEntry& f, std::vector<Value> args, bool keepResult, std::vector<FuncEntry> pending);
	void finishFrame(Thread& th, Value ret);
	Value val(Thread& th, const Item& it);
	Value selfValue();
	Value pathBase(Thread& th, const Ref& r, std::vector<std::string>& path);
	Value readName(Thread& th, const std::string& name);
	void assignName(Thread& th, const std::string& name, const Value& v);
	Value getRef(Thread& th, const Ref& r);
	void setRef(Thread& th, const Ref& r, const Value& v);
	Value thisValue(Thread& th);
	static Value effectivePlayer(const Thread& th);
	void assignItem(Thread& th, const Item& target, const Value& v);
	Value getAttr(const Value& o, const std::string& name);
	Value indexValue(const Value& o, const Value& idx);
	bool doCall(Thread& th, const Item& f, std::vector<Value>& args, Value& out);
	bool callMethod(Thread& th, const Value& o, const std::string& name, std::vector<Value>& args, Value& out);
	Value makevar(Thread& th, const std::string& path);
	std::vector<Value> items(const Value& o);
	void reportUnknown(const std::string& what);
	void reportMissing(Thread& th, const std::string& what);
};

std::string formatString(std::string_view fmt, const std::vector<Value>& args);

}

#endif
