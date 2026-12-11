#ifndef GS2SERVERHOST_H
#define GS2SERVERHOST_H


#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <optional>
#include <tuple>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <scripting/ScriptSystem.h>
#include <scripting/ScriptTypes.h>
#include <scripting/gs2/vm/GS2VM.h>
#include <utilities/CommonTypes.h>

namespace preagonal
{
class Server;
}

namespace preagonal::gs2
{

class GS2ServerHost : public gs2vm::Host
{
public:
	explicit GS2ServerHost(Server* server);

	double now() override;
	bool global(gs2vm::Thread& th, const std::string& low, gs2vm::Value& out) override;
	bool builtin(gs2vm::Thread& th, const std::string& low, std::vector<gs2vm::Value>& args, gs2vm::Value& out) override;
	gs2vm::ObjectPtr createObject(gs2vm::Thread& th, const std::string& type, std::vector<gs2vm::Value>& args) override;
	void unknown(gs2vm::Instance& inst, const std::string& what) override;
	void missingFunction(gs2vm::Instance& inst, const std::string& what, const std::string& function) override;
	void error(gs2vm::Instance& inst, const std::string& message) override;
	void debug(gs2vm::Instance& inst, const std::string& message) override;
	gs2vm::ProgramPtr loadClass(gs2vm::Instance& inst, const std::string& name) override;
	void wake(const std::string& target, const std::string& event) override;
	void catchEvent(gs2vm::Instance& listener, const gs2vm::ObjectPtr& source, const std::string& event, const std::string& handler) override;
	void uncatchEvent(gs2vm::Instance& listener, const gs2vm::ObjectPtr& source, const std::string& event) override;
	void notifyCatchers(const gs2vm::ObjectPtr& source, const std::string& event, const std::vector<gs2vm::Value>& args, const gs2vm::Value& player) override;
	gs2vm::ObjectPtr sendPing(PlayerID id);
	bool namedObject(const std::string& name, gs2vm::Value& out) override;
	gs2vm::DictObject* globals() override { return m_globals.get(); }
	void scriptedObjectCreated(const gs2vm::ObjectPtr& obj) override;
	void destroyObject(const gs2vm::ObjectPtr& obj) override;
	std::shared_ptr<gs2vm::DictObject> playerVars(PlayerID id, bool create);
	gs2vm::Instance* playerInstance(PlayerID id, bool create);
	void sendAfterCreated(NPCID id) { m_sendAfterCreated.insert(id); }
	bool takeSendAfterCreated(NPCID id) { return m_sendAfterCreated.erase(id) > 0; }
	bool readFile(gs2vm::Instance& inst, const std::string& path, std::string& out) override;
	bool writeFile(gs2vm::Instance& inst, const std::string& path, const std::string& data, bool append) override;
	std::vector<std::string> listFiles(gs2vm::Instance& inst, const std::string& pattern, bool recursive) override;
	std::optional<std::filesystem::path> safePath(const std::string& path, bool write, const std::string& who = {}, bool gate = true) const;
	bool npcServerMay(const std::string& graalPath, bool write) const;
	bool folderRightsGate(const std::string& graalPath, bool write, bool builtinDenied, const std::string& who) const;
	void reportFileDenied(const std::string& graalPath, bool write, const std::string& who, const std::string& why) const;

	std::shared_ptr<gs2vm::Instance> instanceFor(const ScriptObject& owner, const CompiledScriptResultPtr& context);
	bool joinScriptlessNpc(NPCID id, const std::string& className, const gs2vm::Value& player);
	void dispatch(gs2vm::Instance& inst, ScriptEvent& event, ScriptEventType type, bool withArgs);
	void update();
	void flushVariables();

	gs2vm::Value playerValue(PlayerID id);
	gs2vm::Value npcValue(NPCID id);
	gs2vm::Value weaponValue(const std::string& name);
	gs2vm::Value levelValue(const std::string& name);
	gs2vm::Instance* instanceOf(const ScriptObject& owner);

	Server* server() const { return m_server; }

private:
	struct Entry
	{
		std::shared_ptr<gs2vm::Instance> instance;
		const ScriptExecutionContext* context = nullptr;
	};

	gs2vm::ProgramPtr programFor(const CompiledScriptResultPtr& context, const std::string& who);

	Server* m_server;
	using InstanceKey = std::tuple<size_t, ScriptObjectType, const void*>;
	std::map<InstanceKey, Entry> m_instances;
	std::unordered_map<const void*, std::pair<std::weak_ptr<std::any>, gs2vm::ProgramPtr>> m_programs;
	std::unordered_map<std::string, gs2vm::ProgramPtr> m_classes;
	double m_lastSweep = 0;
	double m_firstUpdate = -1;
	bool m_startupDone = false;
	std::vector<std::shared_ptr<gs2vm::Instance>> m_pendingInit;
	std::shared_ptr<gs2vm::DictObject> m_globals = std::make_shared<gs2vm::DictObject>();
	std::unordered_map<std::string, std::weak_ptr<gs2vm::Object>> m_named;
	std::vector<std::weak_ptr<gs2vm::Object>> m_scripted;
	std::unordered_map<PlayerID, std::shared_ptr<gs2vm::DictObject>> m_playerVars;
	std::unordered_map<PlayerID, std::string> m_playerVarsAccount;
	std::unordered_map<PlayerID, std::unique_ptr<gs2vm::Instance>> m_playerScripts;
	std::set<NPCID> m_sendAfterCreated;
	struct Catch { std::weak_ptr<gs2vm::Object> source; const gs2vm::Object* raw = nullptr; std::weak_ptr<gs2vm::ThisObject> listener; std::string event; std::string handler; };
	std::vector<Catch> m_catches;
	struct PendingPing { gs2vm::ObjectPtr obj; PlayerID player; double seconds; };
	std::vector<PendingPing> m_pings;
public:
	std::unordered_map<NPCID, std::vector<std::pair<std::string, gs2vm::Value>>> m_pendingNpcValues;
private:
	std::filesystem::path m_root;
	mutable std::set<std::string> m_folderRightsLogged;
	mutable std::unordered_map<std::string, std::chrono::steady_clock::time_point> m_fileDeniedToRC;
};

}

#endif
