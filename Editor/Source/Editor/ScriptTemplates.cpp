#include "ScriptTemplates.h"

namespace Basalt::Editor
{
	std::string BehaviourTemplate(std::string_view className)
	{
		const std::string name(className);
		return "local " + name + " = {\n\tProperties = {\n\t}\n}\n\nfunction " + name + ":OnCreate()\nend\n\nfunction " + name +
			":OnUpdate(dt)\nend\n\nreturn " + name + "\n";
	}

	std::string LuaIdentifierOf(std::string_view stem)
	{
		const auto startsIdentifier = [](const char character)
		{ return character == '_' || (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z'); };
		const auto isIdentifierPart = [startsIdentifier](const char character)
		{ return startsIdentifier(character) || (character >= '0' && character <= '9'); };

		std::string name;
		name.reserve(stem.size());
		for (const char character : stem)
			name.push_back(isIdentifierPart(character) ? character : '_');
		if (name.empty() || !startsIdentifier(name.front())) name.insert(name.begin(), '_');
		return name;
	}

	std::string EmptyTemplate(std::string_view className)
	{
		return "local " + std::string(className) + " = {}\n\nreturn " + std::string(className) + "\n";
	}
} // namespace Basalt::Editor
