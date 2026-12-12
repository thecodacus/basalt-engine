// basaltctl entry point, docs/design/02-RepoAndBuild.md section 2.1.
// The agent CLI and MCP stdio server. Stand-alone: it links only
// nlohmann_json and cpp-httplib, never Basalt. The real CLI lands in M10.

#include <cstdio>

int main(int argc, char** argv)
{
	(void)argc;
	(void)argv;
	std::fputs("basaltctl: not implemented yet\n", stderr);
	return 0;
}
