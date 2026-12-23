#include "FolderBrowser.h"

#include "Basalt/Core/Log.h"
#include "Basalt/FileSystem/FileSystem.h"
#include "ModalDialog.h"

#include <imgui.h>
// imgui_stdlib.h declares the std::string overloads of InputText and needs imgui.h
// first; clang-format keeps the two together by putting it here.
#include "misc/cpp/imgui_stdlib.h"

#include <algorithm>
#include <cctype>

namespace Basalt::Editor
{
	namespace
	{
		// The row that goes up one level. It is a real entry rather than a separate
		// button so that the list reads as one column of folders.
		constexpr std::string_view ParentEntry = "..";

		std::string Lower(std::string text)
		{
			std::transform(
				text.begin(), text.end(), text.begin(), [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
			return text;
		}

		// A folder whose name starts with a dot is hidden from a picker: on the two
		// desktops the editor runs on those are configuration, not somewhere to put a
		// project.
		bool IsHidden(const std::filesystem::path& path)
		{
			const std::string name = FileSystem::ToUtf8(path.filename());
			return name.starts_with('.') || name.empty();
		}

		// The subfolders of `path`, sorted by name. Nothing else -- the `..` entry is
		// added by ListRows, which is the whole list a browser shows.
		std::vector<std::filesystem::path> ListSubFolders(const std::filesystem::path& path)
		{
			std::vector<std::filesystem::path> folders;
			std::error_code error;
			if (!std::filesystem::is_directory(path, error))
			{
				return folders;
			}

			for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(path, error))
			{
				if (error) break;
				if (!entry.is_directory(error) || error) continue;
				if (IsHidden(entry.path())) continue;
				folders.push_back(entry.path());
			}
			std::sort(folders.begin(), folders.end(),
				[](const std::filesystem::path& left, const std::filesystem::path& right)
				{
					const std::string leftName = Lower(FileSystem::ToUtf8(left.filename()));
					const std::string rightName = Lower(FileSystem::ToUtf8(right.filename()));
					return leftName < rightName;
				});
			return folders;
		}
	} // namespace

	std::vector<FolderBrowser::FolderRow> FolderBrowser::ListRows(const std::filesystem::path& path)
	{
		std::vector<FolderRow> rows;
		if (!std::filesystem::is_directory(path))
		{
			return rows;
		}
		if (path.has_parent_path() && path != path.root_path())
		{
			rows.push_back({ path.parent_path(), true });
		}
		for (const std::filesystem::path& folder : ListSubFolders(path))
		{
			rows.push_back({ folder, false });
		}
		return rows;
	}

	void FolderBrowser::Open(const std::filesystem::path& start)
	{
		std::filesystem::path folder = start.empty() ? std::filesystem::current_path() : std::filesystem::absolute(start);
		// A file names the folder it is in: the two callers hand over whatever the last
		// field held, which is a `.bsproj` for the open dialog.
		if (!std::filesystem::is_directory(folder)) folder = folder.parent_path();
		if (!std::filesystem::is_directory(folder)) folder = std::filesystem::current_path();

		m_Current = folder;
		m_Selected = -1;
		m_PathText = FileSystem::ToUtf8(folder);
		m_Open = true;
		// The popup is raised on the first `Draw` after this, not here: it has to be
		// raised from the window that begins it.
		m_Raised = false;
		Refresh();
		ImGui::SetNextWindowSize(ImVec2(520.0F, 420.0F), ImGuiCond_FirstUseEver);
	}

	void FolderBrowser::Refresh()
	{
		m_Selected = -1;
		m_Rows = ListRows(m_Current);
		if (m_Rows.empty() && !std::filesystem::is_directory(m_Current))
		{
			BS_CORE_WARN_TAG("Editor", "{} is not a folder", FileSystem::ToUtf8(m_Current));
		}
	}

	bool FolderBrowser::TakeResult(std::filesystem::path& out)
	{
		if (!m_HaveResult) return false;
		out = m_Result;
		m_HaveResult = false;
		return true;
	}

	void FolderBrowser::Draw(EditorIcons& icons)
	{
		if (!m_Open) return;

		// The popup is raised here rather than by whoever opened the browser, for the same
		// reason the chrome's dialogs raise theirs where they are drawn: a popup's id is
		// resolved against the id stack of the window that is current when it is asked for,
		// so an `OpenPopup` from a Browse button's window and a `BeginPopupModal` from here
		// name two different popups -- the button appears to do nothing and the picker never
		// appears at all. Raising it in the same call that begins it is the one place the two
		// ids cannot disagree.
		//
		// Once, not every frame. Raising it again after it has been answered would re-open
		// the picker the moment the answer closed it, which is what a Cancel button does:
		// the browser would reopen under the user's finger.
		if (!m_Raised)
		{
			m_Raised = true;
			ImGui::OpenPopup(WindowTitle);
		}

		if (!ImGui::BeginPopupModal(WindowTitle, nullptr, ImGuiWindowFlags_AlwaysAutoResize))
		{
			// The modal was closed by something other than a button -- the window manager,
			// or the Escape below.
			m_Open = false;
			return;
		}

		// Escape is Cancel here too. ImGui will not do it for us: a modal is left open on
		// purpose, so every dialog says for itself what the key means.
		CloseModalOnEscape();

		// The path, editable: pasting a path is faster than clicking through five levels,
		// and the field is the one part of the browser an agent can drive without a mouse.
		ImGui::SetNextItemWidth(-1.0F);
		const bool edited = ImGui::InputText("##path", &m_PathText);
		if (edited && ImGui::IsKeyPressed(ImGuiKey_Enter))
		{
			const std::filesystem::path typed = FileSystem::FromUtf8(m_PathText);
			if (std::filesystem::is_directory(typed))
			{
				m_Current = typed;
				Refresh();
			}
			else
			{
				BS_CORE_WARN_TAG("Editor", "{} is not a folder", m_PathText);
			}
		}

		ImGui::BeginChild("##list", ImVec2(-1.0F, 280.0F), true);
		const float rowGlyph = std::max(10.0F, ImGui::GetFrameHeight() - 4.0F);

		for (size_t index = 0; index < m_Rows.size(); ++index)
		{
			const FolderRow& row = m_Rows[index];
			ImGui::PushID(static_cast<int>(index));
			const ImVec2 rowStart = ImGui::GetCursorScreenPos();
			if (icons.IsReady())
			{
				icons.DrawAt(ImVec2(rowStart.x, rowStart.y + (ImGui::GetFrameHeight() - rowGlyph) * 0.5F), UiIcon::Folder, rowGlyph,
					ImGui::GetStyleColorVec4(ImGuiCol_Text));
				ImGui::SetCursorScreenPos(ImVec2(rowStart.x + rowGlyph + 6.0F, rowStart.y));
			}
			const std::string label = row.IsParent ? std::string(ParentEntry) : FileSystem::ToUtf8(row.Path.filename());
			ImGui::Selectable(label.c_str(), m_Selected == static_cast<int>(index), ImGuiSelectableFlags_SpanAllColumns);
			const bool clicked = ImGui::IsItemClicked();
			const bool doubled = clicked && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
			ImGui::PopID();

			if (clicked) m_Selected = static_cast<int>(index);
			if (doubled)
			{
				m_Current = row.IsParent ? m_Current.parent_path() : row.Path;
				m_PathText = FileSystem::ToUtf8(m_Current);
				Refresh();
			}
		}
		ImGui::EndChild();

		const size_t folderCount = !m_Rows.empty() && m_Rows.front().IsParent ? m_Rows.size() - 1 : m_Rows.size();
		ImGui::TextDisabled("%zu folder%s here", folderCount, folderCount == 1 ? "" : "s");

		// The two ways out: take the folder being looked at, or take the one that is
		// selected in the list. Both are the same gesture in the end, and offering both
		// means a person who typed a path and a person who clicked one both find a
		// button under the cursor.
		const std::filesystem::path chosen =
			m_Selected >= 0 && static_cast<size_t>(m_Selected) < m_Rows.size() ? m_Rows[static_cast<size_t>(m_Selected)].Path : m_Current;
		const bool chooseHere = ImGui::Button("Choose this folder", ImVec2(170.0F, 0.0F));
		ImGui::SameLine();
		if (ImGui::Button("Cancel", ImVec2(90.0F, 0.0F)))
		{
			m_Open = false;
			ImGui::CloseCurrentPopup();
		}

		if (chooseHere && std::filesystem::is_directory(chosen))
		{
			m_Result = chosen;
			m_HaveResult = true;
			m_Open = false;
			ImGui::CloseCurrentPopup();
		}

		ImGui::EndPopup();
	}
} // namespace Basalt::Editor
