#include <cctype>
#include <cstdlib>
#include <fstream>
#include <algorithm>
#include <any>
#include <cstdint>
#include <format>
#include <memory>
#include <ranges>
#include <string_view>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <compiler/GS2Context.h>

#include <Server.h>
#include <exceptions/GS2CompilerError.h>
#include <scripting/gs2/ScriptEngineGS2.h>
#include <scripting/gs2/GS2ServerHost.h>
#include <npcserver/NPCServer.h>
#include <object/NPC.h>
#include <level/Level.h>
#include <scripting/ScriptSystem.h>
#include <utilities/Log.h>
#include <utilities/StringUtils.h>

///////////////////////////////////////////////////////////////////////////////
namespace preagonal::gs2
{
///////////////////////////////////////////////////////////////////////////////


CompiledScriptResult ScriptEngineGS2::compileScript(ScriptCompilationTarget target, std::string_view who, const std::string_view script)
{
	// Compile the script.
	const std::string source{script};
	auto result = m_scriptManager.compileScript(source);
	auto response = result.get();

	if (const char* dumpDir = std::getenv("GS2_DUMP_DIR"); dumpDir && *dumpDir)
	{
		std::string base{who};
		for (auto& ch : base) if (!std::isalnum(static_cast<unsigned char>(ch)) && ch != '-' && ch != '_') ch = '_';
		base = std::string{dumpDir} + "/" + base + (target == ScriptCompilationTarget::SERVER ? ".server" : ".client");
		if (std::ofstream f{base + ".gs2", std::ios::binary}; f) f << source;
		if (response.success) { if (std::ofstream f{base + ".bc", std::ios::binary}; f) f.write(reinterpret_cast<const char*>(response.bytecode.buffer()), response.bytecode.length()); }
		else if (std::ofstream f{base + ".err"}; f) for (const auto& e : response.errors) f << handleGS2Error(e) << "\n";
	}

	// Error.
	if (!response.success)
		return CompiledScriptResult{std::make_pair(ScriptCompilationFailureType::SYNTAX_ERROR, string::join(response.errors | std::views::transform([](const GS2CompilerError& error) -> std::string { return handleGS2Error(error); }), "\n"))};

	// Construct the compilation result.
	ScriptExecutionContext scriptContext{ .engine = this };
	for (const auto& joinedClass : response.joinedClasses)
	{
		// TODO: Get class.
		using p = decltype(scriptContext.joinedClasses)::value_type;
		scriptContext.joinedClasses.insert(p(joinedClass, {}));
	}

	// Generate the bytecode.
	std::vector<uint8_t> bytecode;
	bytecode.insert(bytecode.end(), response.bytecode.buffer(), response.bytecode.buffer() + response.bytecode.length());

	// Wrap the bytecode.
	auto wrapper = std::make_any<std::vector<uint8_t>>(std::move(bytecode));
	scriptContext.script = std::make_shared<std::any>(std::move(wrapper));

	// Return the context.
	return CompiledScriptResult{ std::move(scriptContext) };
}

GS2ServerHost& ScriptEngineGS2::host()
{
	if (!m_host) m_host = std::make_unique<GS2ServerHost>(BabyDI::Get<Server>());
	return *m_host;
}

bool ScriptEngineGS2::execute(ScriptEvent& event, ScriptObject source, CompiledScriptResultPtr context)
{
	return execute(event, nullptr, source, context);
}

bool ScriptEngineGS2::execute(ScriptEvent& event, std::vector<ScriptEventType>* additionalEventTypes, ScriptObject source, CompiledScriptResultPtr context)
{
	if (context == nullptr || context->script == nullptr)
		return false;
	auto inst = host().instanceFor(source, context);
	if (inst == nullptr)
		return false;
	host().dispatch(*inst, event, event.type, true);
	bool created = event.type == ScriptEventType::CREATED;
	if (additionalEventTypes != nullptr)
	{
		for (const auto type : *additionalEventTypes)
		{
			host().dispatch(*inst, event, type, false);
			created = created || type == ScriptEventType::CREATED;
		}
	}
	if (created && source.second == ScriptObjectType::NPC)
	{
		if (const auto npc = m_server->getNPC(static_cast<NPCID>(source.first)); npc != nullptr)
		{
			npc->setPropWith<NPCProp::VISFLAGS>(SetBy::SERVER, static_cast<uint8_t>(npc->visFlags | PROPID(NPCVisFlags::CREATED)));
			if (host().takeSendAfterCreated(npc->id))
				if (const auto level = npc->getLevel(); level != nullptr) level->sendNPCToNearbyPlayers(npc, std::nullopt);
		}
	}
	return true;
}

bool ScriptEngineGS2::executeFunction(std::string_view function, ScriptEvent& event, ScriptObject source, CompiledScriptResultPtr context)
{
	return executeFunction(function, event, nullptr, source, context);
}

bool ScriptEngineGS2::executeFunction(std::string_view function, ScriptEvent& event, std::vector<ScriptEventType>*, ScriptObject source, CompiledScriptResultPtr context)
{
	if (context == nullptr || context->script == nullptr)
		return false;
	auto inst = host().instanceFor(source, context);
	if (inst == nullptr)
		return false;
	std::vector<gs2vm::Value> args;
	for (const auto& a : event.args)
	{
		if (const auto* s = std::any_cast<std::string>(&a)) args.emplace_back(*s);
		else if (const auto* d = std::any_cast<double>(&a)) args.emplace_back(*d);
		else args.emplace_back();
	}
	gs2vm::Value player;
	if (event.initiator.second == ScriptObjectType::PLAYER) player = host().playerValue(static_cast<PlayerID>(event.initiator.first));
	return inst->call(function, std::move(args), player);
}

void ScriptEngineGS2::update()
{
	if (m_host) m_host->update();
}

void ScriptEngineGS2::beforeSave()
{
	if (m_host) m_host->flushVariables();
}

std::string ScriptEngineGS2::handleGS2Error(const GS2CompilerError& error)
{
	std::string errorMsg;
	switch (error.level())
	{
		case ErrorLevel::E_INFO:
			errorMsg += std::format("info: {}", error.msg());
			break;
		case ErrorLevel::E_WARNING:
			errorMsg += std::format("warning: {}", error.msg());
			break;
		default:
			errorMsg += std::format("error: {}", error.msg());
			break;
	}

	if (!errorMsg.empty())
		reportScriptException(std::format("Script compiler output:\n{}", errorMsg));

	return errorMsg;
}

void ScriptEngineGS2::reportScriptException(const std::string& error_message)
{
	m_server->sendToNC(error_message);
	log::printLine(log::script, error_message);
}

///////////////////////////////////////////////////////////////////////////////
} // end namespace preagonal::gs2
