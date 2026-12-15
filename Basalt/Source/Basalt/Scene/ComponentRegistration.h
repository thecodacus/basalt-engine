#pragma once

namespace Basalt
{
	// Registers every engine component with the ComponentRegistry, in the row order of
	// 05-ECS-Scene.md section 5.2.1 (03-CoreSystems.md section 3.10.4). Called once by
	// ComponentRegistry::Initialize(); the registry is immutable afterwards.
	void RegisterEngineComponents();
}
