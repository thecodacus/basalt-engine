// BasaltRuntime entry point, docs/design/02-RepoAndBuild.md section 2.1.
// The exported game executable. Real startup (game.json, CLI, layers) lands
// in M1/M15; until then it is a placeholder.

#include <cstdio>

int main(int argc, char** argv)
{
	(void)argc;
	(void)argv;
	std::fputs("BasaltRuntime: not implemented yet\n", stderr);
	return 0;
}
