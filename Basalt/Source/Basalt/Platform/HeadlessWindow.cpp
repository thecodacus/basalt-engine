// The headless window implementation, docs/design/03-CoreSystems.md
// section 3.6.1.

#include "Basalt/Platform/HeadlessWindow.h"

namespace Basalt
{
	HeadlessWindow::HeadlessWindow(const WindowSpecification& specification)
		: m_Title(specification.Title),
		  m_Width(specification.Width),
		  m_Height(specification.Height),
		  m_VSync(specification.VSync),
		  m_Fullscreen(specification.Fullscreen)
	{
	}
}
