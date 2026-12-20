// The editor selection of docs/design/10-Editor.md section 10.1.2, tested with
// the named case of docs/design/13-Testing.md section 13.3.3.
//
// The panels own the selection and nothing about it is undoable, so what it holds
// and how a scene change prunes it are the whole contract.

#include "Editor/Selection.h"

#include "Basalt/Core/Base.h"
#include "Basalt/Core/ThreadPool.h"
#include "Basalt/Scene/Scene.h"
#include "Common/TestEnvironment.h"
#include "Editor/EditorContext.h"

#include <doctest.h>

#include <memory>
#include <vector>

using Basalt::CreateRef;
using Basalt::Entity;
using Basalt::Ref;
using Basalt::Scene;
using Basalt::UUID;
using Basalt::Editor::Selection;
using Basalt::Editor::SelectionMode;

namespace
{
	// Three roots and a child of the first, named so the order is unambiguous.
	struct SelectionFixture
	{
		Basalt::Testing::TestEnvironment Environment;
		std::unique_ptr<Basalt::ThreadPool> Pool = std::make_unique<Basalt::ThreadPool>(1);
		Basalt::Editor::EditorContext Context{ *Pool, nullptr };
		Ref<Scene> Scene_;

		SelectionFixture()
		{
			Scene_ = CreateRef<Scene>("SelectionScene");
			Scene_->CreateEntity("Alpha");
			Entity beta = Scene_->CreateEntity("Beta");
			Scene_->CreateEntity("Gamma");
			Scene_->CreateEntity("AlphaChild");
			const Basalt::Result<void> parented = Scene_->SetParent(Scene_->FindEntityByName("AlphaChild"), beta);
			CHECK(parented.IsOk());
			Context.SetEditScene(Scene_);
		}

		Scene& GetScene() const { return *Scene_; }
		UUID ID(const std::string& name) const { return GetScene().FindEntityByName(name).GetUUID(); }
		std::vector<std::string> Names(const Selection& selection) const
		{
			std::vector<std::string> names;
			for (const UUID& id : selection.GetAll())
				names.push_back(GetScene().FindEntityByUUID(id).GetName());
			return names;
		}
	};
} // namespace

TEST_SUITE("Editor")
{
	TEST_CASE_FIXTURE(SelectionFixture, "Editor: selection combines, validates and orders")
	{
		Selection& selection = Context.GetSelection();
		const UUID alpha = ID("Alpha");
		const UUID beta = ID("Beta");
		const UUID gamma = ID("Gamma");

		SUBCASE("an empty selection has no active entity")
		{
			CHECK(selection.IsEmpty());
			CHECK(selection.GetCount() == 0);
			CHECK(selection.GetActive() == UUID::Invalid());
			CHECK(!selection.Contains(alpha));
		}

		SUBCASE("Replace keeps exactly one entity and makes it active")
		{
			selection.Select(alpha, SelectionMode::Add);
			selection.Select(beta);
			CHECK(selection.GetCount() == 1);
			CHECK(selection.GetActive() == beta);
			CHECK(Names(selection) == std::vector<std::string>{ "Beta" });
		}

		SUBCASE("Add appends once and Toggle flips membership")
		{
			selection.Select(alpha, SelectionMode::Add);
			selection.Select(beta, SelectionMode::Add);
			selection.Select(alpha, SelectionMode::Add);
			CHECK(Names(selection) == std::vector<std::string>{ "Alpha", "Beta" });
			CHECK(selection.GetActive() == beta);

			selection.Select(alpha, SelectionMode::Toggle);
			CHECK(Names(selection) == std::vector<std::string>{ "Beta" });
			selection.Select(alpha, SelectionMode::Toggle);
			CHECK(selection.GetActive() == alpha);

			selection.Select(beta, SelectionMode::Remove);
			CHECK(Names(selection) == std::vector<std::string>{ "Alpha" });
			selection.Select(alpha, SelectionMode::Remove);
			CHECK(selection.IsEmpty());
		}

		SUBCASE("Set keeps the order and drops later duplicates")
		{
			selection.Set({ alpha, beta, alpha, gamma });
			CHECK(Names(selection) == std::vector<std::string>{ "Alpha", "Beta", "Gamma" });
			selection.Set({ gamma, alpha });
			CHECK(Names(selection) == std::vector<std::string>{ "Gamma", "Alpha" });
			CHECK(selection.GetActive() == alpha);
		}

		SUBCASE("Validate drops the UUIDs the scene does not hold")
		{
			selection.Set({ alpha, UUID(0x1234ULL), beta });
			selection.Validate(GetScene());
			CHECK(Names(selection) == std::vector<std::string>{ "Alpha", "Beta" });

			// A destroyed entity leaves the selection the same way a foreign UUID does.
			const Entity betaEntity = GetScene().FindEntityByName("Beta");
			Scene_->DestroyEntity(betaEntity);
			selection.Validate(GetScene());
			CHECK(Names(selection) == std::vector<std::string>{ "Alpha" });
		}
	}
}
