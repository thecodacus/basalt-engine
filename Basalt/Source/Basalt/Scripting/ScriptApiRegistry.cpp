// The scripting API registry: description, coverage counting and the two
// generated documents. docs/design/09-Scripting.md section 9.5.1.

#include "Basalt/Scripting/ScriptApiRegistry.h"

#include "Basalt/Core/Assert.h"
#include "Basalt/Reflection/ComponentRegistry.h"
#include "Basalt/Scripting/ScriptAssets.h"
#include "Basalt/Scripting/ScriptAudio.h"
#include "Basalt/Scripting/ScriptCoroutine.h"
#include "Basalt/Scripting/ScriptDebug.h"
#include "Basalt/Scripting/ScriptEntity.h"
#include "Basalt/Scripting/ScriptInput.h"
#include "Basalt/Scripting/ScriptLog.h"
#include "Basalt/Scripting/ScriptMath.h"
#include "Basalt/Scripting/ScriptPhysics.h"
#include "Basalt/Scripting/ScriptScene.h"
#include "Basalt/Scripting/ScriptStorage.h"
#include "Basalt/Scripting/ScriptTest.h"
#include "Basalt/Scripting/ScriptTime.h"
#include "Basalt/Scripting/ScriptUI.h"
#include "Basalt/Scripting/ScriptValueTypes.h"

#include <algorithm>
#include <memory>

namespace Basalt::Scripting
{
	namespace
	{
		// The registry, built on first use. Nothing outside this file owns it: section
		// 9.5.1's registry holds no VM, so it is not a part of any session's life.
		std::unique_ptr<ScriptApiRegistry> g_GlobalRegistry;
		// Puts every line of `text` behind `prefix`, for the block comments the
		// LuaLS stubs are made of. An empty line becomes a bare prefix rather than
		// a line of trailing whitespace.
		void PrefixLines(const std::string& text, const char* prefix, std::string& out)
		{
			std::size_t start = 0;
			while (true)
			{
				const std::size_t end = text.find('\n', start);
				const std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
				out += prefix;
				if (!line.empty()) out += line;
				out += '\n';
				if (end == std::string::npos) break;
				start = end + 1;
			}
		}

		// Indents an example by four spaces so it reads as Lua inside a comment
		// block, the same way the reference indents it inside a fence.
		void AppendIndentedExample(const ScriptApiEntry& entry, std::string& out)
		{
			std::size_t start = 0;
			while (true)
			{
				const std::size_t end = entry.Example.find('\n', start);
				const std::string line = entry.Example.substr(start, end == std::string::npos ? std::string::npos : end - start);
				if (!line.empty()) out += "    ";
				out += line;
				out += '\n';
				if (end == std::string::npos) break;
				start = end + 1;
			}
		}
	} // namespace

	const char* ToString(ScriptApiKind kind)
	{
		switch (kind)
		{
			case ScriptApiKind::Function:
				return "Function";
			case ScriptApiKind::Method:
				return "Method";
			case ScriptApiKind::PropertyRead:
				return "PropertyRead";
			case ScriptApiKind::PropertyWrite:
				return "PropertyWrite";
			case ScriptApiKind::Constant:
				return "Constant";
			case ScriptApiKind::Callback:
				return "Callback";
		}
		return "Unknown";
	}

	std::uint32_t ScriptApiRegistry::Register(ScriptApiEntry entry)
	{
		BS_CORE_ASSERT(!entry.Module.empty(), "an API entry needs the table it lives in");
		BS_CORE_ASSERT(!entry.Name.empty(), "{}.{} needs a name", entry.Module, entry.Name);
		// The three fields the generated documents are made of. An entry that is
		// missing one would ship as a hole in Docs/ScriptingAPI.md and in the
		// editor's completion, which is exactly what
		// `Scripting: api registry entries are documented` is there to catch.
		BS_CORE_ASSERT(!entry.Signature.empty(), "{}.{} has no signature", entry.Module, entry.Name);
		BS_CORE_ASSERT(!entry.Description.empty(), "{}.{} has no description", entry.Module, entry.Name);
		BS_CORE_ASSERT(!entry.Example.empty(), "{}.{} has no example", entry.Module, entry.Name);

		auto key = std::make_tuple(entry.Module, entry.Name, entry.Kind);
		// Computed outside the condition and read unconditionally: a build without
		// asserts drops the assert below, and a variable only that assert would use is
		// then an unused one. The lookup itself is not optional either -- it is the
		// check, and it is cheap next to the push_back that follows.
		const bool alreadyDescribed = m_Index.find(key) != m_Index.end();
		(void)alreadyDescribed;
		BS_CORE_ASSERT(!alreadyDescribed, "{} {} {} is described twice", entry.Module, entry.Name, ToString(entry.Kind));

		entry.ID = static_cast<std::uint32_t>(m_Entries.size());
		m_Entries.push_back(entry);
		m_Index.emplace(std::move(key), entry.ID);
		return entry.ID;
	}

	std::uint32_t ScriptApiRegistry::FindID(std::string_view module, std::string_view name, ScriptApiKind kind) const
	{
		const auto key = std::make_tuple(std::string(module), std::string(name), kind);
		const auto found = m_Index.find(key);
		BS_CORE_ASSERT(found != m_Index.end(), "{} {} {} was never described", module, name, ToString(kind));
		return found->second;
	}

	void ScriptApiRegistry::Hit(std::uint32_t id) const
	{
		if (!m_CoverageEnabled) return;
		BS_CORE_ASSERT(id < m_Entries.size(), "API entry {} does not exist", id);
		m_Entries[id].CallCount++;
	}

	void ScriptApiRegistry::SetCoverageEnabled(bool enabled)
	{
		m_CoverageEnabled = enabled;
	}

	bool ScriptApiRegistry::IsCoverageEnabled() const
	{
		return m_CoverageEnabled;
	}

	void ScriptApiRegistry::ResetCounts()
	{
		for (ScriptApiEntry& entry : m_Entries)
			entry.CallCount = 0;
	}

	std::vector<const ScriptApiEntry*> ScriptApiRegistry::GetUncovered() const
	{
		std::vector<const ScriptApiEntry*> uncovered;
		for (const ScriptApiEntry& entry : m_Entries)
		{
			if (entry.CallCount != 0) continue;
			if (entry.Kind == ScriptApiKind::Callback) continue;
			uncovered.push_back(&entry);
		}
		return uncovered;
	}

	const std::vector<ScriptApiEntry>& ScriptApiRegistry::GetEntries() const
	{
		return m_Entries;
	}

	std::string ScriptApiRegistry::GenerateMarkdown(std::string_view moduleFilter) const
	{
		std::span<const std::string_view> modules{ &moduleFilter, moduleFilter.empty() ? 0u : 1u };
		return GenerateMarkdown(modules);
	}

	std::string ScriptApiRegistry::GenerateMarkdown(std::span<const std::string_view> modules) const
	{
		std::string out = "# Basalt scripting reference\n\n"
						  "Generated by `ScriptApiRegistry::GenerateMarkdown`. Do not edit: the\n"
						  "`GenerateScriptDocs` target rewrites this file and CI fails when the\n"
						  "committed copy differs from the generated one.\n\n";

		for (const ScriptApiEntry& entry : m_Entries)
		{
			// A caller that named modules the registry has no entry for simply gets no
			// section for them: 09-Scripting.md section 9.6 lists module groups the engine
			// has not bound yet, and an empty answer is the honest one.
			if (!modules.empty() && std::find(modules.begin(), modules.end(), std::string_view(entry.Module)) == modules.end()) continue;
			out += "\n## " + entry.Module + "\n\n### " + entry.Module + "." + entry.Name + "\n\n";
			out += "`" + entry.Signature + "`\n\n";
			out += entry.Description + "\n\n";
			out += "```lua\n";
			out += entry.Example;
			// An example written without a trailing newline still closes its fence.
			if (!out.empty() && out.back() != '\n') out += '\n';
			out += "```\n";
		}
		return out;
	}

	std::string ScriptApiRegistry::GenerateLuaLSStubs() const
	{
		std::string out = "---@meta\n"
						  "-- Generated by ScriptApiRegistry::GenerateLuaLSStubs. Do not edit.\n"
						  "--\n"
						  "-- The signature of every entry is repeated in its comment. LuaLS reads the\n"
						  "-- parameter types from the real binding once the stubs of section 9.5.6 are\n"
						  "-- generated per module; until then the comment is what the editor shows.\n";

		// One `---@class` per module, opened the first time the module appears and
		// closed with nothing: the entries follow it in registration order, which
		// is the order the modules were described in.
		std::string opened;
		for (const ScriptApiEntry& entry : m_Entries)
		{
			if (entry.Module != opened)
			{
				opened = entry.Module;
				out += "\n---@class " + entry.Module + "\n" + entry.Module + " = {}\n";
			}

			PrefixLines(entry.Description, "---\n", out);
			out += "---\n---Signature: " + entry.Signature + "\n";
			if (!entry.Example.empty())
			{
				out += "---\n---Example:\n";
				AppendIndentedExample(entry, out);
			}

			if (entry.Kind == ScriptApiKind::PropertyRead || entry.Kind == ScriptApiKind::PropertyWrite)
			{
				// A property is a field, and the write half is what makes it
				// assignable. Read-only properties are emitted without one.
				const bool writable = entry.Kind == ScriptApiKind::PropertyWrite;
				out += "---@field " + entry.Name + " any\n";
				if (writable) out += entry.Module + "." + entry.Name + " = nil\n";
			}
			else
			{
				out += "function " + entry.Module + "." + entry.Name + "() end\n";
			}
		}
		return out;
	}

	void DescribeAllModules(ScriptApiRegistry& registry)
	{
		// 09-Scripting.md section 9.3.2 step 5 gives the order: value types, Math,
		// Random, Log, Time, Input, Entity and the component proxies, Scene,
		// Assets, Physics, Audio, UI, Debug, Renderer, Application, Storage, Test
		// and the coroutine methods. The list fills up as M11.5 to M11.8 land, and
		// each entry is one Describe<Module>(registry) call in that order.
		DescribeScriptValueTypes(registry);
		DescribeScriptMath(registry);
		DescribeScriptRandom(registry);
		DescribeScriptLog(registry);
		DescribeScriptTime(registry);
		DescribeScriptInput(registry);
		DescribeScriptEntity(registry);
		DescribeScriptCoroutines(registry);
		DescribeScriptStorage(registry);
		DescribeScriptAssets(registry);
		DescribeScriptScene(registry);
		DescribeScriptPhysics(registry);
		DescribeScriptAudio(registry);
		DescribeScriptUI(registry);
		DescribeScriptDebug(registry);
		DescribeScriptTest(registry);
	}
	ScriptApiRegistry& GetGlobalApiRegistry()
	{
		// Idempotent: an application that asks twice keeps the first registry rather
		// than describing every module into it a second time, which Register would
		// reject.
		if (g_GlobalRegistry != nullptr) return *g_GlobalRegistry;
		// Section 9.5.3 step 5 describes a component field from reflection, so the
		// component registry has to hold the engine components before anything is
		// described into the API registry.
		ComponentRegistry::Initialize();
		g_GlobalRegistry = std::make_unique<ScriptApiRegistry>();
		DescribeAllModules(*g_GlobalRegistry);
		return *g_GlobalRegistry;
	}

	void ShutdownGlobalApiRegistry()
	{
		g_GlobalRegistry.reset();
	}

} // namespace Basalt::Scripting
